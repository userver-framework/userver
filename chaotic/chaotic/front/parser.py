import collections
from collections.abc import Generator
import contextlib
import dataclasses
import json
import os
import re
import typing
from typing import Any
from typing import NoReturn

import pydantic
import yaml

from chaotic import error
from chaotic.front import ref
from chaotic.front import types


def load_schema_file(filepath: str | os.PathLike[str], *, yaml_loader: type = yaml.SafeLoader) -> Any:
    with open(filepath, 'rb') as stream:
        if os.path.splitext(filepath)[1].lower() == '.json':
            return json.load(stream)
        return yaml.load(stream, Loader=yaml_loader)


@dataclasses.dataclass(frozen=True)
class ParserConfig:
    erase_prefix: str
    # Allow type: file
    allow_file: bool = False


@dataclasses.dataclass
class ParserState:
    # Current location in file
    infile_path: str

    schemas: dict[str, types.Schema]
    schema_type: str = 'jsonschema'


class ParserError(error.BaseError):
    pass


ERROR_MESSAGES = {
    'extra_forbidden': 'Extra fields are forbidden ({input})',
    'missing': 'Required field "{field}" is missing',
    'string_type': 'String type is expected, {input} is found',
    'bool_type': 'Boolean type is expected, {input} is found',
    'int_type': 'Integer type is expected, {input} is found',
}


def convert_error(
    full_filepath: str,
    infile_path: str,
    schema_type: str,
    err: pydantic.ValidationError,
) -> ParserError:
    assert len(err.errors()) >= 1

    # show only the first error
    error = err.errors()[0]

    if len(error['loc']) > 0:
        # the last location is the missing field name
        field = error['loc'][-1]
    else:
        field = ''

    if error['type'] in ERROR_MESSAGES:
        msg = ERROR_MESSAGES[error['type']].format(**error, field=field)
    else:
        msg = error['msg']

    if infile_path:
        infile_path = infile_path + '/' + '/'.join(map(str, error['loc']))
    else:
        infile_path = '/'.join(map(str, error['loc']))

    return ParserError(
        full_filepath=full_filepath,
        infile_path=infile_path,
        schema_type=schema_type,
        msg=msg,
    )


