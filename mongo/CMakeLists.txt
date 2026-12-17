project(userver-mongo CXX)

set(USERVER_MONGO_LIBMONGOC_NAME mongo::mongoc_static)
set(USERVER_MONGO_LIBBSON_NAME mongo::bson_static)

if(USERVER_CONAN)
    find_package(mongoc-1.0 REQUIRED)
else()
    include(SetupMongoDeps)
endif()

userver_module(
    mongo
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}"
    LINK_LIBRARIES "${USERVER_MONGO_LIBBSON_NAME}"
    LINK_LIBRARIES_PRIVATE "${USERVER_MONGO_LIBMONGOC_NAME}"
    UTEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/*_test.cpp"
    UTEST_LINK_LIBRARIES userver::chaotic
    DBTEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/*_mongotest.cpp"
    DBTEST_DATABASES mongo
    # Commit retry tests require a replica majority while one secondary is paused.
    DBTEST_ENV TESTSUITE_MONGO_RS_INSTANCE_COUNT=5 TESTSUITE_MONGO_SERVER_START_TIMEOUT=30
    UBENCH_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/formats/bson/json_conversion_benchmark.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/formats/bson/member_access_benchmark.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/formats/bson/member_parse_benchmark.cpp"
    COMPONENT_DEPENDS core
    GENERATE_DYNAMIC_CONFIGS
    EMBED_FILES src/cache/base_mongo_cache.yaml src/storages/mongo/component.yaml
                src/storages/mongo/component_multi.yaml src/storages/mongo/dist_lock_component_base.yaml
)

_userver_directory_install(
    COMPONENT mongo
    FILES "${USERVER_ROOT_DIR}/cmake/SetupMongoDeps.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/userver
)

_userver_directory_install(
    COMPONENT mongo
    FILES "${USERVER_ROOT_DIR}/cmake/modules/Findmongoc.cmake" "${USERVER_ROOT_DIR}/cmake/modules/Findbson.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/userver/modules
)

if(USERVER_BUILD_TESTS)
    target_include_directories(
        ${PROJECT_NAME}-unittest PRIVATE # TODO: hack, expose formats/common/merge_test.hpp as public API
                                         $<TARGET_PROPERTY:userver-universal,INCLUDE_DIRECTORIES>
    )
    target_compile_definitions(${PROJECT_NAME}-unittest PRIVATE -DUSERVER_FEATURE_NO_PATCHED_BSON=1)

    add_subdirectory(functional_tests)
endif()
