// 处理路径和停止受理的实现。

#include "wcs_server/event_processor.hpp"

#include <cstddef>
#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "wcs_server/check_log_snapshot.hpp"
#include "wcs_server/public_codes.hpp"
#include "wcs_server/status_view.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 把执行报告中的报警和日志移到处理报告，只留一份，避免发布两次。
void take_outputs(ProcessingReport & report)
{
  if (!report.execution.has_value()) {
    return;
  }
  ExecutionReport & execution = report.execution.value();
  report.shell_alarms.insert(
    report.shell_alarms.end(), execution.shell_alarms.begin(), execution.shell_alarms.end());
  report.logs.insert(report.logs.end(), execution.logs.begin(), execution.logs.end());
  execution.shell_alarms.clear();
  execution.logs.clear();
}

/// 记下看到关闭请求的位置，只记第一次。
/// 执行报告中的报警要先用 take_outputs 合并进来，否则条数会少。
void mark_shutdown_seen(ProcessingReport & report)
{
  if (!report.shutdown_seen_at.has_value()) {
    report.shutdown_seen_at = report.shell_alarms.size();
  }
}

/// 内核发现程序错误后立即结束处理，所以出错的原因在最后一条事件记录里。
std::string describe_program_error(const core::HandleResult & result)
{
  if (result.changes.events.empty()) {
    return "内核没有给出原因";
  }
  return result.changes.events.back().reason;
}

std::string describe_violations(const std::vector<core::InvariantViolation> & violations)
{
  return "共 " + std::to_string(violations.size()) + " 条违反，第一条：" +
         core::describe_violation(violations.front());
}

/// 写出内核原来的应答，供日志和停止受理报警使用。没有应答时返回空串。
std::string describe_kernel_reply(const ProcessingReport & report)
{
  if (!report.result.has_value() || !report.result.value().reply.has_value()) {
    return "";
  }
  const core::Reply & reply = report.result.value().reply.value();
  std::string text =
    std::string("内核原来的应答：") + (reply.accepted ? "接受" : "不接受");
  if (reply.order_id.has_value()) {
    text += "，订单号 " + reply.order_id.value();
  }
  const std::string reason(core::reply_reason_text(reply.reason));
  if (!reason.empty()) {
    text += "，原因“" + reason + "”";
  }
  return text;
}

/// 内核的应答能不能按 05 第 1.3 节写给调用方。
/// @return 不能时返回原因，能时返回 std::nullopt
std::optional<std::string> find_reply_problem(
  const std::optional<core::Reply> & reply, bool is_submit)
{
  const std::string prefix = "内核应答无法对外表达：";
  if (!reply.has_value()) {
    return prefix + "没有应答";
  }
  if (!public_reason_code(reply.value().reason).has_value()) {
    return prefix + "原因没有对外代码，取值 " +
           std::to_string(static_cast<int>(reply.value().reason));
  }
  if (is_submit && reply.value().accepted && reply.value().order_id.value_or("").empty()) {
    return prefix + "提交被接受却没有订单号";
  }
  return std::nullopt;
}

/// 记下请求涉及的编号，供停止原因使用。调用方给的编号可能是错的，只记与处理前的内核状态
/// 对得上的；与请求有没有被接受无关：因其他条件被拒绝的请求，编号照样可能是对的。
/// 内核状态自己也可能已经损坏，所以还要核对操作确实属于这张订单或这台车。
/// 提交的订单这时还没有编号，由调用方从内核的应答中取。
void take_request_ids(
  const core::Event & request, const core::CoreStateCopy & before, std::string & order_id,
  std::string & op_id)
{
  if (std::holds_alternative<core::CancelRequested>(request)) {
    const core::CancelRequested & cancel = std::get<core::CancelRequested>(request);
    if (before.orders.count(cancel.order_id) > 0) {
      order_id = cancel.order_id;
    }
  } else if (std::holds_alternative<core::ResolveRequested>(request)) {
    const core::ResolveRequested & resolve = std::get<core::ResolveRequested>(request);
    const auto order = before.orders.find(resolve.order_id);
    if (order != before.orders.end()) {
      order_id = resolve.order_id;
      const auto operation = before.operations.find(resolve.active_op_id);
      if (order->second.active_op_id == resolve.active_op_id &&
        operation != before.operations.end() &&
        operation->second.order_id == resolve.order_id)
      {
        op_id = resolve.active_op_id;
      }
    }
  } else if (std::holds_alternative<core::ReleaseAmrRequested>(request)) {
    const core::ReleaseAmrRequested & release = std::get<core::ReleaseAmrRequested>(request);
    const auto vehicle = before.vehicles.find(release.amr_id);
    if (vehicle != before.vehicles.end() &&
      vehicle->second.quarantine_op_id == release.quarantine_op_id &&
      !find_quarantine_op_problem(before, release.amr_id, release.quarantine_op_id).has_value())
    {
      op_id = release.quarantine_op_id;
    }
  }
}

