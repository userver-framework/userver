"""Generate typed C++ expressions for array defaults after references have been resolved."""

import math
import re
from typing import Any

from chaotic import error
from chaotic.back.cpp import array_default_formats
from chaotic.back.cpp import types

_CHAOTIC = 'USERVER_NAMESPACE::chaotic'
_JSON = 'USERVER_NAMESPACE::formats::json'


def _text(value: str, cpp_type: str = 'std::string') -> str:
    delimiter = '--'
    assert not re.search(r'[\x00-\x1f\x7f-\x9f]', value), 'String contains a control character'
    assert f'){delimiter}"' not in value, 'String contains the raw string delimiter'
    return f'{cpp_type}{{R"{delimiter}({value}){delimiter}"}}'


def _integer(value: Any, bits: int, path: str) -> int:
    if type(value) is float and value.is_integer() and (bits < 64 or abs(value) < 2**53):
        value = int(value)
    if type(value) is not int or not -(2 ** (bits - 1)) <= value < 2 ** (bits - 1):
        raise ValueError(path, f'expected a signed {bits}-bit integer')
    return value


def _validate(validators: list[str], expr: str, path: str) -> str:
    if validators:
        return f'{_CHAOTIC}::impl::ValidateArrayDefault<{", ".join(validators)}>({expr}, {_text(path, "std::string_view")})'
    return expr


def _json(value: Any, path: str) -> str:
    if isinstance(value, (dict, list)):
        kind = 'kObject' if isinstance(value, dict) else 'kArray'
        constructor = f'{_JSON}::ValueBuilder{{USERVER_NAMESPACE::formats::common::Type::{kind}}}'
        if not value:
            return f'{constructor}.ExtractValue()'
        if isinstance(value, dict):
            inserts = [
                f'builder.EmplaceNocheck({_text(key, "std::string_view")}, {_json(item, f"{path}/{key}")});'
                for key, item in value.items()
            ]
        else:
            inserts = [f'builder.PushBack({_json(item, f"{path}/{i}")});' for i, item in enumerate(value)]
        return (
            f'[] {{ auto builder = {constructor}; builder.Reserve({len(value)}); '
            f'{" ".join(inserts)} return builder.ExtractValue(); }}()'
        )
    if value is None:
        return 'nullptr'
    if isinstance(value, bool):
        return 'true' if value else 'false'
    if isinstance(value, str):
        return _text(value, 'std::string_view')
    if type(value) is int:
        if not -(2**63) <= value < 2**64:
            raise ValueError(path, 'integer is outside the JSON integer range')
        if value >= 2**63:
            return f'{value}ULL'
        return array_default_formats.signed_literal(value)
    if type(value) is float and math.isfinite(value):
        return repr(value)
    raise ValueError(path, 'expected a finite JSON value')


def _json_value(value: Any, path: str) -> str:
    expr = _json(value, path)
    if isinstance(value, (dict, list)):
        return expr
    return f'{_JSON}::ValueBuilder{{{expr}}}.ExtractValue()'


