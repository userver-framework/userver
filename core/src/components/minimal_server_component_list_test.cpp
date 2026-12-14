#include <userver/components/minimal_server_component_list.hpp>

#include <cstdlib>
#include <optional>
#include <string>

#include <fmt/format.h>
#include <gmock/gmock.h>

#include <userver/compiler/demangle.hpp>
#include <userver/components/component.hpp>
#include <userver/components/component_base.hpp>
#include <userver/components/manager_controller_component.hpp>
#include <userver/components/run.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/formats/json/exception.hpp>
#include <userver/formats/yaml/serialize.hpp>
#include <userver/formats/yaml/value_builder.hpp>
#include <userver/fs/blocking/read.hpp>
#include <userver/fs/blocking/temp_directory.hpp>  // for fs::blocking::TempDirectory
#include <userver/fs/blocking/write.hpp>           // for fs::blocking::RewriteFileContents
#include <userver/logging/component.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/scope_guard.hpp>

#include <components/component_list_test.hpp>
#include <userver/utest/port_reservation.hpp>
#include <userver/utest/utest.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

constexpr char kListenerFdEnv[] = "USERVER_TEST_LISTENER_FD";

auto MakeListenerFdEnvGuard() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    const auto* old_value = std::getenv(kListenerFdEnv);
    return utils::ScopeGuard{[saved_value = old_value ? std::optional<std::string>{old_value} : std::nullopt] {
        if (saved_value) {
            // NOLINTNEXTLINE(concurrency-mt-unsafe)
            ::setenv(kListenerFdEnv, saved_value->c_str(), 1);
        } else {
            // NOLINTNEXTLINE(concurrency-mt-unsafe)
            ::unsetenv(kListenerFdEnv);
        }
    }};
}

constexpr std::string_view kStaticConfig = R"(
components_manager:
  coro_pool:
    initial_size: 50
    max_size: 500
  default_task_processor: main-task-processor
  event_thread_pool:
    threads: 4
# /// [Sample task-switch tracing]
# yaml
  task_processors:
    fs-task-processor:
      worker_threads: 2
    main-task-processor:
      worker_threads: 4
      task-trace:
        every: 0
        max-context-switch-count: 1000
        logger: tracer
  components:
    logging:
      fs-task-processor: fs-task-processor
      loggers:
        tracer:
          file_path: $tracer_log_path
          file_path#fallback: '@null'
          level: $tracer_level  # set to debug to get stacktraces
          level#fallback: info
# /// [Sample task-switch tracing]
        default:
          file_path: $default-logger-path
          file_path#fallback: '@null'
          level: warning
    dynamic-config:
      defaults: $dynamic-config-default-overrides
      defaults#fallback: {}
    server:
      listener:
          listen-socket-fd: $server-listen-fd
          task_processor: main-task-processor
config_vars: )";

class ServerMinimalComponentList : public ComponentList {
protected:
    const std::string& GetTempRoot() const { return temp_root_.GetPath(); }

    std::string GetConfigVarsPath() const { return temp_root_.GetPath() + "/config_vars.yaml"; }

    const std::string& GetStaticConfig() const { return static_config_; }

    int GetServerFd() const { return server_socket_.GetNativeFd(); }

    std::string GetStaticConfigWithListenerFdEnv(int fallback_fd) const {
        formats::yaml::ValueBuilder config{formats::yaml::FromString(GetStaticConfig())};
        config.Remove("config_vars");
        auto listener = config["components_manager"]["components"]["server"]["listener"];
        listener.Remove("listen-socket-fd");
        listener["listen-socket-fd#env"] = kListenerFdEnv;
        listener["listen-socket-fd#fallback"] = fallback_fd;
        return formats::yaml::ToString(config.ExtractValue());
    }

private:
    fs::blocking::TempDirectory temp_root_ = fs::blocking::TempDirectory::Create();
    const utest::PortReservation server_socket_{{.ip_version = utest::PortReservation::IpVersion::kV6}};
    std::string static_config_ = std::string{kStaticConfig} + GetConfigVarsPath();
};

class TaskTraceProducer final : public components::ComponentBase {
public:
    static constexpr std::string_view kName = "task-trace-producer";

    TaskTraceProducer(const components::ComponentConfig& config, const components::ComponentContext& context)
        : components::ComponentBase(config, context) {
        // Task tracing is set up by ManagerControllerComponent.
        // It may not work in constructors of components that don't depend on it.
        [[maybe_unused]] const auto&
            manager_controller_component = context.FindComponent<components::ManagerControllerComponent>();

        // Task tracing is guaranteed to work for this task.
        utils::Async(std::string{kName}, [] { engine::Yield(); }).Get();
    }
};

}  // namespace

template <>
inline constexpr auto components::kConfigFileMode<TaskTraceProducer> = ConfigFileMode::kNotRequired;

