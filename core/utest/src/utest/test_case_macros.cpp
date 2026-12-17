#include <userver/utest/test_case_macros.hpp>

#include <string>

#include <fmt/format.h>
#include <gmock/gmock.h>
#include <boost/stacktrace.hpp>

#include <userver/compiler/demangle.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/logging/stacktrace_cache.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/traceful_exception.hpp>

USERVER_NAMESPACE_BEGIN

namespace utest {

void RunTest(TestRunOptions options, utils::function_ref<void()> test) {
    // Let gtest's waitpid() handle SIGCHLD instead of ev_default_loop.
    const engine::TaskProcessorPoolsConfig config{.ev_default_loop_disabled = options.death_tests_enabled};
    engine::RunStandalone(options.worker_count, config, test);
}

}  // namespace utest

namespace utest::impl {

namespace {

std::string TraceToStringIfAny(const std::exception& ex) {
    const auto* traceful = dynamic_cast<const utils::TracefulExceptionBase*>(&ex);
    if (!traceful) {
        return {};
    }
    return logging::stacktrace_cache::to_string(traceful->Trace());
}

void LogFatalException(const std::exception& ex, const char* name) {
    const auto trace = TraceToStringIfAny(ex);
    const auto* newline = trace.empty() ? "" : "\n";

    const auto message = fmt::format(
        "C++ exception with description \"{}\" ({}) thrown in {}.{}{}",
        ex.what(),
        compiler::GetTypeName(typeid(ex)),
        name,
        newline,
        trace
    );
    GTEST_FAIL_AT("unknown file", -1) << message;
}

void LogUnknownFatalException(const char* name) {
    const auto message = fmt::format("Unknown C++ exception thrown in {}.", name);
    GTEST_FAIL_AT("unknown file", -1) << message;
}

template <typename Func>
auto CallLoggingExceptions(const char* name, const Func& func) noexcept {
    try {
        return func();
    } catch (const std::exception& ex) {
        LogFatalException(ex, name);
        return decltype(func())();
    } catch (...) {
        LogUnknownFatalException(name);
        return decltype(func())();
    }
}

bool IsCurrentTestCancelled() {
    const auto& current_test_status = *::testing::UnitTest::GetInstance()->current_test_info()->result();
    return current_test_status.Skipped() || current_test_status.HasFatalFailure();
}

void RunTestWithFixture(const std::function<std::unique_ptr<EnrichedTestBase>()>& factory) {
    const auto test = CallLoggingExceptions("the test fixture's constructor", factory);
    if (!test) {
        return;  // test fixture's constructor has thrown
    }
    if (IsCurrentTestCancelled()) {
        return;
    }

    const utils::FastScopeGuard tear_down_guard{[&test]() noexcept {
        // gtest invokes TearDown even if SetUp fails
        CallLoggingExceptions("TearDown()", [&test] { test->TearDown(); });
    }};

    CallLoggingExceptions("SetUp()", [&test] { test->SetUp(); });
    if (IsCurrentTestCancelled()) {
        return;
    }

    CallLoggingExceptions("the test body", [&test] { test->TestBody(); });
}

}  // namespace

void DoRunTest(TestRunner runner, TestRunOptions options, std::function<std::unique_ptr<EnrichedTestBase>()> factory) {
    UASSERT(runner);
    UASSERT(factory);
    if (options.death_tests_enabled) {
        EXPECT_THAT(
            testing::UnitTest::GetInstance()->current_test_info()->test_suite_name(),
            testing::EndsWith("DeathTest")
        ) << "Tests that use UEXPECT_DEATH should have 'DeathTest' suffix "
             "in their 'test suite name'";
        testing::FLAGS_gtest_death_test_style = "threadsafe";
    }
    runner(options, [&factory] { RunTestWithFixture(factory); });
}

void RunSetUpTestSuite(void (*set_up_test_suite)()) {
    if (set_up_test_suite == &::testing::Test::SetUpTestSuite) {
        set_up_test_suite();
    } else {
        engine::RunStandalone(set_up_test_suite);
    }
}

void RunTearDownTestSuite(void (*tear_down_test_suite)()) {
    if (tear_down_test_suite == &::testing::Test::TearDownTestSuite) {
        tear_down_test_suite();
    } else {
        engine::RunStandalone(tear_down_test_suite);
    }
}

}  // namespace utest::impl

USERVER_NAMESPACE_END
