"""Tests for the client renderer, specifically the unconditional per-schema
file emission introduced to fix the missing-file error when a schema has no
C++ types (e.g. empty components section)."""

import json
import pathlib
import re

import pytest

from chaotic_openapi.back.cpp.client import output as client_output
from chaotic_openapi.back.cpp.client import renderer
from chaotic_openapi.back.cpp.client import translator
from chaotic_openapi.front import parser as front_parser
from chaotic_openapi.front import ref_resolver


def _make_spec(
    schema: dict,
    name: str = 'test_client',
    dynamic_config: str = '',
    dynamic_config_schema_hash: str = '',
):
    p = front_parser.Parser(name)
    p.parse_schema(schema, '<inline>', '<inline>')
    tr = translator.Translator(
        p.service(),
        dynamic_config=dynamic_config,
        dynamic_config_schema_hash=dynamic_config_schema_hash,
        cpp_namespace=f'clients::{name}',
        include_dirs=[],
        middleware_plugins=[],
    )
    return tr.spec()


def _make_context() -> renderer.Context:
    return renderer.Context(
        generate_path=pathlib.Path(''),
        clang_format_bin='',
        uservices_library_tvm_guard_hack=False,
    )


EMPTY_SCHEMA = {
    'openapi': '3.0.0',
    'info': {'title': 'empty', 'version': '1.0'},
    'paths': {
        '/test1': {
            'post': {
                'responses': {'200': {'description': 'OK'}},
            },
        },
    },
    'components': {},
}


def test_empty_schema_emits_all_five_files_per_schema():
    """When schema_files is provided and the schema has no C++ types, the
    renderer must unconditionally emit the full 5-file set so that both
    CMake and ya.make can declare them without special-casing."""
    spec = _make_spec(EMPTY_SCHEMA)
    ctx = _make_context()

    outputs = renderer.render(spec, ctx, schema_files=['openapi.yaml'])
    rel_paths = {o.rel_path for o in outputs}

    client = spec.client_name
    assert f'include/clients/{client}/openapi_fwd.hpp' in rel_paths
    assert f'include/clients/{client}/openapi.hpp' in rel_paths
    assert f'include/clients/{client}/openapi_parsers.ipp' in rel_paths
    assert f'include/clients/{client}/openapi_sax_parsers.hpp' in rel_paths
    assert f'src/clients/{client}/openapi.cpp' in rel_paths


def test_empty_schema_stub_content_is_valid():
    """Stub files for type-less schemas must contain valid (compilable)
    content: .hpp files have #pragma once, .cpp includes its header."""
    spec = _make_spec(EMPTY_SCHEMA)
    ctx = _make_context()

    outputs = renderer.render(spec, ctx, schema_files=['openapi.yaml'])
    by_path = {o.rel_path: o for o in outputs}
    client = spec.client_name

    fwd = by_path[f'include/clients/{client}/openapi_fwd.hpp']
    hpp = by_path[f'include/clients/{client}/openapi.hpp']
    sax = by_path[f'include/clients/{client}/openapi_sax_parsers.hpp']
    cpp = by_path[f'src/clients/{client}/openapi.cpp']

    assert '#pragma once' in fwd.content
    assert '#pragma once' in hpp.content
    assert '#pragma once' in sax.content
    assert 'openapi.hpp' in cpp.content


def test_schema_with_types_not_duplicated():
    """When a schema does have C++ types, the renderer must NOT emit
    extra stub files on top of the real ones (no duplication)."""
    schema_with_types = {
        'openapi': '3.0.0',
        'info': {'title': 'typed', 'version': '1.0'},
        'paths': {},
        'components': {
            'schemas': {
                'MyObj': {'type': 'object', 'properties': {'x': {'type': 'string'}}},
            },
        },
    }
    spec = _make_spec(schema_with_types)
    ctx = _make_context()

    outputs = renderer.render(spec, ctx, schema_files=['openapi.yaml'])
    rel_paths = [o.rel_path for o in outputs]
    client = spec.client_name

    # Each per-schema file must appear exactly once.
    for suffix in ['openapi_fwd.hpp', 'openapi.hpp', 'openapi_parsers.ipp', 'openapi_sax_parsers.hpp']:
        count = rel_paths.count(f'include/clients/{client}/{suffix}')
        assert count == 1, f'{suffix} appeared {count} times (expected 1)'
    count = rel_paths.count(f'src/clients/{client}/openapi.cpp')
    assert count == 1, f'openapi.cpp appeared {count} times (expected 1)'


