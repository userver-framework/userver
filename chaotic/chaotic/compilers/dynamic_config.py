import hashlib
import json
import os
import pathlib
import subprocess
from typing import Any

import jinja2
import yaml

from chaotic import cpp_format
from chaotic import cpp_names
from chaotic import main
from chaotic.back.cpp import renderer
from chaotic.back.cpp import translator
from chaotic.back.cpp import types as cpp_types
from chaotic.front import parser as front_parser
from chaotic.front import ref
from chaotic.front import ref_resolver
from chaotic.front import types as front_types

INCLUDE_DIRS = [
    str(pathlib.Path(__file__).parent.parent.parent / 'include'),
    str(pathlib.Path(__file__).parent.parent.parent.parent / 'universal' / 'include'),
]
TEMPLATE_DIR = str(pathlib.Path(__file__).parent / 'dynamic_config' / 'templates')

CLANG_FORMAT_BIN = None


def get_clang_format_bin():
    global CLANG_FORMAT_BIN  # pylint: disable=global-statement
    if CLANG_FORMAT_BIN is not None:
        return CLANG_FORMAT_BIN

    if os.environ.get('CODEGEN_FORMAT'):
        ya_bin = (
            pathlib.Path(
                __file__,
            ).parent.parent.parent.parent.parent.parent.parent
            / 'ya'
        )
        CLANG_FORMAT_BIN = subprocess.check_output(
            [str(ya_bin), 'tool', 'clang-format', '--print-path'],
            encoding='utf-8',
        ).strip()
    else:
        CLANG_FORMAT_BIN = ''
    return CLANG_FORMAT_BIN


def taxi_alias(type_name: str) -> str:
    return cpp_names.camel_case(type_name.split('::')[-1], True)


# TODO: move to compilers.common?
def write_file(filepath: str, content: str) -> None:
    os.makedirs(os.path.dirname(filepath), exist_ok=True)

    if os.path.exists(filepath):
        with open(filepath, 'r', encoding='utf8') as ifile:
            old_content = ifile.read()
            if old_content == content:
                return

    with open(filepath, 'w') as ofile:
        ofile.write(content)


RE_SPECIALS = '(|[]\\{*+?$^.'


def escape_re_pattern(pattern: str) -> str:
    return ''.join([('\\' if c in RE_SPECIALS else '') + c for c in pattern])


def enrich_jinja_env(env: jinja2.Environment) -> None:
    env.globals['camel_case'] = cpp_names.camel_case
    env.globals['taxi_alias'] = taxi_alias


def hash_schema(schema: Any) -> str:
    """SHA-256 of the canonical JSON of the given schema dict."""
    canonical = json.dumps(schema, sort_keys=True, separators=(',', ':'), ensure_ascii=False)
    return hashlib.sha256(canonical.encode('utf-8')).hexdigest()


