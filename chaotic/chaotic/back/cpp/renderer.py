import collections
from collections.abc import Iterable
import dataclasses
import os
import pathlib

import jinja2

from chaotic import cpp_format
from chaotic import jinja_env
from chaotic.back.cpp import types as cpp_types
from chaotic.front import types

PARENT_DIR = os.path.dirname(__file__)
FORMATS_JSON = '::formats::json'


@dataclasses.dataclass
class CppOutputFile:
    content: str
    ext: str
    subdir: str


@dataclasses.dataclass
class CppOutput:
    filepath_wo_ext: str
    files: list[CppOutputFile]


current_namespace = ''  # pylint: disable=invalid-name


def get_current_namespace() -> str:
    return current_namespace


def close_namespace() -> str:
    if current_namespace:
        data = ''
        for name in reversed(current_namespace.split('::')):
            if name:
                data += '}  // namespace ' + name + '\n'
        return data
    else:
        return ''


def open_namespace(new_ns: str) -> str:
    # pylint: disable=global-statement
    global current_namespace
    current_namespace = new_ns

    if new_ns:
        res = ''
        for namespace in new_ns.split('::'):
            if namespace:
                res += f'namespace {namespace} {{'
        return res
    else:
        return ''


def shortest_cpp_name(type_: cpp_types.CppType, blacklist: list[str] | None = None) -> str:
    if blacklist is None:
        blacklist = []

    resolved = type_.resolved()
    if isinstance(resolved, cpp_types.CppOpenEnum):
        if isinstance(type_, cpp_types.CppRef) and not type_.indirect and not resolved.user_cpp_type:
            return resolved.known.cpp_global_name()
        return type_.cpp_user_name()

    if isinstance(type_, (cpp_types.CppRef, cpp_types.CppArray)):
        return type_.cpp_global_name()

    shortest = type_.raw_cpp_type.in_scope(get_current_namespace())
    if shortest.split('::')[0] not in blacklist:
        return shortest
    else:
        # Name collision, fallback to fully qualified name
        return type_.cpp_global_name()


def enum_map_name(type_: cpp_types.CppType) -> str:
    # In separates scopes. Escape literal In and _ with digits, which cannot start a C++ identifier.
    name = shortest_cpp_name(type_).removeprefix('::').replace('In', 'In0').replace('_', 'In1')
    return 'k' + 'In'.join(reversed(name.split('::'))) + 'Mapping'


def cpp_namespace(name: str) -> str:
    if '::' not in name:
        return ''
    ns_part, _name_part = name.rsplit('::', 1)
    return ns_part


def cpp_type(name: str) -> str:
    if '::' not in name:
        return name
    _ns_part, name_part = name.rsplit('::', 1)
    return name_part


def declaration_includes(types: list[cpp_types.CppType]) -> list[str]:
    includes = set()
    for type_ in types:
        includes.update(set(type_.declaration_includes()))
    return sorted(includes)


def definition_includes(types: list[cpp_types.CppType]) -> list[str]:
    includes = set()
    for type_ in types:
        includes.update(set(type_.definition_includes()))
    return sorted(includes)


def sax_parser_includes(types: list[cpp_types.CppType]) -> list[str]:
    includes = set()
    for type_ in types:
        includes.update(set(type_.sax_parser_includes()))
    return sorted(includes)


def needs_emitted_fields(
    types: Iterable[cpp_types.CppType], generate_serializer: bool, generate_stream_writer: bool
) -> bool:
    if not (generate_serializer and generate_stream_writer):
        return False

    def tracks_fields(type_: cpp_types.CppType) -> bool:
        if isinstance(type_, cpp_types.CppStruct) and type_.need_stream_writer() and type_.extra_type and type_.fields:
            return True
        for child in type_.subtypes():
            if tracks_fields(child):
                return True
        return False

    for type_ in types:
        if tracks_fields(type_):
            return True
    return False


def has_json_parse(parse_formats: list[str]) -> bool:
    return FORMATS_JSON in parse_formats


def extra_cpp_type(type_: cpp_types.CppStruct) -> str:
    extra_type = type_.extra_type
    if extra_type is True:
        return 'USERVER_NAMESPACE::formats::json::Value'
    else:
        assert isinstance(extra_type, cpp_types.CppType)
        container = type_.extra_container()
        return f'{container}<std::string, {extra_type.cpp_user_name()}>'


