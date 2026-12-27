// 命令执行的实现。

#include "wcs_server/command_executor.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{
namespace
{

/// 没有关闭请求，通信上下文却已失效。关闭由外壳自己接管，这时上下文不该关闭；当作普通的
/// 调用失败会让后面每条命令都失败，而系统仍显示正在受理，所以按内部错误停下。
[[noreturn]] void throw_context_closed(const std::string & op_id)
{
  throw std::runtime_error("没有关闭请求，通信上下文却已关闭，操作 " + op_id);
}

/// 调用驱动之前被拦下：看到关闭请求时改写阶段并返回，通信上下文失效时抛出异常。
/// 抛出时阶段保持 run_recorded 的初值 NOT_SENT_STOPPED。
ExecutionStop stop_before_call(
  UnsentReason reason, const std::string & op_id, LoggedStage & stage)
{
  if (reason == UnsentReason::STOP_BLOCKED) {
    throw_context_closed(op_id);
  }
  stage = LoggedStage::NOT_SENT_SHUTDOWN;
  return ExecutionStop::SHUTDOWN_REQUESTED;
}

}  // namespace

CommandExecutor::CommandExecutor(
  FactQueue & queue, OperationRecords & records, BusinessTimers & timers,
  ResponseTimerPort & response_timers, AmrDriver & amr_driver, StationDriver & station_driver,
  CheckRecorder & recorder, const std::string & run_id,
  const std::function<bool()> & is_shutdown_requested,
  const std::function<bool()> & is_context_valid)
: queue_(queue),
  records_(records),
  timers_(timers),
  response_timers_(response_timers),
  amr_driver_(amr_driver),
  station_driver_(station_driver),
  recorder_(recorder),
  run_id_(run_id),
  is_shutdown_requested_(is_shutdown_requested),
  is_context_valid_(is_context_valid)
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
    // 在执行之前设好：执行中抛出异常时，这条命令的记录也已经写过。
    report.recorded_count = index + 1;
    CommandProgress & progress = report.progress.at(index);
    const ExecutionStop stop = std::visit(
      [this, &progress, &report](const auto & command) {return run(command, progress, report);},
      batch.at(index));
    if (stop != ExecutionStop::COMPLETED) {
      report.stop = stop;
      return;
    }
  }
  report.stopped_at = batch.size();
  report.stop = ExecutionStop::COMPLETED;
}

ExecutionStop CommandExecutor::run_recorded(
  const CheckLogRecord & begin, const std::string & op_id, LoggedCommand command,
  const std::function<ExecutionStop(LoggedStage &)> & action)
{
  if (!recorder_.write(begin, op_id)) {
    return ExecutionStop::RECORD_FAILED;
  }
  // 还没有调用时出错，会使系统停止受理，这条命令就是被停止受理拦下的。
  LoggedStage stage = LoggedStage::NOT_SENT_STOPPED;
  ExecutionStop stop = ExecutionStop::COMPLETED;
  try {
    stop = action(stage);
  } catch (...) {
    // 写不进也照样抛出：异常先发现，由它作首个原因；写入失败已经锁存。
    recorder_.write(make_send_stage_record(op_id, command, stage), op_id);
    throw;
  }
  const bool is_written = recorder_.write(make_send_stage_record(op_id, command, stage), op_id);
  // 看到关闭请求时原因不变，剩下的命令才会记为被关闭拦截（04 第 4.7 节）。
  if (!is_written && stop == ExecutionStop::COMPLETED) {
    return ExecutionStop::RECORD_FAILED;
  }
  return stop;
}

ExecutionStop CommandExecutor::run(
  const ResolvedNav & command, CommandProgress & progress, ExecutionReport & report)
{
  const NavGoal & goal = command.goal;
  return run_recorded(
    make_send_begin_record(command), goal.op_id, LoggedCommand::SEND_NAV,
    [&](LoggedStage & stage) {
      return send_goal(
        goal.op_id, [this, &goal]() {return amr_driver_.check_server(goal.amr_id);},
        [this, &goal]() {return amr_driver_.send_nav(goal);}, stage, progress, report);
    });
}