TEST_F(ServerMinimalComponentList, Basic) {
    constexpr std::string_view kConfigVarsTemplate = R"(
    server-listen-fd: {0}
  )";
    const auto config_vars = fmt::format(kConfigVarsTemplate, GetServerFd());

    fs::blocking::RewriteFileContents(GetConfigVarsPath(), config_vars);

    components::RunOnce(components::InMemoryConfig{GetStaticConfig()}, components::MinimalServerComponentList());
}

TEST_F(ServerMinimalComponentList, ListenerFdFromEnv) {
    constexpr int kInvalidFd = -1;
    const auto env_guard = MakeListenerFdEnvGuard();
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    ASSERT_EQ(::setenv(kListenerFdEnv, std::to_string(GetServerFd()).c_str(), 1), 0);

    components::RunOnce(
        components::InMemoryConfig{GetStaticConfigWithListenerFdEnv(kInvalidFd)},
        components::MinimalServerComponentList()
    );
}

TEST_F(ServerMinimalComponentList, ListenerFdFromEnvFallback) {
    const auto env_guard = MakeListenerFdEnvGuard();
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    ASSERT_EQ(::unsetenv(kListenerFdEnv), 0);

    components::RunOnce(
        components::InMemoryConfig{GetStaticConfigWithListenerFdEnv(GetServerFd())},
        components::MinimalServerComponentList()
    );
}

TEST_F(ServerMinimalComponentList, TraceSwitching) {
    constexpr std::string_view kConfigVarsTemplate = R"(
    tracer_log_path: {0}
    server-listen-fd: {1}
  )";
    const std::string logs_path = GetTempRoot() + "/tracing_log.txt";
    const auto config_vars = fmt::format(kConfigVarsTemplate, logs_path, GetServerFd());

    fs::blocking::RewriteFileContents(GetConfigVarsPath(), config_vars);

    components::RunOnce(
        components::InMemoryConfig{GetStaticConfig()},
        components::MinimalServerComponentList().Append<TaskTraceProducer>()
    );

    logging::LogFlush();

    const auto logs = fs::blocking::ReadFileContents(logs_path);
    // Assert not to print all logs multiple times on failure.
    ASSERT_THAT(logs, testing::HasSubstr(" changed state to kRunning"));
    ASSERT_THAT(logs, testing::HasSubstr(" changed state to kCompleted"));
    ASSERT_THAT(logs, testing::Not(testing::HasSubstr("stacktrace= 0# ")));
}

// TODO(TAXICOMMON-10534)
TEST_F(ServerMinimalComponentList, DISABLED_TraceStacktraces) {
    constexpr std::string_view kConfigVarsTemplate = R"(
    tracer_log_path: {0}
    tracer_level: debug
    server-listen-fd: {1}
  )";
    const std::string logs_path = GetTempRoot() + "/tracing_st_log.txt";

    fs::blocking::RewriteFileContents(GetConfigVarsPath(), fmt::format(kConfigVarsTemplate, logs_path, GetServerFd()));

    components::RunOnce(
        components::InMemoryConfig{GetStaticConfig()},
        components::MinimalServerComponentList().Append<TaskTraceProducer>()
    );

    logging::LogFlush();

    const auto logs = fs::blocking::ReadFileContents(logs_path);
    ASSERT_THAT(logs, testing::HasSubstr(" changed state to kQueued"));
    ASSERT_THAT(logs, testing::HasSubstr(" changed state to kRunning"));
    ASSERT_THAT(logs, testing::HasSubstr(" changed state to kCompleted"));
    ASSERT_THAT(logs, testing::HasSubstr("stacktrace= 0# "));
}

TEST_F(ServerMinimalComponentList, InvalidDynamicConfigParam) {
    constexpr std::string_view kConfigVarsTemplate = R"(
    dynamic-config-default-overrides:
      USERVER_LOG_DYNAMIC_DEBUG:
        force-disabled: []
        force-enabled: 42  # <== error
    server-listen-fd: {0}
    default-logger-path: {1}
  )";
    const auto logs_path = GetTempRoot() + "/log.txt";

    fs::blocking::RewriteFileContents(GetConfigVarsPath(), fmt::format(kConfigVarsTemplate, GetServerFd(), logs_path));

    // This is a golden test that shows how exactly dynamic config parsing failure
    // may look. Feel free to change this test if those messages ever change.
    const auto expected_exception_message = fmt::format(
        "Cannot start component dynamic-config: {} while parsing dynamic config "
        "USERVER_LOG_DYNAMIC_DEBUG. Error at path "
        "'USERVER_LOG_DYNAMIC_DEBUG.force-enabled': Wrong type. Expected: kArrayValue, actual: kIntValue",
        // NOTE: GetTypeName(typeid(T)) for old compilers.
        compiler::GetTypeName(typeid(formats::json::TypeMismatchException))
    );

    UEXPECT_THROW_MSG(
        components::RunOnce(components::InMemoryConfig{GetStaticConfig()}, components::MinimalServerComponentList()),
        std::exception,
        expected_exception_message
    );

    EXPECT_THAT(
        fs::blocking::ReadFileContents(logs_path),
        testing::HasSubstr("text=Loading failed: " + expected_exception_message)
    );
}

USERVER_NAMESPACE_END
