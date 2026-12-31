import pytest

from chaotic import error
from chaotic.front import types
from chaotic_openapi.front import base_model
from chaotic_openapi.front import model
from chaotic_openapi.front import parser as front_parser


def test_empty_swagger(simple_parser):
    assert simple_parser({
        'swagger': '2.0',
        'info': {},
        'paths': {},
    }) == model.Service(name='test', description='', operations=[])


def test_swagger_body_schema(simple_parser):
    assert simple_parser(
        {
            'swagger': '2.0',
            'info': {},
            'paths': {
                '/': {
                    'get': {
                        'consumes': ['application/json'],
                        'parameters': [
                            {
                                'name': 'pamparam',
                                'in': 'body',
                                'required': True,
                                'schema': {
                                    'type': 'boolean',
                                },
                            },
                        ],
                        'responses': {},
                    },
                },
            },
        },
    ) == model.Service(
        name='test',
        description='',
        operations=[
            model.Operation(
                description='',
                path='/',
                method='get',
                operationId=None,
                parameters=[],
                requestBody=[
                    model.RequestBody(
                        content_type='application/json',
                        schema=types.Boolean(),
                        required=True,
                    ),
                ],
                responses={},
                security_requirements=model.SecurityOr(or_items=[]),
                x_middlewares=base_model.XMiddlewares(tvm=True),
                x_client_codegen=True,
            ),
        ],
    )


def test_swagger_responses(simple_parser):
    assert simple_parser(
        {
            'swagger': '2.0',
            'info': {},
            'produces': ['text/plain; charset=utf-8', 'application/json'],
            'responses': {
                '500': {
                    'description': 'internal error',
                    'schema': {'type': 'string'},
                    'headers': {
                        'X-Header-Name-1': {'type': 'string'},
                    },
                    'examples': {
                        'text/plain; charset=utf-8': {'example1': 'any', 'example2': 'any'},
                        'application/json': {'example1': 'any'},
                    },
                },
            },
            'paths': {
                '/': {
                    'get': {
                        'produces': ['text/plain; charset=utf-8', 'application/json'],
                        'responses': {
                            '200': {
                                'description': 'ok',
                                'schema': {'type': 'string'},
                                'headers': {
                                    'X-Header-Name-1': {'type': 'string'},
                                    'X-Header-Name-2': {'type': 'array', 'items': {'type': 'integer'}},
                                },
                                'examples': {
                                    'text/plain; charset=utf-8': {'example1': 'any', 'example2': 'any'},
                                    'application/json': {'example1': 'any'},
                                },
                            },
                            '500': {'$ref': '#/responses/500'},
                        },
                    },
                },
            },
        },
    ) == model.Service(
        name='test',
        description='',
        responses={
            '<inline>#/responses/500': model.Response(
                description='internal error',
                headers={
                    'X-Header-Name-1': model.Parameter(
                        name='X-Header-Name-1',
                        in_=model.In.header,
                        description='',
                        examples={},
                        deprecated=False,
                        required=False,
                        allowEmptyValue=False,
                        style=model.Style.simple,
                        schema=types.String(),
                        x_cpp_name=None,
                        x_query_log_mode_hide=False,
                    ),
                },
                content={
                    'text/plain; charset=utf-8': model.MediaType(
                        schema=types.String(),
                        examples={'example1': 'any', 'example2': 'any'},
                    ),
                    'application/json': model.MediaType(
                        schema=types.String(),
                        examples={'example1': 'any'},
                    ),
                },
            ),
        },
        operations=[
            model.Operation(
                description='',
                path='/',
                method='get',
                operationId=None,
                parameters=[],
                requestBody=[],
                responses={
                    200: model.Response(
                        description='ok',
                        headers={
                            'X-Header-Name-1': model.Parameter(
                                name='X-Header-Name-1',
                                in_=model.In.header,
                                description='',
                                examples={},
                                deprecated=False,
                                required=False,
                                allowEmptyValue=False,
                                style=model.Style.simple,
                                schema=types.String(),
                                x_cpp_name=None,
                                x_query_log_mode_hide=False,
                            ),
                            'X-Header-Name-2': model.Parameter(
                                name='X-Header-Name-2',
                                in_=model.In.header,
                                description='',
                                examples={},
                                deprecated=False,
                                required=False,
                                allowEmptyValue=False,
                                style=model.Style.simple,
                                schema=types.Array(items=types.Integer()),
                                x_cpp_name=None,
                                x_query_log_mode_hide=False,
                            ),
                        },
                        content={
                            'text/plain; charset=utf-8': model.MediaType(
                                schema=types.String(),
                                examples={'example1': 'any', 'example2': 'any'},
                            ),
                            'application/json': model.MediaType(
                                schema=types.String(),
                                examples={'example1': 'any'},
                            ),
                        },
                    ),
                    500: model.Ref('<inline>#/responses/500'),
                },
                security_requirements=model.SecurityOr(or_items=[]),
                x_middlewares=base_model.XMiddlewares(tvm=True),
                x_client_codegen=True,
            ),
        ],
    )


