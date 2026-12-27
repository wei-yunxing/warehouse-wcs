// 处理路径和进入停止受理的测试（04 第 4.6、4.7 节）。

#include <gtest/gtest.h>

#include <cstddef>
#include <functional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/command_executor.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"

using wcs::core::CancelNav;
using wcs::core::CancelRequested;
using wcs::core::HandleResult;
using wcs::core::InvariantViolation;
using wcs::core::OpType;
using wcs::core::OrderState;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::core::StartTimer;
using wcs::core::TimerFired;
using wcs::core::VehicleState;
using wcs::server::ActionStatus;
using wcs::server::CommandProgress;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecord;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::SendCall;
using wcs::server::SendStage;
using wcs::server::ServerCheck;
using wcs::server::StationResultReceived;
using wcs::server::StopCause;
using wcs::server::StopTrigger;
using wcs::server::UnsentReason;

namespace
{

const char * const NAV_1_CALL = "nav ORD-000001-01-NAV_SOURCE ORD-000001 robot1 station_1";
const char * const NAV_2_CALL = "nav ORD-000002-01-NAV_SOURCE ORD-000002 robot2 station_3";
const char * const CANCEL_1_CALL = "cancel ORD-000001-01-NAV_SOURCE";
const char * const CANCEL_TIMER = "cancel-ORD-000001";

const SendNav SEND_NAV_2{NAV_2, "robot2", "station_3"};
const SendStationOp SEND_EXTRA_LOAD{EXTRA_LOAD, "station_3", "robot2", OpType::LOAD, "cargo_2"};

void throw_injected()
{
  throw std::runtime_error("注入的内部错误");
}

/// 三种要用到通信上下文的发送，都属于订单 1 的导航。
struct ContextCase
{
  std::string name;
  std::string call;  // 这次发送对驱动的调用
  std::function<void(Bench &)> prepare;
  std::function<ProcessingReport(Bench &)> act;
};

const std::vector<ContextCase> CONTEXT_CASES = {
  {"发送目标", NAV_1_CALL, bring_up, [](Bench & bench) {return submit(bench, 1);}},
  {"批内的取消", CANCEL_1_CALL, accept_order, [](Bench & bench) {
      return bench.processor.handle_request(CancelRequested{ORDER_1});
    }},
  {"迟到受理后的取消", CANCEL_1_CALL, [](Bench & bench) {
      start_order(bench);
      bench.processor.handle_request(CancelRequested{ORDER_1});
    }, [](Bench & bench) {return bench.processor.handle_fact(GoalAccepted{NAV_1});}}};

/// 这次发送没有调用：没有代投，操作记录写明原因；取消不算尝试过，原导航仍是已受理。
void expect_unsent(const Bench & bench, const ContextCase & context_case, UnsentReason reason)
{
  EXPECT_TRUE(port_calls(bench).empty());
  EXPECT_TRUE(bench.queue.is_empty());
  const OperationRecord record = record_of(bench, NAV_1);
  if (context_case.call == NAV_1_CALL) {
    EXPECT_EQ(record.stage, SendStage::NOT_SENT);
    EXPECT_EQ(record.unsent_reason, reason);
    return;
  }
  EXPECT_EQ(record.stage, SendStage::ACCEPTED);
  EXPECT_TRUE(record.has_cancel_intent);
  EXPECT_FALSE(record.is_cancel_attempted);
  EXPECT_EQ(record.unsent_cancel_reason, reason);
}

/// 系统恰好在这一次处理中停止，条件相符，停止受理报警只有一条且在最后。
void expect_stopped(const Bench & bench, const ProcessingReport & report, StopTrigger trigger)
{
  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  ASSERT_TRUE(bench.stop_state.is_stopped());
  EXPECT_EQ(bench.stop_state.first_cause().value().trigger, trigger);
  const Lines alarms = alarm_lines(report);
  ASSERT_FALSE(alarms.empty());
  EXPECT_EQ(alarms.back().rfind("stopped ", 0), 0u);
  for (std::size_t index = 0; index + 1 < alarms.size(); ++index) {
    EXPECT_NE(alarms.at(index).rfind("stopped ", 0), 0u);
  }
}

}  // namespace

