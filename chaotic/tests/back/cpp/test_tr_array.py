import pytest

from chaotic.back.cpp import translator
from chaotic.back.cpp import type_name
from chaotic.back.cpp import types as cpp_types
from chaotic.front import ref_resolver
from chaotic.front import types as front_types


def test_array_int(simple_gen, cpp_primitive_type):
    types = simple_gen({'type': 'array', 'items': {'type': 'integer'}})
    assert types == {
        '::type': cpp_types.CppArray(
            raw_cpp_type=type_name.TypeName('::type'),
            user_cpp_type=None,
            json_schema=front_types.Schema(),
            nullable=False,
            items=cpp_primitive_type(
                validators=cpp_types.CppPrimitiveValidator(prefix='typeA'),
                raw_cpp_type_str='int',
            ),
            container='std::vector',
            validators=cpp_types.CppArrayValidator(),
        ),
    }


@pytest.mark.parametrize('via_ref', [False, True])
def test_required_array_default(schema_parser, cpp_name_func, via_ref):
    array = {'type': 'array', 'items': {'type': 'integer'}, 'default': []}
    if via_ref:
        schema_parser.parse_schema('/definitions/Numbers', array)
        field = {'$ref': '#/definitions/Numbers'}
    else:
        field = {**array, 'nullable': True}
    schema_parser.parse_schema(
        '/definitions/Object',
        {'type': 'object', 'required': ['numbers'], 'properties': {'numbers': field}},
    )

    schemas = ref_resolver.RefResolver().sort_schemas(schema_parser.parsed_schemas())
    gen = translator.Generator(
        config=translator.GeneratorConfig(namespaces={'vfull': ''}, infile_to_name_func=cpp_name_func),
    )
    with pytest.raises(translator.TranslatorError) as exc:
        gen.generate_types(schemas)
    assert exc.value.infile_path == '/definitions/Object/properties/numbers'
    assert 'A required array field cannot have a default' in exc.value.msg


@pytest.mark.parametrize(
    'array, error_path',
    [
        ({'items': {'type': 'integer'}, 'default': [True]}, '/0'),
        ({'items': {'type': 'integer', 'minimum': 0}, 'default': [-1]}, '/0'),
        ({'items': {'type': 'integer', 'format': 'int64'}, 'default': [2**63]}, '/0'),
        ({'items': {'type': 'string'}, 'minItems': 2, 'default': ['only']}, ''),
        ({'items': {'type': 'integer'}, 'uniqueItems': True, 'default': [2, 2]}, ''),
        ({'items': {'type': 'string', 'minLength': 2}, 'default': ['é']}, '/0'),
        (
            {
                'items': {'type': 'object', 'required': ['name'], 'properties': {'name': {'type': 'string'}}},
                'default': [{}],
            },
            '/0/name',
        ),
        ({'items': {'type': 'array', 'items': {'type': 'string', 'enum': ['a', 'b']}}, 'default': [['c']]}, '/0/0'),
        ({'items': {'type': 'array', 'items': {'type': 'integer'}}, 'default': [None]}, '/0'),
    ],
    ids=[
        'boolean-as-integer',
        'minimum',
        'int64-overflow',
        'min-items',
        'unique-items',
        'unicode-length',
        'required-object-field',
        'nested-enum',
        'null-nonnullable-array',
    ],
)
def test_invalid_array_default(simple_gen, array, error_path):
    field = {'type': 'array', **array}
    with pytest.raises(translator.TranslatorError) as exc:
        simple_gen({'type': 'object', 'properties': {'values': field}})
    assert exc.value.infile_path.startswith(f'/definitions/type/properties/values/default{error_path}')


@pytest.mark.parametrize('value', [-(2**63) - 1, 2**64 + 1])
def test_json_array_default_rejects_out_of_range_integer(simple_gen, value):
    field = {'type': 'array', 'items': {}, 'default': [{'number': value}]}
    with pytest.raises(translator.TranslatorError) as exc:
        simple_gen({'type': 'object', 'properties': {'values': field}})
    assert exc.value.infile_path == '/definitions/type/properties/values/default/0/number'
    assert 'integer is outside the JSON integer range' in exc.value.msg