def test_swagger_securuty(simple_parser):
    assert simple_parser(
        {
            'swagger': '2.0',
            'info': {},
            'securityDefinitions': {
                'api_key': {
                    'type': 'apiKey',
                    'name': 'api_key',
                    'in': 'header',
                },
                'oauth_implicit': {
                    'type': 'oauth2',
                    'flow': 'implicit',
                    'authorizationUrl': 'https://example.com/api/oauth/dialog',
                    'scopes': {'read': 'read data', 'other': '-'},
                },
                'oauth_code': {
                    'type': 'oauth2',
                    'flow': 'accessCode',
                    'authorizationUrl': 'https://example.com/api/oauth/dialog',
                    'tokenUrl': 'https://example.com/api/oauth/token',
                    'scopes': {'write': 'modify data', 'read': 'read data', 'other': '-'},
                },
            },
            'security': [
                {
                    'api_key': [],
                    'oauth_implicit': ['read'],
                    'oauth_code': ['read', 'write'],
                }
            ],
            'paths': {
                '/': {
                    'get': {
                        'parameters': [],
                        'responses': {},
                        'security': [
                            {
                                'api_key': [],
                                'oauth_implicit': ['read'],
                                'oauth_code': ['read'],
                            }
                        ],
                    },
                    'post': {
                        'parameters': [],
                        'responses': {},
                        'security': [
                            {
                                'api_key': [],
                                'oauth_implicit': ['write'],
                                'oauth_code': ['write'],
                            }
                        ],
                    },
                    'put': {'parameters': [], 'responses': {}},
                },
            },
        },
    ) == model.Service(
        name='test',
        description='',
        security={
            '<inline>#/securityDefinitions/api_key': model.ApiKeySecurity(
                name='api_key',
                description='',
                api_key_name='api_key',
                in_=model.SecurityIn.header,
            ),
            '<inline>#/securityDefinitions/oauth_implicit': model.OAuthSecurity(
                name='oauth_implicit',
                description='',
                flows=[
                    model.ImplicitFlow(
                        refreshUrl='',
                        scopes={'read': 'read data', 'other': '-'},
                        authorizationUrl='https://example.com/api/oauth/dialog',
                    ),
                ],
            ),
            '<inline>#/securityDefinitions/oauth_code': model.OAuthSecurity(
                name='oauth_code',
                description='',
                flows=[
                    model.AuthCodeFlow(
                        refreshUrl='',
                        scopes={'write': 'modify data', 'read': 'read data', 'other': '-'},
                        authorizationUrl='https://example.com/api/oauth/dialog',
                        tokenUrl='https://example.com/api/oauth/token',
                    ),
                ],
            ),
        },
        operations=[
            model.Operation(
                description='',
                path='/',
                method='get',
                operationId=None,
                parameters=[],
                responses={},
                requestBody=[],
                security_requirements=model.SecurityOr(
                    or_items=[
                        model.SecurityAnd(
                            and_items=[
                                model.ApiKeySecurity(
                                    name='api_key', description='', api_key_name='api_key', in_=model.SecurityIn.header
                                ),
                                model.OAuthSecurity(
                                    name='oauth_implicit',
                                    description='',
                                    flows=[
                                        model.ImplicitFlow(
                                            refreshUrl='',
                                            scopes={'read': 'read data'},
                                            authorizationUrl='https://example.com/api/oauth/dialog',
                                        ),
                                    ],
                                ),
                                model.OAuthSecurity(
                                    name='oauth_code',
                                    description='',
                                    flows=[
                                        model.AuthCodeFlow(
                                            refreshUrl='',
                                            scopes={'read': 'read data'},
                                            authorizationUrl='https://example.com/api/oauth/dialog',
                                            tokenUrl='https://example.com/api/oauth/token',
                                        ),
                                    ],
                                ),
                            ]
                        )
                    ]
                ),
                x_middlewares=base_model.XMiddlewares(tvm=True),
                x_client_codegen=True,
            ),
            model.Operation(
                description='',
                path='/',
                method='post',
                operationId=None,
                parameters=[],
                responses={},
                requestBody=[],
                security_requirements=model.SecurityOr(
                    or_items=[
                        model.SecurityAnd(
                            and_items=[
                                model.ApiKeySecurity(
                                    name='api_key', description='', api_key_name='api_key', in_=model.SecurityIn.header
                                ),
                                model.OAuthSecurity(
                                    name='oauth_implicit',
                                    description='',
                                    flows=[
                                        model.ImplicitFlow(
                                            refreshUrl='',
                                            scopes={},
                                            authorizationUrl='https://example.com/api/oauth/dialog',
                                        ),
                                    ],
                                ),
                                model.OAuthSecurity(
                                    name='oauth_code',
                                    description='',
                                    flows=[
                                        model.AuthCodeFlow(
                                            refreshUrl='',
                                            scopes={'write': 'modify data'},
                                            authorizationUrl='https://example.com/api/oauth/dialog',
                                            tokenUrl='https://example.com/api/oauth/token',
                                        ),
                                    ],
                                ),
                            ]
                        )
                    ]
                ),
                x_middlewares=base_model.XMiddlewares(tvm=True),
                x_client_codegen=True,
            ),
            model.Operation(
                description='',
                path='/',
                method='put',
                operationId=None,
                parameters=[],
                responses={},
                requestBody=[],
                security_requirements=model.SecurityOr(
                    or_items=[
                        model.SecurityAnd(
                            and_items=[
                                model.ApiKeySecurity(
                                    name='api_key', description='', api_key_name='api_key', in_=model.SecurityIn.header
                                ),
                                model.OAuthSecurity(
                                    name='oauth_implicit',
                                    description='',
                                    flows=[
                                        model.ImplicitFlow(
                                            refreshUrl='',
                                            scopes={'read': 'read data'},
                                            authorizationUrl='https://example.com/api/oauth/dialog',
                                        ),
                                    ],
                                ),
                                model.OAuthSecurity(
                                    name='oauth_code',
                                    description='',
                                    flows=[
                                        model.AuthCodeFlow(
                                            refreshUrl='',
                                            scopes={'write': 'modify data', 'read': 'read data'},
                                            authorizationUrl='https://example.com/api/oauth/dialog',
                                            tokenUrl='https://example.com/api/oauth/token',
                                        ),
                                    ],
                                ),
                            ]
                        )
                    ]
                ),
                x_middlewares=base_model.XMiddlewares(tvm=True),
                x_client_codegen=True,
            ),
        ],
    )