// ---------- 正常路径 ----------

TEST(EventProcessor, NormalEvent_StepsInOrder)
{
  Bench bench;
  bring_up(bench);

  const ProcessingReport report = submit(bench, 1);

  EXPECT_EQ(
    bench.script.calls,
    (Lines{
    "copy before", "handle OrderSubmitted", "copy after", "check", "check robot1", NAV_1_CALL,
    "response ORD-000001-01-NAV_SOURCE"}));
  EXPECT_EQ(report.outcome, ProcessingOutcome::COMPLETED);
  EXPECT_TRUE(report.is_handle_called);
  EXPECT_EQ(report.result.value().reply.value().order_id, ORDER_1);
  EXPECT_EQ(
    report.execution.value().progress,
    (std::vector<CommandProgress>{CommandProgress::CALLED}));
  EXPECT_TRUE(report.kernel_alarms.empty());
  EXPECT_TRUE(report.shell_alarms.empty());
  EXPECT_TRUE(report.logs.empty());
  EXPECT_FALSE(report.shutdown_seen_at.has_value());
  EXPECT_FALSE(bench.stop_state.is_stopped());
}

TEST(EventProcessor, DeviceFacts_DeliveredToKernelOnce)
{
  Bench bench;
  start_order(bench);

  // 受理不是内核事件。
  const ProcessingReport accepted = bench.processor.handle_fact(GoalAccepted{NAV_1});
  EXPECT_EQ(accepted.outcome, ProcessingOutcome::COMPLETED);
  EXPECT_FALSE(accepted.is_handle_called);
  EXPECT_TRUE(bench.script.calls.empty());

  // 导航成功，内核按 T05 下发装货。
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  EXPECT_EQ(handle_count(bench), 1u);
  EXPECT_EQ(order_state(bench, ORDER_1), OrderState::LOADING);

  // 不符合契约的装卸结果只报警，不交给内核，也不停止受理。
  bench.processor.handle_fact(GoalAccepted{LOAD_1});
  bench.script.calls.clear();
  const ProcessingReport contract = bench.processor.handle_fact(
    StationResultReceived{LOAD_1, ActionStatus::ABORTED, false, 0, ""});
  EXPECT_EQ(contract.outcome, ProcessingOutcome::COMPLETED);
  EXPECT_EQ(alarm_lines(contract), (Lines{std::string("contract ") + LOAD_1}));
  EXPECT_TRUE(bench.script.calls.empty());

  // 没有登记的定时器不交给内核。
  bench.processor.handle_fact(TimerFired{"backoff-ORD-000001", 9});
  EXPECT_TRUE(bench.script.calls.empty());
}

TEST(EventProcessor, LateAcceptWithIntent_CancelSentOnce)
{
  Bench bench;
  start_order(bench);
  bench.processor.handle_request(CancelRequested{ORDER_1});
  EXPECT_EQ(port_calls(bench), (Lines{"timer cancel-ORD-000001 10s gen2"}));
  bench.script.calls.clear();

  const ProcessingReport report = bench.processor.handle_fact(GoalAccepted{NAV_1});

  EXPECT_EQ(bench.script.calls, (Lines{CANCEL_1_CALL}));
  EXPECT_EQ(report.outcome, ProcessingOutcome::COMPLETED);
  EXPECT_TRUE(report.execution.value().has_device_call);
  EXPECT_TRUE(record_of(bench, NAV_1).is_cancel_attempted);
  EXPECT_FALSE(record_of(bench, NAV_1).unsent_cancel_reason.has_value());
}

