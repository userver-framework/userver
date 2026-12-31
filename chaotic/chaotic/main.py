import argparse
from collections.abc import Callable
import dataclasses
import os
import pathlib
import re
import sys
from typing import Any

import yaml

from chaotic import cpp_names
from chaotic import error
from chaotic.back.cpp import renderer
from chaotic.back.cpp import translator
from chaotic.front import parser as front_parser
from chaotic.front import ref_resolver
from chaotic.front import types


@dataclasses.dataclass(init=False)
class NameMapItem:
    pattern: re.Pattern
    dest: str  # string for str.format()

    def __init__(self, data: str):
        groups = data.split('=')
        if len(groups) != 2:
            raise Exception(f'-n arg must contain "=" ({data})')

        pattern, dest = groups
        self.pattern = re.compile(pattern)
        self.dest = dest

    def match(self, data: str, *, stem: str) -> str | None:
        match = self.pattern.fullmatch(data)  # pylint: disable=no-member
        if match:
            return self.dest.format(*match.groups(), stem=stem)
        return None


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        '-n',
        '--name-map',
        type=NameMapItem,
        required=True,
        action='append',
        help='in-file path (e.g. /schemas/Type) to C++ type mapping',
    )

    parser.add_argument(
        '-e',
        '--erase-path-prefix',
        type=str,
        default='',
        help='Erase path prefix from $refs',
    )

    parser.add_argument(
        '--parse-extra-formats',
        action='store_true',
        help='Parse extra formats besides json (yaml, yaml_config)',
    )
    parser.add_argument(
        '--generate-serializers',
        action='store_true',
        help='Generate JSON serializers for generated types',
    )
    parser.add_argument(
        '--no-sax-parse',
        action='store_false',
        dest='generate_sax_parser',
        help='Do not generate JSON SAX parsers',
    )
    parser.add_argument(
        '--no-stream-writer',
        action='store_false',
        dest='generate_stream_writer',
        help='Do not generate JSON stream writers (serializers)',
    )

    parser.add_argument(
        '-o',
        '--output-dir',
        type=str,
        required=True,
        help='Directory to generate files in',
    )
    parser.add_argument(
        '--relative-to',
        type=str,
        required=True,
        help='Directory for input files root',  # TODO: wording
    )
    parser.add_argument(
        '-I',
        '--include-dir',
        action='append',
        help=(
            'Path to search for include files for x-usrv-cpp-type, used only '
            'to produce a nicer error message if the header is missing.'
        ),
    )
    parser.add_argument(
        '--no-check-includes',
        action='store_false',
        dest='check_includes',
        help='Do not check that x-usrv-cpp-type headers exist',
    )
    parser.add_argument(
        '--clang-format',
        default='clang-format',
        help=(
            'clang-format binary name. Can be either binary name in $PATH or '
            'full filepath to a binary file. Set to empty for no formatting.'
        ),
    )
    parser.add_argument(
        'file',
        type=str,
        nargs='+',
        help='yaml/json input filename',
    )
    return parser.parse_args()


def generate_cpp_name_func(
    name_map: list[NameMapItem],
    erase_prefix: str,
) -> Callable:
    def cpp_name_func(schema_name: str, stem: str) -> str:
        # `{stem}` lands in a C++ name, so a file like `station.internal.yaml`
        # must not put `station.internal` there.
        cpp_stem = cpp_names.cpp_identifier(stem)
        for item in name_map:
            s = erase_prefix + schema_name + '/'
            cpp_name = item.match(s, stem=cpp_stem)
            if cpp_name:
                return cpp_name
        raise Exception(f'Cannot match name: {schema_name}')

    return cpp_name_func


def vfilepath_from_filepath(filepath: str, file_map: list[NameMapItem]) -> str:
    for item in file_map:
        vfilepath = item.match(filepath, stem=pathlib.Path(filepath).stem)
        if vfilepath:
            return vfilepath
    raise Exception(f'Cannot match path: {filepath}')


def traverse_dfs(path: str, data: Any):
    if not isinstance(data, dict):
        return

    items_to_remove = []
    for name, item in data.items():
        subpath = f'{path}{name}/'

        feed = None
        sticky_feed = False
        res = None
        gen = traverse_dfs(subpath, item)
        try:
            while True:
                res = gen.send(feed)
                feed = yield res
                sticky_feed = sticky_feed or feed
        except (GeneratorExit, StopIteration):
            if feed:
                items_to_remove.append(name)
            elif sticky_feed and item == {}:
                items_to_remove.append(name)

    for item in items_to_remove:
        del data[item]

    yield path, data


