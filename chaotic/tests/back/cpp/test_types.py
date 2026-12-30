import pytest

from chaotic.back.cpp import renderer
from chaotic.back.cpp import type_name
from chaotic.back.cpp import types
from chaotic.front import types as front_types


def test_camel_to_snake_case_smoke():
    assert types.camel_to_snake_case('std/chrono') == 'std/chrono'
    assert types.camel_to_snake_case('geometry/Distance') == 'geometry/distance'
    assert types.camel_to_snake_case('unsigned') == 'unsigned'


def test_get_includes_by_cpp_type_smoke():
    assert types.CppType.get_includes_by_cpp_type('geometry::Distance') == [
        'userver/chaotic/io/geometry/distance.hpp',
    ]
    assert types.CppType.get_includes_by_cpp_type('std::vector<xxx>') == [
        'userver/chaotic/io/std/vector.hpp',
    ]
    assert types.CppType.get_includes_by_cpp_type(
        'userver::utils::StrongTypedef<xxx, std::string>',
    ) == ['userver/utils/strong_typedef.hpp', 'userver/chaotic/io/xxx.hpp']


@pytest.mark.parametrize(
    ('name', 'expected'),
    [
        ('Status', 'kStatusMapping'),
        ('Order::Status', 'kStatusInOrderMapping'),
        ('Payment::Status', 'kStatusInPaymentMapping'),
        ('StatusInOrder', 'kStatusIn0OrderMapping'),
        ('Status_Order', 'kStatusIn1OrderMapping'),
        ('StatusIn1Order', 'kStatusIn01OrderMapping'),
        ('Status__Order', 'kStatusIn1In1OrderMapping'),
        ('Input', 'kIn0putMapping'),
    ],
)
def test_enum_mapping_name(name, expected):
    schema = types.CppType(
        raw_cpp_type=type_name.TypeName(name),
        json_schema=front_types.Schema(),
        nullable=False,
        user_cpp_type=None,
    )
    assert renderer.enum_map_name(schema) == expected


def test_need_to_json_string():
    common_kwargs = {
        'raw_cpp_type': type_name.TypeName('::type'),
        'json_schema': front_types.Schema(),
        'nullable': False,
        'user_cpp_type': None,
    }

    assert not types.CppType(**common_kwargs).need_to_json_string()
    assert types.CppStruct(fields={}, **common_kwargs).need_to_json_string()
    assert types.CppStructAllOf(parents=[], **common_kwargs).need_to_json_string()


def test_primitive_metadata_allows_native_serialization(cpp_primitive_type):
    primitive = cpp_primitive_type(
        raw_cpp_type_str='int',
        validators=types.CppPrimitiveValidator(namespace='ns', prefix='Field'),
    )
    assert primitive.is_native_json_scalar()


def test_validated_primitive_keeps_descriptor_serialization(cpp_primitive_type):
    primitive = cpp_primitive_type(
        raw_cpp_type_str='int',
        validators=types.CppPrimitiveValidator(namespace='ns', prefix='Field', min=0),
    )
    assert not primitive.is_native_json_scalar()


def test_custom_primitive_keeps_conversion(cpp_primitive_type):
    primitive = cpp_primitive_type(
        raw_cpp_type_str='int',
        user_cpp_type='my::CustomInteger',
        validators=types.CppPrimitiveValidator(),
    )
    assert not primitive.is_native_json_scalar()


@pytest.mark.parametrize('indirect', [False, True])
def test_primitive_reference_preserves_indirection(indirect, cpp_primitive_type):
    primitive = cpp_primitive_type(
        raw_cpp_type_str='int',
        validators=types.CppPrimitiveValidator(),
    )
    reference = types.CppRef(
        raw_cpp_type=type_name.TypeName('::Reference'),
        json_schema=front_types.Schema(),
        nullable=False,
        user_cpp_type=None,
        orig_cpp_type=primitive,
        indirect=indirect,
        self_ref=False,
    )
    assert reference.is_native_json_scalar() == (not indirect)


@pytest.mark.parametrize(
    'schema,headers',
    [
        ({'type': 'integer'}, []),
        ({'type': 'number', 'minimum': 0}, ['minimum']),
        ({'type': 'number', 'maximum': 0}, ['maximum']),
        ({'type': 'number', 'exclusiveMinimum': 0}, ['exclusive_minimum']),
        ({'type': 'number', 'exclusiveMaximum': 0}, ['exclusive_maximum']),
        ({'type': 'string'}, []),
        ({'type': 'string', 'minLength': 0}, ['min_length']),
        ({'type': 'string', 'maxLength': 0}, ['max_length']),
        ({'type': 'string', 'minLength': 0, 'maxLength': 3}, ['min_max_length']),
        ({'type': 'string', 'pattern': '^a'}, ['pattern']),
        ({'type': 'string', 'pattern': ''}, ['pattern']),
    ],
)
def test_primitive_validator_includes(simple_gen, schema, headers):
    cpp_type = simple_gen(schema)['::type']
    assert set(cpp_type.definition_includes()) == {
        'userver/chaotic/primitive.hpp',
        *(f'userver/chaotic/validators/{header}.hpp' for header in headers),
    }