def _primitive(schema: types.CppPrimitiveType, value: Any, path: str) -> str:
    raw = schema.cpp_global_name()
    checks = schema.validators
    if raw == 'bool':
        if type(value) is not bool:
            raise ValueError(path, 'expected a boolean')
        return 'true' if value else 'false'
    if raw == 'std::string':
        if not isinstance(value, str):
            raise ValueError(path, 'expected a string')
        if checks.minLength is not None and len(value) < checks.minLength:
            raise ValueError(path, f'string is shorter than minLength {checks.minLength}')
        if checks.maxLength is not None and len(value) > checks.maxLength:
            raise ValueError(path, f'string exceeds maxLength {checks.maxLength}')
        if checks.pattern is not None:
            try:
                matches = re.search(checks.pattern, value)
            except re.error as exc:
                raise ValueError(path, f'invalid pattern {checks.pattern!r}: {exc}') from None
            if not matches:
                raise ValueError(path, f'string does not match pattern {checks.pattern!r}')
        return _text(value)
    if raw == 'double':
        if type(value) not in (int, float):
            raise ValueError(path, 'expected a number')
        try:
            value = float(value)
        except OverflowError:
            raise ValueError(path, 'expected a finite number') from None
        if not math.isfinite(value):
            raise ValueError(path, 'expected a finite number')
        expr = repr(value)
    else:
        value = _integer(value, 64 if raw == 'std::int64_t' else 32, path)
        expr = str(value) if raw == 'int' else f'{raw}{{{array_default_formats.signed_literal(value)}}}'
    if checks.min is not None and value < checks.min:
        raise ValueError(path, f'value is below minimum {checks.min}')
    if checks.max is not None and value > checks.max:
        raise ValueError(path, f'value exceeds maximum {checks.max}')
    if checks.exclusiveMin is not None and value <= checks.exclusiveMin:
        raise ValueError(path, f'value must exceed exclusiveMinimum {checks.exclusiveMin}')
    if checks.exclusiveMax is not None and value >= checks.exclusiveMax:
        raise ValueError(path, f'value must be below exclusiveMaximum {checks.exclusiveMax}')
    return expr


def _check_json(value: Any, path: str, active: set[int]) -> None:
    if isinstance(value, str):
        try:
            value.encode('utf-8')
        except UnicodeEncodeError:
            raise ValueError(path, 'expected valid UTF-8') from None
    elif isinstance(value, (list, dict)):
        if id(value) in active:
            raise ValueError(path, 'array default contains a cyclic YAML value')
        active.add(id(value))
        children = value.items() if isinstance(value, dict) else enumerate(value)
        for key, item in children:
            if isinstance(value, dict):
                if not isinstance(key, str):
                    raise ValueError(path, 'expected a string property name')
                _check_json(key, path, active)
            _check_json(item, f'{path}/{key}', active)
        active.remove(id(value))
    elif (
        value is not None and not isinstance(value, (bool, int)) and not (type(value) is float and math.isfinite(value))
    ):
        raise ValueError(path, 'expected a finite JSON value')


