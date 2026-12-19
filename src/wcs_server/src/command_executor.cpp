// 命令执行的实现。

#include "wcs_server/command_executor.hpp"

#include <cstddef>
#include <functional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{

CommandExecutor::CommandExecutor(
  FactQueue & queue, OperationRecords & records, BusinessTimers & timers,
  ResponseTimerPort & response_timers, AmrDriver & amr_driver, StationDriver & station_driver,
  const std::string & run_id, const std::function<bool()> & is_shutdown_requested)
: queue_(queue),
  records_(records),
  timers_(timers),
  response_timers_(response_timers),
  amr_driver_(amr_driver),
  station_driver_(station_driver),
  run_id_(run_id),
  is_shutdown_requested_(is_shutdown_requested)
{
}

void CommandExecutor::execute(
  const std::vector<core::Command> & commands, const core::CoreStateCopy & state,
  ExecutionReport & report)
{
  // 先按“因异常中断”填写，正常结束时再改。这样不论异常从哪一步抛出，报告都是对的。
  report = ExecutionReport{};
  report.progress.assign(commands.size(), CommandProgress::NOT_CALLED);
  // 报警先全部取出：不管预检失败还是中途停下，RaiseAlarm 都照常输出（04 第 4.6、4.7 节）。
  for (const core::Command & command : commands) {
    if (std::holds_alternative<core::RaiseAlarm>(command)) {
      report.kernel_alarms.push_back(std::get<core::RaiseAlarm>(command));
    }
  }

  const PreflightContext context{state, records_, timers_, amr_driver_, station_driver_, run_id_};
  const auto checked = check_batch(commands, context);
  if (std::holds_alternative<PreflightFailure>(checked)) {
    const PreflightFailure failure = std::get<PreflightFailure>(checked);
    report.stop = ExecutionStop::PREFLIGHT_FAILED;
    report.stopped_at = failure.command_index;
    report.preflight_reason = failure.reason;
    report.has_duplicate_goal = failure.is_duplicate_goal;
    return;
  }
  const std::vector<ResolvedCommand> & batch = std::get<std::vector<ResolvedCommand>>(checked);

  // 先登记整批的目标：中途停下时，没有轮到的目标也有记录，阶段为“确认没有发出”。
  for (const ResolvedCommand & command : batch) {
    bool is_registered = true;
    if (std::holds_alternative<ResolvedNav>(command)) {
      is_registered = records_.register_operation(std::get<ResolvedNav>(command).operation);
    } else if (std::holds_alternative<ResolvedStationOp>(command)) {
      is_registered = records_.register_operation(std::get<ResolvedStationOp>(command).operation);
    }
    if (!is_registered) {
      throw std::logic_error("预检通过的目标已经登记过，外壳记录矛盾");
    }
  }

  for (std::size_t index = 0; index < batch.size(); ++index) {
    report.stopped_at = index;
    // 每条命令发送之前查关闭标志（04 第 4.7 节）。报警不发送任何东西，不算被拦截。
    const bool is_alarm = std::holds_alternative<core::RaiseAlarm>(batch.at(index));
    if (!is_alarm && is_shutdown_requested_()) {
      report.stop = ExecutionStop::SHUTDOWN_REQUESTED;
      return;
    }
    CommandProgress & progress = report.progress.at(index);
    const bool is_continued = std::visit(
      [this, &progress, &report](const auto & command) {return run(command, progress, report);},
      batch.at(index));
    if (!is_continued) {
      report.stop = ExecutionStop::SHUTDOWN_REQUESTED;
      return;
    }
  }
  report.stopped_at = batch.size();
  report.stop = ExecutionStop::COMPLETED;
}

bool CommandExecutor::run(
  const ResolvedNav & command, CommandProgress & progress, ExecutionReport & report)
{
  const NavGoal & goal = command.goal;
  return send_goal(
    goal.op_id, [this, &goal]() {return amr_driver_.check_server(goal.amr_id);},
    [this, &goal]() {return amr_driver_.send_nav(goal);}, progress, report);
}

bool CommandExecutor::run(
  const ResolvedStationOp & command, CommandProgress & progress, ExecutionReport & report)
{
  const StationGoal & goal = command.goal;
  return send_goal(
    goal.op_id, [this, &goal]() {return station_driver_.check_server(goal.station_id);},
    [this, &goal]() {return station_driver_.send_op(goal);}, progress, report);
}