def test_swagger_parameters(simple_parser):
    assert simple_parser({
        'swagger': '2.0',
        'info': {},
        'consumes': ['application/json'],
        'parameters': {
            'pamparam1': {
                'name': 'pamparam1',
                'in': 'body',
                'description': '',
                'required': True,
                'schema': {'type': 'string'},
            },
        },
        'paths': {
            '/': {
                'parameters': [
                    {'$ref': '#/parameters/pamparam1'},
                    {
                        'name': 'pamparam2',
                        'in': 'header',
                        'description': '',
                        'required': True,
                        'type': 'array',
                        'items': {
                            'type': 'integer',
                        },
                    },
                    {
                        'name': 'pamparam2',
                        'in': 'path',
                        'description': '',
                        'required': True,
                        'type': 'string',
                    },
                ],
                'get': {
                    'consumes': ['text/plain; charset=utf-8', 'application/json'],
                    'responses': {},
                    'parameters': [
                        {
                            'name': 'pamparam1',
                            'in': 'body',
                            'description': 'override',
                            'required': True,
                            'schema': {'type': 'number'},
                        },
                        {
                            'name': 'pamparam2',
                            'in': 'path',
                            'description': 'override',
                            'required': True,
                            'type': 'number',
                        },
                    ],
                },
            },
        },
    }) == model.Service(
        name='test',
        description='',
        requestBodies={
            '<inline>#/parameters/pamparam1': [
                model.RequestBody(
                    content_type='application/json',
                    required=True,
                    schema=types.String(),
                ),
            ],
        },
        parameters={},
        operations=[
            model.Operation(
                description='',
                path='/',
                method='get',
                operationId=None,
                responses={},
                requestBody=[
                    model.RequestBody(content_type='text/plain; charset=utf-8', required=True, schema=types.Number()),
                    model.RequestBody(content_type='application/json', required=True, schema=types.Number()),
                ],
                security_requirements=model.SecurityOr(or_items=[]),
                x_middlewares=base_model.XMiddlewares(tvm=True),
                x_client_codegen=True,
                parameters=[
                    model.Parameter(
                        name='pamparam2',
                        in_=model.In.header,
                        description='',
                        required=True,
                        schema=types.Array(items=types.Integer()),
                        style=model.Style.simple,
                        examples={},
                        deprecated=False,
                        allowEmptyValue=False,
                        x_cpp_name=None,
                        x_query_log_mode_hide=False,
                    ),
                    model.Parameter(
                        name='pamparam2',
                        in_=model.In.path,
                        description='override',
                        required=True,
                        schema=types.Number(),
                        style=model.Style.simple,
                        examples={},
                        deprecated=False,
                        allowEmptyValue=False,
                        x_cpp_name=None,
                        x_query_log_mode_hide=False,
                    ),
                ],
            ),
        ],
    )