@pytest.mark.parametrize(
    'value, message',
    [
        ('a\0b', 'control character'),
        (')--"', 'raw string delimiter'),
    ],
)
def test_array_default_rejects_unsupported_string(simple_gen, value, message):
    field = {'type': 'array', 'items': {'type': 'string'}, 'default': [value]}
    with pytest.raises(AssertionError, match=message):
        simple_gen({'type': 'object', 'properties': {'values': field}})


@pytest.mark.parametrize(
    'format_, value, expected',
    [
        ('uuid', '{00112233445566778899AABBCCDDEEFF}', '0x00, 0x11, 0x22, 0x33'),
        ('byte', 'A\nP8=', r'std::string{"\x00\xff", 2}'),
        ('byte', 'Zh=', r'std::string{"\x66", 1}'),  # optional padding and nonzero unused bits
        ('date', '2000-02-29', 'Date::Days{11016}'),
        ('date', '9999-12-31', 'microseconds{253402214400000000}'),
        ('date', '10000-01-01', 'system_clock::time_point::max()'),
        ('date-time', '1970-01-01T01:00:59+01:01', 'nanoseconds{-1000000000}'),
        ('date-time', '1970-01-01T00:00:60.9Z', 'nanoseconds{60000000000}'),
        ('date-time-iso-basic', '1970-01-01T01:02:03+010203', 'std::chrono::seconds{3723}'),
        ('date-time-fraction', '1970-01-01T00:00:00.1234567891z', 'nanoseconds{123456789}'),
    ],
)
def test_formatted_array_default(simple_gen, format_, value, expected):
    field = {'type': 'array', 'items': {'type': 'string', 'format': format_}, 'default': [value]}
    model = simple_gen({'type': 'object', 'properties': {'values': field}})['::type']
    expr = model.fields['values'].array_default_expr()
    assert expected in expr
    assert 'ConvertTo' not in expr


@pytest.mark.parametrize('default, needs_validation', [([], False), ([1], False), ([1, 2], True)])
def test_unique_array_default_with_custom_items(simple_gen, default, needs_validation):
    field = {
        'type': 'array',
        'items': {'type': 'integer', 'format': 'int64', 'x-usrv-cpp-type': 'std::int64_t'},
        'uniqueItems': True,
        'default': default,
    }
    model = simple_gen({'type': 'object', 'properties': {'values': field}})['::type']
    expr = model.fields['values'].array_default_expr()
    assert ('ValidateArrayDefault<USERVER_NAMESPACE::chaotic::UniqueItems>' in expr) == needs_validation


@pytest.mark.parametrize(
    'format_, value',
    [
        ('uuid', '00112233445566778899aabb-ccddeeff'),
        ('byte', 'QQ==='),
        ('byte', 'A Q=='),
        ('date', '1900-02-29'),
        ('date-time', '2001-02-03T04:05:06+24:00'),
        ('date-time-iso-basic', '2001-02-03T04:05:06+02:00'),
        ('date-time-fraction', '2001-02-03T04:05:06Z'),
    ],
)
def test_invalid_formatted_array_default(simple_gen, format_, value):
    field = {'type': 'array', 'items': {'type': 'string', 'format': format_}, 'default': [value]}
    with pytest.raises(translator.TranslatorError) as exc:
        simple_gen({'type': 'object', 'properties': {'values': field}})
    assert exc.value.infile_path == '/definitions/type/properties/values/default/0'


def test_unbounded_recursive_array_default(schema_parser, cpp_name_func):
    schema_parser.parse_schema(
        '/definitions/Node',
        {
            'type': 'object',
            'properties': {'children': {'type': 'array', 'items': {'$ref': '#/definitions/Node'}, 'default': [{}]}},
        },
    )
    schemas = ref_resolver.RefResolver().sort_schemas(schema_parser.parsed_schemas())
    gen = translator.Generator(
        config=translator.GeneratorConfig(namespaces={'vfull': ''}, infile_to_name_func=cpp_name_func),
    )
    with pytest.raises(translator.TranslatorError) as exc:
        gen.generate_types(schemas)
    assert exc.value.infile_path.startswith('/definitions/Node/properties/children/default')
    assert 'recurs' in exc.value.msg.lower()


