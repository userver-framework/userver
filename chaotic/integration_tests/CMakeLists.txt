project(chaotic-tests)

include(GoogleTest)
include(ChaoticGen)

file(GLOB_RECURSE SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/*pp)
add_executable(${PROJECT_NAME} ${SOURCES} include/userver/chaotic/io/my/recursive_array_item.hpp)

target_link_libraries(${PROJECT_NAME} userver-chaotic userver-universal-utest)
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
add_google_tests(${PROJECT_NAME})

file(GLOB_RECURSE SCHEMAS ${CMAKE_CURRENT_SOURCE_DIR}/schemas/*.yaml)
set(NON_SAX_SCHEMAS ${CMAKE_CURRENT_SOURCE_DIR}/schemas/no_sax.yaml)
list(REMOVE_ITEM SCHEMAS ${NON_SAX_SCHEMAS})

userver_target_generate_chaotic(
    ${PROJECT_NAME}-chgen
    PARSE_EXTRA_FORMATS GENERATE_SERIALIZERS
    INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/../include
                 ${CMAKE_CURRENT_SOURCE_DIR}/../../universal/include
    LAYOUT "/definitions/([^/]*)/=ns::{0}"
    OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/src
    SCHEMAS ${SCHEMAS}
    RELATIVE_TO ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(${PROJECT_NAME} ${PROJECT_NAME}-chgen)

userver_target_generate_chaotic(
    ${PROJECT_NAME}-chgen-no-sax
    PARSE_EXTRA_FORMATS GENERATE_SERIALIZERS NO_SAX_PARSE NO_STREAMING_SERIALIZER
    INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/../include
                 ${CMAKE_CURRENT_SOURCE_DIR}/../../universal/include
    LAYOUT "/definitions/([^/]*)/=ns::{0}"
    OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/src
    SCHEMAS ${NON_SAX_SCHEMAS}
    RELATIVE_TO ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(${PROJECT_NAME} ${PROJECT_NAME}-chgen-no-sax)

userver_target_generate_chaotic(
    ${PROJECT_NAME}-chgen-stem
    GENERATE_SERIALIZERS
    LAYOUT "/definitions/([^/]*)/=ns::{stem}::{0}"
    OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/src
    SCHEMAS ${CMAKE_CURRENT_SOURCE_DIR}/stem_schemas/station.internal.yaml
    RELATIVE_TO ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(${PROJECT_NAME} ${PROJECT_NAME}-chgen-stem)
