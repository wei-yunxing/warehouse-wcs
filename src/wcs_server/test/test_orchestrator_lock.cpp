// 编排器锁的测试（04 第 4.7 节，ADR-10）。主目录一律用构建目录中的假目录。

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <variant>
#include <vector>

#include "wcs_server/orchestrator_lock.hpp"

using wcs::server::LockError;
using wcs::server::LockLocation;
using wcs::server::OrchestratorLock;
using wcs::server::resolve_lock_location;

namespace
{

// 当前用例专用的假主目录，开始前清空，可以重复运行。
std::filesystem::path make_home()
{
  const std::filesystem::path home = std::filesystem::path(WCS_TEST_TMP_DIR) /
    "orchestrator_lock" / ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::filesystem::remove_all(home);
  std::filesystem::create_directories(home);
  return home;
}

std::filesystem::path lock_file(const std::filesystem::path & home, const std::string & domain)
{
  return home / ".local/state/wcs/locks" / ("orchestrator.domain-" + domain + ".lock");
}

// 另开一个句柄试着加锁后关闭；加上了返回 0，否则返回错误号。
int try_lock(const std::filesystem::path & file, int operation)
{
  const int fd = open(file.c_str(), O_RDWR);
  if (fd < 0) {
    return errno;
  }
  const int result = flock(fd, operation | LOCK_NB) == 0 ? 0 : errno;
  close(fd);
  return result;
}

// 本进程中指向 file 的句柄。
std::vector<int> find_open_fds(const std::filesystem::path & file)
{
  const std::filesystem::path wanted = std::filesystem::canonical(file);
  std::vector<int> fds;
  for (const auto & entry : std::filesystem::directory_iterator("/proc/self/fd")) {
    std::error_code error;
    if (std::filesystem::read_symlink(entry.path(), error) == wanted) {
      fds.push_back(std::stoi(entry.path().filename().string()));
    }
  }
  return fds;
}

mode_t get_mode(const std::filesystem::path & path)
{
  struct stat info {};
  EXPECT_EQ(stat(path.c_str(), &info), 0) << path;
  return info.st_mode & 07777;
}

void expect_acquired(
  OrchestratorLock & lock, const std::filesystem::path & home, const char * domain)
{
  const std::optional<LockError> error = lock.acquire({home.string(), domain});
  EXPECT_FALSE(error.has_value()) << error->reason;
}

void expect_acquire_error(const std::filesystem::path & home, const std::string & prefix)
{
  OrchestratorLock lock;
  const std::optional<LockError> error = lock.acquire({home.string(), "0"});
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->reason.rfind(prefix, 0), 0u) << error->reason;
}

void expect_resolve_error(const char * home, const char * domain_id, const std::string & reason)
{
  const auto result = resolve_lock_location(home, domain_id);
  ASSERT_TRUE(std::holds_alternative<LockError>(result));
  EXPECT_EQ(std::get<LockError>(result).reason, reason);
}

}  // namespace

TEST(OrchestratorLockLocation, ValidDomainId_Accepted)
{
  const auto expect_domain = [](const char * domain_id, const std::string & expected) {
      SCOPED_TRACE(expected);
      const auto result = resolve_lock_location("/home/a", domain_id);
      ASSERT_TRUE(std::holds_alternative<LockLocation>(result));
      EXPECT_EQ(std::get<LockLocation>(result).home, "/home/a");
      EXPECT_EQ(std::get<LockLocation>(result).domain_id, expected);
    };
  expect_domain(nullptr, "0");
  expect_domain("", "0");
  for (const char * domain_id : {"0", "1", "9", "10", "99", "100", "232"}) {
    expect_domain(domain_id, domain_id);
  }
}

TEST(OrchestratorLockLocation, InvalidDomainId_Rejected)
{
  for (const std::string domain_id : {"00", "010", "08", "233", "999", "1000", "-1", "+1",
      " 1", "1 ", "1\n", "1a", "0x1", "4294967296"})
  {
    SCOPED_TRACE(domain_id);
    expect_resolve_error(
      "/home/a", domain_id.c_str(),
      "环境变量 ROS_DOMAIN_ID 不合规（须为 0，或 1–232 且不以 0 开头的十进制数）：" + domain_id);
  }
}

TEST(OrchestratorLockLocation, InvalidHome_RejectedBeforeDomainId)
{
  expect_resolve_error(nullptr, "0", "环境变量 HOME 没有设置或为空");
  expect_resolve_error("", "0", "环境变量 HOME 没有设置或为空");
  expect_resolve_error("home/a", "0", "环境变量 HOME 不是绝对路径：home/a");
  expect_resolve_error("home/a", "00", "环境变量 HOME 不是绝对路径：home/a");
}