ExecutionStop CommandExecutor::run(
  const ResolvedStationOp & command, CommandProgress & progress, ExecutionReport & report)
{
  const StationGoal & goal = command.goal;
  return run_recorded(
    make_send_begin_record(command), goal.op_id, LoggedCommand::SEND_STATION_OP,
    [&](LoggedStage & stage) {
      return send_goal(
        goal.op_id, [this, &goal]() {return station_driver_.check_server(goal.station_id);},
        [this, &goal]() {return station_driver_.send_op(goal);}, stage, progress, report);
    });
}

std::optional<UnsentReason> CommandExecutor::find_call_block() const
{
  // 次序不能换：正在关闭时上下文失效是正常的，不能算程序自身错误（04 第 4.7 节）。
  if (is_shutdown_requested_()) {
    return UnsentReason::SHUTDOWN_BLOCKED;
  }
  if (!is_context_valid_()) {
    return UnsentReason::STOP_BLOCKED;
  }
  return std::nullopt;
}

ExecutionStop CommandExecutor::send_goal(
  const std::string & op_id, const std::function<ServerCheck()> & check_server,
  const std::function<SendCall()> & send, LoggedStage & stage, CommandProgress & progress,
  ExecutionReport & report)
{
  // 放在可用性检查之前：上下文失效时检查只会得到“不可用”，会错误地代投失败（04 第 4.6 节）。
  const std::optional<UnsentReason> block = find_call_block();
  if (block.has_value()) {
    return stop_before_call(block.value(), op_id, stage);
  }
  const ServerCheck check = check_server();
  // 检查期间也可能提出关闭。这时既不发送，也不代投失败（04 第 4.7 节）。
  if (is_shutdown_requested_()) {
    stage = LoggedStage::NOT_SENT_SHUTDOWN;
    return ExecutionStop::SHUTDOWN_REQUESTED;
  }
  if (check != ServerCheck::READY) {
    stage = LoggedStage::NOT_SENT_UNAVAILABLE;
    records_.record_unsent(op_id, UnsentReason::SERVER_UNAVAILABLE);
    queue_.push(SubstituteFailure{op_id, "外壳：动作服务器不可用，目标未发送"});
    progress = CommandProgress::FAILURE_QUEUED;
    const std::string cause =
      check == ServerCheck::CHECK_FAILED ? "可用性检查报错" : "动作服务器不可用";
    report.logs.push_back(
      WriteLog{LogLevel::WARNING, "操作 " + op_id + "：" + cause + "，目标未发送"});
    return ExecutionStop::COMPLETED;
  }

  // 登记和置位都在调用之前：发送中途抛出异常时，不能再说“确认没有发出”。
  records_.mark_send_called(op_id);
  stage = LoggedStage::CALL_EXCEPTION;
  progress = CommandProgress::RESULT_UNKNOWN;
  report.has_device_call = true;
  try {
    return call_send(op_id, send, stage, progress, report);
  } catch (...) {
    // 异常会让系统停止受理，而这个目标可能没有启动受理计时，以后不会再有到期来报警，
    // 在这里补报（04 第 4.5 节）。已经报过的不会重复。异常原样传给调用方。
    collect(records_.report_send_interrupted(op_id), report);
    throw;
  }
}

ExecutionStop CommandExecutor::call_send(
  const std::string & op_id, const std::function<SendCall()> & send, LoggedStage & stage,
  CommandProgress & progress, ExecutionReport & report)
{
  switch (send()) {
    case SendCall::CALLED:
      stage = LoggedStage::CALLED;
      progress = CommandProgress::CALLED;
      // 先记下再计时：启动计时抛出异常时，发送也已经正常返回过。
      records_.mark_send_returned(op_id);
      // 立即开始计时，不等整批结束：后面的命令可能抛出异常，而这个目标的
      // 等待受理报警在停止受理之后仍要照常（04 第 4.6 节）。
      // 发送是异步的，调用立即返回，所以与从调用时开始计时的差别可以忽略（04 第 4.5 节）。
      response_timers_.start(op_id);
      return ExecutionStop::COMPLETED;
    case SendCall::CALL_FAILED:
      stage = LoggedStage::CALL_FAILED;
      collect(records_.report_send_call_failed(op_id), report);
      return ExecutionStop::COMPLETED;
    case SendCall::CONTEXT_CLOSED:
      stage = LoggedStage::CONTEXT_CLOSED;
      return stop_on_closed_context(op_id);
  }
  throw std::logic_error("驱动返回了没有定义的发送结果，操作 " + op_id);
}

