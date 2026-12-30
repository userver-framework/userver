#include <userver/components/run.hpp>

#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <variant>

#include <fmt/format.h>
#include <boost/exception/diagnostic_information.hpp>
#include <boost/stacktrace/stacktrace.hpp>

#include <userver/crypto/openssl.hpp>
#include <userver/dynamic_config/snapshot.hpp>
#include <userver/dynamic_config/value.hpp>
#include <userver/engine/exception.hpp>
#include <userver/engine/task/task_with_result.hpp>
#include <userver/formats/json/impl/simdjson_parsing_scope.hpp>
#include <userver/formats/json/serialize.hpp>
#include <userver/fs/blocking/read.hpp>
#include <userver/logging/impl/mem_logger.hpp>
#include <userver/logging/log.hpp>
#include <userver/logging/stacktrace_cache.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/fast_scope_guard.hpp>
#include <userver/utils/impl/static_registration.hpp>
#include <userver/utils/impl/userver_experiments.hpp>
#include <userver/utils/overloaded.hpp>
#include <userver/utils/regex.hpp>
#include <userver/utils/strerror.hpp>
#include <userver/utils/string_literal.hpp>
#include <userver/utils/traceful_exception.hpp>
#include <userver/utils/trx_tracker.hpp>

#include <components/manager.hpp>
#include <components/manager_config.hpp>
#include <logging/config.hpp>
#include <logging/tp_logger_utils.hpp>
#include <server/handlers/auth/apikey/factories.hpp>
#include <utils/ignore_signal_scope.hpp>
#include <utils/jemalloc.hpp>
#include <utils/signal_catcher.hpp>

USERVER_NAMESPACE_BEGIN

namespace components {

namespace {

class LogScope final {
public:
    LogScope()
        : logger_prev_{logging::GetDefaultLogger()},
          level_scope_{logging::GetDefaultLoggerLevel()}
    {
        logging::impl::SetDefaultLoggerRef(logging::impl::MemLogger::GetMemLogger());
    }

    ~LogScope() {
        logging::impl::MemLogger::GetMemLogger().ForwardTo(nullptr);
        logger_prev_.ForwardTo(nullptr);
        logging::impl::SetDefaultLoggerRef(logger_prev_);
    }

    void SetLogger(logging::LoggerPtr logger) {
        UASSERT(logger);
        logging::impl::SetDefaultLoggerRef(*logger);
        // Destroys the old logger_new_
        logger_new_ = std::move(logger);
        logger_prev_.ForwardTo(&*logger_new_);
        logging::impl::MemLogger::GetMemLogger().ForwardTo(&*logger_new_);
    }

    logging::LoggerRef GetPrevLogger() { return logger_prev_; }

private:
    logging::LoggerPtr logger_new_;
    logging::LoggerRef logger_prev_;
    logging::DefaultLoggerLevelScope level_scope_;
};

void HandleJemallocSettings() {
    static constexpr std::size_t kDefaultMaxBgThreads = 1;

    if (utils::impl::kJemallocBgThread.IsEnabled()) {
        auto ec = utils::jemalloc::SetMaxBgThreads(kDefaultMaxBgThreads);
        if (ec) {
            LOG_WARNING()
                << "Failed to set max_background_threads to " << kDefaultMaxBgThreads << ", code: " << ec.value();
        }

        ec = utils::jemalloc::EnableBgThreads();
        if (ec) {
            LOG_WARNING() << "Failed to enable background_thread, code: " << ec.value();
        }
    }
}

void PreheatStacktraceCollector() {
    const auto now = [] { return std::chrono::steady_clock::now(); };

    const auto start = now();
    const auto dummy_stacktrace = logging::stacktrace_cache::to_string(boost::stacktrace::stacktrace{});
    const auto finish = now();

    const auto
        initialization_duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(finish - start).count();
    if (dummy_stacktrace.empty()) {
        LOG_WARNING()
            << "Failed to initialize stacktrace collector, an attempt took " << initialization_duration_ms << "ms";
    } else {
        LOG_INFO() << "Initialized stacktrace collector within " << initialization_duration_ms << "ms";
    }
}

bool IsTraced() {
    static constexpr utils::StringLiteral kTracerField = "TracerPid:\t";

    try {
        // /proc is only available on linux,
        // on macos this will always throw and return false.
        const std::string proc_status = fs::blocking::ReadFileContents("/proc/self/status");
        const auto tracer_pos = proc_status.find(kTracerField);
        return tracer_pos != std::string::npos && proc_status[tracer_pos + kTracerField.size()] != '0';
    } catch (const std::exception&) {
        return false;
    }
}

enum class RunMode : std::uint8_t { kNormal, kOnce };

using PathOrConfig = std::variant<std::string, components::InMemoryConfig>;

struct ConfigToManagerVisitor {
    const std::optional<std::string>& config_vars_path;
    const std::optional<std::string>& config_vars_override_path;