@pytest.mark.parametrize(
    'consumes',
    [
        'multipart/form-data',
        'application/x-www-form-urlencoded',
    ],
)
def test_swagger_file_in_body_ok(simple_parser, consumes):
    simple_parser(
        {
            'swagger': '2.0',
            'info': {},
            'paths': {
                '/': {
                    'get': {
                        'consumes': [consumes],
                        'parameters': [
                            {
                                'name': 'pamparam',
                                'in': 'formData',
                                'required': True,
                                'type': 'file',
                            },
                        ],
                        'responses': {},
                    },
                },
            },
        },
    )


def test_swagger_file_in_body_wrong_consumes(simple_parser):
    with pytest.raises(error.BaseError) as exc_info:
        simple_parser(
            {
                'swagger': '2.0',
                'info': {},
                'paths': {
                    '/': {
                        'get': {
                            'consumes': ['application/json'],
                            'parameters': [
                                {
                                    'name': 'pamparam',
                                    'in': 'formData',
                                    'required': True,
                                    'type': 'file',
                                },
                            ],
                            'responses': {},
                        },
                    },
                },
            },
        )

    assert (
        exc_info.value.msg
        == '"consumes" must be either "multipart/form-data" or "application/x-www-form-urlencoded" for form parameters'
    )


@pytest.mark.parametrize('content_type', ['multipart/form-data', 'application/x-www-form-urlencoded'])
def test_swagger_form_schema_matches_openapi(simple_parser, content_type):
    swagger_body = (
        simple_parser({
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
        .operations[0]
        .requestBody
    )
    openapi_body = (
        simple_parser({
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
        .operations[0]
        .requestBody
    )

    assert swagger_body == openapi_body


def test_swagger_form_parameters_merge_and_override(simple_parser):
    service = simple_parser({
        'swagger': '2.0',
        'info': {},
        'consumes': ['multipart/form-data', 'application/x-www-form-urlencoded'],
        'parameters': {'Upload': {'in': 'formData', 'name': 'upload', 'type': 'file', 'required': True}},
        'paths': {
            '/upload': {
                'parameters': [
                    {'$ref': '#/parameters/Upload'},
                    {'in': 'formData', 'name': 'note', 'type': 'string'},
                    {'in': 'query', 'name': 'limit', 'type': 'integer'},
                ],
                'post': {
                    'parameters': [
                        {'in': 'formData', 'name': 'note', 'type': 'number', 'required': True},
                        {'in': 'formData', 'name': 'tag', 'type': 'string'},
                    ],
                    'responses': {},
                },
                'put': {'consumes': ['multipart/form-data'], 'responses': {}},
            }
        },
    })
    post, put = service.operations

    assert [body.content_type for body in post.requestBody] == [
        'multipart/form-data',
        'application/x-www-form-urlencoded',
    ]
    for body in post.requestBody:
        assert set(body.schema.properties) == {'upload', 'note', 'tag'}
        assert body.schema.required == ['upload', 'note']
        assert isinstance(body.schema.properties['note'], types.Number)
    assert [param.name for param in post.parameters] == ['limit']
    assert len(put.requestBody) == 1
    assert put.requestBody[0].schema.required == ['upload']
    assert isinstance(put.requestBody[0].schema.properties['note'], types.String)
    assert 'tag' not in put.requestBody[0].schema.properties


@pytest.mark.parametrize('directory', ['', 'schemas/'])
def test_swagger_form_external_parameter_reference(directory):
    parser = front_parser.Parser('test')
    parser.parse_schema(
        {
            'swagger': '2.0',
            'parameters': {'Title': {'in': 'formData', 'name': 'title', 'type': 'string'}},
        },
        directory + 'common.yaml',
        directory + 'common.yaml',
    )
    parser.parse_schema(
        {
            'swagger': '2.0',
            'consumes': ['multipart/form-data'],
            'paths': {
                '/': {
                    'post': {
                        'parameters': [{'$ref': 'common.yaml#/parameters/Title'}],
                        'responses': {},
                    }
                }
            },
        },
        directory + 'main.yaml',
        directory + 'main.yaml',
    )
    body = parser.service().operations[0].requestBody[0]

    assert not body.required
    assert set(body.schema.properties) == {'title'}
    assert body.schema.source_location().filepath == directory + 'main.yaml'


@pytest.mark.parametrize(
    'other_parameter',
    [
        {'in': 'formData', 'name': 'field', 'type': 'string'},
        {'in': 'body', 'name': 'second-body', 'schema': {'type': 'string'}},
    ],
)
def test_swagger_rejects_conflicting_body_parameters(simple_parser, other_parameter):
    with pytest.raises(error.BaseError, match='either form parameters or one body parameter'):
        simple_parser({
            'swagger': '2.0',
            'consumes': ['multipart/form-data'],
            'paths': {
                '/': {
                    'post': {
                        'parameters': [
                            {'in': 'body', 'name': 'body', 'schema': {'type': 'string'}},
                            other_parameter,
                        ],
                        'responses': {},
                    }
                }
            },
        })


def test_swagger_form_explicit_empty_consumes_overrides_global(simple_parser):
    with pytest.raises(error.BaseError, match='for form parameters'):
        simple_parser({
            'swagger': '2.0',
            'consumes': ['multipart/form-data'],
            'paths': {
                '/': {
                    'post': {
                        'consumes': [],
                        'parameters': [{'in': 'formData', 'name': 'field', 'type': 'string'}],
                        'responses': {},
                    }
                }
            },
        })


def test_swagger_body_reference_uses_original_parameter_key(simple_parser):
    service = simple_parser({
        'swagger': '2.0',
        'consumes': ['application/json'],
        'parameters': {
            'Payload': {'in': 'body', 'name': 'payload', 'schema': {'type': 'boolean'}},
        },
        'paths': {
            '/': {
                'post': {
                    'parameters': [{'$ref': '#/parameters/Payload'}],
                    'responses': {},
                }
            }
        },
    })

    body_ref = service.operations[0].requestBody
    assert body_ref == model.Ref('<inline>#/parameters/Payload')
    assert set(service.requestBodies) == {body_ref.ref}
    assert service.requestBodies[body_ref.ref] == [
        model.RequestBody(content_type='application/json', required=True, schema=types.Boolean()),
    ]


@pytest.mark.parametrize('directory', ['', 'schemas/'])
def test_swagger_body_external_parameter_reference(directory):
    parser = front_parser.Parser('test')
    parser.parse_schema(
        {
            'swagger': '2.0',
            'consumes': ['application/json'],
            'parameters': {
                'Payload': {'in': 'body', 'name': 'payload', 'schema': {'type': 'boolean'}},
            },
        },
        directory + 'common.yaml',
        directory + 'common.yaml',
    )
    parser.parse_schema(
        {
            'swagger': '2.0',
            'consumes': ['application/json'],
            'paths': {
                '/': {
                    'post': {
                        'parameters': [{'$ref': 'common.yaml#/parameters/Payload'}],
                        'responses': {},
                    }
                }
            },
        },
        directory + 'main.yaml',
        directory + 'main.yaml',
    )
    service = parser.service()
    body_ref = service.operations[0].requestBody

    assert body_ref == model.Ref(directory + 'common.yaml#/parameters/Payload')
    body = service.requestBodies[body_ref.ref][0]
    assert body.content_type == 'application/json'
    assert isinstance(body.schema, types.Boolean)
    assert body.schema.source_location().filepath == directory + 'common.yaml'