ExecutionStop CommandExecutor::run(
  const core::CancelNav & command, CommandProgress & progress, ExecutionReport & report)
{
  const std::string & op_id = command.op_id;
  return run_recorded(
    make_cancel_begin_record(op_id, CancelSource::COMMAND, records_.find(op_id)),
    op_id, LoggedCommand::CANCEL_NAV,
    [&](LoggedStage & stage) {
      const std::vector<ShellAction> actions = records_.request_cancel(op_id);
      collect(actions, report);
      const bool is_cancel_needed =
      !actions.empty() && std::holds_alternative<CancelGoal>(actions.front());
      if (is_cancel_needed) {
        return call_cancel(op_id, stage, progress, report);
      }
      const bool is_waiting = records_.find(op_id).value().stage == SendStage::WAITING_ACCEPT;
      stage = is_waiting ? LoggedStage::INTENT_ONLY : LoggedStage::NO_TARGET;
      progress = CommandProgress::NO_CALL_NEEDED;
      return ExecutionStop::COMPLETED;
    });
}

ExecutionStop CommandExecutor::send_deferred_cancel(
  const std::string & op_id, CommandProgress & progress, ExecutionReport & report)
{
  return run_recorded(
    make_cancel_begin_record(op_id, CancelSource::DEFERRED, records_.find(op_id)),
    op_id, LoggedCommand::CANCEL_NAV,
    [&](LoggedStage & stage) {return call_cancel(op_id, stage, progress, report);});
}

ExecutionStop CommandExecutor::call_cancel(
  const std::string & op_id, LoggedStage & stage, CommandProgress & progress,
  ExecutionReport & report)
{
  // 调用方检查过关闭之后还写了开始发送记录，这期间可能提出关闭。生效之后不取消在途目标
  // （04 第 4.7 节）。
  const std::optional<UnsentReason> block = find_call_block();
  if (block.has_value()) {
    // 取消没有发出：先撤掉“已尝试”，否则会一直等不存在的回包。
    records_.withdraw_cancel_attempt(op_id, block.value());
    return stop_before_call(block.value(), op_id, stage);
  }
  stage = LoggedStage::CALL_EXCEPTION;
  progress = CommandProgress::RESULT_UNKNOWN;
  report.has_device_call = true;
  switch (amr_driver_.cancel_nav(op_id)) {
    case SendCall::CALLED:
      stage = LoggedStage::CALLED;
      progress = CommandProgress::CALLED;
      return ExecutionStop::COMPLETED;
    case SendCall::CALL_FAILED:
      stage = LoggedStage::CALL_FAILED;
      collect(records_.report_cancel_call_failed(op_id), report);
      return ExecutionStop::COMPLETED;
    case SendCall::CONTEXT_CLOSED:
      stage = LoggedStage::CONTEXT_CLOSED;
      // 同样是调用报错，不登记的话，核实清单会写成“已调用、还没有回包”。
      collect(records_.report_cancel_call_failed(op_id), report);
      return stop_on_closed_context(op_id);
  }
  throw std::logic_error("驱动返回了没有定义的取消结果，操作 " + op_id);
}

ExecutionStop CommandExecutor::run(
  const core::StartTimer & command, CommandProgress & progress, ExecutionReport & report)
{
  progress = CommandProgress::RESULT_UNKNOWN;
  report.has_timer_started = true;
  timers_.start(command);
  progress = CommandProgress::CALLED;
  return ExecutionStop::COMPLETED;
}

ExecutionStop CommandExecutor::run(
  const core::CancelTimer & command, CommandProgress & progress, ExecutionReport &)
{
  progress = CommandProgress::RESULT_UNKNOWN;
  timers_.cancel(command.timer_id);
  progress = CommandProgress::CALLED;
  return ExecutionStop::COMPLETED;
}

ExecutionStop CommandExecutor::run(
  const core::RaiseAlarm &, CommandProgress & progress, ExecutionReport &)
{
  // 开头已经收集，这里没有要做的事。
  progress = CommandProgress::NO_CALL_NEEDED;
  return ExecutionStop::COMPLETED;
}

ExecutionStop CommandExecutor::stop_on_closed_context(const std::string & op_id) const
{
  if (is_shutdown_requested_()) {
    return ExecutionStop::SHUTDOWN_REQUESTED;
  }
  throw_context_closed(op_id);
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
