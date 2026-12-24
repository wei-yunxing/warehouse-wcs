// 测试用的系统调用替身：默认真的操作文件，按设定让某一次调用失败，并按次序记下每次调用。

#ifndef FAULTY_SYSTEM_CALLS_HPP_
#define FAULTY_SYSTEM_CALLS_HPP_

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "wcs_server/system_calls.hpp"

/// 可以注入失败的系统调用。文件一律用不带目录的文件名指定。
///
/// 一次调用由“调用名、文件名、对这个文件的第几次（从 1 起）”确定，
/// 例如 "write"、"wcs_server.jsonl"、2。
/// 对没有打开或已经关闭的描述符操作时抛 std::out_of_range，使测试失败。
class FaultySystemCalls : public wcs::server::SystemCalls
{
public:
  /// 让指定的一次调用返回 -1，并把 errno 设成 error_number。
  void fail_at(
    const std::string & call, const std::string & file, int nth, int error_number);

  /// 让指定的一次 write 最多写 max_size 个字节；0 表示什么也不写，返回 0。
  void limit_write(const std::string & file, int nth, std::size_t max_size);

  /// 到目前为止的全部调用，一次一行：“调用名 文件名”；open 的写法见 describe_open；
  /// 读时钟没有文件名，写成 "read_monotonic_ns"。
  const std::vector<std::string> & calls() const;

  /// 一次 open 在 calls() 中的写法，带打开方式和权限。
  static std::string describe_open(const std::string & file, int flags, mode_t mode);

  int open(const std::string & path, int flags, mode_t mode) override;
  int lstat(const std::string & path, struct stat * status) override;
  ssize_t write(int fd, const char * data, std::size_t size) override;
  int fsync(int fd) override;

  /// 设为失败时仍真的关掉描述符，与 Linux 的行为一致，测试进程也不泄漏描述符。
  int close(int fd) override;

  /// 从 1000 起，每读一次加 1。
  std::int64_t read_monotonic_ns() override;

private:
  std::string count_call(const std::string & call, const std::string & file);
  bool inject_fault(const std::string & key) const;

  wcs::server::PosixSystemCalls posix_;
  std::vector<std::string> calls_;
  std::map<std::string, int> call_counts_;        // 键为“调用名 文件名”
  std::map<std::string, int> faults_;             // 键为“调用名 文件名 第几次”，值为 errno
  std::map<std::string, std::size_t> max_sizes_;  // 键同 faults_
  std::map<int, std::string> open_files_;         // 开着的描述符对应的文件名
  std::int64_t next_ns_ = 1000;
};

#endif  // FAULTY_SYSTEM_CALLS_HPP_