// 单条命令的通信异常、外部输入异常和内核报警都不进入停止受理。
TEST(EventProcessor, ExternalTrouble_NotStopped)
{
  Bench call_fails;
  bring_up(call_fails);
  call_fails.script.send_result = SendCall::CALL_FAILED;
  const ProcessingReport failed = submit(call_fails, 1);
  EXPECT_EQ(failed.outcome, ProcessingOutcome::COMPLETED);
  EXPECT_EQ(alarm_lines(failed), (Lines{std::string("pending ") + NAV_1}));
  EXPECT_FALSE(call_fails.stop_state.is_stopped());

  Bench not_ready;
  bring_up(not_ready);
  not_ready.script.check_result = ServerCheck::NOT_READY;
  EXPECT_EQ(submit(not_ready, 1).outcome, ProcessingOutcome::COMPLETED);
  EXPECT_FALSE(not_ready.stop_state.is_stopped());

  // 非法的导航结果：内核只给出 RaiseAlarm。
  Bench illegal;
  start_order(illegal);
  const ProcessingReport alarmed =
    illegal.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::UNKNOWN});
  EXPECT_EQ(alarmed.outcome, ProcessingOutcome::COMPLETED);
  EXPECT_EQ(alarmed.kernel_alarms.size(), 1u);
  EXPECT_FALSE(illegal.stop_state.is_stopped());
}

// ---------- 五种停止条件（04 第 4.6 节） ----------

TEST(StopTrigger, ProgramError_Stops)
{
  Bench bench;
  bring_up(bench);
  bench.kernel.change_result = [](HandleResult & result) {
      result.program_error = true;
      result.changes.events.back().reason = "注入的程序错误";
      result.commands.push_back(wcs::core::RaiseAlarm{"", "内核报警"});
    };

  const ProcessingReport report = submit(bench, 1);

  expect_stopped(bench, report, StopTrigger::PROGRAM_ERROR);
  const StopCause cause = bench.stop_state.first_cause().value();
  EXPECT_EQ(cause.reason, "注入的程序错误");
  EXPECT_EQ(cause.step, "内核处理");
  EXPECT_EQ(cause.input.rfind("OrderSubmitted", 0), 0u);
  // RaiseAlarm 照常输出，内核原来的应答保留给上层写日志。
  ASSERT_EQ(report.kernel_alarms.size(), 1u);
  EXPECT_EQ(report.kernel_alarms.front().reason, "内核报警");
  EXPECT_TRUE(report.result.value().reply.value().accepted);
}

TEST(EventProcessor, ProgramError_NoCopyAfterNoCheck)
{
  Bench bench;
  bring_up(bench);
  bench.kernel.change_result = [](HandleResult & result) {result.program_error = true;};

  submit(bench, 1);

  EXPECT_EQ(bench.script.calls, (Lines{"copy before", "handle OrderSubmitted"}));
}

TEST(StopTrigger, InvariantViolated_Stops)
{
  Bench bench;
  bring_up(bench);
  InvariantViolation violation;
  violation.subject = "ORD-000001";
  bench.kernel.check_result = std::vector<InvariantViolation>{violation, violation};

  const ProcessingReport report = submit(bench, 1);

  expect_stopped(bench, report, StopTrigger::INVARIANT_VIOLATED);
  EXPECT_EQ(bench.stop_state.first_cause().value().reason.rfind("共 2 条违反", 0), 0u);
  // 保存输入和前后状态，供复现。
  const auto & scene = bench.stop_state.violation_scene().value();
  EXPECT_TRUE(std::holds_alternative<wcs::core::OrderSubmitted>(scene.event));
  EXPECT_TRUE(scene.before.orders.empty());
  EXPECT_EQ(scene.after.orders.count(ORDER_1), 1u);
  EXPECT_EQ(scene.violations.size(), 2u);
}