class SchemaParser:
    def __init__(
        self,
        *,
        config: ParserConfig,
        full_filepath: str,
        full_vfilepath: str,
    ) -> None:
        self._config = config
        # Full filepath on real filesystem
        self.full_filepath: str = full_filepath
        # Full filepath on virtual filesystem, used by $ref
        self.full_vfilepath: str = full_vfilepath
        self._state = ParserState(infile_path='', schemas=dict())

    def parse_schema(self, infile_path: str, input__: dict) -> None:
        self._state.infile_path = ''

        with self._path_enter(infile_path) as _:
            data = self._parse_schema(input__)

            infile_path = self._state.infile_path
            # STUPID draft-handrews-json-schema-01 logic
            erase_prefix = self._config.erase_prefix
            if infile_path.startswith(erase_prefix):
                infile_path = infile_path[len(erase_prefix) :]

            path = self.full_vfilepath + '#' + infile_path
            if path in self._state.schemas:
                self._raise(f'Duplicate path: {path}')
            self._state.schemas[path] = data

    def _parse_schema(self, input__: dict) -> types.Schema | types.Ref:
        data = self.do_parse_schema(input__)
        source_location = types.SourceLocation(
            filepath=self.full_vfilepath,
            location=self._state.infile_path,
        )
        data.source_location_ = source_location
        return data

    def do_parse_schema(self, input__: dict) -> types.Schema | types.Ref:
        if 'type' in input__:
            return self._parse_type(input__['type'], input__)
        elif '$ref' in input__:
            return self._parse_ref(input__['$ref'], input__)
        elif 'allOf' in input__:
            return self._parse_allof(input__['allOf'], input__)
        elif 'oneOf' in input__:
            return self._parse_oneof(input__['oneOf'], input__)
        elif _is_empty_schema(input__):
            return self._parse_any_value(input__)
        elif 'const' in input__:
            return self._parse_const(input__)
        else:
            self._raise('"type" is missing')

    def _parse_any_value(self, input_: dict) -> types.AnyValue:
        return types.AnyValue(**input_)

    def _parse_allof(self, variants: list, input__: dict) -> types.AllOf:
        fields = input__.copy()
        fields.pop('allOf')

        variables: list[types.Schema] = []
        with self._path_enter('allOf') as _:
            for i, variant in enumerate(variants):
                with self._path_enter(str(i)) as _:
                    type_ = self._parse_schema(variant)
                    if not isinstance(type_, (types.SchemaObject, types.Ref)):
                        self._raise(f'Non-object type in allOf: {type_.type}')  # type: ignore
                    variables.append(type_)
        obj = types.AllOf(allOf=variables, **fields)
        return obj

    def _parse_oneof(self, variants: list, input__: dict) -> types.Schema:
        variables = []
        discriminator = input__.get('discriminator')
        if not discriminator:
            # oneOf w/o discriminator
            fields = input__.copy()
            fields.pop('oneOf')
            with self._path_enter('oneOf') as _:
                for i, variant in enumerate(variants):
                    with self._path_enter(str(i)) as _:
                        type_ = self._parse_schema(variant)
                        variables.append(type_)
            obj = types.OneOfWithoutDiscriminator(
                oneOf=variables,
                **fields,
            )
            return obj

        return self._parse_oneof_w_discriminator(variants, input__)

    def _parse_oneof_i(
        self,
        variant: dict,
        discriminator_property: str,
    ) -> types.Ref:
        type_ = self._parse_schema(variant)
        if not isinstance(type_, types.Ref):
            self._raise('Not a $ref in oneOf with discriminator')

        assert self._state
        dest_type: Any = type_
        while isinstance(dest_type, types.Ref):
            dest_type = self._state.schemas.get(dest_type.ref)

        # TODO: fix in TAXICOMMON-8910
        #
        # if not dest_type:
        #     self._raise(
        #         f'$ref to unknown type {type_.ref}, known types:\n'
        #         + '\n'.join(f' - {name}' for name in self._state.schemas),
        #     )
        if dest_type:
            if not isinstance(dest_type, types.SchemaObject):
                self._raise(f'oneOf $ref to non-object ({type(dest_type).__name__})')
            if discriminator_property not in (dest_type.properties or {}):
                self._raise(
                    f'No discriminator property "{discriminator_property}"',
                )

        return type_

    def _parse_oneof_disc_mapping(
        self,
        user_mapping: dict,
        variables: list[types.Ref],
    ) -> types.DiscMapping:
        with self._path_enter('discriminator/mapping') as _:
            idx_mapping = collections.defaultdict(list)

            mapping = types.DiscMapping()
            if all([isinstance(key, str) for key in user_mapping.keys()]):
                mapping.enable_str()
            elif all([isinstance(key, int) for key in user_mapping.keys()]):
                mapping.enable_int()
            else:
                self._raise(f'Not uniform mapping: use the same type for keys: {user_mapping.keys()}')

            for key, value in user_mapping.items():
                with self._path_enter(str(key)) as _:
                    if not isinstance(value, str):
                        self._raise('Not a string in mapping')
                    abs_ref = self._make_abs_ref(value)

                    idx_mapping[abs_ref].append(key)

            for ref_ in variables:
                assert isinstance(ref_, types.Ref)
                map_value = idx_mapping.pop(ref_.ref, None)
                if map_value is None:
                    self._raise(f'Missing $ref in mapping: {ref_.ref}')

                mapping.append(map_value)

            if idx_mapping:
                self._raise(
                    f'$ref(s) outside of oneOf: {list(idx_mapping.keys())}',
                )
        return mapping

    def _parse_oneof_w_discriminator(
        self,
        variants: list,
        input_: dict,
    ) -> types.OneOfWithDiscriminator:
        if 'default' in input_:
            raise types.FieldError('default', types.UNSUPPORTED_DEFAULT_MSG)

        with self._path_enter('discriminator') as _:
            types.OneOfDiscriminatorRaw(**input_['discriminator'])

        discriminator_property = input_['discriminator']['propertyName']

        variables: list[types.Ref] = []
        with self._path_enter('oneOf') as _:
            for i, variant in enumerate(variants):
                with self._path_enter(str(i)) as _:
                    type_ = self._parse_oneof_i(
                        variant,
                        discriminator_property,
                    )
                    variables.append(type_)

        user_mapping = input_['discriminator'].get('mapping')
        if user_mapping is not None:
            mapping = self._parse_oneof_disc_mapping(user_mapping, variables)
        else:
            mapping = types.DiscMapping(str_values=[[ref_.ref.split('/')[-1]] for ref_ in variables], int_values=None)
        obj = types.OneOfWithDiscriminator(
            oneOf=variables,
            discriminator_property=discriminator_property,
            mapping=mapping,
            nullable=input_.get('nullable', False),
        )

        del input_['discriminator']
        del input_['oneOf']
        obj.x_properties = input_

        return obj

    @contextlib.contextmanager
    def _path_enter(self, path_component: str) -> Generator[None, None, None]:
        assert self._state
        old = self._state.infile_path
        if self._state.infile_path:
            self._state.infile_path += '/'
        self._state.infile_path += path_component

        try:
            yield
        except types.FieldError as exc:
            assert self._state
            self._state.infile_path += '/' + exc.field
            self._raise(exc.msg)
        except ParserError:
            raise
        except pydantic.ValidationError as exc:
            raise convert_error(self.full_filepath, self._state.infile_path, 'jsonschema', exc) from None
        except Exception as exc:  # pylint: disable=broad-exception-caught
            self._raise(str(exc))
        else:
            self._state.infile_path = old

    def _raise(self, msg: str) -> NoReturn:
        assert self._state
        raise ParserError(
            self.full_filepath,
            self._state.infile_path,
            self._state.schema_type,
            msg,
        )

    def _parse_type(self, type_: str, input_: dict) -> types.Schema:
        parser = TYPE_PARSERS.get(type_)
        if not parser:
            with self._path_enter('type') as _:
                self._raise(f'Unknown type "{type_}"')
            # Never reach
            return types.Schema()
        else:
            data = parser(self, input_)
            return data

    def _parse_array(self, input_: dict) -> types.Array:
        fields = input_.copy()
        with self._path_enter('items') as _:
            if 'items' not in fields:
                self._raise('"items" is missing')

            items = self._parse_schema(fields.pop('items'))

        if 'default' in fields and not isinstance(fields['default'], list):
            with self._path_enter('default') as _:
                self._raise('Array default must be an array')

        return types.Array(items=items, **fields)

    def _parse_object(self, input_: dict) -> types.SchemaObject:
        fields = input_.copy()
        new_props = {}
        with self._path_enter('properties') as _:
            for prop, raw_value in fields.get('properties', {}).items():
                with self._path_enter(prop) as _:
                    value = self._parse_schema(raw_value)
                    new_props[prop] = value
        fields.pop('properties', None)

        add_props: bool | types.Schema | types.Ref | None
        with self._path_enter('additionalProperties') as _:
            if 'additionalProperties' not in fields:
                add_props = None
            else:
                additional_properties = fields['additionalProperties']
                if isinstance(additional_properties, bool):
                    add_props = additional_properties
                else:
                    add_props = self._parse_schema(additional_properties)
        fields.pop('additionalProperties', None)

        obj = types.SchemaObject(
            additionalProperties=add_props,
            properties=new_props,
            **fields,
        )
        return obj

    def _parse_boolean(self, input_: dict) -> types.Boolean | types.ConstSchema:
        if 'const' in input_:
            return self._parse_typed_const(
                input_,
                types.ConstType.BOOLEAN,
                bool,
                'boolean',
            )
        return types.Boolean(**input_)

    def _parse_int(self, input_: dict) -> types.Integer | types.ConstSchema:
        if 'const' in input_:
            format_str = input_.get('format')
            if format_str == 'int32':
                const_type = types.ConstType.INTEGER32
            elif format_str == 'int64':
                const_type = types.ConstType.INTEGER64
            else:
                const_type = types.ConstType.INTEGER
            # bool is a subtype of int in Python — reject boolean const values
            value = input_['const']
            if isinstance(value, bool):
                with self._path_enter('const') as _:
                    self._raise('const value must be an integer, got boolean')
            return self._parse_typed_const(
                input_,
                const_type,
                int,
                'integer',
            )
        fields = input_.copy()
        format_str = fields.pop('format', None)

        fmt: types.IntegerFormat | None
        if format_str:
            fmt = types.IntegerFormat.from_string(format_str)
        else:
            fmt = None
        return types.Integer(**fields, format=fmt)

    def _parse_number(self, input_: dict) -> types.Number:
        number = types.Number(**input_)
        if number.format not in [None, 'float', 'double']:
            self._raise(f'Unknown "format" ({number.format})')
        return number

    def _parse_string(self, input_: dict) -> types.String | types.ConstSchema:
        if 'const' in input_:
            return self._parse_typed_const(
                input_,
                types.ConstType.STRING,
                str,
                'string',
            )
        fields = input_.copy()
        format_str = fields.pop('format', None)
        fmt: types.StringFormat | None
        if format_str:
            fmt = types.StringFormat.from_string(format_str)
        else:
            fmt = None
        return types.String(**fields, format=fmt)

    def _parse_const(self, input_: dict) -> types.ConstSchema:
        try:
            value = types.CONST_TYPE_ADAPTER.validate_python(input_['const'])
        except pydantic.ValidationError:
            with self._path_enter('const') as _:
                self._raise(
                    f'Unsupported const value type ({type(input_["const"]).__name__}), '
                    'only string, integer, and boolean are supported',
                )
        const_type = types.CONST_PYTHON_TYPE_TO_TYPE[type(value)]
        extra = {k: v for k, v in input_.items() if k != 'const'}
        return types.ConstSchema(const=value, const_type=const_type, **extra)

    def _parse_typed_const(
        self,
        input_: dict,
        expected_const_type: types.ConstType,
        expected_python_type: type,
        type_name: str,
    ) -> types.ConstSchema:
        value = input_['const']
        if not isinstance(value, expected_python_type):
            with self._path_enter('const') as _:
                self._raise(
                    f'const value must be a {type_name}, got {type(value).__name__}',
                )
        value = typing.cast(types.ConstValue, value)
        allowed_fields = types.ConstSchema.allowed_input_fields()
        unsupported = {field for field in input_ if field not in allowed_fields and not field.startswith('x-')}
        if unsupported:
            with self._path_enter('const') as _:
                self._raise(
                    f'"const" cannot be combined with: {sorted(unsupported)}',
                )
        extra = {k: v for k, v in input_.items() if k not in ('const', 'type', 'format')}
        return types.ConstSchema(
            const=value,
            const_type=expected_const_type,
            **extra,
        )

    def _parse_file(self, input_: dict) -> types.String | types.ConstSchema:
        if not self._config.allow_file:
            with self._path_enter('type') as _:
                self._raise('"file" type is not allowed')

        return self._parse_string(input_)

    REF_SHRINK_RE = re.compile('/[^/]+/\\.\\./')
    REF_SHRINK_DOT_RE = re.compile('/\\./')

    @staticmethod
    def _normalize_ref(ref_: str) -> str:
        ref_ = '/' + ref_  # for regex simplicity

        while SchemaParser.REF_SHRINK_RE.search(ref_):
            ref_ = re.sub(SchemaParser.REF_SHRINK_RE, '/', ref_)
        while SchemaParser.REF_SHRINK_DOT_RE.search(ref_):
            ref_ = re.sub(SchemaParser.REF_SHRINK_DOT_RE, '/', ref_)

        return ref_[1:]

    def _make_abs_ref(self, ref_: str) -> str:
        assert self._state

        if not ref.Ref(ref_).file:
            # Local $ref
            return self.full_vfilepath + ref_
        else:
            my_ref = '/'.join(self.full_vfilepath.split('/')[:-1])
            reference = ref.Ref(ref_)
            out_file = self._normalize_ref(os.path.join(my_ref, reference.file))
            return out_file + '#' + reference.fragment

    def _parse_ref(self, ref_: str, input_: dict) -> types.Ref:
        assert self._state

        fields = set(input_.keys())
        fields.remove('$ref')
        # description is explicitly allowed in $ref
        fields.discard('description')

        if 'x-usrv-cpp-indirect' in fields:
            indirect = True
            fields.remove('x-usrv-cpp-indirect')
        elif 'x-taxi-cpp-indirect' in fields:
            indirect = True
            fields.remove('x-taxi-cpp-indirect')
        else:
            indirect = False

        fields.discard('x-usrv-cpp-name')
        fields.discard('x-taxi-cpp-name')

        if 'default' in fields:
            raise types.FieldError('default', types.UNSUPPORTED_DEFAULT_MSG + '. Set it on the referenced schema.')
        if fields:
            self._raise(f'Unknown field(s) {list(fields)}')

        with self._path_enter('$ref') as _:
            abs_ref = self._make_abs_ref(ref_)
            ref_value = types.Ref(
                ref=abs_ref,
                indirect=indirect,
                self_ref=False,
            )

            ref_value.x_properties = input_.copy()
            del ref_value.x_properties['$ref']

            return ref_value

    def parsed_schemas(self) -> types.ParsedSchemas:
        assert self._state
        return types.ParsedSchemas(self._state.schemas)


# Keys that are allowed in a structurally empty ("any value") schema.
# A schema is considered empty if it contains only metadata fields and x- extensions.
_ANY_VALUE_ALLOWED_KEYS = frozenset({'title', 'description', 'example'})


def _is_empty_schema(input_: dict) -> bool:
    """Returns True iff the schema has no structural type constraints."""
    for key in input_:
        if key in _ANY_VALUE_ALLOWED_KEYS:
            continue
        if key.startswith('x-'):
            continue
        return False
    return True


# pylint: disable=protected-access
TYPE_PARSERS = {
    'boolean': SchemaParser._parse_boolean,
    'integer': SchemaParser._parse_int,
    'number': SchemaParser._parse_number,
    'string': SchemaParser._parse_string,
    'file': SchemaParser._parse_file,
    'array': SchemaParser._parse_array,
    'object': SchemaParser._parse_object,
}
