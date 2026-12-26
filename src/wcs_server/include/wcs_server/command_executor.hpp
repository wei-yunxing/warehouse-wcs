// 执行内核给出的一批命令：先整批预检，再逐条执行（04 第 4.5、4.6、4.7 节）。
// 每条设备命令执行前后各写一条核对日志（04 第 8 节“记录与刷新”）。

#ifndef WCS_SERVER__COMMAND_EXECUTOR_HPP_
#define WCS_SERVER__COMMAND_EXECUTOR_HPP_

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/preflight.hpp"

namespace wcs
{
namespace server
{

/// 等待受理应答的计时（04 第 4.5 节）。节点用 ROS 定时器实现，测试用假的实现。
class ResponseTimerPort
{
public:
  virtual ~ResponseTimerPort() = default;

  /// 从现在起计时，到期时按操作号调用 OperationRecords::check_response_pending。
  virtual void start(const std::string & op_id) = 0;
};

/// 一条命令执行到了哪一步。
enum class CommandProgress
{
  NOT_CALLED,       // 没有执行：预检失败，或在它之前、在它这里停下
  FAILURE_QUEUED,   // 服务器不可用，没有调用发送，代投失败已放进队列
  CALLED,           // 已调用，并且正常返回
  RESULT_UNKNOWN,   // 已调用，结果未知：调用报错、抛出异常，或通信上下文已关闭
  NO_CALL_NEEDED    // 不需要对外调用：取消只记下意图或警告，报警只收集
};

/// 一批命令停下的原因。
enum class ExecutionStop
{
  COMPLETED,           // 全部执行完
  PREFLIGHT_FAILED,    // 预检失败，一条也没有执行
  SHUTDOWN_REQUESTED,  // 看到关闭请求
  RECORD_FAILED,       // 核对日志写入失败，后面的命令不再执行
  INTERNAL_ERROR       // 有异常抛给调用方
};

/// 一批命令的执行情况。只说明事实，怎样应答、是否停止受理由调用方决定。
struct ExecutionReport
{
  ExecutionStop stop = ExecutionStop::INTERNAL_ERROR;
  // 停在第几条，从 0 开始；全部执行完时等于命令的条数
  std::size_t stopped_at = 0;
  std::string preflight_reason;              // 预检失败的首个原因，其他情况为空
  bool has_duplicate_goal = false;           // 预检失败是因为重复的目标命令
  std::vector<CommandProgress> progress;     // 与输入的命令一一对应
  // 前几条命令的发送记录由 CommandExecutor 负责，调用方只写其余的。只看 progress 不够：
  // 写过开始发送记录之后才被拦下的命令也是 NOT_CALLED，但它的记录已经写过。
  std::size_t recorded_count = 0;

  // 下面两项只要有一项为 true，就不能说“本次的设备命令没有发出”（04 第 4.6、4.7 节）。
  // 都在调用之前置位，调用中途抛出异常时也算。
  bool has_device_call = false;     // 调用过发送目标或定向取消
  bool has_timer_started = false;   // 启动过业务定时器，包括时长为 0 的

  std::vector<core::RaiseAlarm> kernel_alarms;  // 本批全部 RaiseAlarm，不论停在哪里
  std::vector<RaiseShellAlarm> shell_alarms;    // 执行中产生的外壳报警，按发生顺序
  std::vector<WriteLog> logs;                   // 执行中要写的日志，按发生顺序
};

/// 命令执行。报警和日志只收集进报告，不在执行中途发布（05 第 1.3 节）。
class CommandExecutor
{
public:
  /// 引用的对象由调用方持有，必须比本对象活得更久。
  ///
  /// @param is_shutdown_requested 查询关闭标志
  /// @param is_context_valid      查询通信上下文是否有效
  CommandExecutor(
    FactQueue & queue, OperationRecords & records, BusinessTimers & timers,
    ResponseTimerPort & response_timers, AmrDriver & amr_driver, StationDriver & station_driver,
    CheckRecorder & recorder, const std::string & run_id,
    const std::function<bool()> & is_shutdown_requested,
    const std::function<bool()> & is_context_valid);

  /// 预检并执行一批命令。
  ///
  /// 内部错误以异常抛出，不再执行后面的命令；这时 report 仍然有效，
  /// stop 为 INTERNAL_ERROR，progress 说明哪些命令已经调用。所以报告用参数传出，不用返回值。
  ///
  /// @param commands 内核给出的命令
  /// @param state 处理之后的内核状态，命令指向的操作和订单从这里查
  /// @param report 执行情况，原有内容会被清掉
  void execute(
    const std::vector<core::Command> & commands, const core::CoreStateCopy & state,
    ExecutionReport & report);