TEST(StopTrigger, EachStepThrows_Stops)
{
  struct Sample
  {
    std::string line;
    std::string step;
    bool is_handle_called;
  };
  const std::vector<Sample> samples = {
    {"copy before", "处理前复制状态", false},
    {"handle OrderSubmitted", "内核处理", true},
    {"copy after", "处理后复制状态", true},
    {"check", "不变量检查", true},
    {NAV_1_CALL, "整批预检和执行", true}};
  for (const Sample & sample : samples) {
    SCOPED_TRACE(sample.line);
    Bench bench;
    bring_up(bench);
    on_line(bench, sample.line, throw_injected);

    const ProcessingReport report = submit(bench, 1);

    expect_stopped(bench, report, StopTrigger::STEP_THREW);
    EXPECT_EQ(bench.stop_state.first_cause().value().reason, "注入的内部错误");
    EXPECT_EQ(bench.stop_state.first_cause().value().step, sample.step);
    EXPECT_EQ(report.is_handle_called, sample.is_handle_called);
    EXPECT_EQ(bench.script.calls.back(), sample.line);
  }

  // 抛出的不是 std::exception 也不能逃出去。
  Bench bench;
  bring_up(bench);
  on_line(bench, "check", []() {throw 42;});
  expect_stopped(bench, submit(bench, 1), StopTrigger::STEP_THREW);
}

TEST(StopTrigger, RecordContradiction_Stops)
{
  // 外壳没有登记过的操作：不能核实，报警里不填操作号。
  Bench unknown;
  bring_up(unknown);
  const ProcessingReport first = unknown.processor.handle_fact(GoalAccepted{"ORD-000009-01-LOAD"});
  expect_stopped(unknown, first, StopTrigger::STEP_THREW);
  EXPECT_EQ(alarm_lines(first), (Lines{"stopped "}));

  // 已拒绝的目标又收到结果。
  Bench rejected;
  start_order(rejected);
  rejected.processor.handle_fact(GoalRejected{NAV_1});
  const ProcessingReport second =
    rejected.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  expect_stopped(rejected, second, StopTrigger::STEP_THREW);
  EXPECT_FALSE(second.is_handle_called);
  EXPECT_EQ(alarm_lines(second), (Lines{std::string("stopped ") + NAV_1}));
  EXPECT_EQ(second.shell_alarms.back().order_id, ORDER_1);
  EXPECT_EQ(record_of(rejected, NAV_1).stage, SendStage::REJECTED);
}

TEST(StopTrigger, DuplicateGoal_Stops)
{
  Bench bench;
  accept_order(bench);
  // 中间一条重复了订单 1 已受理的导航，前后两条都是新的。
  replace_batch(
    bench, {SEND_NAV_2, SendNav{NAV_1, "robot1", "station_1"}, SEND_EXTRA_LOAD,
      CancelNav{NAV_1}});

  const ProcessingReport report = submit(bench, 2);

  expect_stopped(bench, report, StopTrigger::DUPLICATE_GOAL);
  EXPECT_TRUE(port_calls(bench).empty());
  ASSERT_EQ(report.logs.size(), 1u);
  EXPECT_EQ(report.logs.front().text, "内核原来的应答：接受，订单号 ORD-000002");
  // 不重复的登记为停止拦截。
  for (const char * op_id : {NAV_2, EXTRA_LOAD}) {
    EXPECT_EQ(record_of(bench, op_id).stage, SendStage::NOT_SENT);
    EXPECT_EQ(record_of(bench, op_id).unsent_reason, UnsentReason::STOP_BLOCKED);
    EXPECT_EQ(record_of(bench, op_id).order_id, ORDER_2);
  }
  // 重复的那一条，原来的记录不变；同批的取消另记为未发出。
  const OperationRecord original = record_of(bench, NAV_1);
  EXPECT_EQ(original.stage, SendStage::ACCEPTED);
  EXPECT_FALSE(original.unsent_reason.has_value());
  EXPECT_EQ(original.unsent_cancel_reason, UnsentReason::STOP_BLOCKED);
  EXPECT_FALSE(original.is_cancel_attempted);
}

TEST(StopTrigger, MissingAssociation_Stops)
{
  Bench bench;
  bring_up(bench);
  bench.script.devices.erase("robot1");  // 驱动不认识内核分配的车

  const ProcessingReport report = submit(bench, 1);

  expect_stopped(bench, report, StopTrigger::BROKEN_ASSOCIATION);
  EXPECT_NE(
    bench.stop_state.first_cause().value().reason.find("驱动不认识车辆"), std::string::npos);
  EXPECT_TRUE(port_calls(bench).empty());
  EXPECT_EQ(record_of(bench, NAV_1).unsent_reason, UnsentReason::STOP_BLOCKED);
}