/// 驱动回调异常的停止原因。record 是外壳为这个操作保存的记录，没有登记过时为空，
/// 这时不写操作号：它不能核实（04 第 4.6 节）。
std::string describe_callback_failure(
  const CallbackFailure & failure, const std::optional<OperationRecord> & record)
{
  std::string text =
    "回调“" + describe_callback(failure.kind) + "”抛出异常：" + failure.reason;
  if (record.has_value()) {
    text += "；操作 " + record.value().op_id + "，订单 " + record.value().order_id;
  }
  if (!failure.is_fact_queued) {
    text += "；这条事实没有入队，可能缺失";
  }
  return text;
}

/// 这条命令是否确实没有执行。预检之前就停下时没有执行报告，整批都没有执行。
bool is_not_called(const ProcessingReport & report, std::size_t index)
{
  return !report.execution.has_value() ||
         report.execution.value().progress.at(index) == CommandProgress::NOT_CALLED;
}

}  // namespace

EventProcessor::EventProcessor(
  KernelGateway & kernel, OperationRecords & records, BusinessTimers & timers,
  CommandExecutor & executor, CheckRecorder & recorder, StopState & stop_state,
  DeviceObservations & observations, const std::function<bool()> & is_shutdown_requested)
: kernel_(kernel),
  records_(records),
  timers_(timers),
  executor_(executor),
  recorder_(recorder),
  stop_state_(stop_state),
  observations_(observations),
  is_shutdown_requested_(is_shutdown_requested)
{
}

// ---------- 五个入口 ----------

ProcessingReport EventProcessor::handle_fact(const ShellFact & fact)
{
  // 输入的名称和操作号由各个 process 填写。
  return run_guarded(
    "", "", [this, &fact](Attempt & attempt) {
      std::visit([this, &attempt](const auto & concrete) {process(concrete, attempt);}, fact);
      // 一轮结束的标记每轮都有，没有可记录的内容，不写日志。
      if (attempt.report.outcome == ProcessingOutcome::RECORDED_ONLY &&
      !std::holds_alternative<PollRoundEnded>(fact))
      {
        attempt.report.logs.push_back(
          WriteLog{LogLevel::INFO, "系统已停止受理，只记录：" + attempt.input});
      }
    });
}

ProcessingReport EventProcessor::handle_request(const core::Event & request)
{
  return run_guarded(
    core::describe_event(request), "", [this, &request](Attempt & attempt) {
      attempt.is_request = true;
      if (stop_state_.is_stopped()) {
        attempt.report.logs.push_back(
          WriteLog{LogLevel::INFO, "系统已停止受理，本次请求未处理：" + attempt.input});
        return;
      }
      run_event(request, attempt);
    });
}

ProcessingReport EventProcessor::handle_response_timeout(const std::string & op_id)
{
  return run_guarded(
    "等待受理的计时到期 " + op_id, op_id, [this, &op_id](Attempt & attempt) {
      attempt.step = "复查操作记录";
      apply(records_.check_response_pending(op_id), attempt);
    });
}

ProcessingReport EventProcessor::report_problems(
  StopTrigger trigger, const std::string & input, const std::string & step,
  const std::vector<std::string> & problems)
{
  return run_guarded(
    input, "", [this, trigger, &step, &problems](Attempt & attempt) {
      attempt.is_reporting = true;
      attempt.step = step;
      if (!stop_state_.is_stopped()) {
        // 上一次可能记下了文字，却没有来得及停止受理。这样的不算报告过。
        reported_problems_.clear();
      }
      std::string reason;
      for (const std::string & problem : problems) {
        if (!reported_problems_.insert(problem).second) {
          continue;  // 以前报告过，或本次已经写过
        }
        reason += (reason.empty() ? "" : "；") + problem;
      }
      if (!reason.empty()) {
        enter_stop(trigger, reason, attempt);
      }
    });
}