    ManagerConfig operator()(const std::string& path) const {
        return ManagerConfig::FromFile(path, config_vars_path, config_vars_override_path);
    }

    ManagerConfig operator()(const components::InMemoryConfig& config) const {
        return ManagerConfig::FromString(config.GetUnderlying(), config_vars_path, config_vars_override_path);
    }
};

logging::LoggerPtr MakeDefaultLogger(const ManagerConfig& manager_config) {
    const auto logger_configs = logging::impl::ExtractLoggerConfigs(manager_config);

    // NOLINTNEXTLINE(readability-qualified-auto)
    const auto default_logger_config = std::ranges::find_if(logger_configs, [](const auto& logger_config) {
        return logger_config.logger_name == "default";
    });
    if (default_logger_config == logger_configs.end()) {
        return {};
    }

    std::shared_ptr<std::mutex> write_mutex;
    if (default_logger_config->file_path != "@null") {
        const auto& default_path = default_logger_config->file_path;
        const bool has_shared_writer = std::ranges::any_of(logger_configs, [&](const auto& logger_config) {
            return logger_config.logger_name != "default" && logger_config.file_path == default_path;
        });
        if (has_shared_writer) {
            write_mutex = std::make_shared<std::mutex>();
        }
    }

    return logging::impl::MakeTpLogger(*default_logger_config, std::move(write_mutex));
}

ManagerConfig ParseManagerConfigAndSetupLogging(
    LogScope& log_scope,
    const PathOrConfig& config,
    const std::optional<std::string>& config_vars_path,
    const std::optional<std::string>& config_vars_override_path
) {
    std::string details = "configs from ";
    details += std::visit(
        utils::Overloaded{
            [](const std::string& path) { return fmt::format("file '{}'", path); },
            [](const InMemoryConfig&) { return std::string{"in-memory config"}; }
        },
        config
    );
    if (config_vars_path) {
        details += fmt::format(" using config_vars from cmdline in file '{}'", *config_vars_path);
    }
    if (config_vars_override_path) {
        details += fmt::format(" overriding config_vars with values from file '{}'", *config_vars_override_path);
    }

    try {
        auto manager_config = std::visit(ConfigToManagerVisitor{config_vars_path, config_vars_override_path}, config);

        if (auto default_logger = MakeDefaultLogger(manager_config)) {
            // This line enables basic logging. Any logging before would go to
            // MemLogger and be transferred to the logger in the cycle below.
            log_scope.SetLogger(default_logger);
            log_scope.GetPrevLogger().ForwardTo(&*default_logger);
        }

        LOG_INFO() << "Parsed " << details;
        return manager_config;
    } catch (const std::exception& ex) {
        throw std::runtime_error(fmt::format("Error while parsing {}. Details: {}", details, ex.what()));
    }
}

void CatchSignalsLoop(impl::Manager& manager, RunMode run_mode, utils::SignalCatcher& signal_catcher) noexcept {
    if (run_mode == RunMode::kOnce) {
        return;
    }

    LOG_INFO() << "Starting to catch signals";
    for (;;) {
        auto signum = signal_catcher.Catch();
        if (signum == SIGTERM || signum == SIGQUIT) {
            break;
        } else if (signum == SIGINT) {
            if (IsTraced()) {
                // SIGINT is masked and cannot be used
                std::raise(SIGTRAP);
            } else {
                break;
            }
        } else if (signum == SIGUSR1 || signum == SIGUSR2) {
            LOG_INFO() << "Signal caught: " << utils::strsignal(signum);
            manager.OnSignal(signum);
        } else {
            LOG_WARNING() << "Got unexpected signal: " << signum << " (" << utils::strsignal(signum) << ')';
            UASSERT_MSG(false, "unexpected signal");
        }
    }
}

void DoRun(
    const PathOrConfig& config,
    const std::optional<std::string>& config_vars_path,
    const std::optional<std::string>& config_vars_override_path,
    const ComponentList& component_list,
    RunMode run_mode
) {
    const auto start_time = std::chrono::steady_clock::now();

    utils::impl::FinishStaticRegistration();

    utils::SignalCatcher signal_catcher{SIGINT, SIGTERM, SIGQUIT, SIGUSR1, SIGUSR2};
    const utils::IgnoreSignalScope ignore_sigpipe_scope(SIGPIPE);

    ++server::handlers::auth::apikey::auth_checker_apikey_module_activation;
    crypto::Openssl::Init();

    LogScope log_scope;
    auto manager_config =
        ParseManagerConfigAndSetupLogging(log_scope, config, config_vars_path, config_vars_override_path);

    utils::impl::UserverExperimentsScope experiments_scope;
    std::optional<formats::json::impl::SimdjsonParsingScope> simdjson_parsing_scope;

    // Must outlive the manager, because the tasks read the flag.
    const utils::trx_tracker::impl::GlobalEnabler enabler{manager_config.enable_trx_tracker};
    std::optional<impl::Manager> manager;

    try {
        experiments_scope.EnableOnly(manager_config.enabled_experiments);
        using formats::json::impl::ParsingBackend;
        simdjson_parsing_scope.emplace(
            utils::impl::kUseSimdjsonParsing.IsEnabled() ? ParsingBackend::kSimdjson : ParsingBackend::kRapidJson
        );

        HandleJemallocSettings();
        if (manager_config.preheat_stacktrace_collector) {
            PreheatStacktraceCollector();
        }

        manager.emplace(std::make_unique<ManagerConfig>(std::move(manager_config)), start_time);

        // Start component system in background.
        // POSIX signals can be already handled while component system is loading.
        auto signal_on_stop = run_mode == RunMode::kNormal;
        auto start_components_task = manager->StartComponentSystem(component_list, signal_on_stop);

        // The main event loop.
        // Other threads handle coroutines.
        CatchSignalsLoop(*manager, run_mode, signal_catcher);

        if (run_mode == RunMode::kNormal) {
            start_components_task.RequestCancel();
        }

        try {
            start_components_task.BlockingWait();
            start_components_task.Get();
        } catch (const engine::WaitInterruptedException&) {
            return;
        }
    } catch (const std::exception& ex) {
        LOG_ERROR() << "Loading failed: " << ex;
        throw;
    }
}

}  // namespace

void Run(
    const std::string& config_path,
    const std::optional<std::string>& config_vars_path,
    const std::optional<std::string>& config_vars_override_path,
    const ComponentList& component_list
) {
    DoRun(config_path, config_vars_path, config_vars_override_path, component_list, RunMode::kNormal);
}

void RunOnce(
    const std::string& config_path,
    const std::optional<std::string>& config_vars_path,
    const std::optional<std::string>& config_vars_override_path,
    const ComponentList& component_list
) {
    DoRun(config_path, config_vars_path, config_vars_override_path, component_list, RunMode::kOnce);
}

void Run(const InMemoryConfig& config, const ComponentList& component_list) {
    DoRun(config, {}, {}, component_list, RunMode::kNormal);
}

void RunOnce(const InMemoryConfig& config, const ComponentList& component_list) {
    DoRun(config, {}, {}, component_list, RunMode::kOnce);
}

void RequestStop() { kill(getpid(), SIGTERM); }

namespace impl {

std::string GetStaticConfigSchema(const ComponentList& component_list) {
    auto manager_schema = components::GetManagerConfigSchema();
    UASSERT(manager_schema.properties);
    (*manager_schema.properties)
        .insert_or_assign("components", yaml_config::SchemaPtr(component_list.GetStaticConfigSchema()));

    auto schema = yaml_config::Schema::EmptyObject();
    schema.UpdateDescription("Root object");
    schema.properties.emplace();
    schema.properties->emplace("components_manager", yaml_config::SchemaPtr(std::move(manager_schema)));

    return ToString(formats::yaml::ValueBuilder{schema}.ExtractValue()) + "\n";
}

std::string GetDynamicConfigDefaults() {
    return formats::json::ToPrettyString(dynamic_config::impl::MakeDefaultDocsMap().AsJson());
}

}  // namespace impl

}  // namespace components

USERVER_NAMESPACE_END
