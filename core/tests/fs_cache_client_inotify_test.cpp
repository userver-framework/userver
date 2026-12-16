#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string_view>

#include <fmt/format.h>

#include <userver/engine/deadline.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/fs/blocking/temp_directory.hpp>
#include <userver/fs/blocking/write.hpp>
#include <userver/fs/fs_cache_client.hpp>
#include <userver/testsuite/testpoint_control.hpp>
#include <userver/utest/utest.hpp>
#include <userver/utils/function_ref.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

class CallbackTestpointClient final : public testsuite::TestpointClientBase {
public:
    explicit CallbackTestpointClient(utils::function_ref<void()> on_testpoint)
        : on_testpoint_(on_testpoint)
    {}

    ~CallbackTestpointClient() override { Unregister(); }

    void Execute(std::string_view, const formats::json::Value&, Callback) const override { on_testpoint_(); }

private:
    utils::function_ref<void()> on_testpoint_;
};

bool WaitForCachedFile(const fs::FsCacheClient& cache, std::string_view path) {
    constexpr auto kPollInterval = std::chrono::milliseconds{10};
    const auto deadline = engine::Deadline::FromDuration(utest::kMaxTestWaitTime);
    while (!deadline.IsReached()) {
        if (cache.TryGetFile(path)) {
            return true;
        }
        engine::SleepFor(kPollInterval);
    }
    return false;
}

}  // namespace

UTEST(FsCacheClient, KeepsWatchingWhenHiddenDirectoryIsUnreadable) {
    const auto temp_dir = fs::blocking::TempDirectory::Create();
    const auto cache_root = fmt::format("{}/.cache", temp_dir.GetPath());
    fs::blocking::CreateDirectories(cache_root);
    const auto hidden_dir = fmt::format("{}/.unreadable", cache_root);
    using std::filesystem::perms;
    fs::blocking::CreateDirectories(hidden_dir, perms::owner_write | perms::owner_exec);

    const fs::FsCacheClient cache{{
        .dir = cache_root,
        .update_period = std::chrono::milliseconds{100},
        .task_processor = engine::current_task::GetTaskProcessor(),
    }};

    constexpr std::string_view kReadyFile = "/ready.txt";
    fs::blocking::RewriteFileContents(fmt::format("{}{}", cache_root, kReadyFile), "ready");
    const bool watcher_ready = WaitForCachedFile(cache, kReadyFile);
    ASSERT_TRUE(fs::blocking::RemoveSingleFile(hidden_dir));
    ASSERT_TRUE(watcher_ready) << "The watcher did not start with an unreadable hidden directory";

    constexpr std::string_view kNewFile = "/after-delete.txt";
    fs::blocking::RewriteFileContents(fmt::format("{}{}", cache_root, kNewFile), "new");
    EXPECT_TRUE(WaitForCachedFile(cache, kNewFile)) << "The watcher stopped after the hidden directory was removed";
}

UTEST(FsCacheClient, KeepsWatchingAfterDirectoryRenameDuringScan) {
    const auto temp_dir = fs::blocking::TempDirectory::Create();
    const auto cache_root = fmt::format("{}/cache", temp_dir.GetPath());
    const auto renamed_root = fmt::format("{}/renamed", temp_dir.GetPath());
    fs::blocking::CreateDirectories(fmt::format("{}/first", cache_root));
    fs::blocking::CreateDirectories(fmt::format("{}/second", cache_root));

    engine::SingleConsumerEvent root_restored;
    std::size_t visited_entries = 0;
    const auto rename_during_scan = [&] {
        switch (++visited_entries) {
            case 1:
                // The first entry is a directory whose original path will disappear.
                fs::blocking::Rename(cache_root, renamed_root);
                break;
            case 2:
                // Reaching the other entry shows that the watcher survived the missing path.
                fs::blocking::Rename(renamed_root, cache_root);
                root_restored.Send();
                break;
        }
    };
    testsuite::TestpointControl testpoint_control;
    CallbackTestpointClient client{rename_during_scan};
    testpoint_control.SetClient(client);
    testpoint_control.SetEnabledNames({"fs-cache-before-classifying-entry"});

    const fs::FsCacheClient cache{{
        .dir = cache_root,
        .update_period = std::chrono::milliseconds{100},
        .task_processor = engine::current_task::GetTaskProcessor(),
    }};
    ASSERT_TRUE(root_restored.WaitForEventFor(utest::kMaxTestWaitTime)) << "The scan stopped during the rename";

    constexpr std::string_view kNewFile = "/after-rename.txt";
    fs::blocking::RewriteFileContents(fmt::format("{}{}", cache_root, kNewFile), "new");
    EXPECT_TRUE(WaitForCachedFile(cache, kNewFile));
}

USERVER_NAMESPACE_END