std::optional<ProcessingReport> EventProcessor::handle_callback_failure(
  const std::optional<CallbackFailure> & failure)
{
  if (!recorder_.has_failure() && !record_failure_.has_value() && !failure.has_value()) {
    return std::nullopt;
  }
  return run_guarded(
    "驱动回调", "", [this, &failure](Attempt & attempt) {
      attempt.is_reporting = true;
      // 先处理写入失败：同一个回调中它先发生，首个原因是它（04 第 4.6 节）。
      attempt.step = "写核对日志";
      stop_on_record_failure(attempt);
      if (failure.has_value()) {
        attempt.step = describe_callback(failure.value().kind);
        attempt.op_id = failure.value().op_id;
        const std::string reason =
        describe_callback_failure(failure.value(), records_.find(attempt.op_id));
        enter_stop(StopTrigger::STEP_THREW, reason, attempt);
      }
    });
}

const UnfinishedWork & EventProcessor::unfinished_work() const
{
  return unfinished_work_;
}

ProcessingReport EventProcessor::run_guarded(
  const std::string & input, const std::string & op_id,
  const std::function<void(Attempt &)> & work)
{
  Attempt attempt;
  attempt.input = input;
  attempt.op_id = op_id;
  if (stop_state_.is_stopped()) {
    attempt.report.outcome = ProcessingOutcome::RECORDED_ONLY;
  }
  try {
    work(attempt);
  } catch (const std::exception & error) {
    if (attempt.is_reporting && !stop_state_.is_stopped()) {
      throw;  // 首个原因是正在登记的那个错误，不能换成这个异常。由调用方重做
    }
    enter_stop(StopTrigger::STEP_THREW, error.what(), attempt);
  } catch (...) {
    enter_stop(StopTrigger::STEP_THREW, "抛出的不是标准异常", attempt);
  }
  // 放在处理异常之后：两者同时出现时，首个原因是先发现的异常（04 第 4.6 节）。
  // 关闭拦截之后、补发取消时和写订单快照时的写入失败也在这里处理。
  stop_on_record_failure(attempt);
  // 放在处理写入失败之后：那时才能确定这次处理有没有进入停止受理。
  keep_unfinished_work(attempt);
  // 被停止受理或关闭覆盖的内核应答不再对外给出，只留在日志中（05 第 1.3 节）。
  const std::string kernel_reply = describe_kernel_reply(attempt.report);
  if (attempt.report.outcome != ProcessingOutcome::COMPLETED && !kernel_reply.empty()) {
    attempt.report.logs.push_back(WriteLog{LogLevel::WARNING, kernel_reply});
  }
  return attempt.report;
}

void EventProcessor::keep_unfinished_work(const Attempt & attempt)
{
  const ProcessingReport & report = attempt.report;
  // 已经开始调用内核的不算没有交出，即使内核抛出异常（04 第 4.7 节）。
  if (attempt.event.has_value() && !report.is_handle_called) {
    unfinished_work_.events_not_handed.push_back(attempt.event.value());
  }
  if (report.outcome == ProcessingOutcome::SHUTDOWN_BLOCKED && report.result.has_value()) {
    unfinished_work_.blocked_result = report.result;
  }
}

void EventProcessor::keep_late_result(
  const std::variant<NavResultReceived, StationResultReceived> & result,
  ProcessingReport & report)
{
  LateResult late;
  late.is_after_stop = stop_state_.is_stopped();
  late.is_after_shutdown = is_shutdown_requested_();
  if (late.is_after_shutdown) {
    // 这个结果可能引起报警，关闭通知要排在它前面（05 第 1.3 节）。
    mark_shutdown_seen(report);
  }
  if (late.is_after_stop || late.is_after_shutdown) {
    late.result = result;
    unfinished_work_.late_results.push_back(late);
  }
}

// ---------- 各种事实 ----------

void EventProcessor::process(const GoalAccepted & fact, Attempt & attempt)
{
  attempt.input = "收到受理 " + fact.op_id;
  attempt.op_id = fact.op_id;
  attempt.step = "更新操作记录";
  apply(records_.handle_accepted(fact), attempt);
}

void EventProcessor::process(const GoalRejected & fact, Attempt & attempt)
{
  attempt.input = "收到拒绝受理 " + fact.op_id;
  attempt.op_id = fact.op_id;
  attempt.step = "更新操作记录";
  attempt.is_substitute = true;
  apply(records_.handle_rejected(fact), attempt);
}