def extract_schemas_to_scan(
    inp: dict,
    name_map: list[NameMapItem],
) -> dict[str, Any]:
    schemas = []

    gen = traverse_dfs('/', inp)
    ok_ = None
    while True:
        try:
            path, data = gen.send(ok_)
            # print('path ', path)
            ok_ = False
            for item in name_map:
                if item.pattern.fullmatch(path):
                    schemas.append((path, data))
                    ok_ = True
                    break
        except (GeneratorExit, StopIteration):
            break

    return dict(schemas)


def read_schemas(
    erase_path_prefix: str,
    filepaths: list[str],
    name_map,
    file_map,
    dependencies: list[types.ResolvedSchemas] = [],
) -> types.ResolvedSchemas:
    config = front_parser.ParserConfig(erase_prefix=erase_path_prefix)
    rr = ref_resolver.RefResolver()

    schemas = []
    for fname in filepaths:
        data = front_parser.load_schema_file(fname, yaml_loader=getattr(yaml, 'CLoader', yaml.Loader))

        scan_objects = extract_schemas_to_scan(data, name_map)

        vfilepath = vfilepath_from_filepath(fname, file_map)
        parser = front_parser.SchemaParser(
            config=config,
            full_filepath=fname,
            full_vfilepath=vfilepath,
        )
        for path, obj in rr.sort_json_types(
            scan_objects,
            erase_path_prefix,
        ).items():
            parser.parse_schema(path.rstrip('/'), obj)
        schemas.append(parser.parsed_schemas())

    dep_resolved = {}
    for dependency in dependencies:
        dep_resolved.update(dependency.schemas)
    return rr.sort_schemas(
        types.ParsedSchemas.merge(schemas),
        external_schemas=types.ResolvedSchemas(schemas=dep_resolved),
    )


def write_file(filepath: str, content: str) -> None:
    if os.path.exists(filepath):
        with open(filepath, 'r', encoding='utf8') as ifile:
            old_content = ifile.read()
            if old_content == content:
                return

    with open(filepath, 'w') as ofile:
        ofile.write(content)


def main() -> None:
    args = parse_args()

    try:
        schemas = read_schemas(
            args.erase_path_prefix,
            args.file,
            args.name_map,
            [NameMapItem('(.*)={0}')],
        )
        cpp_name_func = generate_cpp_name_func(
            args.name_map,
            args.erase_path_prefix,
        )

        gen = translator.Generator(
            config=translator.GeneratorConfig(
                include_dirs=None if not args.check_includes else args.include_dir or [],
                namespaces={file: '' for file in args.file},
                infile_to_name_func=cpp_name_func,
            ),
        )
        types = gen.generate_types(schemas, external_schemas={})
    except error.BaseError as exc:
        print(exc, file=sys.stderr)
        sys.exit(1)

    outputs = renderer.OneToOneFileRenderer(
        relative_to=args.relative_to,
        # The renderer strips the extension; stripping it here as well would
        # turn `station.internal.yaml` into `station`.
        vfilepath_to_relfilepath={file: file for file in args.file},
        clang_format_bin=args.clang_format,
        parse_extra_formats=args.parse_extra_formats,
        generate_serializer=args.generate_serializers,
        generate_sax_parser=args.generate_sax_parser,
        generate_stream_writer=args.generate_stream_writer,
    ).render(types)
    for output in outputs:
        if output.filepath_wo_ext.startswith('/'):
            filename_rel = os.path.relpath(
                output.filepath_wo_ext,
                args.relative_to,
            )
        else:
            filename_rel = output.filepath_wo_ext

        dirname = os.path.dirname(os.path.join(args.output_dir, filename_rel))
        os.makedirs(dirname, exist_ok=True)

        for file in output.files:
            write_file(
                os.path.join(args.output_dir, filename_rel + file.ext),
                file.content,
            )
    print(
        f'Handled {len(types)} schema types in {len(outputs)} file groups.',
        file=sys.stderr,
    )


if __name__ == '__main__':
    main()
