include(ChaoticGen)

userver_target_generate_chaotic(
    userver-chaotic-scalar-serializers-benchmark-chgen
    GENERATE_SERIALIZERS NO_SAX_PARSE
    INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/../include" "${CMAKE_CURRENT_SOURCE_DIR}/../../universal/include"
    LAYOUT "/definitions/([^/]*)/=ns::{0}"
    OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/src"
    SCHEMAS "${CMAKE_CURRENT_SOURCE_DIR}/schemas/scalar_serializers.yaml"
    RELATIVE_TO "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_executable(
    userver-chaotic-scalar-serializers-benchmark scalar_serializers_benchmark.cpp
                                                 "${CMAKE_CURRENT_SOURCE_DIR}/../../universal/benchmarks/main.cpp"
)
target_link_libraries(
    userver-chaotic-scalar-serializers-benchmark PRIVATE userver-chaotic benchmark::benchmark
                                                         userver-chaotic-scalar-serializers-benchmark-chgen
)
userver_add_ubench_test(NAME userver-chaotic-scalar-serializers-benchmark)
