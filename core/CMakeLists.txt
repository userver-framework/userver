project(userver-core CXX)

include(GetUserverVersion)
include(ChaoticGen)
message(STATUS "Userver version ${USERVER_VERSION}")

include(CheckFunctionExists)
check_function_exists("accept4" HAVE_ACCEPT4)
check_function_exists("pipe2" HAVE_PIPE2)

set(BUILD_CONFIG ${CMAKE_CURRENT_BINARY_DIR}/build_config.hpp)
if(${CMAKE_SOURCE_DIR}/.git/HEAD IS_NEWER_THAN ${BUILD_CONFIG})
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/build_config.hpp.in ${BUILD_CONFIG} ESCAPE_QUOTES @ONLY)
endif()

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp
     ${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp
)

file(GLOB_RECURSE UNIT_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*_test.cpp)

file(GLOB_RECURSE STRESS_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*_stresstest.cpp)

list(REMOVE_ITEM SOURCES ${UNIT_TEST_SOURCES} ${STRESS_TEST_SOURCES})

file(GLOB_RECURSE BENCH_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/*_benchmark.cpp)
file(GLOB_RECURSE LIBUBENCH_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/main.cpp)
list(REMOVE_ITEM SOURCES ${BENCH_SOURCES} ${LIBUBENCH_SOURCES})

find_package_required(ZLIB "zlib1g-dev")

find_package(Iconv REQUIRED)

find_package(libev REQUIRED)
find_package(libnghttp2 REQUIRED)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(USERVER_CONAN)
        find_package(liburing REQUIRED CONFIG)
        # Conan exports liburing::liburing. CMake forbids ALIAS-of-ALIAS, so
        # both convenience names must alias the real imported target.
        if(NOT TARGET liburing::uring)
            add_library(liburing::uring ALIAS liburing::liburing)
        endif()
        if(NOT TARGET uring::uring)
            add_library(uring::uring ALIAS liburing::liburing)
        endif()
    else()
        find_package(liburing REQUIRED)
    endif()
endif()

if(USERVER_CONAN)
    find_package(c-ares REQUIRED)
    find_package(CURL REQUIRED)
    find_package(cryptopp REQUIRED)

    find_package(concurrentqueue REQUIRED)
else()
    include(SetupCAres)
    include(SetupCURL)
    include(SetupCryptoPP)
endif()

add_library(${PROJECT_NAME} STATIC ${SOURCES})

# thread_local usage in Moodycamel is incompatible with userver scheduler that migrates coroutines between threads.
target_compile_definitions(${PROJECT_NAME} PUBLIC MOODYCAMEL_NO_THREAD_LOCAL)

if(USERVER_DISABLE_PHDR_CACHE)
    target_compile_definitions(${PROJECT_NAME} PRIVATE USERVER_DISABLE_PHDR_CACHE)
endif()

if(USERVER_DISABLE_RSEQ_ACCELERATION)
    target_compile_definitions(${PROJECT_NAME} PRIVATE USERVER_DISABLE_RSEQ_ACCELERATION)
else()
    add_subdirectory(${USERVER_THIRD_PARTY_DIRS}/librseq librseq)
    target_link_libraries(${PROJECT_NAME} PRIVATE userver-librseq)
endif()

if(NOT USERVER_FEATURE_STACK_USAGE_MONITOR)
    target_compile_definitions(${PROJECT_NAME} PRIVATE USERVER_DISABLE_STACK_USAGE_MONITOR)
endif()

# https://github.com/jemalloc/jemalloc/issues/820
if(USERVER_FEATURE_JEMALLOC
   AND NOT USERVER_SANITIZE
   AND NOT CMAKE_SYSTEM_NAME MATCHES "Darwin"
)
    set_property(
        SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/utils/jemalloc.cpp
               ${CMAKE_CURRENT_SOURCE_DIR}/src/server/handlers/jemalloc.cpp
        APPEND
        PROPERTY COMPILE_FLAGS -DUSERVER_FEATURE_JEMALLOC_ENABLED=1
    )
endif()

target_link_libraries(
    ${PROJECT_NAME}
    PUBLIC userver-universal Boost::locale CURL::libcurl
    PRIVATE Boost::atomic Boost::program_options Iconv::Iconv OpenSSL::SSL OpenSSL::Crypto ZLIB::ZLIB
)
if(TARGET Boost::endian)
    # Boost from CPM
    target_link_libraries(${PROJECT_NAME} PUBLIC Boost::endian Boost::lockfree)
endif()
if(BOOST_CPM)
    target_link_libraries(
        ${PROJECT_NAME}
        PUBLIC Boost::smart_ptr
        PRIVATE Boost::exception
    )
endif()

list(
    APPEND
    EMBED_FILES
    src/baggage/baggage_manager.yaml
    src/cache/caching_component_base.yaml
    src/cache/lru_cache_component_base.yaml
    src/clients/http/component.yaml
    src/clients/http/component_core.yaml
    src/clients/http/middlewares/pipeline_component.yaml
    src/clients/http/middlewares/retry_budget/component.yaml
    src/components/impl/component_base.yaml
    src/components/dump_configurator.yaml
    src/components/fs_cache.yaml
    src/components/logging_configurator.yaml
    src/components/process_starter.yaml
    src/components/single_threaded_task_processors.yaml
    src/components/statistics_storage.yaml
    src/components/tcp_acceptor_base.yaml
    src/congestion_control/component.yaml
    src/dump/dumper.yaml
    src/dynamic_config/client/component.yaml
    src/dynamic_config/storage/component.yaml
    src/dynamic_config/updater/component.yaml
    src/engine/task_processors_load_monitor.yaml
    src/logging/component.yaml
    src/middlewares/factory_component_base.yaml
    src/middlewares/pipeline.yaml
    src/middlewares/runner_component_base.yaml
    src/server/component.yaml
    src/server/handlers/auth/auth_checker_settings_component.yaml
    src/server/handlers/auth/digest/auth_checker_settings_component.yaml
    src/server/handlers/auth/digest/nonce_cache_settings_component.yaml
    src/server/handlers/dynamic_debug_log.yaml
    src/server/handlers/handler_base.yaml
    src/server/handlers/http_handler_base.yaml
    src/server/handlers/http_handler_static.yaml
    src/server/handlers/implicit_options.yaml
    src/server/handlers/ping.yaml
    src/server/handlers/server_monitor.yaml
    src/server/handlers/tests_control.yaml
    src/server/handlers/websocket_handler.yaml
    src/server/middlewares/cors.yaml
    src/server/middlewares/configuration.yaml
    src/server/middlewares/headers_propagator.yaml
    src/storages/secdist/component.yaml
    src/storages/secdist/provider_component.yaml
    src/testsuite/testsuite_support.yaml
    src/tracing/manager_component.yaml
    src/utils/statistics/system_statistics_collector.yaml
)

foreach(FILE ${EMBED_FILES})
    string(MAKE_C_IDENTIFIER "${PROJECT_NAME}-embed_${FILE}" EMBED_TARGET_NAME)
    userver_embed_file(
        ${EMBED_TARGET_NAME}
        FILEPATH "${FILE}"
        HPP_FILENAME "${FILE}"
    )
    target_link_libraries(${PROJECT_NAME} PRIVATE "$<BUILD_INTERFACE:${EMBED_TARGET_NAME}>")
endforeach()

add_subdirectory(${USERVER_THIRD_PARTY_DIRS}/llhttp llhttp)

add_subdirectory(${USERVER_THIRD_PARTY_DIRS}/http-parser http-parser)

target_link_libraries(${PROJECT_NAME} PRIVATE userver-http-parser userver-llhttp)

set(USERVER_UBOOST_CORO_DEFAULT ON)
if(CMAKE_SYSTEM_NAME MATCHES "Darwin" AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64")
    # Use system Boost.Context and Boost.Coroutine2 with latest patches for arm64, otherwise userver will crash at
    # startup.
    #
    # NOTE: this makes it practically impossible to build userver with sanitizers on macOS, because Boost.Context and
    # Boost.Coroutine2 will cause an odr violation when linking sanitized usages in userver with stock Debug static
    # library.
    set(USERVER_UBOOST_CORO_DEFAULT OFF)
    if("${Boost_VERSION_STRING}" VERSION_LESS "1.83.0")
        message(FATAL_ERROR "Please update Boost to at least 1.83.0, it contains important fixes "
                            "for Boost.Context and Boost.Coroutine2"
        )
    endif()
endif()

# Boost.Context 1.88 through 1.91 conflict with userver's task-local exception state.
# The upstream fix was merged after Boost 1.91.
if("${Boost_VERSION_STRING}" VERSION_GREATER_EQUAL "1.92.0")
    set(USERVER_UBOOST_CORO_DEFAULT OFF)
endif()

option(USERVER_FEATURE_UBOOST_CORO "Use vendored boost context instead of a system one" ${USERVER_UBOOST_CORO_DEFAULT})

if(USERVER_FEATURE_UBOOST_CORO)
    add_subdirectory(${USERVER_THIRD_PARTY_DIRS}/uboost_coro uboost_coro_build)
    target_link_libraries(${PROJECT_NAME} PRIVATE userver-uboost-coro)
    target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/uboost_coro/include)
else()
    target_link_libraries(${PROJECT_NAME} PRIVATE Boost::context)
    if(NOT USERVER_CONAN AND (TARGET Boost::coroutine2))
        target_link_libraries(${PROJECT_NAME} PRIVATE Boost::coroutine2)
    endif()
    target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/sys_coro/include)
endif()

target_link_libraries(
    ${PROJECT_NAME}
    PUBLIC c-ares::cares
    PRIVATE cryptopp::cryptopp libev::libev libnghttp2::nghttp2
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(${PROJECT_NAME} PRIVATE liburing::uring)
endif()

if(USERVER_CONAN)
    target_link_libraries(${PROJECT_NAME} PUBLIC concurrentqueue::concurrentqueue)
else()
    target_include_directories(
        ${PROJECT_NAME} SYSTEM PUBLIC $<BUILD_INTERFACE:${USERVER_THIRD_PARTY_DIRS}/moodycamel/include>
    )
    _userver_directory_install(
        COMPONENT core
        DIRECTORY ${USERVER_THIRD_PARTY_DIRS}/moodycamel/include/moodycamel
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/userver/third_party
    )
endif()

if(NOT CMAKE_SYSTEM_NAME MATCHES "Darwin"
   AND NOT CMAKE_SYSTEM_NAME MATCHES "BSD"
   AND NOT WIN32
)
    target_link_libraries(${PROJECT_NAME} PUBLIC atomic)
endif()

target_include_directories(
    ${PROJECT_NAME} PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
                           $<BUILD_INTERFACE:${USERVER_THIRD_PARTY_DIRS}/pfr/include>
)
_userver_directory_install(
    COMPONENT core
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/..
)
_userver_directory_install(
    COMPONENT core
    DIRECTORY ${USERVER_THIRD_PARTY_DIRS}/pfr/include/boost
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/userver/third_party
)

if(NOT WIN32)
    target_include_directories(
        ${PROJECT_NAME} SYSTEM BEFORE PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/libc_include_fixes>
    )
endif()

# The bug is only triggered with optimizations enabled -- TAXICOMMON-1729
set_property(
    SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/engine/errno_test.cpp
    APPEND
    PROPERTY COMPILE_FLAGS -O2
)

target_include_directories(
    ${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../universal/src/ ${CMAKE_CURRENT_SOURCE_DIR}/src/
                            ${CMAKE_CURRENT_BINARY_DIR}
)

userver_target_generate_chaotic_dynamic_configs(${PROJECT_NAME}-dynamic-configs dynamic_configs/*.yaml)
target_link_libraries(${PROJECT_NAME} PUBLIC ${PROJECT_NAME}-dynamic-configs)

# TODO: move to generator(?)
userver_target_generate_chaotic(
    ${PROJECT_NAME}-static-config-dns-client
    INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/../chaotic/include
    LAYOUT "/=userver::static_config::DnsClient"
    OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/static_configs
    OUTPUT_PREFIX userver/static_config
    SCHEMAS ${CMAKE_CURRENT_SOURCE_DIR}/static_configs/dns_client.yaml
    RELATIVE_TO ${CMAKE_CURRENT_SOURCE_DIR}/static_configs
    INSTALL_INCLUDES_COMPONENT core
)
target_link_libraries(${PROJECT_NAME} PUBLIC ${PROJECT_NAME}-static-config-dns-client)

# Must go below all the target options and definitions.
_check_compile_flags(${PROJECT_NAME})

if(USERVER_FEATURE_UTEST)
    add_subdirectory(utest)
endif()

if(USERVER_BUILD_TESTS)
    add_executable(${PROJECT_NAME}-unittest ${UNIT_TEST_SOURCES})
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(${PROJECT_NAME}-unittest PRIVATE tests/fs_cache_client_inotify_test.cpp)
    endif()

    target_include_directories(${PROJECT_NAME}-unittest PRIVATE $<TARGET_PROPERTY:${PROJECT_NAME},INCLUDE_DIRECTORIES>)
    target_link_libraries(${PROJECT_NAME}-unittest PRIVATE userver-utest OpenSSL::Crypto)

    add_google_tests(${PROJECT_NAME}-unittest)

    add_executable(${PROJECT_NAME}-stresstest ${STRESS_TEST_SOURCES})
    target_include_directories(
        ${PROJECT_NAME}-stresstest PRIVATE $<TARGET_PROPERTY:${PROJECT_NAME},INCLUDE_DIRECTORIES>
    )
    target_link_libraries(${PROJECT_NAME}-stresstest PRIVATE userver-utest)
    add_google_tests(${PROJECT_NAME}-stresstest)

    add_subdirectory(functional_tests)
endif()

if(USERVER_FEATURE_UTEST)
    add_library(userver-ubench ${LIBUBENCH_SOURCES})
    target_include_directories(userver-ubench PUBLIC $<TARGET_PROPERTY:${PROJECT_NAME},INCLUDE_DIRECTORIES>)
    target_compile_definitions(userver-ubench PUBLIC $<TARGET_PROPERTY:${PROJECT_NAME},COMPILE_DEFINITIONS>)
    target_link_libraries(userver-ubench PUBLIC ${PROJECT_NAME} userver-universal-internal-ubench)
    _userver_install_targets(COMPONENT core TARGETS userver-ubench userver-universal-internal-ubench)
endif()

if(USERVER_BUILD_TESTS)
    add_executable(${PROJECT_NAME}-benchmark ${BENCH_SOURCES})
    target_include_directories(${PROJECT_NAME}-benchmark PRIVATE $<TARGET_PROPERTY:${PROJECT_NAME},INCLUDE_DIRECTORIES>)
    target_link_libraries(${PROJECT_NAME}-benchmark PRIVATE userver-ubench)

    add_google_benchmark_tests(${PROJECT_NAME}-benchmark)
endif()

_userver_install_targets(
    COMPONENT core TARGETS ${PROJECT_NAME} ${PROJECT_NAME}-dynamic-configs ${PROJECT_NAME}-static-config-dns-client
)
_userver_directory_install(
    COMPONENT core
    DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/dynamic_configs/include
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/.."
)
_userver_directory_install(
    COMPONENT core
    FILES "${USERVER_ROOT_DIR}/cmake/UserverTestsuite.cmake"
          "${USERVER_ROOT_DIR}/cmake/UserverTestsuiteDbRegistry.cmake"
          "${USERVER_ROOT_DIR}/cmake/UserverTestsuiteVenv.cmake" "${USERVER_ROOT_DIR}/cmake/TargetIteration.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/userver
)
_userver_install_component_config(core)
_userver_directory_install(
    COMPONENT core
    FILES "${USERVER_ROOT_DIR}/cmake/modules/Findc-ares.cmake" "${USERVER_ROOT_DIR}/cmake/modules/Findlibnghttp2.cmake"
          "${USERVER_ROOT_DIR}/cmake/modules/Findlibev.cmake" "${USERVER_ROOT_DIR}/cmake/modules/Findliburing.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/userver/modules
)

file(GLOB TESTSUITE_INSTALL_FILES "${USERVER_ROOT_DIR}/testsuite/*.txt" "${USERVER_ROOT_DIR}/testsuite/*.py")

_userver_directory_install(
    COMPONENT core
    FILES ${TESTSUITE_INSTALL_FILES}
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/userver/testsuite
)

_userver_directory_install(
    COMPONENT core
    PROGRAMS "${USERVER_ROOT_DIR}/testsuite/env.in"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/userver/testsuite
)

_userver_directory_install(
    COMPONENT core
    DIRECTORY "${USERVER_ROOT_DIR}/testsuite/pytest_plugins/"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/userver/testsuite/pytest_plugins/
)

_userver_install_component(COMPONENT core DEPENDS chaotic)