def test_schema_files_none_preserves_old_behavior():
    """Passing schema_files=None must not emit any stub files (backward
    compat for callers that do not supply the schema file list)."""
    spec = _make_spec(EMPTY_SCHEMA)
    ctx = _make_context()

    outputs = renderer.render(spec, ctx, schema_files=None)
    rel_paths = {o.rel_path for o in outputs}
    client = spec.client_name

    assert f'include/clients/{client}/openapi_fwd.hpp' not in rel_paths
    assert f'src/clients/{client}/openapi.cpp' not in rel_paths


def test_qos_header_does_not_register_empty_config():
    spec = _make_spec(EMPTY_SCHEMA)
    outputs = renderer.render(spec, _make_context())
    paths = {output.rel_path for output in outputs}
    assert 'include/clients/test_client/qos.hpp' not in paths


def test_qos_config_without_schema_hash_uses_explicit_tag():
    """QoS keys explicitly opt out of schema metadata when no hash is supplied."""
    spec = _make_spec(EMPTY_SCHEMA, dynamic_config='TEST_CLIENT_QOS')
    outputs = renderer.render(spec, _make_context())
    by_path = {output.rel_path: output for output in outputs}

    qos = by_path['include/clients/test_client/qos.hpp'].content
    assert '"TEST_CLIENT_QOS"' in qos
    assert 'DefaultAsJsonString{"{}"},' in qos
    assert 'NoSchemaHash{},' in qos
    assert qos.index('NoSchemaHash{},') > qos.index('DefaultAsJsonString{"{}"},')
    assert 'dynamic_config::SchemaHash{' not in qos


def test_qos_config_preserves_opaque_schema_hash():
    """QoS keys with a supplied opaque hash use the schema-bearing constructor."""
    spec = _make_spec(
        EMPTY_SCHEMA,
        dynamic_config='TEST_CLIENT_QOS',
        dynamic_config_schema_hash='opaque-schema-hash',
    )
    outputs = renderer.render(spec, _make_context())
    by_path = {output.rel_path: output for output in outputs}

    qos = by_path['include/clients/test_client/qos.hpp'].content
    assert '"TEST_CLIENT_QOS"' in qos
    assert 'SchemaHash{"opaque-schema-hash"}' in qos
    assert 'NoSchemaHash' not in qos


def test_qos_header_direct_includes_are_declared_in_build_metadata():
    include_pattern = re.compile(r'^#include [<"]([^>"]+)[>"]$')

    for schema_hash in ('', 'opaque-schema-hash'):
        spec = _make_spec(
            EMPTY_SCHEMA,
            dynamic_config='TEST_CLIENT_QOS',
            dynamic_config_schema_hash=schema_hash,
        )
        outputs = renderer.render(spec, _make_context())
        by_path = {output.rel_path: output for output in outputs}
        qos_path = 'include/clients/test_client/qos.hpp'
        qos = by_path[qos_path].content

        rendered_includes = {match.group(1) for line in qos.splitlines() if (match := include_pattern.fullmatch(line))}
        declared_includes = set(
            client_output._get_template_includes(
                'qos.hpp',
                spec.client_name,
                graph={},
                external=client_output.External(libraries=[], userver_modules=[]),
            ),
        )

        assert rendered_includes
        assert rendered_includes <= declared_includes, rendered_includes - declared_includes


