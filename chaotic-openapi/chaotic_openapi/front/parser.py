from collections.abc import Callable
import dataclasses
import re
import typing
from typing import Any

import pydantic

from chaotic import error as chaotic_error
from chaotic.front import parser as chaotic_parser
from chaotic.front import ref
from chaotic.front import types
from chaotic_openapi.front import base_model
from chaotic_openapi.front import errors
from chaotic_openapi.front import model
from chaotic_openapi.front import openapi
from chaotic_openapi.front import ref_resolver
from chaotic_openapi.front import swagger


@dataclasses.dataclass
class ParserState:
    service: model.Service
    # Full filepath in filesystem as-is
    full_filepath: str = ''
    # Virtual filepath for .cpp/.hpp file generation (e.g. relative paths)
    full_vfilepath: str = ''
    # Whether operations of the document are parsed, a document generated elsewhere provides types only
    with_operations: bool = True


class Parser:
    def __init__(
        self,
        name: str,
    ) -> None:
        self._state = ParserState(service=model.Service(name=name))

    def parse_schema(
        self,
        schema: dict,
        full_filepath: str,
        full_vfilepath: str,
        *,
        with_operations: bool = True,
    ) -> None:
        self._state.full_filepath = full_filepath
        self._state.full_vfilepath = full_vfilepath
        self._state.with_operations = with_operations
        parser = self._guess_parser(schema)
        try:
            parsed = parser(**schema)
        except pydantic.ValidationError as exc:
            raise errors.convert_error(self._state.full_filepath, '', parser.schema_type(), exc) from None

        first_operation = len(self._state.service.operations)
        self._append_schema(parsed)
        for operation in self._state.service.operations[first_operation:]:
            if operation.expected_status_codes is None:
                operation.expected_status_codes = parsed.x_expected_status_codes

    def _guess_parser(self, schema: dict):
        if 'openapi' in schema or 'components' in schema:
            return openapi.OpenApi
        elif 'swagger' in schema or 'definitions' in schema:
            return swagger.Swagger
        assert False, f"Don't know about file format ({self._state.full_filepath}): {schema}"

    def _convert_openapi_header(
        self,
        name: str,
        header: openapi.Header | openapi.Ref,
        infile_path: str,
    ) -> model.Parameter:
        if isinstance(header, openapi.Ref):
            resolved = self._state.service.headers[self._locate_ref(header.ref)]
            # components/headers/* doesn't know the HTTP header name,
            # but the actual $ref does.
            return dataclasses.replace(resolved, name=name)

        # Header is a Parameter w/o name and in
        # We're lazy, convert it using model_dump()
        header_dict = header.model_dump(by_alias=True)
        header_dict['name'] = name
        header_dict['in'] = 'header'

        parameter = openapi.Parameter(**header_dict)
        return self._convert_openapi_parameter(parameter, infile_path)

    def _convert_swagger_header(self, name: str, header: swagger.Header, infile_path: str) -> model.Parameter:
        header_dict = header.model_dump(by_alias=True, exclude_none=True)
        return model.Parameter(
            name=name,
            in_=model.In.header,
            description=header.description or '',
            examples={},
            deprecated=False,
            required=False,
            allowEmptyValue=False,
            style=model.Style.simple,
            schema=self._parse_schema(header_dict, infile_path + '/schema'),
            x_cpp_name=None,
            x_query_log_mode_hide=False,
        )

    def _convert_media_type(
        self,
        media_type: openapi.MediaType,
        infile_path: str,
    ) -> model.MediaType:
        assert '#' not in infile_path, infile_path

        schema_ref = self._parse_schema(media_type.schema_, infile_path + '/schema')
        mt = model.MediaType(schema=schema_ref, examples=media_type.examples)
        if media_type.example:
            mt.examples['example'] = media_type.example
        return mt

    RIGHT_SLASH_RE = re.compile('/[^/]*$')

    def _locate_ref(self, ref_: str) -> str:
        if not ref.Ref(ref_).file:
            return self._state.full_filepath + ref_
        cur = re.sub(self.RIGHT_SLASH_RE, '/', self._state.full_filepath)
        return chaotic_parser.SchemaParser._normalize_ref(cur + ref_)

    def _convert_openapi_parameter(
        self,
        parameter: openapi.Parameter | openapi.Ref,
        infile_path: str,
    ) -> model.Parameter:
        if isinstance(parameter, openapi.Ref):
            return self._state.service.parameters[self._locate_ref(parameter.ref)]

        if parameter.explode and parameter.in_ == openapi.In.query:
            in_ = model.In.queryExplode
        else:
            in_ = model.In(parameter.in_)

        p = model.Parameter(
            name=parameter.name,
            in_=in_,
            description=parameter.description or '',
            examples=parameter.examples,
            deprecated=parameter.deprecated,
            required=parameter.required,
            allowEmptyValue=parameter.allowEmptyValue,
            style=model.Style(parameter.style),
            schema=self._parse_schema(parameter.schema_, infile_path + '/schema'),
            x_cpp_name=parameter.x_cpp_name,
            x_query_log_mode_hide=(parameter.x_query_log_mode == openapi.QueryLogMode.hide),
        )
        return p

    def _is_swagger_request_body(
        self,
        parameter: swagger.Parameter | swagger.Ref,
        global_params: dict[str, model.Parameter | list[model.RequestBody]],
    ) -> bool:
        if isinstance(parameter, swagger.Ref):
            return isinstance(global_params[self._locate_ref(parameter.ref)], list)

        return parameter.in_ in [swagger.In.body, swagger.In.formData]

    def _convert_swagger_request_body(
        self,
        request_body: swagger.Parameter | swagger.Ref,
        infile_path: str,
        consumes: list[str] = [],
    ) -> list[model.RequestBody] | model.Ref:
        if isinstance(request_body, swagger.Ref):
            ref_ = ref_resolver.normalize_ref(
                self._state.full_filepath,
                request_body.ref,
            )
            return model.Ref(ref_)

        if request_body.in_ == swagger.In.body:
            return [
                model.RequestBody(
                    content_type=mime,
                    schema=self._parse_schema(request_body.schema_, infile_path + '/schema'),
                    required=True,
                )
                for mime in consumes
            ]

        assert request_body.in_ == swagger.In.formData

        if request_body.type == 'file':
            if 'multipart/form-data' not in consumes and 'application/x-www-form-urlencoded' not in consumes:
                raise chaotic_error.BaseError(
                    full_filepath=self._state.full_filepath,
                    infile_path=infile_path,
                    schema_type='swagger',
                    msg='"consumes" must be either "multipart/form-data" or "application/x-www-form-urlencoded" for "type: file"',
                )

        schema = self._parse_schema(
            request_body.model_dump(
                by_alias=True,
                exclude={'name', 'in_', 'description', 'required', 'allowEmptyValue', 'collectionFormat'},
                exclude_unset=True,
            ),
            infile_path,
            allow_file=True,
        )
        return [
            model.RequestBody(
                content_type=mime,
                schema=schema,
                required=True,
            )
            for mime in consumes
        ]

    def _convert_swagger_parameter(
        self,
        parameter: swagger.Parameter | swagger.Ref,
        infile_path: str,
    ) -> model.Parameter:
        if isinstance(parameter, swagger.Ref):
            return self._state.service.parameters[self._locate_ref(parameter.ref)]

        schema = self._parse_schema(
            parameter.model_dump(
                by_alias=True,
                exclude={'name', 'in_', 'description', 'required', 'allowEmptyValue', 'collectionFormat'},
                exclude_unset=True,
            ),
            infile_path,
            allow_file=True,
        )

        style: model.Style
        if parameter.in_ == swagger.In.query:
            style = model.Style.form
        else:
            style = model.Style.simple

        p = model.Parameter(
            name=parameter.name,
            in_=model.In(parameter.in_),
            description=parameter.description or '',
            examples={},
            deprecated=False,
            required=parameter.required,
            allowEmptyValue=parameter.allowEmptyValue,
            style=style,
            schema=schema,
            x_cpp_name=parameter.x_cpp_name,
            x_query_log_mode_hide=False,
        )

        return p

    def _convert_openapi_response(
        self,
        response: openapi.Response | openapi.Ref,
        infile_path: str,
    ) -> model.Response | model.Ref:
        assert infile_path.count('#') <= 1

        if isinstance(response, openapi.Ref):
            ref_ = ref_resolver.normalize_ref(
                self._state.full_filepath,
                response.ref,
            )

            # validate
            ref.Ref(ref_)

            return model.Ref(ref_)

        content = {}
        for content_type, openapi_content in response.content.items():
            content[content_type] = self._convert_media_type(
                openapi_content,
                infile_path + f'/content/{content_type}',
            )
        return model.Response(
            description=response.description,
            headers={
                name: self._convert_openapi_header(name, header, infile_path + f'/headers/{name}')
                for name, header in response.headers.items()
            },
            content=content,  # TODO
        )

    def _convert_swagger_response(
        self,
        response: swagger.Response | swagger.Ref,
        produces: list[str],
        infile_path: str,
    ) -> model.Response | model.Ref:
        assert infile_path.count('#') <= 1

        if isinstance(response, swagger.Ref):
            ref_ = ref_resolver.normalize_ref(
                self._state.full_filepath,
                response.ref,
            )

            # validate
            ref.Ref(ref_)

            return model.Ref(ref_)

        if response.schema_:
            schema = self._parse_schema(response.schema_, infile_path + '/schema')
            content = {
                mime: model.MediaType(schema=schema, examples=response.examples.get(mime, {})) for mime in produces
            }
        else:
            content = {}
        return model.Response(
            description=response.description,
            headers={
                name: self._convert_swagger_header(name, header, infile_path + f'/headers/{name}')
                for name, header in response.headers.items()
            },
            content=content,
        )

    def _convert_openapi_request_body(
        self,
        request_body: openapi.RequestBody | openapi.Ref,
        infile_path: str,
    ) -> list[model.RequestBody] | model.Ref:
        if isinstance(request_body, openapi.Ref):
            ref_ = ref_resolver.normalize_ref(
                self._state.full_filepath,
                request_body.ref,
            )
            return model.Ref(ref_)

        requestBody = []
        for content_type, media_type in request_body.content.items():
            schema = self._parse_schema(
                media_type.schema_,
                f'{infile_path}/content/[{content_type}]/schema',
            )
            requestBody.append(
                model.RequestBody(
                    content_type=content_type,
                    schema=schema,
                    required=request_body.required,
                )
            )
        return requestBody

    def _convert_openapi_flows(self, flows: openapi.OAuthFlows) -> list[model.Flow]:
        model_flows: list[model.Flow] = []
        if flows.implicit:
            implicit = flows.implicit
            refreshUrl = implicit.refreshUrl or ''
            model_flows.append(model.ImplicitFlow(refreshUrl, implicit.scopes, implicit.authorizationUrl))
        if flows.password:
            pwd = flows.password
            refreshUrl = pwd.refreshUrl or ''
            model_flows.append(model.PasswordFlow(refreshUrl, pwd.scopes, pwd.tokenUrl))
        if flows.clientCredentials:
            creds: openapi.ClientCredFlow = flows.clientCredentials
            refreshUrl = creds.refreshUrl or ''
            model_flows.append(model.ClientCredFlow(refreshUrl, creds.scopes, creds.tokenUrl))
        if flows.authorizationCode:
            authCode = flows.authorizationCode
            refreshUrl = authCode.refreshUrl or ''
            model_flows.append(
                model.AuthCodeFlow(refreshUrl, authCode.scopes, authCode.authorizationUrl, authCode.tokenUrl),
            )

        return model_flows

    def _convert_openapi_security(
        self,
        scheme_name: str,
        security_scheme: openapi.SecurityScheme | openapi.Ref,
        flows_scopes: list[str] | None = None,
    ) -> model.Security:
        if isinstance(security_scheme, openapi.Ref):
            resolved = self._state.service.security[self._locate_ref(security_scheme.ref)]
            return dataclasses.replace(resolved, name=scheme_name)

        description = security_scheme.description or ''
        match security_scheme.type:
            case openapi.SecurityType.http:
                assert security_scheme.scheme_
                scheme = security_scheme.scheme_.lower()
                supported_schemes = ('digest', 'bearer', 'basic')
                if scheme not in supported_schemes:
                    raise chaotic_error.BaseError(
                        full_filepath=self._state.full_filepath,
                        infile_path='',
                        schema_type='openapi',
                        msg=(f'Unsupported HTTP security scheme "{scheme}". Supported schemes: {supported_schemes}'),
                    )
                return model.HttpSecurity(
                    scheme_name,
                    description,
                    typing.cast(typing.Literal['digest', 'bearer', 'basic'], scheme),
                    security_scheme.bearerFormat,
                )
            case openapi.SecurityType.apiKey:
                assert security_scheme.name
                assert security_scheme.in_
                security_in = model.SecurityIn(security_scheme.in_.name)
                return model.ApiKeySecurity(scheme_name, description, security_scheme.name, security_in)
            case openapi.SecurityType.oauth2:
                assert security_scheme.flows
                flows = self._convert_openapi_flows(security_scheme.flows)
                if flows_scopes:
                    for flow in flows:
                        flow.scopes = {key: flow.scopes[key] for key in flows_scopes if key in flow.scopes}
                return model.OAuthSecurity(scheme_name, description, flows)
            case openapi.SecurityType.openIdConnect:
                assert security_scheme.openIdConnectUrl
                return model.OpenIdConnectSecurity(scheme_name, description, security_scheme.openIdConnectUrl)
            case _:
                assert False

    def _convert_swagger_security(
        self,
        scheme_name: str,
        security_def: swagger.SecurityDef,
        flows_scopes: list[str] | None = None,
    ) -> model.Security:
        description = security_def.description or ''
        match security_def.type:
            case swagger.SecurityType.basic:
                return model.Security(scheme_name, description)
            case swagger.SecurityType.apiKey:
                assert security_def.name
                assert security_def.in_
                security_in = model.SecurityIn(security_def.in_.name)
                return model.ApiKeySecurity(scheme_name, description, security_def.name, security_in)
            case swagger.SecurityType.oauth2:
                flow: model.Flow
                match security_def.flow:
                    case swagger.OAuthFlow.implicit:
                        assert security_def.authorizationUrl
                        flow = model.ImplicitFlow('', security_def.scopes, security_def.authorizationUrl)
                    case swagger.OAuthFlow.password:
                        assert security_def.tokenUrl
                        flow = model.PasswordFlow('', security_def.scopes, security_def.tokenUrl)
                    case swagger.OAuthFlow.application:
                        assert security_def.tokenUrl
                        flow = model.ClientCredFlow('', security_def.scopes, security_def.tokenUrl)
                    case swagger.OAuthFlow.accessCode:
                        assert security_def.authorizationUrl
                        assert security_def.tokenUrl
                        flow = model.AuthCodeFlow(
                            '', security_def.scopes, security_def.authorizationUrl, security_def.tokenUrl
                        )
                    case _:
                        assert False

                if flows_scopes:
                    flow.scopes = {key: flow.scopes[key] for key in flows_scopes if key in flow.scopes}
                return model.OAuthSecurity(scheme_name, description, [flow])
            case _:
                assert False

    def _append_schema(
        self,
        parsed: openapi.OpenApi | swagger.Swagger,
    ) -> None:
        components_schemas: dict[str, Any] = {}
        components_schemas_path = ''
        if isinstance(parsed, openapi.OpenApi):
            parsed = typing.cast(openapi.OpenApi, parsed)
            components_schemas = parsed.components.schemas
            components_schemas_path = '/components/schemas'

            # components/headers
            for name, header in parsed.components.headers.items():
                infile_path = '/components/headers/' + name
                self._state.service.headers[self._state.full_filepath + '#' + infile_path] = (
                    self._convert_openapi_header(
                        name,
                        header,
                        infile_path,
                    )
                )

            # components/securitySchemes
            default_security = parsed.security
            security_schemas = parsed.components.securitySchemes
            for scheme_name, sec_scheme in security_schemas.items():
                infile_path = f'/components/securitySchemes/{scheme_name}'
                security_scheme = self._convert_openapi_security(scheme_name, sec_scheme)
                self._state.service.security[self._state.full_filepath + '#' + infile_path] = security_scheme

            def _convert_op_security(security: openapi.Security | None) -> model.SecurityOr:
                if security is None:
                    security = default_security

                return model.SecurityOr(
                    or_items=[
                        model.SecurityAnd(
                            and_items=[
                                self._convert_openapi_security(scheme_name, security_schemas[scheme_name], scopes)
                                for scheme_name, scopes in requirement.items()
                            ]
                        )
                        for requirement in security
                    ]
                )

            # components/requestBodies
            for name, requestBody in parsed.components.requestBodies.items():
                infile_path = f'/components/requestBodies/{name}'
                body = self._convert_openapi_request_body(
                    requestBody,
                    infile_path,
                )
                assert not isinstance(body, model.Ref)
                self._state.service.requestBodies[self._state.full_filepath + '#' + infile_path] = body

            # components/parameters
            for name, parameter in parsed.components.parameters.items():
                infile_path = '/components/parameters/' + name
                self._state.service.parameters[self._state.full_filepath + '#' + infile_path] = (
                    self._convert_openapi_parameter(parameter, infile_path)
                )

            # components/responses
            for name, response in parsed.components.responses.items():
                infile_path = f'/components/responses/{name}'
                model_resp = self._convert_openapi_response(response, infile_path)
                assert isinstance(model_resp, model.Response)
                self._state.service.responses[self._state.full_filepath + '#' + infile_path] = model_resp

            # paths
            for path, path_item in parsed.paths.items() if self._state.with_operations else ():
                infile_path = f'/paths/[{path}]'
                path_params: dict[tuple[str, model.In], model.Parameter] = {}
                for i, path_parameter in enumerate(path_item.parameters):
                    param = self._convert_openapi_parameter(path_parameter, infile_path + f'/parameters/{i}')
                    path_params[(param.name, param.in_)] = param

                self._append_openapi_operation(path, 'get', path_item.get, _convert_op_security, path_params)
                self._append_openapi_operation(path, 'post', path_item.post, _convert_op_security, path_params)
                self._append_openapi_operation(path, 'put', path_item.put, _convert_op_security, path_params)
                self._append_openapi_operation(path, 'delete', path_item.delete, _convert_op_security, path_params)
                self._append_openapi_operation(path, 'options', path_item.options, _convert_op_security, path_params)
                self._append_openapi_operation(path, 'head', path_item.head, _convert_op_security, path_params)
                self._append_openapi_operation(path, 'patch', path_item.patch, _convert_op_security, path_params)
                self._append_openapi_operation(path, 'trace', path_item.trace, _convert_op_security, path_params)
            self._make_sure_operations_are_unique()
        elif isinstance(parsed, swagger.Swagger):
            parsed = typing.cast(swagger.Swagger, parsed)
            components_schemas = parsed.definitions
            components_schemas_path = '/definitions'

            # consumes
            consumes = parsed.consumes

            # parameters
            global_params: dict[str, model.Parameter | list[model.RequestBody]] = {}
            for name, sw_parameter in parsed.parameters.items():
                if self._is_swagger_request_body(sw_parameter, global_params):
                    infile_path = '/requestBodies/' + name
                    sw_bodies = self._convert_swagger_request_body(sw_parameter, infile_path, consumes)
                    assert not isinstance(sw_bodies, model.Ref)
                    self._state.service.requestBodies[self._state.full_filepath + '#' + infile_path] = sw_bodies
                    global_params[self._state.full_filepath + f'#/parameters/{name}'] = sw_bodies
                else:
                    infile_path = '/parameters/' + name
                    sw_param = self._convert_swagger_parameter(sw_parameter, infile_path)
                    self._state.service.parameters[self._state.full_filepath + '#' + infile_path] = sw_param
                    global_params[self._state.full_filepath + f'#/parameters/{name}'] = sw_param

            # produces
            produces = parsed.produces

            # responses
            for name, sw_response in parsed.responses.items():
                infile_path = f'/responses/{name}'
                model_resp = self._convert_swagger_response(sw_response, produces, infile_path)
                assert isinstance(model_resp, model.Response)
                self._state.service.responses[self._state.full_filepath + '#' + infile_path] = model_resp

            # securityDefinitions
            default_security = parsed.security
            security_defs = parsed.securityDefinitions
            for scheme_name, sec_def in security_defs.items():
                infile_path = f'/securityDefinitions/{scheme_name}'
                security_def = self._convert_swagger_security(scheme_name, sec_def)
                self._state.service.security[self._state.full_filepath + '#' + infile_path] = security_def

            def _convert_op_security(security: swagger.Security | None) -> model.SecurityOr:
                if security is None:
                    security = default_security

                return model.SecurityOr(
                    or_items=[
                        model.SecurityAnd(
                            and_items=[
                                self._convert_swagger_security(scheme_name, security_defs[scheme_name], scopes)
                                for scheme_name, scopes in requirement.items()
                            ]
                        )
                        for requirement in security
                    ]
                )

            # paths
            for sw_path, sw_path_item in parsed.paths.items() if self._state.with_operations else ():
                infile_path = f'/paths/[{sw_path}]'
                sw_path_params: dict[tuple[str, model.In], model.Parameter] = {}
                sw_path_body: list[model.RequestBody] | model.Ref = []
                for i, sw_path_parameter in enumerate(sw_path_item.parameters):
                    if self._is_swagger_request_body(sw_path_parameter, global_params):
                        sw_path_body = self._convert_swagger_request_body(
                            sw_path_parameter,
                            infile_path + f'/requestBodies/{i}',
                        )
                    else:
                        sw_param = self._convert_swagger_parameter(sw_path_parameter, infile_path + f'/parameters/{i}')
                        sw_path_params[(sw_param.name, sw_param.in_)] = sw_param

                def _convert_op_params(
                    op_params: swagger.Parameters,
                    infile_path: str,
                    consumes: list[str],
                ) -> tuple[list[model.Parameter], list[model.RequestBody] | model.Ref]:
                    params = sw_path_params.copy()
                    body = sw_path_body
                    for i, sw_parameter in enumerate(op_params):
                        if self._is_swagger_request_body(sw_parameter, global_params):
                            body = self._convert_swagger_request_body(
                                sw_parameter,
                                infile_path + '/requestBody',
                                consumes,
                            )
                        else:
                            param = self._convert_swagger_parameter(sw_parameter, infile_path + f'/parameters/{i}')
                            params[(param.name, param.in_)] = param

                    return list(params.values()), body

                self._append_swagger_operation(
                    parsed.basePath + sw_path,
                    'get',
                    sw_path_item.get,
                    _convert_op_security,
                    _convert_op_params,
                )
                self._append_swagger_operation(
                    parsed.basePath + sw_path,
                    'post',
                    sw_path_item.post,
                    _convert_op_security,
                    _convert_op_params,
                )
                self._append_swagger_operation(
                    parsed.basePath + sw_path,
                    'put',
                    sw_path_item.put,
                    _convert_op_security,
                    _convert_op_params,
                )
                self._append_swagger_operation(
                    parsed.basePath + sw_path,
                    'delete',
                    sw_path_item.delete,
                    _convert_op_security,
                    _convert_op_params,
                )
                self._append_swagger_operation(
                    parsed.basePath + sw_path,
                    'options',
                    sw_path_item.options,
                    _convert_op_security,
                    _convert_op_params,
                )
                self._append_swagger_operation(
                    parsed.basePath + sw_path,
                    'head',
                    sw_path_item.head,
                    _convert_op_security,
                    _convert_op_params,
                )
                self._append_swagger_operation(
                    parsed.basePath + sw_path,
                    'patch',
                    sw_path_item.patch,
                    _convert_op_security,
                    _convert_op_params,
                )
            self._make_sure_operations_are_unique()
        else:
            assert False

        # components/schemas or definitions
        parser = chaotic_parser.SchemaParser(
            config=chaotic_parser.ParserConfig(erase_prefix=''),
            full_filepath=self._state.full_filepath,
            full_vfilepath=self._state.full_vfilepath,
        )
        for name, schema in components_schemas.items():
            infile_path = components_schemas_path + '/' + name
            parser.parse_schema(infile_path, schema)
        parsed_schemas = parser.parsed_schemas()
        for name, schema in parsed_schemas.schemas.items():
            self._state.service.schemas[name] = schema

    def _make_sure_operations_are_unique(self) -> None:
        seen = set()
        for operation in self._state.service.operations:
            new = (operation.path, operation.method.upper())
            if new in seen:
                raise Exception(f'Operation {operation.method.upper()} {operation.path} is duplicated')
            seen.add(new)

    def _parse_schema(self, schema: Any, infile_path: str, allow_file=False) -> types.Schema | types.Ref:
        parser = chaotic_parser.SchemaParser(
            config=chaotic_parser.ParserConfig(
                erase_prefix='',
                allow_file=allow_file,
            ),
            full_filepath=self._state.full_filepath,
            full_vfilepath=self._state.full_vfilepath,
        )
        parser.parse_schema(infile_path, schema)
        parsed_schemas = parser.parsed_schemas()
        assert len(parsed_schemas.schemas) == 1
        schema_ref = list(parsed_schemas.schemas.values())[0]

        if isinstance(schema_ref, types.Ref):
            ref_ = types.Ref(
                ref=chaotic_parser.SchemaParser._normalize_ref(schema_ref.ref),
                indirect=schema_ref.indirect,
                self_ref=schema_ref.self_ref,
            )
            ref_.source_location_ = schema_ref.source_location_
            return ref_
        else:
            return schema_ref

    def _append_openapi_operation(
        self,
        path: str,
        method: str,
        operation: openapi.Operation | None,
        security_converter: Callable[[openapi.Security | None], model.SecurityOr],
        path_params: dict[tuple[str, model.In], model.Parameter],
    ) -> None:
        if not operation:
            return

        infile_path = f'/paths/[{path}]/{method}'

        if operation.requestBody:
            requestBody = self._convert_openapi_request_body(
                operation.requestBody,
                infile_path + '/requestBody',
            )
        else:
            requestBody = []

        params = path_params.copy()
        for i, parameter in enumerate(operation.parameters):
            param = self._convert_openapi_parameter(parameter, infile_path + f'/parameters/{i}')
            params[(param.name, param.in_)] = param

        self._state.service.operations.append(
            model.Operation(
                description=operation.description,
                path=path,
                method=method,
                operationId=operation.operationId,
                parameters=list(params.values()),
                requestBody=requestBody,
                responses={
                    int(status): self._convert_openapi_response(response, infile_path + f'/responses/{status}')
                    for status, response in operation.responses.items()
                },
                security_requirements=security_converter(operation.security),
                x_middlewares=operation.x_taxi_middlewares or base_model.XMiddlewares(tvm=True),
                x_client_codegen=operation.x_client_codegen,
                x_handler_codegen=operation.x_taxi_handler_codegen,
                expected_status_codes=operation.x_expected_status_codes,
            ),
        )

    def _append_swagger_operation(
        self,
        path: str,
        method: str,
        operation: swagger.Operation | None,
        security_converter: Callable[[swagger.Security | None], model.SecurityOr],
        params_converter: Callable[
            [swagger.Parameters, str, list[str]],
            tuple[list[model.Parameter], list[model.RequestBody] | model.Ref],
        ],
    ) -> None:
        if not operation:
            return

        infile_path = f'/paths/[{path}]/{method}'

        params, body = params_converter(operation.parameters, infile_path, operation.consumes)

        self._state.service.operations.append(
            model.Operation(
                description=operation.description,
                path=path,
                method=method,
                operationId=operation.operationId,
                parameters=params,
                requestBody=body,
                responses={
                    int(status): self._convert_swagger_response(
                        response,
                        operation.produces,
                        infile_path + f'/responses/{status}',
                    )
                    for status, response in operation.responses.items()
                },
                security_requirements=security_converter(operation.security),
                x_middlewares=operation.x_taxi_middlewares or base_model.XMiddlewares(tvm=True),
                x_client_codegen=operation.x_client_codegen,
                x_handler_codegen=operation.x_taxi_handler_codegen,
                expected_status_codes=operation.x_expected_status_codes,
            ),
        )

    def service(self) -> model.Service:
        return self._state.service
