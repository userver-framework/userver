import pytest

from chaotic import main
from chaotic.back.cpp import translator
from chaotic.back.cpp import type_name
from chaotic.front import ref_resolver
from chaotic.front import types as front_types


def test_simple(simple_gen):
    foo_schema = (
        simple_gen({
            'type': 'object',
            'properties': {
                'foo': {
                    'oneOf': [
                        {'type': 'integer'},
                        {'type': 'string'},
                        {'type': 'number'},
                    ],
                },
            },
            'additionalProperties': False,
        })['::type']
        .fields['foo']
        .schema
    )

    assert foo_schema.raw_cpp_type == type_name.TypeName(['', 'type', 'Foo'])
    assert len(foo_schema.variants) == 3

    assert foo_schema.variants[0].raw_cpp_type == type_name.TypeName('int')
    assert foo_schema.variants[1].raw_cpp_type == type_name.TypeName(['std', 'string'])
    assert foo_schema.variants[2].raw_cpp_type == type_name.TypeName('double')


def test_empty_mapping(clean, schema_parser):
    parser = schema_parser

    parser.parse_schema(
        '/definitions/A',
        {
            'type': 'object',
            'properties': {'bar': {'type': 'string'}},
            'additionalProperties': False,
        },
    )

    parser.parse_schema(
        '/definitions/B',
        {
            'type': 'object',
            'properties': {'bar': {'type': 'string'}},
            'additionalProperties': False,
        },
    )

    parser.parse_schema(
        '/definitions/oneof',
        {
            'type': 'object',
            'properties': {
                'foo': {
                    'oneOf': [{'$ref': '#/definitions/A'}, {'$ref': '#/definitions/B'}],
                    'discriminator': {
                        'propertyName': 'bar',
                    },
                },
            },
            'additionalProperties': False,
        },
    )

    cpp_name_func = main.generate_cpp_name_func(
        [main.NameMapItem('/definitions/([^/]*)/={0}')],
        '',
    )

    schemas = parser.parsed_schemas()
    rr = ref_resolver.RefResolver()
    resolved_schemas = rr.sort_schemas(schemas)
    gen = translator.Generator(
        config=translator.GeneratorConfig(
            namespaces={'vfull': ''},
            infile_to_name_func=cpp_name_func,
        ),
    )
    cpp_types = gen.generate_types(resolved_schemas)
    cpp_types = clean(cpp_types)

    foo_schema = cpp_types['::oneof'].fields['foo'].schema

    assert foo_schema.mapping_type == front_types.MappingType.STR
    assert list(foo_schema.variants.keys()) == ['A', 'B']


def test_str_mapping(clean, schema_parser):
    parser = schema_parser

    parser.parse_schema(
        '/definitions/A',
        {
            'type': 'object',
            'properties': {'bar': {'type': 'string'}},
            'additionalProperties': False,
        },
    )

    parser.parse_schema(
        '/definitions/B',
        {
            'type': 'object',
            'properties': {'bar': {'type': 'string'}},
            'additionalProperties': False,
        },
    )

    parser.parse_schema(
        '/definitions/oneof',
        {
            'type': 'object',
            'properties': {
                'foo': {
                    'oneOf': [{'$ref': '#/definitions/A'}, {'$ref': '#/definitions/B'}],
                    'discriminator': {
                        'propertyName': 'bar',
                        'mapping': {'aaa': '#/definitions/A', 'bbb': '#/definitions/B'},
                    },
                },
            },
            'additionalProperties': False,
        },
    )

    cpp_name_func = main.generate_cpp_name_func(
        [main.NameMapItem('/definitions/([^/]*)/={0}')],
        '',
    )

    schemas = parser.parsed_schemas()
    rr = ref_resolver.RefResolver()
    resolved_schemas = rr.sort_schemas(schemas)
    gen = translator.Generator(
        config=translator.GeneratorConfig(
            namespaces={'vfull': ''},
            infile_to_name_func=cpp_name_func,
        ),
    )
    cpp_types = gen.generate_types(resolved_schemas)
    cpp_types = clean(cpp_types)

    foo_schema = cpp_types['::oneof'].fields['foo'].schema

    assert foo_schema.mapping_type == front_types.MappingType.STR
    assert list(foo_schema.variants.keys()) == ['aaa', 'bbb']

    assert foo_schema.variants['aaa'].cpp_name == '::A'
    assert foo_schema.variants['bbb'].cpp_name == '::B'


