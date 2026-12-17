project(userver-kv-cache CXX)

userver_module(
    kv-cache
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}"
    UTEST_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    COMPONENT_DEPENDS core
)
