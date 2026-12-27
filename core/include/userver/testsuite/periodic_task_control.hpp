#pragma once

/// @file userver/testsuite/periodic_task_control.hpp
/// @brief @copybrief testsuite::PeriodicTaskControl

#include <string>
#include <string_view>
#include <unordered_set>

#include <userver/concurrent/variable.hpp>
#include <userver/utils/impl/transparent_hash.hpp>

USERVER_NAMESPACE_BEGIN

namespace utils {
class PeriodicTask;
}  // namespace utils

namespace testsuite {

/// @brief Periodic task control interface for testsuite
/// @details All methods are coro-safe.
class PeriodicTaskControl final {
public:
    /// Runs the task with the given name once and returns whether it succeeded.
    bool RunPeriodicTask(std::string_view name);

    /// @brief Suspends the named periodic tasks and resumes all other registered tasks.
    void SetSuspendedPeriodicTasks(const std::unordered_set<std::string>& names);

private:
    friend class PeriodicTaskRegistrationHolder;

    void RegisterPeriodicTask(std::string_view name, utils::PeriodicTask& task);

    void UnregisterPeriodicTask(std::string_view name, utils::PeriodicTask& task);

    utils::PeriodicTask& FindPeriodicTask(std::string_view name);

    concurrent::Variable<utils::impl::TransparentMap<std::string, utils::PeriodicTask&>> periodic_tasks_;
};

/// RAII helper for testsuite registration
class PeriodicTaskRegistrationHolder {
public:
    PeriodicTaskRegistrationHolder(
        PeriodicTaskControl& periodic_task_control,
        std::string name,
        utils::PeriodicTask& task
    );
    ~PeriodicTaskRegistrationHolder();

    PeriodicTaskRegistrationHolder(const PeriodicTaskRegistrationHolder&) = delete;
    PeriodicTaskRegistrationHolder(PeriodicTaskRegistrationHolder&&) = delete;
    PeriodicTaskRegistrationHolder& operator=(const PeriodicTaskRegistrationHolder&) = delete;
    PeriodicTaskRegistrationHolder& operator=(PeriodicTaskRegistrationHolder&&) = delete;

private:
    PeriodicTaskControl& periodic_task_control_;
    std::string name_;
    utils::PeriodicTask& task_;
};

}  // namespace testsuite

USERVER_NAMESPACE_END
