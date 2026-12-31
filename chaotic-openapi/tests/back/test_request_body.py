import pytest

from chaotic.back.cpp import type_name
from chaotic.back.cpp import types as cpp_types
from chaotic.front import types as front_types
from chaotic_openapi.back.cpp.client import renderer
from chaotic_openapi.back.cpp.client import types
from chaotic_openapi.back.cpp.common import types as common_types


def test_request_body(translate_single_schema):
    schema = {
        'openapi': '3.0.0',
        'info': {'title': '', 'version': '1.0'},
        'paths': {
            '/': {
                'get': {
                    'requestBody': {
                        'required': True,
                        'content': {
                            'application/json': {
                                'schema': {
                                    'type': 'boolean',
                                },
                            },
                        },
                    },
                    'responses': {},
                },
            },
        },
    }
    assert translate_single_schema(schema) == types.ClientSpec(
        client_name='test',
        cpp_namespace='test_namespace',
        dynamic_config='',
        operations=[
            types.Operation(
                method='GET',
                path='/',
                operation_id=None,
                request_bodies=[
                    types.Body(
                        content_type='application/json',
                        schema=cpp_types.CppPrimitiveType(
                            raw_cpp_type=type_name.TypeName('bool'),
                            json_schema=front_types.Boolean(
                                type='boolean',
                            ),
                            nullable=False,
                            user_cpp_type=None,
                            validators=cpp_types.CppPrimitiveValidator(),
                        ),
                    ),
                ],
            ),
        ],
    )


def test_request_body_ref(translate_single_schema):
    schema = {
        'openapi': '3.0.0',
        'info': {'title': '', 'version': '1.0'},
        'paths': {
            '/': {
                'get': {
                    'requestBody': {
                        '$ref': '#/components/requestBodies/Foo',
                    },
                    'responses': {},
                },
            },
        },
        'components': {
            'requestBodies': {
                'Foo': {
                    'required': True,
                    'content': {
                        'application/json': {
                            'schema': {
                                'type': 'boolean',
                            },
                        },
                    },
                },
            },
        },
    }
    assert translate_single_schema(schema) == types.ClientSpec(
        client_name='test',
        cpp_namespace='test_namespace',
        dynamic_config='',
        operations=[
            types.Operation(
                method='GET',
                path='/',
                operation_id=None,
                request_bodies=[
                    types.Body(
                        content_type='application/json',
                        schema=cpp_types.CppPrimitiveType(
                            raw_cpp_type=type_name.TypeName('bool'),
                            json_schema=front_types.Boolean(
                                type='boolean',
                            ),
                            nullable=False,
                            user_cpp_type=None,
                            validators=cpp_types.CppPrimitiveValidator(),
                        ),
                    ),
                ],
            ),
        ],
    )


def test_request_body_nonrequired(translate_single_schema):
    schema = {
        'openapi': '3.0.0',
        'info': {'title': '', 'version': '1.0'},
        'paths': {
            '/': {
                'get': {
                    'requestBody': {
                        'required': False,
                        'content': {
                            'application/json': {
                                'schema': {
                                    'type': 'boolean',
                                },
                            },
                        },
                    },
                    'responses': {},
                },
            },
        },
    }
    assert translate_single_schema(schema) == types.ClientSpec(
        client_name='test',
        dynamic_config='',
        cpp_namespace='test_namespace',
        operations=[
            types.Operation(
                method='GET',
                path='/',
                operation_id=None,
                request_bodies=[
                    types.Body(
                        content_type='application/json',
                        schema=cpp_types.CppPrimitiveType(
                            raw_cpp_type=type_name.TypeName('bool'),
                            json_schema=front_types.Boolean(
                                type='boolean',
                                nullable=False,
                            ),
                            nullable=False,
                            user_cpp_type=None,
                            validators=cpp_types.CppPrimitiveValidator(),
                        ),
                    ),
                ],
            ),
        ],
    )


