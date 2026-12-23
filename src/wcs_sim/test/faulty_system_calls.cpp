// 系统调用替身的实现。描述符一律用 at 查文件名：对没有打开或已经关闭的描述符操作时，
// 抛异常使测试失败，不会悄悄作用到别的文件上。

#include "faulty_system_calls.hpp"

#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace
{

// 成功的调用也可能改掉 errno（POSIX 允许）。替身故意改成一个不相干的值，
// 使“没有马上保存 errno”的错误在测试中暴露出来。
constexpr int UNRELATED_ERROR = EDOM;

std::string file_name_of(const std::string & path)
{
  return std::filesystem::path(path).filename().string();
}

std::string join_key(const std::string & call, const std::string & file, int nth)
{
  return call + " " + file + " " + std::to_string(nth);
}

}  // namespace

void FaultySystemCalls::fail_at(
  const std::string & call, const std::string & file, int nth, int error_number)
{
  faults_[join_key(call, file, nth)] = error_number;
}

void FaultySystemCalls::limit_write(const std::string & file, int nth, std::size_t max_size)
{
  max_sizes_[join_key("write", file, nth)] = max_size;
}

const std::vector<std::string> & FaultySystemCalls::calls() const
{
  return calls_;
}

std::string FaultySystemCalls::describe_open(const std::string & file, int flags, mode_t mode)
{
  return "open " + file + " flags=" + std::to_string(flags) + " mode=" + std::to_string(mode);
}

int FaultySystemCalls::open(const std::string & path, int flags, mode_t mode)
{
  const std::string file = file_name_of(path);
  calls_.push_back(describe_open(file, flags, mode));
  const std::string key = make_key("open", file);
  if (has_fault(key)) {
    errno = faults_.at(key);
    return -1;
  }
  const int fd = posix_.open(path, flags, mode);
  if (fd >= 0) {
    open_files_[fd] = file;
  }
  return fd;
}

int FaultySystemCalls::lstat(const std::string & path, struct stat * status)
{
  const std::string file = file_name_of(path);
  calls_.push_back("lstat " + file);
  const std::string key = make_key("lstat", file);
  if (has_fault(key)) {
    errno = faults_.at(key);
    return -1;
  }
  return posix_.lstat(path, status);
}

ssize_t FaultySystemCalls::write(int fd, const char * data, std::size_t size)
{
  const std::string file = open_files_.at(fd);
  calls_.push_back("write " + file);
  const std::string key = make_key("write", file);
  if (has_fault(key)) {
    errno = faults_.at(key);
    return -1;
  }
  const auto limit = max_sizes_.find(key);
  if (limit == max_sizes_.end()) {
    return posix_.write(fd, data, size);
  }
  if (limit->second == 0) {
    return 0;
  }
  return posix_.write(fd, data, std::min(size, limit->second));
}

int FaultySystemCalls::fsync(int fd)
{
  const std::string file = open_files_.at(fd);
  calls_.push_back("fsync " + file);
  const std::string key = make_key("fsync", file);
  if (has_fault(key)) {
    errno = faults_.at(key);
    return -1;
  }
  return posix_.fsync(fd);
}

int FaultySystemCalls::close(int fd)
{
  const std::string file = open_files_.at(fd);
  open_files_.erase(fd);
  calls_.push_back("close " + file);
  const std::string key = make_key("close", file);
  const int result = posix_.close(fd);
  if (has_fault(key)) {
    errno = faults_.at(key);
    return -1;
  }
  if (result == 0) {
    errno = UNRELATED_ERROR;
  }
  return result;
}

std::int64_t FaultySystemCalls::read_monotonic_ns()
{
  calls_.push_back("read_monotonic_ns");
  errno = UNRELATED_ERROR;
  const std::int64_t now = next_ns_;
  next_ns_ += 1;
  return now;
}

std::string FaultySystemCalls::make_key(const std::string & call, const std::string & file)
{
  int & count = call_counts_[call + " " + file];
  count += 1;
  return join_key(call, file, count);
}

bool FaultySystemCalls::has_fault(const std::string & key) const
{
  return faults_.find(key) != faults_.end();
}
