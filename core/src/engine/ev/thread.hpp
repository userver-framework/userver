#pragma once

#include <string>
#include <thread>

#include <ev.h>

#include <userver/engine/deadline.hpp>

#include <engine/ev/async_payload_base.hpp>
#include <engine/ev/event_loop.hpp>
#include <userver/concurrent/impl/intrusive_mpsc_queue.hpp>
#include <utils/statistics/thread_statistics.hpp>

USERVER_NAMESPACE_BEGIN

namespace engine::ev {

// Avoid ev_async_send on timers that have bigger timeouts
inline constexpr std::chrono::microseconds kMinDurationToDefer{19500};

/// Returns true if the calling thread runs a userver event loop.
bool IsEvThread() noexcept;

class Thread final {
public:
    struct UseDefaultEvLoop {};
    static constexpr UseDefaultEvLoop kUseDefaultEvLoop{};

    explicit Thread(const std::string& thread_name);
    Thread(const std::string& thread_name, UseDefaultEvLoop);

    ~Thread();

    struct ev_loop* GetEvLoop() const { return event_loop_.GetEvLoop(); }

    // Callbacks passed to RunInEvLoopAsync() are serialized.
    // All callbacks are guaranteed to execute.
    void RunInEvLoopAsync(AsyncPayloadBase& payload) noexcept;

    // Callbacks passed to RunInEvLoopDeferred() are serialized.
    // Same as RunInEvLoopAsync but doesn't force the wakeup of ev-loop, adding
    // delay up to ~1ms.
    void RunInEvLoopDeferred(AsyncPayloadBase& payload, Deadline deadline) noexcept;

    /// Returns true if the caller runs the event loop owned by this thread.
    bool IsCurrentThread() const;

    std::uint8_t GetCurrentLoadPercent() const;
    const std::string& GetName() const;

private:
    Thread(const std::string& thread_name, EventLoop::EvLoopType ev_loop_type);

    void RegisterInEvLoop(AsyncPayloadBase& payload);

    void Start();

    void StopEventLoop();
    void RunEvLoop();

    static void UpdateLoopWatcher(struct ev_loop*, ev_async* w, int) noexcept;
    static void UpdateTimersWatcher(struct ev_loop*, ev_timer* w, int) noexcept;
    void UpdateLoopWatcherImpl();
    static void BreakLoopWatcher(struct ev_loop*, ev_async* w, int) noexcept;
    void BreakLoopWatcherImpl();

    concurrent::impl::IntrusiveMpscQueue<AsyncPayloadBase> func_queue_{};

    EventLoop event_loop_;

    std::thread thread_{};

    ev_timer defer_timer_{};
    ev_async watch_update_{};
    ev_async watch_break_{};

    const std::string name_;
    utils::statistics::ThreadCpuStatsStorage cpu_stats_storage_;
    bool is_running_{false};
};

}  // namespace engine::ev

USERVER_NAMESPACE_END
