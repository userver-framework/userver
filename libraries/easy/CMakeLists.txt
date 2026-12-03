project(userver-easy CXX)

userver_module(
    easy
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}"
    LINK_LIBRARIES userver::postgresql
    LINK_LIBRARIES_PRIVATE Boost::program_options
    UTEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/*_test.cpp"
    COMPONENT_DEPENDS core
)
