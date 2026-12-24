// 系统调用替身的实现。描述符一律用 at 查文件名：查不到就抛异常，
// 不会让写错的描述符悄悄作用到别的文件上。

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

std::string file_name_of(const std::string & path)
{
  return std::filesystem::path(path).filename().string();
}

std::string make_key(const std::string & call, const std::string & file, int nth)
{
  return call + " " + file + " " + std::to_string(nth);
}

// 成功的调用也可能改掉 errno（POSIX 允许）。替身在每次成功之后都改成一个不相干的值，
// 使“没有马上保存 errno”和“没有失败却去看 errno”的错误在测试中暴露出来。
void spoil_errno()
{
  errno = EDOM;
}

}  // namespace

void FaultySystemCalls::fail_at(
  const std::string & call, const std::string & file, int nth, int error_number)
{
  faults_[make_key(call, file, nth)] = error_number;
}

void FaultySystemCalls::limit_write(const std::string & file, int nth, std::size_t max_size)
{
  max_sizes_[make_key("write", file, nth)] = max_size;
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
  if (inject_fault(count_call("open", file))) {
    return -1;
  }
  const int fd = posix_.open(path, flags, mode);
  if (fd >= 0) {
    open_files_[fd] = file;
    spoil_errno();
  }
  return fd;
}

int FaultySystemCalls::lstat(const std::string & path, struct stat * status)
{
  const std::string file = file_name_of(path);
  calls_.push_back("lstat " + file);
  if (inject_fault(count_call("lstat", file))) {
    return -1;
  }
  const int result = posix_.lstat(path, status);
  if (result == 0) {
    spoil_errno();
  }
  return result;
}

ssize_t FaultySystemCalls::write(int fd, const char * data, std::size_t size)
{
  const std::string file = open_files_.at(fd);
  calls_.push_back("write " + file);
  const std::string key = count_call("write", file);
  if (inject_fault(key)) {
    return -1;
  }
  const auto limit = max_sizes_.find(key);
  const std::size_t max_size = limit == max_sizes_.end() ? size : limit->second;
  ssize_t count = 0;
  if (max_size > 0) {
    count = posix_.write(fd, data, std::min(size, max_size));
  }
  if (count >= 0) {
    spoil_errno();
  }
  return count;
}

int FaultySystemCalls::fsync(int fd)
{
  const std::string file = open_files_.at(fd);
  calls_.push_back("fsync " + file);
  if (inject_fault(count_call("fsync", file))) {
    return -1;
  }
  const int result = posix_.fsync(fd);
  if (result == 0) {
    spoil_errno();
  }
  return result;
}

int FaultySystemCalls::close(int fd)
{
  const std::string file = open_files_.at(fd);
  open_files_.erase(fd);
  calls_.push_back("close " + file);
  const int result = posix_.close(fd);
  if (inject_fault(count_call("close", file))) {
    return -1;
  }
  if (result == 0) {
    spoil_errno();
  }
  return result;
}

std::int64_t FaultySystemCalls::read_monotonic_ns()
{
  calls_.push_back("read_monotonic_ns");
  const std::int64_t now = next_ns_;
  next_ns_ += 1;
  spoil_errno();
  return now;
}

// 给这次调用计数，返回它的键。
std::string FaultySystemCalls::count_call(const std::string & call, const std::string & file)
{
  int & count = call_counts_[call + " " + file];
  count += 1;
  return make_key(call, file, count);
}

// 这次调用设了失败时，设好 errno 并返回 true。
bool FaultySystemCalls::inject_fault(const std::string & key) const
{
  const auto fault = faults_.find(key);
  if (fault == faults_.end()) {
    return false;
  }
  errno = fault->second;
  return true;
}