TEST(OrchestratorLock, Acquired_HoldsExclusiveFlock)
{
  const std::filesystem::path home = make_home();
  OrchestratorLock lock;
  expect_acquired(lock, home, "0");
  EXPECT_EQ(try_lock(lock_file(home, "0"), LOCK_EX), EWOULDBLOCK);
  // 共享锁也加不上，说明持有的是独占锁。
  EXPECT_EQ(try_lock(lock_file(home, "0"), LOCK_SH), EWOULDBLOCK);
}

TEST(OrchestratorLock, SecondInstance_RejectedAndFirstKeepsLock)
{
  const std::filesystem::path home = make_home();
  OrchestratorLock first;
  expect_acquired(first, home, "0");

  OrchestratorLock second;
  // 失败的对象不持有锁，再试一次得到同样的错误，而不是异常。
  for (int attempt = 0; attempt < 2; ++attempt) {
    const std::optional<LockError> error = second.acquire({home.string(), "0"});
    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->reason, "已有编排节点在运行，锁文件被占用：" + lock_file(home, "0").string());
  }
  // 只剩第一个对象的句柄：失败时打开的句柄已经关闭。
  EXPECT_EQ(find_open_fds(lock_file(home, "0")).size(), 1u);
  EXPECT_EQ(try_lock(lock_file(home, "0"), LOCK_EX), EWOULDBLOCK);
}

TEST(OrchestratorLock, DifferentDomains_Independent)
{
  const std::filesystem::path home = make_home();
  OrchestratorLock first;
  OrchestratorLock second;
  expect_acquired(first, home, "0");
  expect_acquired(second, home, "1");
  EXPECT_EQ(try_lock(lock_file(home, "1"), LOCK_EX), EWOULDBLOCK);
}

TEST(OrchestratorLock, Destroyed_CanBeAcquiredAgainAndFileKept)
{
  const std::filesystem::path home = make_home();
  {
    OrchestratorLock first;
    expect_acquired(first, home, "0");
  }
  EXPECT_TRUE(std::filesystem::is_regular_file(lock_file(home, "0")));
  EXPECT_EQ(try_lock(lock_file(home, "0"), LOCK_EX), 0);
  OrchestratorLock second;
  expect_acquired(second, home, "0");
}

TEST(OrchestratorLock, NewDirectoriesPrivateAndExistingUnchanged)
{
  const std::filesystem::path home = make_home();
  std::filesystem::create_directory(home / ".local");
  ASSERT_EQ(chmod((home / ".local").c_str(), 0755), 0);
  // 暂时清掉 umask，看到的就是代码要求的权限，不受运行环境影响。
  const mode_t old_mask = umask(0);
  OrchestratorLock lock;
  expect_acquired(lock, home, "0");
  umask(old_mask);

  EXPECT_EQ(get_mode(home / ".local"), 0755u);
  EXPECT_EQ(get_mode(home / ".local/state"), 0700u);
  EXPECT_EQ(get_mode(home / ".local/state/wcs"), 0700u);
  EXPECT_EQ(get_mode(home / ".local/state/wcs/locks"), 0700u);
  EXPECT_EQ(get_mode(lock_file(home, "0")), 0600u);
}

TEST(OrchestratorLock, Handle_ClosedOnExec)
{
  const std::filesystem::path home = make_home();
  OrchestratorLock lock;
  expect_acquired(lock, home, "0");
  const std::vector<int> fds = find_open_fds(lock_file(home, "0"));
  ASSERT_EQ(fds.size(), 1u);
  EXPECT_NE(fcntl(fds.front(), F_GETFD) & FD_CLOEXEC, 0);
}

TEST(OrchestratorLock, HomeMissing_ErrorAndNotCreated)
{
  const std::filesystem::path home = make_home() / "missing";
  expect_acquire_error(home, "不能建立锁目录 " + (home / ".local").string() + "：");
  EXPECT_FALSE(std::filesystem::exists(home));
}

TEST(OrchestratorLock, DirectoryBlockedByFile_Error)
{
  const std::filesystem::path home = make_home();
  std::ofstream(home / ".local") << "x";
  // .local 已经存在（虽然是文件），到下一级才失败。
  expect_acquire_error(home, "不能建立锁目录 " + (home / ".local/state").string() + "：");
}

TEST(OrchestratorLock, LockFileIsDirectory_Error)
{
  const std::filesystem::path home = make_home();
  std::filesystem::create_directories(lock_file(home, "0"));
  expect_acquire_error(home, "不能打开锁文件 " + lock_file(home, "0").string() + "：");
}

TEST(OrchestratorLock, AcquireWhileHolding_Throws)
{
  const std::filesystem::path home = make_home();
  OrchestratorLock lock;
  expect_acquired(lock, home, "0");
  EXPECT_THROW(lock.acquire({home.string(), "1"}), std::logic_error);
}
