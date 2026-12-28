import pytest

from chaotic.back.cpp import translator
from chaotic.back.cpp import types as cpp_types
from chaotic.front import parser


@pytest.mark.parametrize('tag', ['x-usrv-with-fallback', 'x-taxi-with-fallback'])
@pytest.mark.parametrize('enabled', [True, False])
def test_enum_fallback(simple_gen, tag, enabled):
    schema = simple_gen({
        'type': 'string',
        'enum': ['unknown', 'order', 'shipment'],
        tag: enabled,
        'default': 'shipment',
    })['::type']
    assert isinstance(schema, cpp_types.CppStringEnum)
    assert schema.with_fallback is enabled
    assert [item.cpp_name for item in schema.enums] == ['kUnknown', 'kOrder', 'kShipment']
    assert schema.default == '::type::kShipment'


def test_closed_enum_is_default(simple_gen):
    schema = simple_gen({'type': 'string', 'enum': ['order', 'shipment']})['::type']
    assert not schema.with_fallback


@pytest.mark.parametrize('enabled', [True, False])
def test_matching_aliases(simple_gen, enabled):
    schema = simple_gen({
        'type': 'string',
        'enum': ['unknown', 'order'],
        'x-usrv-with-fallback': enabled,
        'x-taxi-with-fallback': enabled,
    })['::type']
    assert schema.with_fallback is enabled


@pytest.mark.parametrize('tag', ['x-usrv-with-fallback', 'x-taxi-with-fallback'])
@pytest.mark.parametrize('value', [None, 0, 1, 'true', [], {}])
def test_non_boolean_fallback(simple_gen, tag, value):
    with pytest.raises(translator.TranslatorError, match=f'{tag} must be a boolean'):
        simple_gen({'type': 'string', 'enum': ['unknown'], tag: value})


@pytest.mark.parametrize('enabled', [True, False])
def test_conflicting_aliases(simple_gen, enabled):
    with pytest.raises(translator.TranslatorError, match='must have the same value'):
        simple_gen({
            'type': 'string',
            'enum': ['unknown'],
            'x-usrv-with-fallback': enabled,
            'x-taxi-with-fallback': not enabled,
        })


@pytest.mark.parametrize(
    'schema',
    [
        {'type': 'string'},
        {'type': 'string', 'enum': []},
    ],
)
def test_requires_string_enum(simple_gen, schema):
    with pytest.raises(translator.TranslatorError, match='requires type: string and a non-empty enum'):
        simple_gen({**schema, 'x-usrv-with-fallback': True})


@pytest.mark.parametrize('type_', ['integer', 'boolean', 'object'])
def test_fallback_on_other_types_is_rejected(simple_gen, type_):
    with pytest.raises(parser.ParserError, match='with-fallback is not allowed in this context'):
        simple_gen({'type': type_, 'x-usrv-with-fallback': True})


@pytest.mark.parametrize('bad', [None, 0, 'true', [], {}])
def test_open_enum_requires_boolean(simple_gen, bad):
    with pytest.raises(translator.TranslatorError, match='x-usrv-open-enum must be a boolean'):
        simple_gen({'type': 'string', 'enum': ['order'], 'x-usrv-open-enum': bad})


@pytest.mark.parametrize(
    'extra',
    [
        {'x-taxi-with-fallback': True},
        {'x-usrv-with-fallback': True},
        {'minLength': 0},
        {'maxLength': 2},
        {'pattern': 'x'},
        {'format': 'uuid'},
    ],
)
def test_unsupported_open_enum_combinations(simple_gen, extra):
    with pytest.raises(translator.TranslatorError, match='x-usrv-open-enum'):
        simple_gen({'type': 'string', 'enum': ['order'], 'x-usrv-open-enum': True, **extra})


@pytest.mark.parametrize('enum', [None, []])
def test_open_enum_requires_values(simple_gen, enum):
    spec = {'type': 'string', 'x-usrv-open-enum': True}
    if enum is not None:
        spec['enum'] = enum
    with pytest.raises(translator.TranslatorError, match='non-empty enum'):
        simple_gen(spec)


@pytest.mark.parametrize('type_', ['integer', 'boolean', 'object'])
def test_open_enum_on_other_types_is_rejected(simple_gen, type_):
    with pytest.raises(parser.ParserError, match='x-usrv-open-enum is not allowed in this context'):
        simple_gen({'type': type_, 'x-usrv-open-enum': True})


@pytest.mark.parametrize('enabled', [False, True])
def test_optional_nullable_enum(simple_gen, enabled):
    field = {'type': 'string', 'enum': ['order'], 'nullable': True, 'x-usrv-open-enum': enabled}
    with pytest.raises(translator.TranslatorError, match='optional nullable fields are not supported'):
        simple_gen({'type': 'object', 'properties': {'kind': field}})


def test_open_enum_aliases(simple_gen):
    schema = {'type': 'string', 'enum': ['order']}
    current = simple_gen({**schema, 'x-usrv-open-enum': True})['::type']
    legacy = simple_gen({**schema, 'x-taxi-open-enum': True})['::type']
    assert isinstance(legacy, cpp_types.CppOpenEnum)
    assert legacy.cpp_user_name() == current.cpp_user_name()
    with pytest.raises(translator.TranslatorError, match='must have the same value'):
        simple_gen({**schema, 'x-usrv-open-enum': False, 'x-taxi-open-enum': True})


@pytest.mark.parametrize('key', ['x-usrv-cpp-type', 'x-taxi-cpp-type'])
def test_open_enum_with_custom_cpp_type(simple_gen, key):
    schema = simple_gen({
        'type': 'string',
        'enum': ['order'],
        'x-usrv-open-enum': True,
        key: 'my::CustomString',
    })['::type']
    assert isinstance(schema, cpp_types.CppOpenEnum)
    assert schema.cpp_user_name() == 'my::CustomString'


@pytest.mark.parametrize('open_first', [True, False])
def test_open_enum_known_name_collision(schema_parser, cpp_name_func, open_first):
    schemas = [
        ('Status', {'type': 'string', 'enum': ['order'], 'x-usrv-open-enum': True}),
        ('Status_Known', {'type': 'object', 'properties': {}}),
    ]
    if not open_first:
        schemas.reverse()
    for name, schema in schemas:
        schema_parser.parse_schema('/definitions/' + name, schema)
    gen = translator.Generator(
        translator.GeneratorConfig(namespaces={'vfull': ''}, include_dirs=None, infile_to_name_func=cpp_name_func),
    )
    with pytest.raises(translator.TranslatorError, match='Duplicate type name: ::Status_Known'):
        gen.generate_types(schema_parser.parsed_schemas())