// 进入停止受理的过程中再出错：只进入一次，首个原因不变，其余命令照样记录。
TEST(StopTrigger, StopHandlingFails_FirstCauseKept)
{
  Bench bench;
  accept_order(bench);
  // 第 1 条让预检失败；记录拦截时，同一条又因外壳没有记录而抛出异常。
  replace_batch(bench, {CancelNav{"ORD-000009-01-NAV_SOURCE"}, SEND_EXTRA_LOAD});

  const ProcessingReport report = submit(bench, 2);

  expect_stopped(bench, report, StopTrigger::BROKEN_ASSOCIATION);
  EXPECT_NE(
    bench.stop_state.first_cause().value().reason.find("不存在，或不是导航"), std::string::npos);
  EXPECT_EQ(report.shell_alarms.size(), 1u);
  ASSERT_EQ(report.logs.size(), 2u);
  EXPECT_NE(report.logs.front().text.find("首个原因不变"), std::string::npos);
  EXPECT_EQ(report.logs.back().text, "内核原来的应答：接受，订单号 ORD-000002");
  EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::STOP_BLOCKED);
}

// ---------- 执行之前停下 ----------

TEST(EventProcessor, FailBeforeExecute_NoDeviceNoTimerCall)
{
  const std::vector<std::function<void(Bench &)>> failures = {
    [](Bench & bench) {
      bench.kernel.change_result = [](HandleResult & result) {result.program_error = true;};
    },
    [](Bench & bench) {on_line(bench, "copy after", throw_injected);},
    [](Bench & bench) {
      bench.kernel.check_result = std::vector<InvariantViolation>{InvariantViolation{}};
    },
    [](Bench & bench) {on_line(bench, "check", throw_injected);}};
  for (std::size_t index = 0; index < failures.size(); ++index) {
    SCOPED_TRACE(index);
    // T03 的目标。
    Bench goal;
    bring_up(goal);
    failures.at(index)(goal);
    EXPECT_EQ(submit(goal, 1).outcome, ProcessingOutcome::STOPPED);
    EXPECT_TRUE(port_calls(goal).empty());
    EXPECT_EQ(record_of(goal, NAV_1).stage, SendStage::NOT_SENT);
    EXPECT_EQ(record_of(goal, NAV_1).unsent_reason, UnsentReason::STOP_BLOCKED);

    // T08 的取消和取消超时。
    Bench cancel;
    accept_order(cancel);
    failures.at(index)(cancel);
    cancel.processor.handle_request(CancelRequested{ORDER_1});
    EXPECT_TRUE(port_calls(cancel).empty());
    EXPECT_FALSE(cancel.timers.is_registered(CANCEL_TIMER, 2));
    EXPECT_TRUE(record_of(cancel, NAV_1).has_cancel_intent);
    EXPECT_EQ(record_of(cancel, NAV_1).unsent_cancel_reason, UnsentReason::STOP_BLOCKED);
    EXPECT_FALSE(record_of(cancel, NAV_1).is_cancel_attempted);
    EXPECT_EQ(record_of(cancel, NAV_1).stage, SendStage::ACCEPTED);
  }
}

// ---------- 执行中途停下：停止拦截和关闭拦截 ----------