void EventProcessor::process(const CancelReplied & fact, Attempt & attempt)
{
  attempt.input = "收到取消回包 " + fact.op_id;
  attempt.op_id = fact.op_id;
  attempt.step = "更新操作记录";
  apply(records_.handle_cancel_replied(fact), attempt);
}

void EventProcessor::process(const NavResultReceived & fact, Attempt & attempt)
{
  attempt.input = "收到导航结果 " + fact.op_id;
  attempt.op_id = fact.op_id;
  attempt.step = "更新操作记录";
  keep_late_result(fact, attempt.report);
  apply(records_.handle_nav_result(fact), attempt);
}

void EventProcessor::process(const StationResultReceived & fact, Attempt & attempt)
{
  attempt.input = "收到装卸结果 " + fact.op_id;
  attempt.op_id = fact.op_id;
  attempt.step = "更新操作记录";
  keep_late_result(fact, attempt.report);
  apply(records_.handle_station_result(fact), attempt);
}

void EventProcessor::process(const SubstituteFailure & fact, Attempt & attempt)
{
  attempt.input = "代投失败 " + fact.op_id;
  attempt.op_id = fact.op_id;
  attempt.step = "更新操作记录";
  attempt.is_substitute = true;
  apply(records_.handle_substitute_failure(fact), attempt);
}

void EventProcessor::process(const core::TimerFired & fact, Attempt & attempt)
{
  attempt.input = core::describe_event(fact);
  attempt.step = "核对定时器登记";
  if (stop_state_.is_stopped()) {
    // 登记不动：停止之后不启动也不作废定时器。
    // 没有别的记录会列出这次到期，所以留给核实清单；停止之前已经作废的不算。
    if (timers_.is_registered(fact.timer_id, fact.generation)) {
      attempt.event = fact;
    }
    return;
  }
  if (!timers_.take_expired(fact)) {
    attempt.report.logs.push_back(
      WriteLog{LogLevel::INFO, "定时器已经作废，不交给内核：" + attempt.input});
    return;
  }
  run_event(fact, attempt);
}

void EventProcessor::process(const core::DeviceOnline & fact, Attempt & attempt)
{
  attempt.input = core::describe_event(fact);
  if (stop_state_.is_stopped()) {
    observations_.record(fact);
    return;
  }
  run_event(fact, attempt);
}

void EventProcessor::process(const core::DeviceOffline & fact, Attempt & attempt)
{
  attempt.input = core::describe_event(fact);
  if (stop_state_.is_stopped()) {
    observations_.record(fact);
    return;
  }
  run_event(fact, attempt);
}

void EventProcessor::process(const core::DeviceReadyChanged & fact, Attempt & attempt)
{
  attempt.input = core::describe_event(fact);
  if (stop_state_.is_stopped()) {
    observations_.record(fact);
    return;
  }
  run_event(fact, attempt);
}

void EventProcessor::process(const PollRoundEnded &, Attempt & attempt)
{
  // 只是一个位置标记：处理到它时发布设备状态，由调用方完成，停止受理之后也照常。
  attempt.input = "一轮设备轮询结束";
}

// ---------- 动作的唯一出口 ----------

void EventProcessor::apply(const std::vector<ShellAction> & actions, Attempt & attempt)
{
  for (const ShellAction & action : actions) {
    if (std::holds_alternative<DeliverEvent>(action)) {
      // 停止之后不交给内核，也就不代投失败；发送阶段和原始结果已经记下（04 第 4.6 节）。
      if (!stop_state_.is_stopped()) {
        run_event(std::get<DeliverEvent>(action).event, attempt);
      }
    } else if (std::holds_alternative<CancelGoal>(action)) {
      cancel_goal(std::get<CancelGoal>(action).op_id, attempt);
    } else if (std::holds_alternative<RaiseShellAlarm>(action)) {
      attempt.report.shell_alarms.push_back(std::get<RaiseShellAlarm>(action));
    } else {
      attempt.report.logs.push_back(std::get<WriteLog>(action));
    }
  }
}