@pytest.mark.parametrize(
    'content_type,template_name',
    [
        ('multipart/form-data', 'multipart.formdata'),
        ('application/x-www-form-urlencoded', 'xwwwformurlencoded'),
    ],
)
@pytest.mark.parametrize('body_kind', ['swagger', 'openapi', 'openapi-ref'])
@pytest.mark.parametrize('request_expr', ['request.body', 'renamed_payload', 'std::get<1>(request.body)'])
def test_form_fields(translate_single_schema, content_type, template_name, body_kind, request_expr):
    operation = {'responses': {}}
    if body_kind == 'swagger':
        schema = {'swagger': '2.0', 'info': {}, 'paths': {'/': {'post': operation}}}
        operation.update(
            consumes=[content_type],
            parameters=[{'name': 'file', 'in': 'formData', 'type': 'string', 'required': True}],
        )
        expected_fields = [common_types.FormField(name='file', cpp_name='file', optional=False)]
    else:
        schema = {
            'openapi': '3.0.0',
            'info': {'title': '', 'version': '1.0'},
            'paths': {'/': {'post': operation}},
        }
        operation['requestBody'] = {
            'required': True,
            'content': {
                content_type: {
                    'schema': {
                        'type': 'object',
                        'required': ['first-name'],
                        'properties': {
                            'first-name': {'type': 'string'},
                            'age': {'type': 'integer'},
                            'active': {'type': 'boolean', 'default': False},
                        },
                        'additionalProperties': False,
                    },
                },
            },
        }
        if body_kind == 'openapi-ref':
            media = operation['requestBody']['content'][content_type]
            schema['components'] = {'schemas': {'Form': media['schema']}}
            media['schema'] = {'$ref': '#/components/schemas/Form'}
        expected_fields = [
            common_types.FormField(name='first-name', cpp_name='first_name', optional=False),
            common_types.FormField(name='age', cpp_name='age', optional=True),
            common_types.FormField(name='active', cpp_name='active', optional=False),
        ]

    body = translate_single_schema(schema).operations[0].request_bodies[0]
    template = renderer.JINJA_ENV.get_template(f'templates/requests.application.{template_name}.jinja')
    rendered = template.module.serialize(body, request_expr, 'http_request')

    assert body.form_fields() == expected_fields
    for field in expected_fields:
        assert f'"{field.name}"' in rendered
        member = f'({request_expr}).{field.cpp_name}'
        value = f'*{member}' if field.optional else member
        assert f'PrimitiveToString({value})' in rendered
    if body_kind == 'openapi':
        assert f'if (({request_expr}).age)' in rendered
        assert f'if (({request_expr}).active)' not in rendered
        assert f'({request_expr}).first-name' not in rendered


@pytest.mark.parametrize('content_type', ['multipart/form-data', 'application/x-www-form-urlencoded'])
def test_swagger_and_openapi_form_cpp_parity(translate_single_schema, content_type):
    swagger_spec = translate_single_schema({
        'swagger': '2.0',
        'info': {},
        'paths': {
            '/upload': {
                'post': {
                    'consumes': [content_type],
                    'parameters': [
                        {'in': 'formData', 'name': 'upload-file', 'type': 'file', 'required': True},
                        {'in': 'formData', 'name': 'title', 'type': 'string', 'x-usrv-cpp-name': 'caption'},
                        {'in': 'formData', 'name': 'count', 'type': 'integer', 'default': 7},
                    ],
                    'responses': {},
                }
            }
        },
    })
    openapi_spec = translate_single_schema({
        'openapi': '3.0.0',
        'info': {'title': '', 'version': '1.0'},
        'paths': {
            '/upload': {
                'post': {
                    'requestBody': {
                        'required': True,
                        'content': {
                            content_type: {
                                'schema': {
                                    'type': 'object',
                                    'required': ['upload-file'],
                                    'properties': {
                                        'upload-file': {'type': 'string', 'format': 'binary'},
                                        'title': {'type': 'string', 'x-usrv-cpp-name': 'caption'},
                                        'count': {'type': 'integer', 'default': 7},
                                    },
                                    'additionalProperties': False,
                                }
                            }
                        },
                    },
                    'responses': {},
                }
            }
        },
    })

    assert swagger_spec == openapi_spec
    body = swagger_spec.operations[0].request_bodies[0]
    assert body.form_fields() == [
        common_types.FormField(
            name='upload-file', cpp_name='upload_file', optional=False, is_file=content_type == 'multipart/form-data'
        ),
        common_types.FormField(name='title', cpp_name='caption', optional=True),
        common_types.FormField(name='count', cpp_name='count', optional=False),
    ]


def test_swagger_body_parameter_reference(translate_single_schema):
    spec = translate_single_schema({
        'swagger': '2.0',
        'consumes': ['application/json'],
        'parameters': {'Payload': {'in': 'body', 'name': 'payload', 'schema': {'type': 'boolean'}}},
        'paths': {'/': {'post': {'parameters': [{'$ref': '#/parameters/Payload'}], 'responses': {}}}},
    })

    body = spec.operations[0].request_bodies[0]
    assert body.content_type == 'application/json'
    assert body.schema.cpp_user_name() == 'bool'
    assert body.form_fields() == []


def test_referenced_body_uses_operation_consumes(translate_single_schema):
    spec = translate_single_schema({
        'swagger': '2.0',
        'parameters': {'Payload': {'in': 'body', 'name': 'payload', 'schema': {'type': 'string'}}},
        'paths': {
            '/': {
                'parameters': [{'$ref': '#/parameters/Payload'}],
                'post': {'consumes': ['application/json'], 'responses': {}},
                'put': {'consumes': ['application/octet-stream'], 'responses': {}},
            },
        },
    })
    bodies = {op.method: op.request_bodies[0] for op in spec.operations}
    assert bodies['POST'].content_type == 'application/json'
    assert bodies['PUT'].content_type == 'application/octet-stream'
    assert bodies['POST'].schema == bodies['PUT'].schema
