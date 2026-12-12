#include <userver/fs/fs_cache_client.hpp>

#include <exception>
#include <filesystem>

#include <userver/engine/task/task_processor_fwd.hpp>
#include <userver/fs/read.hpp>
#include <userver/logging/log.hpp>
#include <userver/rcu/rcu_map.hpp>
#include <userver/utils/async.hpp>
#include <userver/utils/periodic_task.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

std::string GetNormalizeDirectory(std::string_view dir) {
    auto slice = dir.size();
    // NOLINTNEXTLINE(modernize-loop-convert)
    for (auto it = dir.rbegin(); it != dir.rend(); ++it) {
        if (*it == '/') {
            --slice;
        } else {
            break;
        }
    }
    return std::string{dir.data(), slice};
}

}  // namespace

namespace fs {

#ifdef __linux__
namespace {

// The cached directory itself may be hidden, so only the components below it are
// inspected: a hidden directory hides everything inside it
bool IsHiddenBelow(std::string_view path, std::string_view dir) {
    if (path.size() <= dir.size()) {
        return false;
    }
    auto rest = path.substr(dir.size());
    while (!rest.empty()) {
        if (rest.front() == '.') {
            return true;
        }
        const auto slash = rest.find('/');
        if (slash == std::string_view::npos) {
            return false;
        }
        rest.remove_prefix(slash + 1);
    }
    return false;
}

}  // namespace
#endif  // __linux__

FsCacheClient::FsCacheClient(const Settings& settings)
    : dir_(GetNormalizeDirectory(settings.dir)),
      update_period_(settings.update_period),
      max_size_to_cache_(settings.max_size_to_cache),
      tp_(settings.task_processor)
{
    UpdateCache();

    if (update_period_ == std::chrono::milliseconds(0)) {
        return;
    }

#ifdef __linux__
    inotify_task_ = utils::CriticalAsync("inotify_task", [this] { InotifyWork(); });
#else
    cache_updater_.Start("fs_cache_updater", utils::PeriodicTask::Settings{update_period_}, [this] { UpdateCache(); });
#endif
}

void FsCacheClient::UpdateCache() {
    auto map = fs::ReadRecursiveFilesInfoWithData(tp_, dir_, {fs::SettingsReadFile::kSkipHidden}, max_size_to_cache_);
    rcu::RcuMap<std::string, const fs::FileInfoWithData, impl::FsCacheRcuMapTraits>::RawMap raw_map;
    raw_map.reserve(map.size());
    for (auto& [key, value] : map) {
        raw_map.emplace(std::move(key), std::move(value));
    }
    data_.Assign(std::move(raw_map));
}

#ifdef __linux__
void FsCacheClient::InotifyWork() {
    namespace sys_linux = engine::io::sys_linux;
    sys_linux::Inotify inotify;

    HandleCreateDirectory(inotify, dir_);

    while (!engine::current_task::ShouldCancel()) {
        auto event = inotify.Poll({});
        LOG_INFO() << event;
        if (!event) {
            return;
        }

        if (event->mask & sys_linux::EventType::kMovedFrom || event->mask & sys_linux::EventType::kDelete) {
            if (!(event->mask & sys_linux::EventType::kIsDir)) {
                HandleDelete(event->path);
            } else {
                HandleDeleteDirectory(inotify, event->path);
            }
        } else if (event->mask & sys_linux::EventType::kMovedTo || event->mask & sys_linux::EventType::kCreate ||
                   event->mask & sys_linux::EventType::kModify)
        {
            if (!(event->mask & sys_linux::EventType::kIsDir)) {
                HandleCreate(event->path);
            } else {
                HandleCreateDirectory(inotify, event->path);
            }
        }
    }
}

void FsCacheClient::HandleDelete(const std::string& path) { data_.Erase(GetLexicallyRelative(path, dir_)); }

void FsCacheClient::HandleDeleteDirectory(engine::io::sys_linux::Inotify& inotify, const std::string& path) {
    LOG_INFO() << "HandleDeleteDirectory()";
    inotify.RmWatch(path);
}

void FsCacheClient::HandleCreate(const std::string& path) {
    if (IsHiddenBelow(path, dir_)) {
        return;
    }

    try {
        FileInfoWithData info{};
        info.extension = std::filesystem::path(path).extension().string();
        const auto file_size = std::filesystem::file_size(path);
        if (file_size > max_size_to_cache_) {
            info.data_or_path = std::filesystem::absolute(std::filesystem::path{path});
        } else {
            info.data_or_path = ReadFileContents(tp_, path);
        }
        data_.InsertOrAssign(
            GetLexicallyRelative(path, dir_),
            std::make_shared<const FileInfoWithData>(std::move(info))
        );
    } catch (const std::exception& ex) {
        LOG_LIMITED_WARNING() << "Failed to cache file " << path << ": " << ex;
    }
}

void FsCacheClient::HandleCreateDirectory(engine::io::sys_linux::Inotify& inotify, const std::string& path) {
    engine::AsyncNoTracing(tp_, [&] { HandleCreateDirectoryBlocking(inotify, path); }).Get();
}

void FsCacheClient::HandleCreateDirectoryBlocking(engine::io::sys_linux::Inotify& inotify, const std::string& path) {
    LOG_INFO() << "HandleCreateDirectory(" << path << ")";
    namespace sys_linux = engine::io::sys_linux;
    inotify.AddWatch(
        path,
        {
            sys_linux::EventType::kModify,
            sys_linux::EventType::kMovedFrom,
            sys_linux::EventType::kMovedTo,
            sys_linux::EventType::kDelete,
            sys_linux::EventType::kCreate,
        }
    );

    for (auto it = std::filesystem::directory_iterator(path); it != std::filesystem::directory_iterator(); ++it) {
        if (is_directory(it->status())) {
            HandleCreateDirectoryBlocking(inotify, path + '/' + it->path().filename().string());
        } else {
            HandleCreate(path + '/' + it->path().filename().string());
        }
    }
}
#endif

FileInfoWithDataConstPtr FsCacheClient::TryGetFile(std::string_view path) const {
    LOG_DEBUG() << "Find file " << path;
    return data_.Get(path);
}

}  // namespace fs

USERVER_NAMESPACE_END
