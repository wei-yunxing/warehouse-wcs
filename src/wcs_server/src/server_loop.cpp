// 执行循环和收尾的实现。

#include "wcs_server/server_loop.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <optional>
#include <set>
#include <string>

#include "wcs_server/check_log_verify.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 出现异常之后，隔多久再继续（03 第 7 节）。
constexpr std::chrono::nanoseconds RETRY_INTERVAL = std::chrono::seconds(1);

/// 等待期间隔多久查一次关闭标志。规格要求不超过 100 ms，留出睡眠晚醒的余量。
constexpr std::chrono::nanoseconds CHECK_INTERVAL = std::chrono::milliseconds(50);

/// 执行循环的一次运行：每一轮的两步，以及出现异常之后的处理。
class LoopRunner
{
public:
  LoopRunner(ServerShell & shell, const LoopPorts & ports)
  : shell_(shell),
    ports_(ports)
  {
  }

  void run()
  {
    while (run_round()) {
    }
    if (failure_count_ == 0) {
      return;
    }
    try {
      ports_.write_log(
        WriteLog{
              LogLevel::ERROR,
              "执行循环外层一共捕获 " + std::to_string(failure_count_) + " 次异常"});
    } catch (...) {
      // 内存不足时可能写不成，不能因此跳过收尾。
    }
  }

private:
  /// 做一轮。@return 是否继续下一轮
  bool run_round()
  {
    const char * step = "每轮开头的处理";
    std::exception_ptr error;
    try {
      if (!shell_.run_between_callbacks()) {
        return false;
      }
      step = "执行回调";
      ports_.spin_once();
      return true;
    } catch (...) {
      error = std::current_exception();
    }
    // 在 catch 之外处理：处理中再出现的异常要重新接住。
    note_failure(step, error);
    return recover(step, error);
  }

  /// 停止受理，等 1 秒。停止受理没有生效时，等 1 秒后重做，不开始下一轮。
  /// @return 是否继续下一轮；看到关闭请求时为 false
  bool recover(const char * step, const std::exception_ptr & error)
  {
    while (true) {
      const bool is_handled = try_stop(step, error);
      if (ports_.is_shutdown_requested() || !wait_before_retry()) {
        // 不再开始下一轮，核实清单马上要写停止状态，所以没有生效的再试一次。
        if (is_handled || try_stop(step, error)) {
          publish_shutdown_notice();
        }
        // 仍然没有生效的，由核实清单补登。这时不发布关闭通知：随它发布的系统状态会写成没有停止。
        return false;
      }
      if (is_handled) {
        return true;
      }
    }
  }

  /// 让外壳停止受理。@return 是否处理完；再出现异常时为 false
  bool try_stop(const char * step, const std::exception_ptr & error)
  {
    try {
      shell_.handle_loop_failure(step, error);
      return true;
    } catch (...) {
      note_failure("停止受理", std::current_exception());
      // 停止状态先于日志和发布生效，后面才出错的不用重做。
      return shell_.is_stopped();
    }
  }

  void publish_shutdown_notice()
  {
    try {
      shell_.publish_shutdown_notice();
    } catch (...) {
      note_failure("发布关闭通知", std::current_exception());
    }
  }

  /// 从现在起等 1 秒，期间只查关闭标志。@return 等满返回 true，看到关闭请求返回 false
  bool wait_before_retry()
  {
    const std::int64_t end_ns = ports_.read_monotonic_ns() + RETRY_INTERVAL.count();
    while (true) {
      const std::int64_t left_ns = end_ns - ports_.read_monotonic_ns();
      if (left_ns <= 0) {
        return true;
      }
      ports_.sleep(std::min(CHECK_INTERVAL, std::chrono::nanoseconds(left_ns)));
      if (ports_.is_shutdown_requested()) {
        return false;
      }
    }
  }

  /// 计数；这种说明第一次出现时写一条错误日志。步骤只写进日志，不参与比较。
  void note_failure(const char * step, const std::exception_ptr & error)
  {
    ++failure_count_;
    try {
      const std::string reason = describe_error(error);
      if (reported_reasons_.insert(reason).second) {
        ports_.write_log(
          WriteLog{
                LogLevel::ERROR,
                std::string("执行循环捕获异常，步骤“") + step + "”：" + reason +
                "。同样的说明之后只计数"});
      }
    } catch (...) {
      // 内存不足时可能写不成这条日志。次数已经计入，不能因此打断停止受理和收尾。
    }
  }

  ServerShell & shell_;
  const LoopPorts & ports_;
  int failure_count_ = 0;
  std::set<std::string> reported_reasons_;
};

}  // namespace

ShutdownWatch::ShutdownWatch(
  const std::function<bool()> & is_requested,
  const std::function<std::int64_t()> & read_monotonic_ns)
: is_requested_(is_requested),
  read_monotonic_ns_(read_monotonic_ns)
{
}

bool ShutdownWatch::check()
{
  if (!is_requested_()) {
    return false;
  }
  if (!first_seen_ns_.has_value()) {
    first_seen_ns_ = read_monotonic_ns_();
  }
  return true;
}

std::optional<std::int64_t> ShutdownWatch::first_seen_ns() const
{
  return first_seen_ns_;
}

void run_server_loop(ServerShell & shell, const LoopPorts & ports)
{
  LoopRunner(shell, ports).run();
}

bool finish_check_log(
  ServerShell & shell, CheckLog & log, CheckRecorder & recorder,
  std::optional<std::int64_t> shutdown_mono_ns,
  const std::function<void(const WriteLog &)> & write_log)
{
  // 已经停写时，清单的第一条就写不进，什么也不会留下；写到一半失败时也不再写后面的。
  // 这两种情况的错误文件和错误日志在停写时已经写过，这里不再报告。
  try {
    return write_verify_list(shell.make_verify_list(shutdown_mono_ns), recorder) && log.finish();
  } catch (const std::exception & error) {
    write_log(
      WriteLog{LogLevel::ERROR, std::string("收尾时抛出异常，核对日志没有提交：") + error.what()});
  } catch (...) {
    write_log(WriteLog{LogLevel::ERROR, "收尾时抛出的不是标准异常，核对日志没有提交"});
  }
  return false;
}

}  // namespace server
}  // namespace wcs
