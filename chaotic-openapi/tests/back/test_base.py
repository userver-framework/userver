import pytest

from chaotic import error
from chaotic_openapi.back.cpp.client import types


def test_base(translate_single_schema):
    schema = {
        'openapi': '3.0.0',
        'info': {'title': '', 'version': '1.0'},
        'paths': {},
    }
    assert translate_single_schema(schema) == types.ClientSpec(
        client_name='test',
        cpp_namespace='test_namespace',
        dynamic_config='',
    )


def test_trace(translate_single_schema):
    operation = {'responses': {}}
    schema = {
        'openapi': '3.0.0',
        'info': {'title': '', 'version': '1.0'},
        'paths': {'/items': {'trace': operation}},
    }
    with pytest.raises(error.BaseError, match='TRACE /items is unsupported'):
        translate_single_schema(schema)

    operation['x-usrv-client-codegen'] = False
    assert not translate_single_schema(schema).operations
