#include <engine/task/task_processor_config.hpp>

#include <cstdint>
#include <stdexcept>

#include <fmt/format.h>

#include <userver/formats/json/value.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/assert.hpp>
#include <userver/utils/trivial_map.hpp>
#include <userver/yaml_config/yaml_config.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine {

namespace {

std::string GenerateWorkerThreadName(std::string_view tp_name) {
    static constexpr std::string_view kExpectedSuffix = "-task-processor";
    if (tp_name.ends_with(kExpectedSuffix)) {
        std::string_view short_name{tp_name};
        short_name.remove_suffix(kExpectedSuffix.size());
        if (!short_name.empty() && short_name.size() <= 5) {
            return fmt::format("{}-worker", short_name);
        }
    }
    throw std::runtime_error(fmt::format(
        "thread_name is only automatically derived for task processors with "
        "names in the form: \"\\w{{1,5}}-task-processor\". Please specify "
        "thread_name in the config explicitly for '{}' task processor",
        tp_name
    ));
}

}  // namespace

OsScheduling Parse(const yaml_config::YamlConfig& value, formats::parse::To<OsScheduling>) {
    static constexpr utils::TrivialBiMap kMap([](auto selector) {
        return selector()
            .Case(OsScheduling::kNormal, "normal")
            .Case(OsScheduling::kLowPriority, "low-priority")
            .Case(OsScheduling::kIdle, "idle");
    });

    return utils::ParseFromValueString(value, kMap);
}

TaskProcessorConfig Parse(const yaml_config::YamlConfig& value, formats::parse::To<TaskProcessorConfig>) {
    TaskProcessorConfig config;
    config.should_guess_cpu_limit = value["guess-cpu-limit"].As<bool>(config.should_guess_cpu_limit);
    config.worker_threads = value["worker_threads"].As<std::size_t>();
    config.thread_name = value["thread_name"].As<std::string>({});
    config.os_scheduling = value["os-scheduling"].As<OsScheduling>(config.os_scheduling);
    config.handoff_lifo_max_streak =
        value["completion-handoff-max-streak"].As<std::uint32_t>(config.handoff_lifo_max_streak);
    config.enable_handoff_scope = value["enable-handoff-scope"].As<bool>(config.enable_handoff_scope);
    config.spinning_iterations = value["spinning-iterations"].As<int>(config.spinning_iterations);
    config.task_processor_queue = value["task-processor-queue"].As<TaskQueueType>(config.task_processor_queue);

    const auto task_trace = value["task-trace"];
    if (!task_trace.IsMissing()) {
        config.task_trace_every = task_trace["every"].As<std::size_t>(config.task_trace_every);
        config.task_trace_max_csw = task_trace["max-context-switch-count"].As<std::size_t>(1000);
        config.task_trace_logger_name = task_trace["logger"].As<std::string>();
    }

    config.trace_coroutines = value["trace-coroutines"].As<bool>(config.trace_coroutines);

    return config;
}

void TaskProcessorConfig::SetName(const std::string& new_name) {
    name = new_name;
    if (thread_name.empty()) {
        thread_name = GenerateWorkerThreadName(name);
    }
}

}  // namespace engine

USERVER_NAMESPACE_END