TEST(EventProcessor, ThrowsMidBatch_RestStopBlockedPendingAlarmFirst)
{
  Bench bench;
  accept_order(bench);
  replace_batch(
    bench, {SEND_NAV_2, SEND_EXTRA_LOAD, CancelNav{NAV_1}, StartTimer{CANCEL_TIMER, 5, 2}});
  on_line(bench, NAV_2_CALL, throw_injected);

  const ProcessingReport report = submit(bench, 2);

  expect_stopped(bench, report, StopTrigger::STEP_THREW);
  EXPECT_EQ(port_calls(bench), (Lines{"check robot2", NAV_2_CALL}));
  // 结果未知的目标补发等待受理报警，排在停止受理报警之前。
  EXPECT_EQ(alarm_lines(report), (Lines{std::string("pending ") + NAV_2, "stopped "}));
  EXPECT_TRUE(report.execution.value().has_device_call);
  EXPECT_EQ(record_of(bench, NAV_2).stage, SendStage::WAITING_ACCEPT);
  EXPECT_FALSE(record_of(bench, NAV_2).unsent_reason.has_value());
  EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::STOP_BLOCKED);
  EXPECT_EQ(record_of(bench, NAV_1).unsent_cancel_reason, UnsentReason::STOP_BLOCKED);
  EXPECT_FALSE(record_of(bench, NAV_1).is_cancel_attempted);
}

TEST(EventProcessor, ShutdownMidBatch_RestShutdownBlocked)
{
  Bench bench;
  accept_order(bench);
  replace_batch(
    bench, {SEND_NAV_2, SEND_EXTRA_LOAD, CancelNav{NAV_1}, StartTimer{CANCEL_TIMER, 5, 2}});
  on_line(bench, NAV_2_CALL, [&bench]() {bench.is_shutdown = true;});

  const ProcessingReport report = submit(bench, 2);

  EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
  EXPECT_TRUE(report.is_handle_called);
  EXPECT_FALSE(bench.stop_state.is_stopped());
  EXPECT_TRUE(report.shell_alarms.empty());
  EXPECT_EQ(
    port_calls(bench),
    (Lines{"check robot2", NAV_2_CALL, "response ORD-000002-01-NAV_SOURCE"}));
  EXPECT_FALSE(record_of(bench, NAV_2).unsent_reason.has_value());
  EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::SHUTDOWN_BLOCKED);
  EXPECT_TRUE(record_of(bench, NAV_1).has_cancel_intent);
  EXPECT_EQ(record_of(bench, NAV_1).unsent_cancel_reason, UnsentReason::SHUTDOWN_BLOCKED);
  EXPECT_FALSE(record_of(bench, NAV_1).is_cancel_attempted);
  EXPECT_FALSE(bench.timers.is_registered(CANCEL_TIMER, 2));
}

// 看到关闭请求时已有几条外壳报警；执行中产生的也算在内。
TEST(EventProcessor, ShutdownSeenAfterAlarm_PositionCountsAlarm)
{
  Bench bench;
  accept_order(bench);
  replace_batch(bench, {SEND_NAV_2, SEND_EXTRA_LOAD});
  bench.script.send_result = SendCall::CALL_FAILED;  // 第 1 条报警后继续
  on_line(bench, "check station_3", [&bench]() {bench.is_shutdown = true;});

  const ProcessingReport report = submit(bench, 2);

  EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
  EXPECT_EQ(alarm_lines(report), (Lines{std::string("pending ") + NAV_2}));
  EXPECT_EQ(report.shutdown_seen_at, 1u);
}

TEST(EventProcessor, ShutdownBeforeHandle_KernelNotCalled)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, "copy before", [&bench]() {bench.is_shutdown = true;});

  const ProcessingReport report = submit(bench, 1);

  EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
  EXPECT_FALSE(report.is_handle_called);
  EXPECT_FALSE(report.result.has_value());
  EXPECT_EQ(bench.script.calls, (Lines{"copy before"}));
  EXPECT_EQ(report.shutdown_seen_at, 0u);
  EXPECT_FALSE(bench.stop_state.is_stopped());
}

TEST(EventProcessor, ShutdownBeforeLateCancel_RecordedUnsent)
{
  Bench bench;
  start_order(bench);
  bench.processor.handle_request(CancelRequested{ORDER_1});
  bench.script.calls.clear();
  bench.is_shutdown = true;

  const ProcessingReport report = bench.processor.handle_fact(GoalAccepted{NAV_1});

  EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
  EXPECT_EQ(report.shutdown_seen_at, 0u);
  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_EQ(record_of(bench, NAV_1).unsent_cancel_reason, UnsentReason::SHUTDOWN_BLOCKED);
  EXPECT_FALSE(record_of(bench, NAV_1).is_cancel_attempted);
  EXPECT_EQ(record_of(bench, NAV_1).stage, SendStage::ACCEPTED);
}