class Compiler:
    def __init__(self, error_type: type[error.BaseError]) -> None:
        self._error_type = error_type
        self._active: set[types.CppArray] = set()
        self._enum_names: dict[types.CppType, dict[str | int, str]] = {}

    def default(self, schema: types.CppArray) -> str:
        if schema.default_cpp_expr is not None:
            return schema.default_cpp_expr
        assert schema.default is not None
        location = schema.json_schema.source_location_
        path = f'{location.location}/default' if location else '/default'
        if schema in self._active:
            raise ValueError(path, 'Recursive array default')
        self._active.add(schema)
        try:
            _check_json(schema.default, path, set())
            schema.default_cpp_expr = self.value(schema, schema.default, path)
        except ValueError as exc:
            error_path, message = exc.args
            raise self._error_type(location.filepath if location else '', error_path, 'jsonschema', message) from None
        finally:
            self._active.remove(schema)
        return schema.default_cpp_expr

    def value(self, schema: types.CppType, value: Any, path: str) -> str:
        if isinstance(schema, types.CppRef):
            expr = self.value(schema.orig_cpp_type, value, path)
            if schema.indirect:
                return f'{schema.cpp_user_name()}{{{expr}}}'
            return expr
        if isinstance(schema, types.CppPrimitiveType):
            expr = _primitive(schema, value, path)
        elif isinstance(schema, types.CppStringWithFormat):
            if not isinstance(value, str):
                raise ValueError(path, 'expected a string')
            expr = array_default_formats.format_expr(schema, value, path)
        elif isinstance(schema, (types.CppStringEnum, types.CppIntEnum)):
            expr = self._enum(schema, value, path)
        elif isinstance(schema, types.CppConstType):
            if type(schema.const_value) is int:
                value = _integer(value, 64 if schema.cpp_type == 'std::int64_t' else 32, path)
            if type(value) is not type(schema.const_value) or value != schema.const_value:
                raise ValueError(path, f'expected const {schema.const_value!r}')
            expr = f'{schema.cpp_global_name()}{{}}'
        elif isinstance(schema, types.CppAnyValue):
            expr = _json_value(value, path)
            if schema.cpp_global_name() == f'{_JSON}::RawString':
                return f'{schema.cpp_global_name()}{{{expr}}}'
        elif isinstance(schema, types.CppArray):
            expr = self._array(schema, value, path)
        elif isinstance(schema, types.CppStruct):
            expr = self._object(schema, value, path)
        elif isinstance(schema, types.CppStructAllOf):
            expr = self._all_of(schema, value, path)
        elif isinstance(schema, (types.CppVariant, types.CppVariantWithDiscriminator)):
            expr = self._one_of(schema, value, path)
        else:
            raise ValueError(path, f'unsupported default for {schema.cpp_global_name()}')
        if (
            schema.user_cpp_type
            or isinstance(schema, types.CppOpenEnum)
            or (isinstance(schema, types.CppStruct) and schema._is_default_dict())
        ):
            return f'{_CHAOTIC}::ConvertTo<{schema.cpp_user_name()}>({expr})'
        return expr

    def _enum(self, schema: types.CppStringEnum | types.CppIntEnum, value: Any, path: str) -> str:
        if isinstance(schema, types.CppIntEnum):
            value = _integer(value, 64, path)
            if schema not in self._enum_names:
                self._enum_names[schema] = {member.value: f'k{member.cpp_name}' for member in schema.enums}
        else:
            if not isinstance(value, str):
                raise ValueError(path, 'expected an enum string')
            if schema not in self._enum_names:
                self._enum_names[schema] = {member.raw_name: member.cpp_name for member in schema.enums}
        name = self._enum_names[schema].get(value)
        if name is None:
            if not isinstance(schema, types.CppStringEnum) or not schema.with_fallback:
                raise ValueError(path, f'unknown enum value {value!r}')
            name = schema.enums[0].cpp_name
        return f'{schema.cpp_global_name()}::{name}'

    def _array(self, schema: types.CppArray, value: Any, path: str) -> str:
        if value is None and schema.nullable:
            value = []
        if not isinstance(value, list):
            raise ValueError(path, 'expected an array')
        items = [self.value(schema.items, item, f'{path}/{index}') for index, item in enumerate(value)]
        expr = f'{schema.cpp_global_name()}{{{", ".join(items)}}}'
        item_schema = schema.items
        while isinstance(item_schema, types.CppRef) and not item_schema.indirect:
            item_schema = item_schema.orig_cpp_type
        simple = isinstance(item_schema, (types.CppPrimitiveType, types.CppIntEnum, types.CppStringEnum))
        simple = simple and not item_schema.user_cpp_type
        checks = schema.validators
        validators = []
        is_set = schema.container in ('std::set', 'std::unordered_set')
        distinct = 0 if not items else None
        if simple and (checks.uniqueItems or is_set):
            # Use the converted value: enum fallback and rounding to double can merge distinct inputs.
            if isinstance(item_schema, types.CppPrimitiveType) and item_schema.cpp_global_name() == 'double':
                distinct = len(set(map(float, value)))
            else:
                distinct = len(set(items))
        size = len(items) if schema.container == 'std::vector' else distinct if is_set else None
        if checks.minItems is not None:
            if size is None:
                validators.append(f'{_CHAOTIC}::MinItems<{checks.minItems}>')
            elif size < checks.minItems:
                raise ValueError(path, f'array is shorter than minItems {checks.minItems}')
        if checks.maxItems is not None:
            if size is None:
                validators.append(f'{_CHAOTIC}::MaxItems<{checks.maxItems}>')
            elif size > checks.maxItems:
                raise ValueError(path, f'array exceeds maxItems {checks.maxItems}')
        if checks.uniqueItems and not is_set and size not in (0, 1):
            if distinct is None or size is None:
                validators.append(f'{_CHAOTIC}::UniqueItems')
            elif distinct != size:
                raise ValueError(path, 'duplicate elements violate uniqueItems')
        return _validate(validators, expr, path)

    def _object(self, schema: types.CppStruct, value: Any, path: str) -> str:
        if value is None:
            value = {}  # Object descriptors accept null and then apply field defaults.
        if not isinstance(value, dict):
            raise ValueError(path, 'expected an object')
        fields = []
        for key, field in schema.fields.items():
            child_path = f'{path}/{key}'
            if key not in value:
                if field.has_array_default():
                    array = field.schema.resolved()
                    assert isinstance(array, types.CppArray)
                    self.default(array)
                elif field.required and not field.schema.nullable and field._default() is None:
                    raise ValueError(child_path, 'missing required property')
                continue
            child = value[key]
            if child is None:
                if field.has_array_default():
                    raise ValueError(child_path, 'expected an array')
                if field.is_optional() or field._default() is not None:
                    continue
            expr = self.value(field.schema, child, child_path)
            fields.append(f'.{field.cpp_field_name()} = {expr}')

        extra = {key: item for key, item in value.items() if key not in schema.fields}
        if schema.extra_type is True:
            fields.append(f'.extra = {_json_value(extra, path)}')
        elif isinstance(schema.extra_type, types.CppType) and extra:
            item_type = schema.extra_type
            map_type = f'{schema.extra_container()}<std::string, {item_type.cpp_user_name()}>'
            inserts = []
            for key, item in extra.items():
                expr = self.value(item_type, item, f'{path}/{key}')
                inserts.append(f'result.emplace({_text(key)}, {expr});')
            fields.append(f'.extra = [] {{ {map_type} result; {" ".join(inserts)} return result; }}()')
        elif extra and schema.strict_parsing and not schema.extra_type:
            key = next(iter(extra))
            raise ValueError(f'{path}/{key}', 'unknown property')
        return f'{schema.cpp_global_name()}{{{", ".join(fields)}}}'

    def _all_of(self, schema: types.CppStructAllOf, value: Any, path: str) -> str:
        if value is None:
            value = {}
        if not isinstance(value, dict):
            raise ValueError(path, 'expected an object for allOf')
        parents = [parent for parent in schema.parents_dereferenced() if isinstance(parent, types.CppStruct)]
        if len(parents) != len(schema.parents):
            raise ValueError(path, 'allOf requires object schemas')
        known = {key for parent in parents for key in parent.fields}
        extra = {key: item for key, item in value.items() if key not in known}
        if extra and all(parent.strict_parsing and not parent.extra_type for parent in parents):
            key = next(iter(extra))
            raise ValueError(f'{path}/{key}', 'unknown property')
        bases = []
        for parent in parents:
            fields = {key: value[key] for key in parent.fields if key in value}
            if parent.extra_type:
                fields.update(extra)
            bases.append(self._object(parent, fields, path))
        return f'{schema.cpp_global_name()}{{{", ".join(bases)}}}'

    def _one_of(self, schema: types.CppVariant | types.CppVariantWithDiscriminator, value: Any, path: str) -> str:
        if isinstance(schema, types.CppVariantWithDiscriminator):
            key = schema.property_name
            if not isinstance(value, dict) or key not in value:
                raise ValueError(path, f'missing discriminator {key!r}')
            tag = value[key]
            if schema.is_int_discriminator():
                tag = _integer(tag, 64, f'{path}/{key}')
            if not isinstance(tag, (int, str)) or tag not in schema.variants:
                raise ValueError(f'{path}/{key}', f'unknown discriminator {tag!r}')
            # Two tags can refer to the same C++ type. Preserve the mapping index.
            index = list(schema.variants).index(tag)
            alternative = self.value(schema.variants[tag], value, path)
        else:
            matches = []
            for index, variant in enumerate(schema.variants):
                try:
                    alternative = self.value(variant, value, path)
                except ValueError:
                    continue
                matches.append((index, alternative))
            if len(matches) != 1:
                message = f'expected exactly one matching oneOf alternative, found {len(matches)}'
                if matches:
                    message += '; use a discriminator to select the alternative'
                raise ValueError(path, message)
            index, alternative = matches[0]

        return f'{schema.cpp_global_name()}{{std::in_place_index<{index}>, {alternative}}}'
