// wcs_server 核对日志写入器的实现（04 第 8 节“记录与刷新”“结束与完整”，06 第 7.1 节）。

#include "wcs_server/check_log.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace wcs
{
namespace server
{

namespace
{

constexpr mode_t FILE_MODE = 0600;

// 核实清单的结尾记录（06 第 7.4 节）。它整行写完，清单才算写完。
const char VERIFY_LIST_END_KIND[] = "VERIFY_END";

// 一次系统调用失败的内容。
struct CallError
{
  int number = 0;
  std::string text;
};

CallError make_call_error(int error_number)
{
  return {error_number, std::generic_category().message(error_number)};
}

// 写完整行，成功返回空。主文件和错误文件共用这一套补写规则（06 第 7.1 节）。
std::optional<CallError> write_line(SystemCalls & system, int fd, const std::string & line)
{
  std::size_t written = 0;
  while (written < line.size()) {
    const ssize_t count = system.write(fd, line.data() + written, line.size() - written);
    // errno 马上存下来：后面的任何调用都可能改掉它。只有 count 为 -1 时它才有意义。
    const int error_number = errno;
    if (count > 0) {
      written += static_cast<std::size_t>(count);
    } else if (count == 0) {
      // 不能重试：一直返回 0 时会无限循环。这时没有错误号，记 0。
      return CallError{0, "write 返回 0"};
    } else if (error_number != EINTR) {
      return make_call_error(error_number);
    }
    // 剩下的情形是被信号打断：一个字节也没写，下一轮重写同一段，不算失败。
  }
  return std::nullopt;
}

// 写出并刷新错误文件中唯一的一行。返回第一个错误：它最接近原因，后面的错误不覆盖它。
std::optional<CallError> write_error_file(
  SystemCalls & system, const std::string & path, const std::string & line)
{
  const int fd = system.open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, FILE_MODE);
  if (fd < 0) {
    return make_call_error(errno);
  }
  std::optional<CallError> error = write_line(system, fd, line);
  if (!error.has_value() && system.fsync(fd) != 0) {
    error = make_call_error(errno);
  }
  // 前面出错也要关闭，否则描述符一直占用到进程退出。
  if (system.close(fd) != 0 && !error.has_value()) {
    error = make_call_error(errno);
  }
  return error;
}

// 只有明确得到“不存在”才算不存在：没有权限等查不清的情形，不能当作没有旧证据。
// 用 lstat 而不是 stat：它不跟随链接，悬空的符号链接也算存在。
bool is_absent(SystemCalls & system, const std::string & path)
{
  struct stat status = {};
  return system.lstat(path, &status) != 0 && errno == ENOENT;
}

}  // namespace

CheckLog::CheckLog(
  const std::string & directory, const std::string & run_id, SystemCalls & system,
  ErrorReporter report_error)
: main_path_(directory + "/wcs_server.jsonl"),
  committed_path_(directory + "/wcs_server.committed"),
  errors_path_(directory + "/wcs_server.errors.jsonl"),
  run_id_(run_id),
  system_(system),
  report_error_(std::move(report_error))
{
}

CheckLog::~CheckLog()
{
  if (main_fd_.has_value()) {
    close_main_file();
  }
}

std::optional<std::string> CheckLog::open()
{
  if (state_ != State::NOT_OPENED) {
    throw std::logic_error("核对日志已经打开过");
  }

  // O_EXCL：文件已存在就失败，不接着写别的进程或旧运行的证据。
  // 先新建主文件再查另外两个：新建成功之后，用同一目录启动的其他进程就过不了这一步。
  const int fd = system_.open(
    main_path_, O_WRONLY | O_APPEND | O_CREAT | O_EXCL | O_CLOEXEC, FILE_MODE);
  if (fd < 0) {
    // 先取出 errno 再拼字符串，拼接时的内存分配可能改掉它。
    const CallError error = make_call_error(errno);
    return "不能新建 " + main_path_ + ": " + error.text;
  }
  main_fd_ = fd;

  for (const std::string & path : {committed_path_, errors_path_}) {
    if (!is_absent(system_, path)) {
      close_main_file();
      return "同名文件已存在，或不能确认它不存在: " + path;
    }
  }
  state_ = State::OPENED;
  return std::nullopt;
}

bool CheckLog::write(const std::string & kind, const std::vector<RecordField> & fields)
{
  require_opened();
  if (state_ == State::STOPPED) {
    return false;
  }

  const std::int64_t seq = last_seq_ + 1;
  const std::int64_t mono_ns = system_.read_monotonic_ns();
  const std::string line = encode_record(seq, mono_ns, run_id_, kind, fields);
  const std::optional<CallError> error = write_line(system_, main_fd_.value(), line);
  if (error.has_value()) {
    stop_writing({"write", error->number, error->text, seq});
    return false;
  }
  last_seq_ = seq;
  // 在这里判断，不另设函数让调用方通知：调用方忘记通知时，错误记录就会写错。
  if (kind == VERIFY_LIST_END_KIND) {
    is_verify_list_written_ = true;
  }
  return true;
}

bool CheckLog::flush()
{
  require_opened();
  if (state_ == State::STOPPED) {
    return false;
  }
  if (system_.fsync(main_fd_.value()) != 0) {
    // 不重试，EINTR 也一样：失败之后无法确认哪些数据已经到了磁盘。
    const CallError error = make_call_error(errno);
    stop_writing({"fsync", error.number, error.text, std::nullopt});
    return false;
  }
  return true;
}

bool CheckLog::finish()
{
  // 还没有打开、已经提交和已经停写，都由第一次 flush 处理。
  if (!flush()) {
    return false;
  }
  // 总数包括结束记录自己，所以等于它的序号。
  if (!write("END", {{"total", last_seq_ + 1}}) || !flush()) {
    return false;
  }

  // 先关闭主文件再建立标记：标记一旦建立就表示日志完整，关闭出错不能发生在它之后。
  const std::optional<int> close_error_number = close_main_file();
  if (close_error_number.has_value()) {
    const CallError error = make_call_error(close_error_number.value());
    stop_writing({"close", error.number, error.text, std::nullopt});
    return false;
  }

  // O_EXCL：标记已经存在时它不是本进程建立的，不能当作自己的提交，也不删改它。
  const int committed_fd = system_.open(
    committed_path_, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, FILE_MODE);
  if (committed_fd < 0) {
    const CallError error = make_call_error(errno);
    stop_writing({"commit", error.number, error.text, std::nullopt});
    return false;
  }
  state_ = State::COMMITTED;

  if (system_.close(committed_fd) != 0) {
    // 标记已经建立，提交收不回来；这时写错误文件，反而会把完整的日志变成不完整。
    const CallError error = make_call_error(errno);
    const std::string message = "wcs_server 核对日志已提交，关闭提交标记出错: " + error.text;
    std::cerr << message + "\n";
    report_error_(message);
  }
  return true;
}

bool CheckLog::is_stopped() const
{
  return state_ == State::STOPPED;
}

void CheckLog::require_opened() const
{
  if (state_ == State::NOT_OPENED) {
    throw std::logic_error("核对日志还没有打开");
  }
  if (state_ == State::COMMITTED) {
    throw std::logic_error("核对日志已经提交");
  }
}

// 返回关闭出错时的 errno，成功返回空。只有结束步骤要看它；打开失败、停写和析构时忽略，
// 因为那时日志已经不会被当作完整。
std::optional<int> CheckLog::close_main_file()
{
  // 先清掉再关：不论关闭是否成功，描述符都已失效，再关一次可能关掉别处刚打开的文件。
  const int fd = main_fd_.value();
  main_fd_.reset();
  if (system_.close(fd) != 0) {
    return errno;
  }
  return std::nullopt;
}

void CheckLog::stop_writing(LogFailure failure)
{
  // 先改状态：后面的步骤不论怎样出错，都不会再写主文件，也不会再次进入这里。
  state_ = State::STOPPED;
  // 结束步骤中关闭主文件或建立标记失败时，主文件已经关过。
  if (main_fd_.has_value()) {
    close_main_file();
  }

  failure.is_verify_list_written = is_verify_list_written_;
  const std::string line = encode_failure(system_.read_monotonic_ns(), run_id_, failure);
  const std::optional<CallError> error = write_error_file(system_, errors_path_, line);

  const std::string message =
    "wcs_server 核对日志停写: " + failure.call + " 失败: " + failure.error;
  if (error.has_value()) {
    // 先拼成一整行再输出，减少与其他输出交错。
    const std::string output = message + "；错误文件也写不进: " + error->text + "\n";
    std::cerr << output;
  }
  report_error_(message);
}

}  // namespace server
}  // namespace wcs