def extra_cpp_parser_type(extra_type: cpp_types.CppType) -> str:
    assert isinstance(extra_type, cpp_types.CppType)
    return extra_type.parser_type(ns='TODO', name='Extra')


def cpp_struct_is_strict_parsing(struct: cpp_types.CppStruct) -> bool:
    assert isinstance(struct, cpp_types.CppStruct)
    return struct.strict_parsing and not struct.extra_type


def make_env() -> jinja2.Environment:
    env = jinja_env.make_env(
        'chaotic/chaotic/back/cpp',
        os.path.join(PARENT_DIR),
    )

    env.filters['cpp_string_literal'] = cpp_format.string_literal
    env.globals['enumerate'] = enumerate

    env.globals['cpp_struct_is_strict_parsing'] = cpp_struct_is_strict_parsing

    env.globals['declaration_includes'] = declaration_includes
    env.globals['needs_emitted_fields'] = needs_emitted_fields
    env.globals['definition_includes'] = definition_includes
    env.globals['sax_parser_includes'] = sax_parser_includes

    env.globals['cpp_namespace'] = cpp_namespace
    env.globals['cpp_type'] = cpp_type

    env.globals['extra_cpp_type'] = extra_cpp_type
    env.globals['extra_cpp_parser_type'] = extra_cpp_parser_type

    env.globals['open_namespace'] = open_namespace
    env.globals['close_namespace'] = close_namespace
    env.globals['get_current_namespace'] = get_current_namespace
    env.globals['shortest_cpp_name'] = shortest_cpp_name
    env.globals['enum_map_name'] = enum_map_name
    env.globals['has_json_parse'] = has_json_parse

    return env


JINJA_ENV = make_env()


