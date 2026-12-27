// 执行循环和收尾（03 第 7 节“正常关闭”，04 第 4.6、4.7、8 节）。
// 不依赖 ROS：执行器、时钟和等待都由调用方传入，才能用替身核对时间和次序。

#ifndef WCS_SERVER__SERVER_LOOP_HPP_
#define WCS_SERVER__SERVER_LOOP_HPP_

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>

#include "wcs_server/check_log.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/server_shell.hpp"

namespace wcs
{
namespace server
{

/// 查询关闭标志，并记下第一次看到关闭请求的时间。
///
/// 外壳和执行循环的全部检查点都经过同一个对象，记下的才是真正第一次看到的时间，
/// 核实清单要写它（04 第 4.7 节）。只在执行器线程中使用。
class ShutdownWatch
{
public:
  /// @param is_requested      读关闭标志
  /// @param read_monotonic_ns 单调时钟的整数纳秒
  ShutdownWatch(
    const std::function<bool()> & is_requested,
    const std::function<std::int64_t()> & read_monotonic_ns);

  /// 是否已经提出关闭请求。
  bool check();

  /// 第一次看到关闭请求的时间，没有看到时为空。
  std::optional<std::int64_t> first_seen_ns() const;

private:
  std::function<bool()> is_requested_;
  std::function<std::int64_t()> read_monotonic_ns_;
  std::optional<std::int64_t> first_seen_ns_;
};

/// 执行循环用到的外部动作。
struct LoopPorts
{
  std::function<void()> spin_once;                       // 至多执行一个回调，最多等 100 ms
  std::function<bool()> is_shutdown_requested;           // 与外壳用同一个 ShutdownWatch
  std::function<std::int64_t()> read_monotonic_ns;       // 单调时钟的整数纳秒
  std::function<void(std::chrono::nanoseconds)> sleep;   // 等待一段时间
  std::function<void(const WriteLog &)> write_log;       // 写一条运行日志，不得抛出异常
};

/// 执行循环：每一轮先做外壳的 run_between_callbacks，再执行一个回调，直到提出关闭请求。
///
/// 两步中的任何异常都在这里接住，不让进程退出：停止受理，隔 1 秒再从下一轮开头继续
/// （03 第 7 节“执行循环外层捕获全部异常”）。只在读时钟或等待抛出异常时才会抛出异常。
void run_server_loop(ServerShell & shell, const LoopPorts & ports);

/// 收尾：写核实清单，结束并提交核对日志。在执行循环返回之后、关闭通信之前调用一次。
///
/// 核对日志已经停写时跳过；写到一半失败时不再追加（04 第 4.7 节“核实清单”）。
///
/// @param log              已经打开的核对日志
/// @param recorder         写 log 的入口
/// @param shutdown_mono_ns 见 ServerShell::make_verify_list
/// @param write_log        写一条运行日志，不得抛出异常
/// @return 核对日志是否已经提交
bool finish_check_log(
  ServerShell & shell, CheckLog & log, CheckRecorder & recorder,
  std::optional<std::int64_t> shutdown_mono_ns,
  const std::function<void(const WriteLog &)> & write_log);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__SERVER_LOOP_HPP_
