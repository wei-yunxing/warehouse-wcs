// 核对日志写入器用到的系统调用（06 第 7.1 节）。单独成接口，测试才能让指定的一次调用失败。

#ifndef WCS_SIM__SYSTEM_CALLS_HPP_
#define WCS_SIM__SYSTEM_CALLS_HPP_

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace wcs
{
namespace sim
{

/// 写入器用到的系统调用。返回值和 errno 的含义与同名 POSIX 函数相同。
class SystemCalls
{
public:
  virtual ~SystemCalls() = default;
  virtual int open(const std::string & path, int flags, mode_t mode) = 0;
  virtual int lstat(const std::string & path, struct stat * status) = 0;
  virtual ssize_t write(int fd, const char * data, std::size_t size) = 0;
  virtual int fsync(int fd) = 0;
  virtual int close(int fd) = 0;

  /// 单调时钟的整数纳秒（06 第 7.3 节）。
  virtual std::int64_t read_monotonic_ns() = 0;
};

/// 直接调用操作系统的实现。
class PosixSystemCalls : public SystemCalls
{
public:
  int open(const std::string & path, int flags, mode_t mode) override;
  int lstat(const std::string & path, struct stat * status) override;
  ssize_t write(int fd, const char * data, std::size_t size) override;
  int fsync(int fd) override;
  int close(int fd) override;

  /// @throws std::system_error 读时钟失败。Linux 上不会发生；不返回假时间，
  ///   因为记录中的时间要用来跨进程比较先后（04 第 8 节）
  std::int64_t read_monotonic_ns() override;
};

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__SYSTEM_CALLS_HPP_