class CompilerBase:
    def __init__(self, *, strict_parsing_default: bool, split_validator_includes: bool = False) -> None:
        self._variables_types: dict[str, dict[str, cpp_types.CppType]] = {}
        self._definitions: dict[
            str,
            tuple[front_types.ResolvedSchemas, dict[str, cpp_types.CppType]],
        ] = {}
        self._defaults: dict[str, Any] = {}
        self._schema_hashes: dict[str, str] = {}
        self.seen_includes: dict[str, set[str]] = {}
        self._strict_parsing_default = strict_parsing_default
        self._split_validator_includes = split_validator_includes

    def extract_definition_names(self, filepath: str) -> list[str]:
        content = front_parser.load_schema_file(filepath, yaml_loader=getattr(yaml, 'CLoader', yaml.Loader))
        return list(set(self._extract_definition_names(content)) - {''})

    def _extract_definition_names(self, content: Any) -> list[str]:
        if isinstance(content, dict):
            refs = []
            ref_ = content.get('$ref')
            if isinstance(ref_, str):
                filename = ref.Ref(ref_).file
                refs.append(filename)

            for _, value in ref_resolver.iter_schema_items(content):
                refs += self._extract_definition_names(value)

            return refs

        if isinstance(content, list):
            refs = []
            for value in content:
                refs += self._extract_definition_names(value)
            return refs

        return []

    def extract_variable_type(self) -> cpp_types.CppType:
        keys = list(self._variables_types.keys())
        assert len(keys) == 1
        name = keys[0]

        name_lower = self.format_ns_name(name)
        var_types = self._variables_types[name]
        return var_types[f'::taxi_config::{name_lower}::VariableTypeRaw']

    def format_ns_name(self, name: str) -> str:
        return name.lower().replace('/', '_').replace('-', '_').split('.')[0]

    def parse_definition(
        self,
        filepath: str,
        name: str,
        include_dirs: list[str] | None = [],
    ) -> None:
        name_lower = self.format_ns_name(name)
        name_map = [main.NameMapItem('/([^/]+)/={0}')]
        # fname = f'taxi_config/definitions/{name}'
        fname = f'{name}'

        schemas, types, seen_includes = self._generate_types(
            filepath,
            namespace=f'taxi_config::{name_lower}',
            name_map=name_map,
            erase_prefix='',
            fname=fname,
            include_dirs=include_dirs,
        )
        self._definitions[name] = (schemas, types)
        self.seen_includes[filepath] = seen_includes

    def definitions_includes_hpp(self) -> list[str]:
        types = self._collect_types()
        includes: list[str] = []
        for type_ in types.values():
            includes += type_.declaration_includes()
        return sorted(set(includes))

    def definitions_includes_cpp(self) -> list[str]:
        types = self._collect_types()
        includes: list[str] = []
        for type_ in types.values():
            includes += type_.definition_includes()
        return sorted(set(includes))

    def parse_variable(
        self,
        filepath: str,
        name: str,
        namespace: str,
        include_dirs: list[str] | None = [],
    ) -> None:
        name_lower = self.format_ns_name(name)
        name_map = [
            # Variable type
            main.NameMapItem('/schema/=VariableTypeRaw'),
            # Aux. types
            main.NameMapItem('/schema/definitions/([^/]+)/={0}'),
        ]
        # The virtual name is used for generated filepath identification
        # fname = f'taxi_config/variables/{name}.types.yaml'
        fname = f'{name}'

        schemas, types, seen_includes = self._generate_types(
            filepath,
            namespace=f'{namespace}::{name_lower}',
            erase_prefix='/schema',
            name_map=name_map,
            fname=fname,
            include_dirs=include_dirs,
        )

        self._variables_types[name] = types
        self._parse_variable_file(filepath, name)
        self.seen_includes[filepath] = seen_includes

    def _collect_schemas(self) -> list[front_types.ResolvedSchemas]:
        schemas = []
        for def_schemas, _definitions in self._definitions.values():
            schemas.append(def_schemas)
        return schemas

    def _collect_types(self) -> dict[str, cpp_types.CppType]:
        types = {}
        for _def_schemas, definitions in self._definitions.values():
            types.update(definitions)
        return types

    def _generate_types(
        self,
        filepath: str,
        namespace: str,
        erase_prefix: str,
        name_map,
        fname: str,
        include_dirs: list[str] | None,
    ) -> tuple[front_types.ResolvedSchemas, dict[str, cpp_types.CppType], set[str]]:
        schemas = main.read_schemas(
            erase_path_prefix=erase_prefix,
            filepaths=[filepath],
            name_map=name_map,
            file_map=[main.NameMapItem(escape_re_pattern(filepath) + '=' + fname)],
            dependencies=self._collect_schemas(),
        )
        cpp_name_func = main.generate_cpp_name_func(
            name_map=name_map,
            erase_prefix=erase_prefix,
        )
        # `include_dirs=None` disables the "does x-usrv-cpp-type header exist"
        # check altogether (see GeneratorConfig.include_dirs), which is useful
        # for build systems (e.g. ya.make) that cannot cheaply
        # provide the real include search path at codegen time.
        merged_include_dirs = None if include_dirs is None else include_dirs + INCLUDE_DIRS
        gen = translator.Generator(
            config=translator.GeneratorConfig(
                include_dirs=merged_include_dirs,
                namespaces={fname: namespace},
                infile_to_name_func=cpp_name_func,
                autodiscover_default_dict=True,
                strict_parsing_default=self._strict_parsing_default,
                split_validator_includes=self._split_validator_includes,
            ),
        )
        types = gen.generate_types(
            schemas,
            external_schemas=self._collect_types(),
        )
        return schemas, types, gen.seen_includes

    def variables_includes_hpp(self, name: str) -> list[str]:
        types = self._variables_types[name]
        includes: list[str] = []
        for type_ in types.values():
            includes += type_.declaration_includes()

        return sorted(set(includes))

    def variables_includes_cpp(self, name: str) -> list[str]:
        types = self._variables_types[name]
        includes: list[str] = []
        for type_ in types.values():
            includes += type_.definition_includes()
        return sorted(set(includes))

    def variables_external_includes_hpp(self, name: str) -> list[str]:
        types = self._variables_types[name]
        return self.renderer_for_variable(
            name,
            False,
            False,
            namespace='taxi_config',
        ).extract_external_includes(types, '')

    def compute_schema_hash(self, filepath: str, schema: Any) -> str:
        """Compute the schema hash for a config variable.

        Overridable hook: subclasses may need extra processing before
        hashing (e.g. inlining external $ref values), see
        util/dynamic_configs/dynamic_configs.py.
        """
        return hash_schema(schema)

    def _parse_variable_file(self, filepath: str, name: str) -> None:
        """Read the config file once, extracting default value and schema hash."""
        content = front_parser.load_schema_file(filepath, yaml_loader=getattr(yaml, 'CLoader', yaml.Loader))
        self._defaults[name] = content['default']
        schema = content.get('schema')
        if not schema:
            raise ValueError(f"Config '{name}' has no 'schema' field. A schema is required for chaotic codegen.")
        self._schema_hashes[name] = self.compute_schema_hash(filepath, schema)

    def _jinja(self) -> jinja2.Environment:
        raise NotImplementedError()

    def create_aliases(
        self,
        types: dict[str, cpp_types.CppType],
    ) -> list[tuple[str, str]]:
        return []

    def renderer_for_variable(
        self,
        name: str,
        parse_extra_formats: bool,
        generate_stream_writer: bool,
        namespace: str,
    ) -> renderer.OneToOneFileRenderer:
        return renderer.OneToOneFileRenderer(
            relative_to='/',
            vfilepath_to_relfilepath={
                name: f'{namespace}/variables/{name}.types.hpp',
                **{
                    name: (f'{namespace}/definitions/{name.split(".")[0].replace("/", "_")}.hpp')
                    for name in self._definitions
                },
            },
            clang_format_bin=get_clang_format_bin(),
            parse_extra_formats=parse_extra_formats,
            generate_serializer=parse_extra_formats,
            generate_sax_parser=False,
            generate_stream_writer=False,
        )

    def variable_type(self, name: str) -> str:
        types = self._variables_types[name]
        name_lower = self.format_ns_name(name)
        var_type = types[f'::taxi_config::{name_lower}::VariableTypeRaw']
        return var_type.cpp_user_name()

    # TODO: move jinja files to arcadia_compiler
    def generate_variable(
        self,
        name: str,
        output_dir: str,
        parse_extra_formats: bool,
        generate_stream_writer: bool = False,
        namespace: str = 'taxi_config',
        generate_taxi_aliases: bool = True,
    ) -> None:
        types = self._variables_types[name]
        outputs = self.renderer_for_variable(name, parse_extra_formats, generate_stream_writer, namespace).render(
            types,
            local_pair_header=False,
            # pair_header=f'taxi_config/variables/{name}.types.hpp',
        )

        name_lower = self.format_ns_name(name)
        var_type = types[f'::{namespace}::{name_lower}::VariableTypeRaw']

        types_cpp = ''
        assert len(outputs) == 1
        for file in outputs[0].files:
            if file.ext == '.cpp':
                assert not types_cpp, f'Several .cpp files are rendered for dynamic config variable {name}'
                types_cpp = file.content
                continue
            write_file(
                os.path.join(
                    output_dir,
                    file.subdir + f'{namespace}/variables/{name}.types' + file.ext,
                ),
                file.content,
            )
        assert types_cpp, f'No .cpp file is rendered for dynamic config variable {name}'

        # variable.{hpp,cpp}
        schema_hash = self._schema_hashes[name]

        env = {
            'types_hpp': f'{namespace}/variables/{name}.types.hpp',
            'variable_hpp': f'{namespace}/variables/{name}.hpp',
            'name_lower': name_lower,
            'name': name,
            'type': var_type.parser_type('', ''),
            'types': types,
            'aliases': self.create_aliases(types),
            'cpp_type': var_type,
            'cpp_user_type': var_type.cpp_user_name(),
            'default_value': json.dumps(self._defaults[name]),
            'schema_hash': schema_hash,
            'namespace': namespace,
            'generate_taxi_aliases': generate_taxi_aliases,
            'types_cpp': types_cpp,
        }

        tpl = self._jinja().get_template('variable.hpp.jinja')
        write_file(
            os.path.join(
                output_dir,
                f'include/{namespace}/variables/{name}.hpp',
            ),
            cpp_format.format_pp(
                tpl.render(env),
                binary=get_clang_format_bin(),
            ),
        )

        tpl = self._jinja().get_template('variable.cpp.jinja')
        write_file(
            os.path.join(output_dir, f'src/{namespace}/variables/{name}.cpp'),
            cpp_format.format_pp(
                tpl.render(env),
                binary=get_clang_format_bin(),
            ),
        )

    def generate_definition(
        self,
        name: str,
        output_dir: str,
        parse_extra_formats: bool,
    ) -> None:
        _schemas, types = self._definitions[name]
        outputs = renderer.OneToOneFileRenderer(
            relative_to='/',
            vfilepath_to_relfilepath={name: f'taxi_config/definitions/{name}'},
            clang_format_bin=get_clang_format_bin(),
            parse_extra_formats=parse_extra_formats,
            generate_serializer=parse_extra_formats,
        ).render(
            types,
            local_pair_header=False,
            pair_header=f'taxi_config/definitions/{name}',
        )

        # types.{hpp,cpp}
        assert len(outputs) == 1
        for file in outputs[0].files:
            write_file(
                os.path.join(
                    output_dir,
                    file.subdir + f'taxi_config/definitions/{name}' + file.ext,
                ),
                file.content,
            )


def make_oss_env():
    loader = jinja2.FileSystemLoader(TEMPLATE_DIR)
    env = jinja2.Environment(loader=loader)
    enrich_jinja_env(env)
    return env


def make_arcadia_env():
    import library.python.resource as arc_resource

    def arc_resource_loader(name: str) -> jinja2.BaseLoader:
        # TODO: move to uservices
        return arc_resource.resfs_read(
            f'taxi/uservices/userver/chaotic/chaotic/compilers/dynamic_config/templates/{name}',
        ).decode('utf-8')

    loader = jinja2.FunctionLoader(arc_resource_loader)

    env = jinja2.Environment(loader=loader)
    enrich_jinja_env(env)
    return env


def make_env():
    try:
        return make_arcadia_env()
    except ImportError:
        return make_oss_env()


JINJA_ENV = make_env()


class Compiler(CompilerBase):
    def _jinja(self) -> jinja2.Environment:
        return JINJA_ENV
