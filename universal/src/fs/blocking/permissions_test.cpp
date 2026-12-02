#include <filesystem>

#include <gtest/gtest.h>

#include <userver/fs/blocking/read.hpp>
#include <userver/fs/blocking/temp_directory.hpp>
#include <userver/fs/blocking/temp_file.hpp>
#include <userver/fs/blocking/write.hpp>
#include <userver/utest/assert_macros.hpp>

USERVER_NAMESPACE_BEGIN

namespace fs::blocking {

namespace {

using StdPerms = std::filesystem::perms;
using PermOptions = std::filesystem::perm_options;

}  // namespace

TEST(FsPermissions, ChmodOptions) {
    const auto file = TempFile::Create();
    const auto& path = file.GetPath();

    Chmod(path, StdPerms::owner_read);
    EXPECT_EQ(std::filesystem::status(path).permissions(), StdPerms::owner_read);

    Chmod(path, StdPerms::owner_write, PermOptions::add);
    EXPECT_EQ(std::filesystem::status(path).permissions(), StdPerms::owner_read | StdPerms::owner_write);

    Chmod(path, StdPerms::owner_read, PermOptions::remove);
    EXPECT_EQ(std::filesystem::status(path).permissions(), StdPerms::owner_write);
}

TEST(FsPermissions, AtomicRewriteOptions) {
    const auto directory = TempDirectory::Create();
    const auto path = (std::filesystem::path{directory.GetPath()} / "atomic").string();
    constexpr auto kReadWrite = StdPerms::owner_read | StdPerms::owner_write;

    RewriteFileContentsAtomically(path, "std add", StdPerms::group_read, PermOptions::add);
    EXPECT_EQ(std::filesystem::status(path).permissions(), kReadWrite | StdPerms::group_read);
    EXPECT_EQ(ReadFileContents(path), "std add");

    RewriteFileContentsAtomically(path, "std remove", StdPerms::owner_write, PermOptions::remove);
    EXPECT_EQ(std::filesystem::status(path).permissions(), StdPerms::owner_read);
    EXPECT_EQ(ReadFileContents(path), "std remove");
}

TEST(FsPermissionsDeathTest, RejectSymlinkPermissions) {
    const auto directory = TempDirectory::Create();
    const auto target_path = (std::filesystem::path{directory.GetPath()} / "target").string();
    const auto link_path = (std::filesystem::path{directory.GetPath()} / "link").string();
    RewriteFileContents(target_path, "contents");
    const auto permissions = StdPerms::owner_read | StdPerms::owner_write;
    Chmod(target_path, permissions);
    std::filesystem::create_symlink(target_path, link_path);

    EXPECT_UINVARIANT_FAILURE_MSG(Chmod(link_path, StdPerms::owner_read), "symlink is ambiguous");
    EXPECT_UINVARIANT_FAILURE_MSG(
        Chmod(link_path, StdPerms::owner_read, PermOptions::replace | PermOptions::nofollow),
        "symlink is ambiguous"
    );
    EXPECT_EQ(std::filesystem::status(target_path).permissions(), permissions);
}

}  // namespace fs::blocking

USERVER_NAMESPACE_END
