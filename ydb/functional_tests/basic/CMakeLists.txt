project(userver-ydb-tests-basic CXX)

add_executable(
    ${PROJECT_NAME}
    "ydb_service.cpp" "views/describe-table/post/view.cpp" "views/select-list/post/view.cpp"
    "views/select-rows/post/view.cpp" "views/upsert-row/post/view.cpp" "views/upsert-row-old/post/view.cpp"
)
target_link_libraries(${PROJECT_NAME} userver::ydb YDB-CPP-SDK::Scheme)
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# The pinned standalone SDK does not support endpoint cancellation.
userver_chaos_testsuite_add(TESTS_DIRECTORY tests ENV "USERVER_YDB_SKIP_ENDPOINT_DRAIN_TEST=1")
userver_chaos_testsuite_add(TESTS_DIRECTORY tests-metrics)