def test_array_default_does_not_add_openapi_dependencies(tmp_path):
    root = tmp_path / 'a.yaml'
    dependency = tmp_path / 'z.yaml'
    schema = {
        'components': {
            'schemas': {
                'Records': {
                    'type': 'array',
                    'items': {'$ref': 'z.yaml#/components/schemas/Record'},
                    'default': [{'$ref': 'missing.yaml#/literal', 'x-usrv-cpp-type': 'fake::Type'}],
                },
            },
        },
    }
    root.write_text(json.dumps(schema))

    assert [path for path, _ in ref_resolver.sort_openapis({str(root): schema, str(dependency): {}})] == [
        str(dependency),
        str(root),
    ]
    assert client_output.extract_includes('test', root, tmp_path) == ['clients/test/z.hpp']
    assert client_output.external_libraries(str(tmp_path)) == client_output.External(libraries=[], userver_modules=[])


@pytest.mark.parametrize('multiple', [False, True])
def test_binary_request_representation(multiple):
    content = {'application/octet-stream': {'schema': {'type': 'string'}}}
    if multiple:
        content['application/json'] = {'schema': {'type': 'boolean'}}
    schema = {
        'openapi': '3.0.0',
        'info': {'title': '', 'version': '1.0'},
        'paths': {
            '/binary': {
                'post': {
                    'requestBody': {'required': True, 'content': content},
                    'responses': {'200': {'description': 'OK'}},
                },
            },
        },
    }
    outputs = renderer.render(_make_spec(schema), _make_context())
    by_path = {output.rel_path: output.content for output in outputs}
    header = by_path['include/clients/test_client/requests.hpp']
    source = by_path['src/clients/test_client/requests.cpp']

    if multiple:
        assert 'struct RequestBodyApplicationOctetStream' in header
        assert 'using RequestBodyApplicationJson = bool;' in header
        assert 'http_request.data(std::get<0>(request.body).data);' in source
    else:
        assert 'using Body = std::string;' in header
        assert 'http_request.data(request.body);' in source
        assert 'request.body.data' not in source


def test_empty_request_serialization():
    outputs = renderer.render(_make_spec(EMPTY_SCHEMA), _make_context())
    source = next(output.content for output in outputs if output.rel_path.endswith('/requests.cpp'))

    assert source.count('void SerializeRequest(') == 1
    assert 'const Request&,' in source
    assert source.count('openapi::ParameterSinkHttpClient sink(') == 1
    assert source.count('sink.Flush();') == 1
    assert 'request.body' not in source


@pytest.mark.parametrize(
    'media_type, schema',
    [
        ('application/problem+json', {'type': 'string'}),
        ('application/vnd.api+json', {'type': 'array', 'items': {'type': 'integer'}}),
        ('application/custom', {'type': 'object', 'properties': {'foo': {'type': 'string'}}}),
    ],
)
def test_single_json_response(media_type, schema):
    response = {'description': 'OK', 'content': {media_type: {'schema': schema}}}
    spec = _make_spec({
        'openapi': '3.0.0',
        'info': {'title': '', 'version': '1.0'},
        'paths': {'/example': {'get': {'responses': {'200': response}}}},
    })
    outputs = renderer.render(spec, _make_context())
    source = next(output.content for output in outputs if output.rel_path.endswith('/responses.cpp'))
    assert 'r.body = json.As<' in source


def test_multiple_json_response_types():
    content = {mime: {'schema': {'type': 'string'}} for mime in ('application/json', 'application/problem+json')}
    response = {'description': 'OK', 'content': content}
    spec = _make_spec({
        'openapi': '3.0.0',
        'info': {'title': '', 'version': '1.0'},
        'paths': {'/example': {'get': {'responses': {'200': response}}}},
    })
    outputs = renderer.render(spec, _make_context())
    source = next(output.content for output in outputs if output.rel_path.endswith('/responses.cpp'))
    assert 'r.body.emplace<0>(FromJsonString(' in source
    assert 'r.body.emplace<1>(FromJsonString(' in source