// ---------- 通信上下文已关闭 ----------

TEST(EventProcessor, ContextClosed_StopsOnlyWithoutShutdown)
{
  for (const ContextCase & sample : CONTEXT_CASES) {
    SCOPED_TRACE(sample.name);
    Bench running;
    sample.prepare(running);
    running.script.send_result = SendCall::CONTEXT_CLOSED;
    expect_stopped(running, sample.act(running), StopTrigger::STEP_THREW);

    Bench closing;
    sample.prepare(closing);
    closing.script.send_result = SendCall::CONTEXT_CLOSED;
    on_line(closing, sample.call, [&closing]() {closing.is_shutdown = true;});
    const ProcessingReport report = sample.act(closing);
    EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
    EXPECT_EQ(report.shutdown_seen_at, 0u);
    EXPECT_FALSE(closing.stop_state.is_stopped());
    EXPECT_TRUE(report.shell_alarms.empty());
  }
}

TEST(EventProcessor, ContextInvalidBeforeCall_StopsNothingSent)
{
  for (const ContextCase & context_case : CONTEXT_CASES) {
    SCOPED_TRACE(context_case.name);
    Bench bench;
    context_case.prepare(bench);
    bench.script.calls.clear();
    bench.has_context = false;

    const ProcessingReport report = context_case.act(bench);

    expect_stopped(bench, report, StopTrigger::STEP_THREW);
    EXPECT_EQ(report.shell_alarms.size(), 1u);
    EXPECT_EQ(
      bench.stop_state.first_cause().value().reason,
      std::string("没有关闭请求，通信上下文却已关闭，操作 ") + NAV_1);
    EXPECT_FALSE(report.execution.value().has_device_call);
    expect_unsent(bench, context_case, UnsentReason::STOP_BLOCKED);
  }
}

// 写开始发送记录期间提出关闭：上下文失效是关闭的一部分，不停止受理（04 第 4.7 节）。
TEST(EventProcessor, ContextInvalidShutdownWhileWritingBegin_NotStopped)
{
  for (const ContextCase & context_case : CONTEXT_CASES) {
    SCOPED_TRACE(context_case.name);
    Bench bench;
    context_case.prepare(bench);
    bench.script.calls.clear();
    bench.has_context = false;
    bench.recorder = wcs::server::CheckRecorder{
      [&bench](const wcs::server::CheckLogRecord & record) {
        bench.is_shutdown = bench.is_shutdown || record.kind == "SEND_BEGIN";
        return bench.script.write_record(record);
      }};

    const ProcessingReport report = context_case.act(bench);

    EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
    EXPECT_EQ(report.shutdown_seen_at, 0u);
    EXPECT_FALSE(bench.stop_state.is_stopped());
    EXPECT_TRUE(report.shell_alarms.empty());
    EXPECT_FALSE(report.execution.value().has_device_call);
    expect_unsent(bench, context_case, UnsentReason::SHUTDOWN_BLOCKED);
  }
}

// ---------- 取消超时与拒绝的先后（03 第 7 节） ----------