bool CommandExecutor::send_goal(
  const std::string & op_id, const std::function<ServerCheck()> & check_server,
  const std::function<SendCall()> & send, CommandProgress & progress, ExecutionReport & report)
{
  const ServerCheck check = check_server();
  // 检查期间也可能提出关闭。这时既不发送，也不代投失败（04 第 4.7 节）。
  if (is_shutdown_requested_()) {
    return false;
  }
  if (check != ServerCheck::READY) {
    records_.record_unsent(op_id, UnsentReason::SERVER_UNAVAILABLE);
    queue_.push(SubstituteFailure{op_id, "外壳：动作服务器不可用，目标未发送"});
    progress = CommandProgress::FAILURE_QUEUED;
    const std::string cause =
      check == ServerCheck::CHECK_FAILED ? "可用性检查报错" : "动作服务器不可用";
    report.logs.push_back(
      WriteLog{LogLevel::WARNING, "操作 " + op_id + "：" + cause + "，目标未发送"});
    return true;
  }

  // 登记和置位都在调用之前：发送中途抛出异常时，不能再说“确认没有发出”。
  records_.mark_send_called(op_id);
  progress = CommandProgress::RESULT_UNKNOWN;
  report.has_device_call = true;
  try {
    return call_send(op_id, send, progress, report);
  } catch (...) {
    // 异常会让系统停止受理，而这个目标可能没有启动受理计时，以后不会再有到期来报警，
    // 在这里补报（04 第 4.5 节）。已经报过的不会重复。异常原样传给调用方。
    collect(records_.report_send_interrupted(op_id), report);
    throw;
  }
}

bool CommandExecutor::call_send(
  const std::string & op_id, const std::function<SendCall()> & send,
  CommandProgress & progress, ExecutionReport & report)
{
  switch (send()) {
    case SendCall::CALLED:
      progress = CommandProgress::CALLED;
      // 立即开始计时，不等整批结束：后面的命令可能抛出异常，而这个目标的
      // 等待受理报警在停止受理之后仍要照常（04 第 4.6 节）。
      response_timers_.start(op_id);
      return true;
    case SendCall::CALL_FAILED:
      collect(records_.report_send_call_failed(op_id), report);
      return true;
    case SendCall::CONTEXT_CLOSED:
      return stop_on_closed_context(op_id);
  }
  throw std::logic_error("驱动返回了没有定义的发送结果，操作 " + op_id);
}

bool CommandExecutor::run(
  const core::CancelNav & command, CommandProgress & progress, ExecutionReport & report)
{
  const std::vector<ShellAction> actions = records_.request_cancel(command.op_id);
  collect(actions, report);
  const bool is_cancel_needed =
    !actions.empty() && std::holds_alternative<CancelGoal>(actions.front());
  if (!is_cancel_needed) {
    progress = CommandProgress::NO_CALL_NEEDED;
    return true;
  }

  return send_cancel(command.op_id, progress, report);
}

bool CommandExecutor::send_cancel(
  const std::string & op_id, CommandProgress & progress, ExecutionReport & report)
{
  progress = CommandProgress::RESULT_UNKNOWN;
  report.has_device_call = true;
  switch (amr_driver_.cancel_nav(op_id)) {
    case SendCall::CALLED:
      progress = CommandProgress::CALLED;
      return true;
    case SendCall::CALL_FAILED:
      collect(records_.report_cancel_call_failed(op_id), report);
      return true;
    case SendCall::CONTEXT_CLOSED:
      return stop_on_closed_context(op_id);
  }
  throw std::logic_error("驱动返回了没有定义的取消结果，操作 " + op_id);
}

bool CommandExecutor::run(
  const core::StartTimer & command, CommandProgress & progress, ExecutionReport & report)
{
  progress = CommandProgress::RESULT_UNKNOWN;
  report.has_timer_started = true;
  timers_.start(command);
  progress = CommandProgress::CALLED;
  return true;
}

bool CommandExecutor::run(
  const core::CancelTimer & command, CommandProgress & progress, ExecutionReport &)
{
  progress = CommandProgress::RESULT_UNKNOWN;
  timers_.cancel(command.timer_id);
  progress = CommandProgress::CALLED;
  return true;
}

bool CommandExecutor::run(
  const core::RaiseAlarm &, CommandProgress & progress, ExecutionReport &)
{
  // 开头已经收集，这里没有要做的事。
  progress = CommandProgress::NO_CALL_NEEDED;
  return true;
}

bool CommandExecutor::stop_on_closed_context(const std::string & op_id) const
{
  if (is_shutdown_requested_()) {
    return false;
  }
  // 关闭由外壳自己接管，没有关闭请求时上下文不该关闭。当作普通的调用失败会让后面每条命令
  // 都失败，而系统仍显示正在受理，所以按内部错误停下。
  throw std::runtime_error("没有关闭请求，通信上下文却已关闭，操作 " + op_id);
}

void CommandExecutor::collect(
  const std::vector<ShellAction> & actions, ExecutionReport & report)
{
  for (const ShellAction & action : actions) {
    if (std::holds_alternative<RaiseShellAlarm>(action)) {
      report.shell_alarms.push_back(std::get<RaiseShellAlarm>(action));
    } else if (std::holds_alternative<WriteLog>(action)) {
      report.logs.push_back(std::get<WriteLog>(action));
    }
  }
}

}  // namespace server
}  // namespace wcs