def test_array_minmax_items(simple_gen, cpp_primitive_type):
    types = simple_gen({
        'type': 'array',
        'minItems': 1,
        'maxItems': 3,
        'items': {'type': 'integer'},
    })
    assert types == {
        '::type': cpp_types.CppArray(
            raw_cpp_type=type_name.TypeName('::type'),
            user_cpp_type=None,
            json_schema=front_types.Schema(),
            nullable=False,
            items=cpp_primitive_type(
                validators=cpp_types.CppPrimitiveValidator(prefix='typeA'),
                raw_cpp_type_str='int',
            ),
            container='std::vector',
            validators=cpp_types.CppArrayValidator(minItems=1, maxItems=3),
        ),
    }


@pytest.mark.parametrize(
    'item_schema,expected_cpp_type,expected_validators',
    [
        (
            {'type': 'integer'},
            'int',
            cpp_types.CppPrimitiveValidator(prefix='typeA'),
        ),
        (
            {'type': 'string'},
            'std::string',
            cpp_types.CppPrimitiveValidator(prefix='typeA'),
        ),
        (
            {'type': 'boolean'},
            'bool',
            cpp_types.CppPrimitiveValidator(),
        ),
    ],
)
def test_array_unique_items_valid_types(
    simple_gen,
    cpp_primitive_type,
    item_schema,
    expected_cpp_type,
    expected_validators,
):
    types = simple_gen({
        'type': 'array',
        'uniqueItems': True,
        'items': item_schema,
    })
    assert types == {
        '::type': cpp_types.CppArray(
            raw_cpp_type=type_name.TypeName('::type'),
            user_cpp_type=None,
            json_schema=front_types.Schema(),
            nullable=False,
            items=cpp_primitive_type(
                validators=expected_validators,
                raw_cpp_type_str=expected_cpp_type,
            ),
            container='std::vector',
            validators=cpp_types.CppArrayValidator(uniqueItems=True),
        ),
    }


@pytest.mark.parametrize(
    'item_schema',
    [
        {'type': 'number'},
        {'type': 'array', 'items': {'type': 'integer'}},
        {'type': 'array', 'items': {'type': 'array', 'items': {'type': 'integer'}}},
    ],
)
def test_array_unique_items_defers_item_type_check_to_cpp(simple_gen, item_schema):
    types = simple_gen({
        'type': 'array',
        'uniqueItems': True,
        'items': item_schema,
    })
    assert types['::type'].validators == cpp_types.CppArrayValidator(uniqueItems=True)


def test_array_array_with_validators(simple_gen, cpp_primitive_type):
    types = simple_gen({
        'type': 'array',
        'items': {'type': 'array', 'items': {'type': 'integer', 'minimum': 1}},
    })
    assert types == {
        '::type': cpp_types.CppArray(
            raw_cpp_type=type_name.TypeName('::type'),
            user_cpp_type=None,
            json_schema=front_types.Schema(),
            nullable=False,
            items=cpp_types.CppArray(
                raw_cpp_type=type_name.TypeName('::typeA'),
                user_cpp_type=None,
                json_schema=front_types.Schema(),
                nullable=False,
                items=cpp_primitive_type(
                    validators=cpp_types.CppPrimitiveValidator(
                        min=1,
                        prefix='typeAA',
                    ),
                    raw_cpp_type_str='int',
                ),
                container='std::vector',
                validators=cpp_types.CppArrayValidator(),
            ),
            container='std::vector',
            validators=cpp_types.CppArrayValidator(),
        ),
    }


@pytest.mark.parametrize(
    'validation,headers',
    [
        ({}, []),
        ({'uniqueItems': False}, []),
        ({'uniqueItems': True}, ['unique_items']),
        ({'minItems': 0}, ['min_items']),
        ({'maxItems': 0}, ['max_items']),
        ({'minItems': 0, 'maxItems': 3}, ['min_items', 'max_items']),
    ],
)
@pytest.mark.parametrize('nested', [False, True])
def test_array_validator_includes(simple_gen, validation, headers, nested):
    schema = {'type': 'array', 'items': {'type': 'integer'}, **validation}
    if nested:
        schema = {'type': 'array', 'items': schema}
    cpp_type = simple_gen(schema, split_validator_includes=True)['::type']
    assert set(cpp_type.definition_includes()) == {
        'userver/chaotic/array.hpp',
        'userver/chaotic/with_type.hpp',
        'userver/chaotic/primitive.hpp',
        *(f'userver/chaotic/validators/{header}.hpp' for header in headers),
    }