TEST(EventProcessor, T09_QueuedRejectionBeforeCancelTimeout_CanceledWithoutQuarantine)
{
  Bench bench;
  start_order(bench);
  bench.processor.handle_request(CancelRequested{ORDER_1});
  ASSERT_EQ(order_state(bench, ORDER_1), OrderState::CANCELING);
  bench.script.calls.clear();
  bench.queue.push(GoalRejected{NAV_1});

  // 取消超时到期：先处理完队列，再处理自己。
  ProcessingReport timeout;
  bench.loop.drain_then_run(
    [&]() {timeout = bench.processor.handle_fact(TimerFired{CANCEL_TIMER, 2});});

  EXPECT_EQ(
    bench.script.calls,
    (Lines{
    "copy before", "handle NavFinished", "copy after", "check",
    "copy before", "handle TimerFired", "copy after", "check"}));
  EXPECT_EQ(order_state(bench, ORDER_1), OrderState::CANCELED);
  EXPECT_EQ(
    bench.orchestrator.resources().find_vehicle("robot1").value().state,
    VehicleState::AVAILABLE);
  // E3：T09 不发 CancelTimer，登记仍在，到期照常交给内核，由内核判为过期。
  ASSERT_EQ(timeout.result.value().changes.events.size(), 1u);
  EXPECT_EQ(
    timeout.result.value().changes.events.front().reason,
    "E3：过期，定时器代次 2 与订单当前代次 3 不同（编号：cancel-ORD-000001）");
  ASSERT_EQ(bench.reports.size(), 1u);
  EXPECT_TRUE(bench.reports.front().kernel_alarms.empty());
  EXPECT_TRUE(timeout.kernel_alarms.empty());
  EXPECT_TRUE(timeout.shell_alarms.empty());
}

TEST(EventProcessor, T24_TimeoutBeforeRejection_QuarantinedThenReleased)
{
  Bench bench;
  start_order(bench);
  bench.processor.handle_request(CancelRequested{ORDER_1});

  const ProcessingReport timeout = bench.processor.handle_fact(TimerFired{CANCEL_TIMER, 2});
  EXPECT_EQ(order_state(bench, ORDER_1), OrderState::CANCELED);
  EXPECT_EQ(timeout.kernel_alarms.size(), 1u);
  EXPECT_EQ(
    bench.orchestrator.resources().find_vehicle("robot1").value().state,
    VehicleState::QUARANTINED);

  bench.processor.handle_fact(GoalRejected{NAV_1});

  // V04：代投的失败是原导航的终结结果，解除隔离。
  EXPECT_EQ(
    bench.orchestrator.resources().find_vehicle("robot1").value().state,
    VehicleState::AVAILABLE);
  EXPECT_FALSE(bench.stop_state.is_stopped());
}

TEST(EventProcessor, ReportProblems_EmptyDoesNothing)
{
  Bench bench;
  start_order(bench);

  const ProcessingReport report =
    bench.processor.report_problems(StopTrigger::BROKEN_ASSOCIATION, "查询", "核实字段", {});

  EXPECT_EQ(report.outcome, ProcessingOutcome::COMPLETED);
  EXPECT_TRUE(report.shell_alarms.empty());
  EXPECT_TRUE(report.logs.empty());
  EXPECT_FALSE(bench.stop_state.is_stopped());
}

TEST(EventProcessor, ReportProblems_UsesGivenTrigger)
{
  // 处理路径以外的步骤抛出异常时，调用方按第 3 个条件报告。
  Bench bench;
  start_order(bench);

  const ProcessingReport report = bench.processor.report_problems(
    StopTrigger::STEP_THREW, "设备轮询", "检查设备", {"驱动抛出异常"});

  expect_stopped(bench, report, StopTrigger::STEP_THREW);
  EXPECT_EQ(bench.stop_state.first_cause().value().reason, "驱动抛出异常");
  EXPECT_EQ(bench.stop_state.first_cause().value().order_id, "");
}

// 两台设备由同一张订单持有时，会报出文字相同的损坏。
TEST(EventProcessor, ReportProblems_RepeatedInOneCall_WrittenOnce)
{
  Bench bench;
  start_order(bench);

  const ProcessingReport first = bench.processor.report_problems(
    StopTrigger::BROKEN_ASSOCIATION, "发布设备状态", "核对记录的关联", {"甲", "甲", "乙"});
  const ProcessingReport second = bench.processor.report_problems(
    StopTrigger::BROKEN_ASSOCIATION, "发布设备状态", "核对记录的关联", {"甲", "乙"});

  expect_stopped(bench, first, StopTrigger::BROKEN_ASSOCIATION);
  EXPECT_EQ(bench.stop_state.first_cause().value().reason, "甲；乙");
  EXPECT_TRUE(second.logs.empty());
}