void EventProcessor::cancel_goal(const std::string & op_id, Attempt & attempt)
{
  attempt.step = "定向取消";
  ProcessingReport & report = attempt.report;
  const bool is_stopped = stop_state_.is_stopped();
  if (is_stopped || is_shutdown_requested_()) {
    if (!is_stopped) {
      mark_shutdown_seen(report);
    }
    // 两者同时成立时算停止受理拦截：停止受理优先于其他规则（04 第 4.6 节）。
    const UnsentReason reason =
      is_stopped ? UnsentReason::STOP_BLOCKED : UnsentReason::SHUTDOWN_BLOCKED;
    records_.withdraw_cancel_attempt(op_id, reason);
    write_blocked_pair(
      make_cancel_begin_record(op_id, CancelSource::DEFERRED, records_.find(op_id)), op_id,
      LoggedCommand::CANCEL_NAV, reason);
    report.logs.push_back(
      WriteLog{LogLevel::WARNING, "操作 " + op_id + "：系统已停止受理或正在关闭，定向取消未发出"});
    if (!is_stopped) {
      report.outcome = ProcessingOutcome::SHUTDOWN_BLOCKED;
    }
    return;
  }

  // 先放进处理报告再调用：驱动抛出异常时，报告仍能说明取消已经调用过。
  report.execution = ExecutionReport{};
  ExecutionReport & execution = report.execution.value();
  execution.progress = {CommandProgress::NOT_CALLED};
  execution.stop =
    executor_.send_deferred_cancel(op_id, execution.progress.front(), execution);
  execution.stopped_at = execution.stop == ExecutionStop::COMPLETED ? 1 : 0;
  take_outputs(report);
  if (execution.stop == ExecutionStop::RECORD_FAILED &&
    execution.progress.front() == CommandProgress::NOT_CALLED)
  {
    // 开始发送记录写不进，没有调用驱动：不能留下“已尝试”，否则会一直等不存在的回包。
    // 关闭复查拦下时同样没有调用，但执行方已经撤过，不能撤第二次。
    // 写不进会使系统停止受理，所以算停止受理拦截。
    records_.withdraw_cancel_attempt(op_id, UnsentReason::STOP_BLOCKED);
  }
  if (execution.stop == ExecutionStop::SHUTDOWN_REQUESTED) {
    mark_shutdown_seen(report);
    report.outcome = ProcessingOutcome::SHUTDOWN_BLOCKED;
  }
}

// ---------- 处理路径（04 第 4.6 节） ----------

void EventProcessor::run_event(const core::Event & event, Attempt & attempt)
{
  ProcessingReport & report = attempt.report;
  attempt.input = core::describe_event(event);
  attempt.event = event;

  attempt.step = "处理前复制状态";
  const core::CoreStateCopy before = kernel_.copy_state();

  // 调用内核之前的关闭检查点（04 第 4.7 节）。
  if (is_shutdown_requested_()) {
    mark_shutdown_seen(report);
    report.outcome = ProcessingOutcome::SHUTDOWN_BLOCKED;
    report.logs.push_back(
      WriteLog{LogLevel::WARNING, "系统正在关闭，已出队，未交内核：" + attempt.input});
    return;
  }

  if (attempt.is_request) {
    // 放在调用内核之前：之后停在任何一步，停止原因里都带得上编号。
    take_request_ids(event, before, attempt.order_id, attempt.op_id);
  }

  attempt.step = "内核处理";
  report.is_handle_called = true;
  report.result = kernel_.handle(event);
  const core::HandleResult & result = report.result.value();
  // 报警照常输出，不论后面停在哪一步，包括预检失败和中途停下（04 第 4.6、4.7 节）。
  for (const core::Command & command : result.commands) {
    if (std::holds_alternative<core::RaiseAlarm>(command)) {
      report.kernel_alarms.push_back(std::get<core::RaiseAlarm>(command));
    }
  }
  if (result.program_error) {
    // 内核状态已不可信，不再复制和检查：它们可能抛出异常，盖住首个原因。
    enter_stop(StopTrigger::PROGRAM_ERROR, describe_program_error(result), attempt);
    return;
  }
  if (attempt.is_substitute) {
    // 内核已经处理过代投。立即记下：后面的步骤抛出异常时，这件事也不变。
    records_.mark_substitute_handled(attempt.op_id);
  }

  attempt.step = "处理后复制状态";
  const core::CoreStateCopy after = kernel_.copy_state();

  attempt.step = "不变量检查";
  const std::vector<core::InvariantViolation> violations =
    kernel_.check(before, event, result, after);
  if (!violations.empty()) {
    enter_stop(
      StopTrigger::INVARIANT_VIOLATED, describe_violations(violations), attempt,
      ViolationScene{event, before, after, violations});
    return;
  }

  if (attempt.is_request) {
    // 放在执行命令之前：等生成应答时才发现，设备命令已经发出去了（04 第 4.6 节“整批预检”）。
    attempt.step = "核对内核应答";
    const std::optional<std::string> problem = find_reply_problem(
      result.reply, std::holds_alternative<core::OrderSubmitted>(event));
    if (problem.has_value()) {
      enter_stop(StopTrigger::BROKEN_ASSOCIATION, problem.value(), attempt);
      return;
    }
    if (std::holds_alternative<core::OrderSubmitted>(event)) {
      // 上面已核对有应答。没有创建订单时为空。
      attempt.order_id = result.reply.value().order_id.value_or("");
    }
  }

  run_commands(after, attempt);

  // 停止受理或有命令被关闭拦截的这一次不取样（04 第 8 节“取样时点”）。
  if (report.outcome == ProcessingOutcome::COMPLETED) {
    attempt.step = "写订单快照";
    recorder_.write(make_snapshot_record(event, result.changes, after), attempt.op_id);
  }
}