def test_int_mapping(clean, schema_parser):
    parser = schema_parser

    parser.parse_schema(
        '/definitions/A',
        {
            'type': 'object',
            'properties': {'bar': {'type': 'integer'}},
            'additionalProperties': False,
        },
    )

    parser.parse_schema(
        '/definitions/B',
        {
            'type': 'object',
            'properties': {'bar': {'type': 'integer'}},
            'additionalProperties': False,
        },
    )

    parser.parse_schema(
        '/definitions/oneof',
        {
            'type': 'object',
            'properties': {
                'foo': {
                    'oneOf': [{'$ref': '#/definitions/A'}, {'$ref': '#/definitions/B'}],
                    'discriminator': {
                        'propertyName': 'bar',
                        'mapping': {0: '#/definitions/A', 1: '#/definitions/A', 2: '#/definitions/B'},
                    },
                },
            },
            'additionalProperties': False,
        },
    )

    cpp_name_func = main.generate_cpp_name_func(
        [main.NameMapItem('/definitions/([^/]*)/={0}')],
        '',
    )

    schemas = parser.parsed_schemas()
    rr = ref_resolver.RefResolver()
    resolved_schemas = rr.sort_schemas(schemas)
    gen = translator.Generator(
        config=translator.GeneratorConfig(
            namespaces={'vfull': ''},
            infile_to_name_func=cpp_name_func,
        ),
    )
    cpp_types = gen.generate_types(resolved_schemas)
    cpp_types = clean(cpp_types)

    foo_schema = cpp_types['::oneof'].fields['foo'].schema

    assert foo_schema.mapping_type == front_types.MappingType.INT
    assert list(foo_schema.variants.keys()) == [0, 1, 2]

    assert foo_schema.variants[0].cpp_name == '::A'
    assert foo_schema.variants[1].cpp_name == '::A'
    assert foo_schema.variants[2].cpp_name == '::B'


def test_oneof_array_default_uses_selected_index(simple_gen):
    field = {
        'type': 'array',
        'items': {'oneOf': [{'type': 'integer'}, {'type': 'string'}]},
        'default': ['chosen', 42],
    }
    generated = simple_gen({'type': 'object', 'properties': {'choices': field}})
    expr = generated['::type'].fields['choices'].array_default_expr()
    assert expr.index('std::in_place_index<1>') < expr.index('std::in_place_index<0>')


@pytest.mark.parametrize('value,matches', [(5, 2), ('invalid', 0)])
def test_oneof_array_default_must_match_exactly_one_alternative(simple_gen, value, matches):
    field = {
        'type': 'array',
        'items': {'oneOf': [{'type': 'integer', 'minimum': 0}, {'type': 'integer', 'maximum': 10}]},
        'default': [value],
    }
    with pytest.raises(translator.TranslatorError, match=f'oneOf.*found {matches}'):
        simple_gen({'type': 'object', 'properties': {'choices': field}})


def test_discriminator_array_default_preserves_repeated_type_index(schema_parser, cpp_name_func):
    schema_parser.parse_schema(
        '/definitions/Choice',
        {'type': 'object', 'properties': {'kind': {'type': 'integer'}}, 'required': ['kind']},
    )
    ref = '#/definitions/Choice'
    field = {
        'type': 'array',
        'items': {'oneOf': [{'$ref': ref}], 'discriminator': {'propertyName': 'kind', 'mapping': {7: ref, 8: ref}}},
        'default': [{'kind': 8.0}],
    }
    schema_parser.parse_schema('/definitions/Model', {'type': 'object', 'properties': {'choices': field}})
    schemas = ref_resolver.RefResolver().sort_schemas(schema_parser.parsed_schemas())
    gen = translator.Generator(translator.GeneratorConfig(namespaces={'vfull': ''}, infile_to_name_func=cpp_name_func))
    model = gen.generate_types(schemas)['::Model']
    assert 'std::in_place_index<1>' in model.fields['choices'].array_default_expr()
