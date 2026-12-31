project(userver-chaotic-openapi CXX)

include(ChaoticGen)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/bin/chaotic-openapi-gen" "${CMAKE_CURRENT_BINARY_DIR}/chaotic-openapi-gen" @ONLY
)

userver_module(
    chaotic-openapi
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}"
    LINK_LIBRARIES userver-core userver-chaotic
    UTEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/*_test.cpp"
    UTEST_LINK_LIBRARIES userver-core userver-chaotic
    COMPONENT_DEPENDS core
)

target_sources(
    userver-chaotic-openapi PRIVATE chaotic_openapi/back/cpp/client/templates/requests.form.jinja
                                    chaotic_openapi/content_types.py
)

if(USERVER_BUILD_TESTS)
    userver_venv_setup(
        NAME userver-chaotic-tests
        PYTHON_OUTPUT_VAR USERVER_CHAOTIC_OPENAPI_PYTEST_PYTHON_BINARY
        REQUIREMENTS "${USERVER_ROOT_DIR}/scripts/chaotic/requirements.txt"
                     "${USERVER_ROOT_DIR}/testsuite/requirements.txt"
        UNIQUE
    )
    add_test(
        NAME chaotic-openapi-tests-pytest
        COMMAND env "PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}:${CMAKE_CURRENT_SOURCE_DIR}/../chaotic"
                "${USERVER_CHAOTIC_OPENAPI_PYTEST_PYTHON_BINARY}" -m pytest -vvs "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )

    add_subdirectory(integration_tests)
    if(USERVER_CHAOTIC_GOLDEN_TESTS)
        add_subdirectory(golden_tests)
    endif()
endif()

_userver_directory_install(
    COMPONENT chaotic-openapi
    DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/chaotic_openapi"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/userver"
)
_userver_directory_install(
    COMPONENT chaotic-openapi
    PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/chaotic-openapi-gen"
    DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