void EventProcessor::run_commands(const core::CoreStateCopy & after, Attempt & attempt)
{
  ProcessingReport & report = attempt.report;
  attempt.step = "整批预检和执行";
  report.execution = ExecutionReport{};
  ExecutionReport & execution = report.execution.value();
  executor_.execute(report.result.value().commands, after, execution);
  take_outputs(report);

  switch (execution.stop) {
    case ExecutionStop::COMPLETED:
      return;
    case ExecutionStop::PREFLIGHT_FAILED:
      enter_stop(
        execution.has_duplicate_goal ?
        StopTrigger::DUPLICATE_GOAL : StopTrigger::BROKEN_ASSOCIATION,
        execution.preflight_reason, attempt);
      return;
    case ExecutionStop::SHUTDOWN_REQUESTED: {
        mark_shutdown_seen(report);
        report.outcome = ProcessingOutcome::SHUTDOWN_BLOCKED;
        const std::vector<std::string> errors =
          record_blocked(UnsentReason::SHUTDOWN_BLOCKED, report);
        if (!errors.empty()) {
          throw std::logic_error(errors.front());  // 与通信关闭无关的错误，照旧停止受理
        }
        return;
      }
    case ExecutionStop::RECORD_FAILED:
      stop_on_record_failure(attempt);
      return;
    case ExecutionStop::INTERNAL_ERROR:
      break;  // 内部错误以异常抛出，不会正常返回
  }
  throw std::logic_error("命令执行正常返回，报告中却是内部错误");
}

// ---------- 停止受理 ----------

void EventProcessor::enter_stop(
  StopTrigger trigger, const std::string & reason, Attempt & attempt,
  const std::optional<ViolationScene> & scene)
{
  ProcessingReport & report = attempt.report;
  const bool is_first = !stop_state_.is_stopped();
  if (is_first) {
    report.outcome = ProcessingOutcome::STOPPED;
  }

  StopCause cause{trigger, reason, attempt.input, attempt.step, attempt.order_id, ""};
  const std::optional<OperationRecord> record = records_.find(attempt.op_id);
  if (record.has_value()) {
    cause.order_id = record.value().order_id;
    cause.op_id = record.value().op_id;
  }
  cause.kernel_reply = describe_kernel_reply(report);
  // 先让停止状态生效，再做其他事。下面再出错时，首个原因和报警都不会变。
  const std::vector<ShellAction> entry_actions = stop_state_.enter(cause, scene);

  // 执行中补发的等待受理报警排在停止受理报警之前。
  take_outputs(report);
  if (is_first) {
    for (const std::string & error : record_blocked(UnsentReason::STOP_BLOCKED, report)) {
      // 记录拦截时的错误不再走一遍停止流程，只追加日志。
      const StopCause later{
        StopTrigger::BROKEN_ASSOCIATION, error, attempt.input, "记录被拦截的命令", "", ""};
      apply(stop_state_.enter(later), attempt);
    }
  }
  apply(entry_actions, attempt);
}