class OneToOneFileRenderer:
    def __init__(
        self,
        *,
        relative_to: str,
        vfilepath_to_relfilepath: dict[str, str],
        clang_format_bin: str,
        parse_extra_formats: bool = False,
        generate_serializer: bool = False,
        generate_sax_parser: bool = False,
        generate_stream_writer: bool = False,
    ) -> None:
        self._relative_to = relative_to
        self._vfilepath_to_relfilepath_map = vfilepath_to_relfilepath
        self._clang_format_bin = clang_format_bin
        self._parse_extra_formats = parse_extra_formats
        self._generate_serializer = generate_serializer
        self._generate_sax_parser = generate_sax_parser
        self._generate_stream_writer = generate_stream_writer

    @staticmethod
    def filepath_wo_ext(filepath: str) -> str:
        path = pathlib.Path(filepath)
        return str(path.parent / path.stem)

    def _vfilepath_to_relfilepath(self, vfilepath: str) -> str:
        return self._vfilepath_to_relfilepath_map[vfilepath]

    def extract_external_includes(
        self,
        types_cpp: dict[str, cpp_types.CppType],
        ignore_filepath_wo_ext: str,
    ) -> list[str]:
        return list(map(self.filepath_to_include, self.extract_external_stems(types_cpp, ignore_filepath_wo_ext)))

    def extract_external_sax_parser_includes(
        self,
        types_cpp: dict[str, cpp_types.CppType],
        ignore_filepath_wo_ext: str,
    ) -> list[str]:
        return list(
            map(self.filepath_to_sax_parser_include, self.extract_external_stems(types_cpp, ignore_filepath_wo_ext))
        )

    def extract_external_stems(
        self,
        types_cpp: dict[str, cpp_types.CppType],
        ignore_filepath_wo_ext: str,
    ) -> list[str]:
        result = set()

        def visitor(
            schema: types.Schema,
            _parent: types.Schema | None,
        ) -> None:
            if not isinstance(schema, types.Ref):
                return

            filepath = self.filepath_wo_ext(
                self._vfilepath_to_relfilepath(
                    schema.schema_.source_location().filepath,
                ),
            )
            if filepath != ignore_filepath_wo_ext:
                result.add(filepath)

        for type_ in types_cpp.values():
            assert type_.json_schema
            visitor(type_.json_schema, None)
            type_.json_schema.visit_children(visitor)

        return sorted(result)

    def filepath_to_smth(self, filepath_wo_ext: str, ext: str) -> str:
        if filepath_wo_ext.startswith('/'):
            return os.path.relpath(filepath_wo_ext, self._relative_to) + ext
        else:
            return filepath_wo_ext + ext

    def filepath_to_include(self, filepath_wo_ext: str) -> str:
        return self.filepath_to_smth(filepath_wo_ext, '.hpp')

    def filepath_to_sax_parser_include(self, filepath_wo_ext: str) -> str:
        return self.filepath_to_smth(filepath_wo_ext, '_sax_parsers.hpp')

    def render(
        self,
        types: dict[str, cpp_types.CppType],
        local_pair_header=True,
        pair_header: str | None = None,
    ) -> list[CppOutput]:
        files: dict[str, dict[str, cpp_types.CppType]] = collections.defaultdict(dict)

        for name, type_ in types.items():
            assert type_.json_schema
            filepath = self.filepath_wo_ext(
                self._vfilepath_to_relfilepath(
                    type_.json_schema.source_location().filepath,
                ),
            )
            files[str(filepath)][name] = type_

        if self._parse_extra_formats:
            parse_formats = [
                FORMATS_JSON,
                '::formats::yaml',
                '::yaml_config',
            ]
        else:
            parse_formats = [FORMATS_JSON]

        output = []
        for filepath_wo_ext, types_cpp in files.items():
            external_includes = self.extract_external_includes(
                types_cpp,
                filepath_wo_ext,
            )
            external_sax_parser_includes = self.extract_external_sax_parser_includes(
                types_cpp,
                filepath_wo_ext,
            )

            if pair_header:
                p_header = pair_header
            else:
                if local_pair_header:
                    p_header = os.path.basename(filepath_wo_ext)
                else:
                    p_header = filepath_wo_ext

            assert not self._generate_sax_parser or has_json_parse(parse_formats), (
                'SAX parsing requires JSON parse format'
            )
            env = {
                'pair_header': p_header,
                'types': types_cpp,
                'userver': 'USERVER_NAMESPACE',
                'external_includes': external_includes,
                'external_sax_parser_includes': external_sax_parser_includes,
                'parse_formats': parse_formats,
                'generate_serializer': self._generate_serializer,
                'generate_sax_parser': self._generate_sax_parser,
                'generate_stream_writer': self._generate_stream_writer,
            }

            output_files: list[CppOutputFile] = []

            tpl = JINJA_ENV.get_template('templates/type_fwd.hpp.jinja')
            fwd_hpp = tpl.render(types=types_cpp)
            fwd_hpp = cpp_format.format_pp(
                fwd_hpp,
                binary=self._clang_format_bin,
            )
            output_files.append(
                CppOutputFile(
                    content=fwd_hpp,
                    ext='_fwd.hpp',
                    subdir='include/',
                )
            )

            tpl = JINJA_ENV.get_template('templates/type.hpp.jinja')
            hpp = tpl.render(**env)
            hpp = cpp_format.format_pp(hpp, binary=self._clang_format_bin)
            output_files.append(
                CppOutputFile(
                    content=hpp,
                    ext='.hpp',
                    subdir='include/',
                ),
            )

            tpl = JINJA_ENV.get_template('templates/type_parsers.ipp.jinja')
            parsers_ipp = tpl.render(**env)
            parsers_ipp = cpp_format.format_pp(
                parsers_ipp,
                binary=self._clang_format_bin,
            )
            output_files.append(
                CppOutputFile(
                    content=parsers_ipp,
                    ext='_parsers.ipp',
                    subdir='include/',
                )
            )

            if self._generate_sax_parser:
                tpl = JINJA_ENV.get_template('templates/type_sax_parsers.hpp.jinja')
                sax_parsers_hpp = tpl.render(**env)
                sax_parsers_hpp = cpp_format.format_pp(
                    sax_parsers_hpp,
                    binary=self._clang_format_bin,
                )
                output_files.append(
                    CppOutputFile(
                        content=sax_parsers_hpp,
                        ext='_sax_parsers.hpp',
                        subdir='include/',
                    )
                )

            tpl = JINJA_ENV.get_template('templates/type.cpp.jinja')
            cpp = tpl.render(**env)
            cpp = cpp_format.format_pp(cpp, binary=self._clang_format_bin)
            output_files.append(CppOutputFile(content=cpp, ext='.cpp', subdir='src/'))

            output.append(
                CppOutput(
                    filepath_wo_ext=filepath_wo_ext,
                    files=output_files,
                ),
            )

        return output
