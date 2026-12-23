// 系统调用接口的真实实现：原样转给操作系统，不重试、不解释返回值，规则都在写入器中。

#include "wcs_sim/system_calls.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <system_error>

namespace wcs
{
namespace sim
{

namespace
{

constexpr std::int64_t NANOSECONDS_PER_SECOND = 1000000000;

}  // namespace

// 成员函数与 POSIX 函数同名，前面的 :: 表示调用操作系统的那一个，否则会调用自己。
int PosixSystemCalls::open(const std::string & path, int flags, mode_t mode)
{
  return ::open(path.c_str(), flags, mode);
}

int PosixSystemCalls::lstat(const std::string & path, struct stat * status)
{
  return ::lstat(path.c_str(), status);
}

ssize_t PosixSystemCalls::write(int fd, const char * data, std::size_t size)
{
  return ::write(fd, data, size);
}

int PosixSystemCalls::fsync(int fd)
{
  return ::fsync(fd);
}

int PosixSystemCalls::close(int fd)
{
  return ::close(fd);
}

std::int64_t PosixSystemCalls::read_monotonic_ns()
{
  struct timespec now = {};
  if (::clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
    throw std::system_error(errno, std::generic_category(), "clock_gettime");
  }
  // 先转成 64 位再乘，不依赖 tv_sec 在各平台上的宽度。
  return static_cast<std::int64_t>(now.tv_sec) * NANOSECONDS_PER_SECOND + now.tv_nsec;
}

}  // namespace sim
}  // namespace wcs
