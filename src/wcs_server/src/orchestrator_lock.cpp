// 编排器锁的实现。启动文件另有一份 Python 实现，两边按 04 第 4.7 节逐字照做（03 第 7 节）。

#include "wcs_server/orchestrator_lock.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <variant>

namespace wcs
{
namespace server
{
namespace
{

constexpr int MAX_DOMAIN_ID = 232;
constexpr mode_t LOCK_DIR_MODE = 0700;
constexpr mode_t LOCK_FILE_MODE = 0600;

// rcl 解析 ROS_DOMAIN_ID 时把以 0 开头的数按八进制处理。禁止前导零后，
// 文件名里的编号才与 ROS 实际使用的域编号相同。
bool is_valid_domain_id(const std::string & text)
{
  if (text == "0") {
    return true;
  }
  // 先限长度和字符再转换：很长的数字串不会溢出，std::stoi 也不会抛异常。
  if (text.empty() || text.size() > 3 || text.front() == '0' ||
    text.find_first_not_of("0123456789") != std::string::npos)
  {
    return false;
  }
  return std::stoi(text) <= MAX_DOMAIN_ID;
}

// 不用 std::strerror：它不保证线程安全。
std::string describe_system_error(int error_number)
{
  return std::generic_category().message(error_number);
}

}  // namespace

std::variant<LockLocation, LockError> resolve_lock_location(
  const char * home, const char * domain_id)
{
  if (home == nullptr || *home == '\0') {
    return LockError{"环境变量 HOME 没有设置或为空"};
  }
  if (*home != '/') {
    return LockError{std::string("环境变量 HOME 不是绝对路径：") + home};
  }
  const std::string domain = domain_id == nullptr || *domain_id == '\0' ? "0" : domain_id;
  if (!is_valid_domain_id(domain)) {
    return LockError{
      "环境变量 ROS_DOMAIN_ID 不合规（须为 0，或 1–232 且不以 0 开头的十进制数）：" + domain};
  }
  return LockLocation{home, domain};
}

OrchestratorLock::~OrchestratorLock()
{
  if (fd_ >= 0) {
    close(fd_);
  }
}

std::optional<LockError> OrchestratorLock::acquire(const LockLocation & location)
{
  if (fd_ >= 0) {
    throw std::logic_error("OrchestratorLock 已经持有锁，不能再次 acquire");
  }

  // 逐级创建。主目录本身不创建；已经存在的目录不改权限。
  std::filesystem::path directory = location.home;
  for (const char * name : {".local", "state", "wcs", "locks"}) {
    directory /= name;
    if (mkdir(directory.c_str(), LOCK_DIR_MODE) != 0 && errno != EEXIST) {
      const int error_number = errno;
      return LockError{
        "不能建立锁目录 " + directory.string() + "：" + describe_system_error(error_number)};
    }
  }

  const std::string path =
    (directory / ("orchestrator.domain-" + location.domain_id + ".lock")).string();
  // O_CLOEXEC：执行新程序时关闭句柄，子进程不会把锁带走。
  const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, LOCK_FILE_MODE);
  if (fd < 0) {
    const int error_number = errno;
    return LockError{"不能打开锁文件 " + path + "：" + describe_system_error(error_number)};
  }
  // 必须用 flock：它与 fcntl 记录锁互不感知，两边用得不一样时启动文件的试探会失效。
  if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
    const int error_number = errno;
    close(fd);
    if (error_number == EWOULDBLOCK) {
      return LockError{"已有编排节点在运行，锁文件被占用：" + path};
    }
    return LockError{"不能对锁文件加锁 " + path + "：" + describe_system_error(error_number)};
  }
  fd_ = fd;
  return std::nullopt;
}

}  // namespace server
}  // namespace wcs