  /// 迟到受理之后补发一次定向取消，并写出它的开始发送和发送阶段记录。
  ///
  /// 记录中必须已经记为“已尝试”。关闭和停止受理由调用方在调用之前检查；写完开始发送记录
  /// 之后，本函数再查一次关闭请求和通信上下文，被拦下时不调用取消，并撤掉“已尝试”。
  /// 报告只追加，不清掉原有内容。
  ///
  /// @return SHUTDOWN_REQUESTED 表示调用之前查到关闭请求（progress 仍为 NOT_CALLED），
  ///   或调用报错时通信上下文已经失效且有关闭请求。
  ///   RECORD_FAILED 表示有一条记录写不进；progress 仍为 NOT_CALLED 时，是开始发送
  ///   记录写不进，取消没有调用
  /// @throws std::runtime_error 没有关闭请求而通信上下文已经失效。progress 仍为 NOT_CALLED
  ///   时，是调用之前查到的，取消没有调用
  ExecutionStop send_deferred_cancel(
    const std::string & op_id, CommandProgress & progress, ExecutionReport & report);

private:
  // 每种命令一个函数，用 std::visit 分派。返回 COMPLETED 时继续执行下一条，
  // 其他取值是整批停下的原因。
  ExecutionStop run(
    const ResolvedNav & command, CommandProgress & progress, ExecutionReport & report);
  ExecutionStop run(
    const ResolvedStationOp & command, CommandProgress & progress, ExecutionReport & report);
  ExecutionStop run(
    const core::CancelNav & command, CommandProgress & progress, ExecutionReport & report);
  ExecutionStop run(
    const core::StartTimer & command, CommandProgress & progress, ExecutionReport & report);
  ExecutionStop run(
    const core::CancelTimer & command, CommandProgress & progress, ExecutionReport & report);
  ExecutionStop run(
    const core::RaiseAlarm & command, CommandProgress & progress, ExecutionReport & report);

  /// 按“开始发送记录 → 执行 → 发送阶段记录”执行一条设备命令，全部设备命令都经过这里。
  ///
  /// @param begin  开始发送记录。写不进时不执行 action
  /// @param action 执行命令。参数是“此刻中断的话，阶段应当写什么”，由它随着执行更新
  /// @return action 的返回值；有记录写不进、action 又没有别的停下原因时为 RECORD_FAILED
  ExecutionStop run_recorded(
    const CheckLogRecord & begin, const std::string & op_id, LoggedCommand command,
    const std::function<ExecutionStop(LoggedStage &)> & action);

  /// 调用驱动之前查关闭标志，再查通信上下文（04 第 4.6、4.7 节）。
  /// @return 不能调用的原因；可以调用时为空
  std::optional<UnsentReason> find_call_block() const;

  /// 装货、卸货和导航共同的发送过程，只有检查和发送两个调用不同。
  ExecutionStop send_goal(
    const std::string & op_id, const std::function<ServerCheck()> & check_server,
    const std::function<SendCall()> & send, LoggedStage & stage, CommandProgress & progress,
    ExecutionReport & report);

  /// 调用发送，并按返回值记录和启动受理计时。
  ExecutionStop call_send(
    const std::string & op_id, const std::function<SendCall()> & send, LoggedStage & stage,
    CommandProgress & progress, ExecutionReport & report);

  /// 调用一次定向取消。
  ExecutionStop call_cancel(
    const std::string & op_id, LoggedStage & stage, CommandProgress & progress,
    ExecutionReport & report);

  /// 调用报错、通信上下文已经失效：有关闭请求时返回 SHUTDOWN_REQUESTED，
  /// 没有时抛出 std::runtime_error。
  ExecutionStop stop_on_closed_context(const std::string & op_id) const;

  /// 把操作记录要求的报警和日志收进报告。
  static void collect(const std::vector<ShellAction> & actions, ExecutionReport & report);

  FactQueue & queue_;
  OperationRecords & records_;
  BusinessTimers & timers_;
  ResponseTimerPort & response_timers_;
  AmrDriver & amr_driver_;
  StationDriver & station_driver_;
  CheckRecorder & recorder_;
  std::string run_id_;
  std::function<bool()> is_shutdown_requested_;
  std::function<bool()> is_context_valid_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__COMMAND_EXECUTOR_HPP_