void EventProcessor::stop_on_record_failure(Attempt & attempt)
{
  if (!record_failure_.has_value()) {
    record_failure_ = recorder_.take_failure();
  }
  if (!record_failure_.has_value()) {
    return;
  }
  // 现场指没有写进去的那条记录，它的操作号可能与当前输入的不同。
  attempt.op_id = record_failure_.value().op_id;
  enter_stop(
    StopTrigger::CHECK_LOG_FAILED, "记录种类 " + record_failure_.value().kind, attempt);
  record_failure_.reset();  // 登记成了才清除，中途出错的下一次重做
}

std::vector<std::string> EventProcessor::record_blocked(
  UnsentReason reason, const ProcessingReport & report)
{
  std::vector<std::string> errors;
  if (!report.result.has_value()) {
    return errors;  // 没有内核结果，也就没有命令
  }
  const core::HandleResult & result = report.result.value();
  // 没有执行报告时，一条记录也没有写过。
  const std::size_t recorded_count =
    report.execution.has_value() ? report.execution.value().recorded_count : 0;
  for (std::size_t index = 0; index < result.commands.size(); ++index) {
    if (!is_not_called(report, index)) {
      continue;
    }
    const core::Command & command = result.commands.at(index);
    try {
      register_blocked(command, reason, result);
    } catch (const std::exception & error) {
      errors.push_back(error.what());
    }
    if (index >= recorded_count) {
      write_blocked(command, reason);
    }
  }
  return errors;
}

void EventProcessor::register_blocked(
  const core::Command & command, UnsentReason reason, const core::HandleResult & result)
{
  if (std::holds_alternative<core::SendNav>(command)) {
    record_blocked_goal(std::get<core::SendNav>(command).op_id, reason, result);
  } else if (std::holds_alternative<core::SendStationOp>(command)) {
    record_blocked_goal(std::get<core::SendStationOp>(command).op_id, reason, result);
  } else if (std::holds_alternative<core::CancelNav>(command)) {
    records_.record_blocked_cancel(std::get<core::CancelNav>(command).op_id, reason);
  }
  // 定时器和报警不按操作记录，执行报告已经说明有没有调用。
}

void EventProcessor::record_blocked_goal(
  const std::string & op_id, UnsentReason reason, const core::HandleResult & result)
{
  const std::optional<OperationRecord> record = records_.find(op_id);
  if (!record.has_value()) {
    // 执行之前停下的一批还没有登记过。处理后的状态这时可能没有，所以从变更集中取。
    const auto operation = result.changes.operations.find(op_id);
    if (operation == result.changes.operations.end()) {
      throw std::logic_error("变更集中没有操作 " + op_id + "，无法登记没有发出的目标");
    }
    records_.register_operation(operation->second);
  } else if (record.value().stage != SendStage::NOT_SENT) {
    return;  // 重复的目标命令：原来那次已经发出过，记录不变（04 第 4.6 节）
  }
  records_.record_unsent(op_id, reason);
}

void EventProcessor::write_blocked(const core::Command & command, UnsentReason reason)
{
  if (std::holds_alternative<core::SendNav>(command)) {
    const core::SendNav & nav = std::get<core::SendNav>(command);
    write_blocked_pair(
      make_blocked_begin_record(nav, records_.find(nav.op_id)), nav.op_id,
      LoggedCommand::SEND_NAV, reason);
  } else if (std::holds_alternative<core::SendStationOp>(command)) {
    const core::SendStationOp & station = std::get<core::SendStationOp>(command);
    write_blocked_pair(
      make_blocked_begin_record(station, records_.find(station.op_id)), station.op_id,
      LoggedCommand::SEND_STATION_OP, reason);
  } else if (std::holds_alternative<core::CancelNav>(command)) {
    const std::string & op_id = std::get<core::CancelNav>(command).op_id;
    write_blocked_pair(
      make_cancel_begin_record(op_id, CancelSource::COMMAND, records_.find(op_id)), op_id,
      LoggedCommand::CANCEL_NAV, reason);
  }
}

void EventProcessor::write_blocked_pair(
  const CheckLogRecord & begin, const std::string & op_id, LoggedCommand command,
  UnsentReason reason)
{
  const LoggedStage stage = reason == UnsentReason::STOP_BLOCKED ?
    LoggedStage::NOT_SENT_STOPPED : LoggedStage::NOT_SENT_SHUTDOWN;
  recorder_.write(begin, op_id);
  recorder_.write(make_send_stage_record(op_id, command, stage), op_id);
}

}  // namespace server
}  // namespace wcs
