// 处理路径遇到核对日志写入失败时停止受理的测试（04 第 4.6 节第 6 项）。

#include <gtest/gtest.h>

#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/service_reply.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"
#include "wcs_server/system_status.hpp"

using wcs::core::CancelNav;
using wcs::core::CancelRequested;
using wcs::core::Command;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::core::StartTimer;
using wcs::server::CheckLogRecord;
using wcs::server::CheckRecorder;
using wcs::server::GoalAccepted;
using wcs::server::OrderEvent;
using wcs::server::OrderEventKind;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::SendCall;
using wcs::server::SendStage;
using wcs::server::ServerCheck;
using wcs::server::ServiceReply;
using wcs::server::ShellFact;
using wcs::server::StopCause;
using wcs::server::StopTrigger;
using wcs::server::UnsentReason;

namespace
{

const char * const NAV_2_CALL = "nav ORD-000002-01-NAV_SOURCE ORD-000002 robot2 station_3";
const char * const NAV_2_BEGIN = "SEND_BEGIN ORD-000002-01-NAV_SOURCE SEND_NAV";
const char * const NAV_2_STAGE = "SEND_STAGE ORD-000002-01-NAV_SOURCE SEND_NAV ";  // 后接阶段
const char * const LOAD_BEGIN = "SEND_BEGIN ORD-000002-77-LOAD SEND_STATION_OP";
const char * const CANCEL_BEGIN = "SEND_BEGIN ORD-000001-01-NAV_SOURCE CANCEL_NAV";
const char * const CANCEL_NOT_SENT =
  "SEND_STAGE ORD-000001-01-NAV_SOURCE CANCEL_NAV NOT_SENT_SHUTDOWN";
const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

const char * const NOT_SENT = "本次的设备命令没有发出";
const char * const MAYBE_SENT = "设备命令可能已发出，须核实";

const SendNav SEND_NAV_2{NAV_2, "robot2", "station_3"};
const SendStationOp SEND_EXTRA_LOAD{
  EXTRA_LOAD, "station_3", "robot2", wcs::core::OpType::LOAD, "cargo_2"};
// 两个目标、一个取消、一个定时器，各种命令都有。
const std::vector<Command> FULL_BATCH = {
  SEND_NAV_2, SEND_EXTRA_LOAD, CancelNav{NAV_1}, StartTimer{"cancel-ORD-000001", 5, 2}};

/// 订单 1 的导航已受理；提交订单 2 时执行 commands，其中一条记录写不进。
ProcessingReport submit_with_failure(
  Bench & bench, const std::vector<Command> & commands, const std::string & failing_record)
{
  accept_order(bench);
  replace_batch(bench, commands);
  bench.script.failing_record = failing_record;
  return submit(bench, 2);
}

/// 因写不进 kind 记录而停止：首个原因、现场和唯一的停止报警都指向这条记录的操作。
void expect_record_stop(
  const Bench & bench, const ProcessingReport & report, const std::string & kind,
  const std::string & order_id, const std::string & op_id, const Lines & earlier_alarms = {})
{
  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  ASSERT_TRUE(bench.stop_state.is_stopped());
  const StopCause cause = bench.stop_state.first_cause().value();
  EXPECT_EQ(cause.trigger, StopTrigger::CHECK_LOG_FAILED);
  EXPECT_EQ(cause.reason, "记录种类 " + kind);
  Lines alarms = earlier_alarms;
  alarms.push_back("stopped " + op_id);
  ASSERT_EQ(alarm_lines(report), alarms);
  EXPECT_EQ(report.shell_alarms.back().order_id, order_id);
  EXPECT_EQ(
    report.shell_alarms.back().reason.rfind(
      "系统停止受理。触发条件：核对日志写入失败；首个原因：记录种类 " + kind + "。", 0), 0u);
}

void expect_stopped_reply(const ProcessingReport & report, const std::string & suffix)
{
  const ServiceReply reply = make_service_reply(report);
  EXPECT_EQ(reply.outcome, wcs::server::ReplyOutcome::UNCERTAIN);
  EXPECT_EQ(reply.reason_code, "STOPPED_DURING_PROCESSING");
  EXPECT_EQ(reply.reason, "处理本次请求时系统停止受理，结果不确定，" + suffix);
}

/// 订单 1 的取消没有发出，原导航仍是已受理。
void expect_cancel_unsent(const Bench & bench)
{
  EXPECT_TRUE(port_calls(bench).empty());
  EXPECT_EQ(record_of(bench, NAV_1).unsent_cancel_reason, UnsentReason::STOP_BLOCKED);
  EXPECT_FALSE(record_of(bench, NAV_1).is_cancel_attempted);
  EXPECT_EQ(record_of(bench, NAV_1).stage, SendStage::ACCEPTED);
}

/// 开始发送记录写成功之后、返回之前提出关闭请求：这时调用方的关闭检查已经过去。
void request_shutdown_after_begin(Bench & bench)
{
  bench.recorder = CheckRecorder{[&bench](const CheckLogRecord & record) {
      const bool is_written = bench.script.write_record(record);
      if (record.kind == "SEND_BEGIN") {
        bench.is_shutdown = true;
      }
      return is_written;
    }};
}

/// 让订单 1 的导航走到发取消的前一步：内核的取消命令，或迟到受理后补发的定向取消。
/// 返回时调用记录和核对日志都已清空，下一步处理会发取消。
void prepare_cancel(Bench & bench, bool is_deferred)
{
  if (is_deferred) {
    start_order(bench);
    bench.processor.handle_request(CancelRequested{ORDER_1});
  } else {
    accept_order(bench);
  }
  request_shutdown_after_begin(bench);
  bench.script.calls.clear();
  bench.script.timeline.clear();
}

ProcessingReport send_cancel(Bench & bench, bool is_deferred)
{
  if (is_deferred) {
    return bench.processor.handle_fact(GoalAccepted{NAV_1});
  }
  return bench.processor.handle_request(CancelRequested{ORDER_1});
}

/// 核对日志的写入，按顺序，不含内核和设备的调用。
Lines log_lines(const Bench & bench)
{
  Lines lines;
  for (const std::string & line : bench.script.timeline) {
    if (line.rfind("log", 0) == 0) {
      lines.push_back(line);
    }
  }
  return lines;
}

/// 取消没有发出，原因是关闭，原导航仍是已受理。
void expect_cancel_shutdown_blocked(const Bench & bench, const ProcessingReport & report)
{
  EXPECT_TRUE(port_calls(bench).empty());
  EXPECT_FALSE(record_of(bench, NAV_1).is_cancel_attempted);
  EXPECT_EQ(record_of(bench, NAV_1).unsent_cancel_reason, UnsentReason::SHUTDOWN_BLOCKED);
  EXPECT_EQ(record_of(bench, NAV_1).stage, SendStage::ACCEPTED);
  ASSERT_TRUE(report.execution.has_value());
  EXPECT_FALSE(report.execution.value().has_device_call);
  // 关闭通知排在全部外壳报警之前，包括随后的停止受理报警。
  EXPECT_EQ(report.shutdown_seen_at, std::optional<std::size_t>(0u));
}

}  // namespace

TEST(RecordFailure, GoalBegin_WholeBatchStopBlocked)
{
  Bench bench;

  const ProcessingReport report = submit_with_failure(bench, FULL_BATCH, NAV_2_BEGIN);

  expect_record_stop(bench, report, "SEND_BEGIN", ORDER_2, NAV_2);
  expect_stopped_reply(report, NOT_SENT);
  EXPECT_EQ(record_of(bench, NAV_2).unsent_reason, UnsentReason::STOP_BLOCKED);
  EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::STOP_BLOCKED);
  expect_cancel_unsent(bench);
}

// 现场是没有写进去的那条记录的操作，不是前面已经发出的那个。
TEST(RecordFailure, SecondGoalBegin_SceneIsSecondGoal)
{
  Bench bench;

  const ProcessingReport report = submit_with_failure(bench, FULL_BATCH, LOAD_BEGIN);

  expect_record_stop(bench, report, "SEND_BEGIN", ORDER_2, EXTRA_LOAD);
  expect_stopped_reply(report, MAYBE_SENT);
  EXPECT_EQ(record_of(bench, NAV_2).stage, SendStage::WAITING_ACCEPT);
  EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::STOP_BLOCKED);
}

TEST(RecordFailure, StageAfterCall_CalledKeptRestStopBlocked)
{
  for (const SendCall send_result : {SendCall::CALLED, SendCall::CALL_FAILED}) {
    for (const bool is_last : {false, true}) {
      SCOPED_TRACE(std::to_string(static_cast<int>(send_result)) + (is_last ? " 最后一条" : ""));
      const bool is_called = send_result == SendCall::CALLED;
      Bench bench;
      accept_order(bench);
      bench.script.send_result = send_result;
      replace_batch(bench, is_last ? std::vector<Command>{SEND_NAV_2} : FULL_BATCH);
      bench.script.failing_record =
        std::string(NAV_2_STAGE) + (is_called ? "CALLED" : "CALL_FAILED");

      const ProcessingReport report = submit(bench, 2);

      // 调用报错时已经报过等待受理，它排在停止报警之前。
      expect_record_stop(
        bench, report, "SEND_STAGE", ORDER_2, NAV_2,
        is_called ? Lines{} : Lines{std::string("pending ") + NAV_2});
      expect_stopped_reply(report, MAYBE_SENT);
      EXPECT_EQ(record_of(bench, NAV_2).stage, SendStage::WAITING_ACCEPT);
      EXPECT_EQ(record_of(bench, NAV_2).is_send_returned, is_called);
      EXPECT_FALSE(record_of(bench, NAV_2).unsent_reason.has_value());
      if (!is_last) {
        EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::STOP_BLOCKED);
        EXPECT_EQ(record_of(bench, NAV_1).unsent_cancel_reason, UnsentReason::STOP_BLOCKED);
      }
    }
  }
}

// 两种情形都有一个目标因服务器不可用而排队代投，随后停止受理。
TEST(RecordFailure, ServerUnavailable_ReasonKeptQueuedFailureNotDelivered)
{
  for (const bool is_own_stage : {true, false}) {
    SCOPED_TRACE(is_own_stage ? "它自己的阶段记录写不进" : "后一条的开始记录写不进");
    Bench bench;
    accept_order(bench);
    bench.script.check_result = ServerCheck::NOT_READY;
    replace_batch(bench, FULL_BATCH);
    bench.script.failing_record =
      is_own_stage ? std::string(NAV_2_STAGE) + "NOT_SENT_UNAVAILABLE" : LOAD_BEGIN;

    const ProcessingReport report = submit(bench, 2);
    bench.script.calls.clear();
    bench.reports.clear();
    bench.loop.drain();

    expect_record_stop(
      bench, report, is_own_stage ? "SEND_STAGE" : "SEND_BEGIN", ORDER_2,
      is_own_stage ? NAV_2 : EXTRA_LOAD);
    expect_stopped_reply(report, NOT_SENT);
    ASSERT_EQ(bench.reports.size(), 1u);
    EXPECT_EQ(bench.reports.front().outcome, ProcessingOutcome::RECORDED_ONLY);
    EXPECT_EQ(handle_count(bench), 0u);
    EXPECT_EQ(record_of(bench, NAV_2).unsent_reason, UnsentReason::SERVER_UNAVAILABLE);
    EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::STOP_BLOCKED);
  }
}

// 两个目标都不可用，第二个的阶段记录写不进：两个代投都已经排队。
TEST(RecordFailure, BothUnavailable_ReasonsAndQueuedFailuresKept)
{
  Bench bench;
  accept_order(bench);
  bench.script.check_result = ServerCheck::NOT_READY;
  replace_batch(bench, FULL_BATCH);
  bench.script.failing_record =
    std::string("SEND_STAGE ") + EXTRA_LOAD + " SEND_STATION_OP NOT_SENT_UNAVAILABLE";

  const ProcessingReport report = submit(bench, 2);

  expect_record_stop(bench, report, "SEND_STAGE", ORDER_2, EXTRA_LOAD);
  expect_stopped_reply(report, NOT_SENT);
  EXPECT_EQ(record_of(bench, NAV_2).unsent_reason, UnsentReason::SERVER_UNAVAILABLE);
  EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::SERVER_UNAVAILABLE);
  wcs::server::FactQueue queued = bench.queue;  // 在副本上看队列内容
  for (const char * const op_id : {NAV_2, EXTRA_LOAD}) {
    const std::optional<ShellFact> fact = queued.take_next();
    ASSERT_TRUE(fact.has_value());
    ASSERT_TRUE(std::holds_alternative<wcs::server::SubstituteFailure>(fact.value()));
    EXPECT_EQ(std::get<wcs::server::SubstituteFailure>(fact.value()).op_id, op_id);
  }
  EXPECT_TRUE(queued.is_empty());

  bench.script.calls.clear();
  bench.loop.drain();

  EXPECT_TRUE(bench.queue.is_empty());
  EXPECT_EQ(handle_count(bench), 0u);
}

TEST(RecordFailure, KernelCancelBegin_RecordedUnsent)
{
  Bench bench;
  accept_order(bench);
  bench.script.failing_record = CANCEL_BEGIN;

  const ProcessingReport report = bench.processor.handle_request(CancelRequested{ORDER_1});

  expect_record_stop(bench, report, "SEND_BEGIN", ORDER_1, NAV_1);
  expect_stopped_reply(report, NOT_SENT);
  expect_cancel_unsent(bench);
}

TEST(RecordFailure, DeferredCancel_UnsentOnlyIfNotCalled)
{
  for (const bool is_begin : {true, false}) {
    SCOPED_TRACE(is_begin ? "开始记录写不进" : "阶段记录写不进");
    Bench bench;
    start_order(bench);
    bench.processor.handle_request(CancelRequested{ORDER_1});
    bench.script.calls.clear();
    bench.script.failing_record =
      is_begin ? CANCEL_BEGIN : "SEND_STAGE ORD-000001-01-NAV_SOURCE CANCEL_NAV CALLED";

    const ProcessingReport report = bench.processor.handle_fact(GoalAccepted{NAV_1});

    expect_record_stop(bench, report, is_begin ? "SEND_BEGIN" : "SEND_STAGE", ORDER_1, NAV_1);
    if (is_begin) {
      expect_cancel_unsent(bench);
    } else {
      EXPECT_EQ(port_calls(bench), (Lines{std::string("cancel ") + NAV_1}));
      EXPECT_TRUE(record_of(bench, NAV_1).is_cancel_attempted);
      EXPECT_FALSE(record_of(bench, NAV_1).unsent_cancel_reason.has_value());
    }
  }
}

TEST(RecordFailure, ShutdownWhileWritingCancelBegin_CancelNotSent)
{
  for (const bool is_deferred : {false, true}) {
    SCOPED_TRACE(is_deferred ? "迟到受理后的定向取消" : "内核的取消命令");
    Bench bench;
    prepare_cancel(bench, is_deferred);

    const ProcessingReport report = send_cancel(bench, is_deferred);

    expect_cancel_shutdown_blocked(bench, report);
    EXPECT_EQ(
      log_lines(bench), (Lines{
      std::string("log ") + CANCEL_BEGIN, std::string("log ") + CANCEL_NOT_SENT}));
    EXPECT_FALSE(bench.stop_state.is_stopped());
    EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
  }
}

// 同样的情形，发送阶段记录又写不进：停止受理，取消没有发出的原因仍是关闭。
TEST(RecordFailure, ShutdownWhileWritingCancelBeginAndStageFails_Stopped)
{
  for (const bool is_deferred : {false, true}) {
    SCOPED_TRACE(is_deferred ? "迟到受理后的定向取消" : "内核的取消命令");
    Bench bench;
    prepare_cancel(bench, is_deferred);
    bench.script.failing_record = CANCEL_NOT_SENT;

    const ProcessingReport report = send_cancel(bench, is_deferred);

    expect_record_stop(bench, report, "SEND_STAGE", ORDER_1, NAV_1);
    expect_cancel_shutdown_blocked(bench, report);
    EXPECT_EQ(
      log_lines(bench), (Lines{
      std::string("log ") + CANCEL_BEGIN, std::string("log-failed ") + CANCEL_NOT_SENT}));
  }
}

TEST(RecordFailure, SendThrowsAndStageFails_ExceptionIsFirstCause)
{
  Bench bench;
  on_line(bench, NAV_2_CALL, []() {throw std::runtime_error("注入的内部错误");});

  const ProcessingReport report =
    submit_with_failure(bench, FULL_BATCH, std::string(NAV_2_STAGE) + "CALL_EXCEPTION");

  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  const StopCause cause = bench.stop_state.first_cause().value();
  EXPECT_EQ(cause.trigger, StopTrigger::STEP_THREW);
  EXPECT_EQ(cause.reason, "注入的内部错误");
  EXPECT_EQ(alarm_lines(report), (Lines{std::string("pending ") + NAV_2, "stopped "}));
  expect_stopped_reply(report, MAYBE_SENT);
  EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::STOP_BLOCKED);
  // 写入失败只留一条日志，另一条是内核原来的应答。
  ASSERT_EQ(report.logs.size(), 2u);
  EXPECT_EQ(
    report.logs.front().text,
    "系统已经停止受理，又出现一个原因，首个原因不变。本次：核对日志写入失败，输入“" +
    cause.input + "”，步骤“整批预检和执行”，记录种类 SEND_STAGE");
}

TEST(RecordFailure, ShutdownDuringCheckAndStageFails_NoticeBeforeStop)
{
  Bench bench;
  on_line(bench, "check robot2", [&bench]() {bench.is_shutdown = true;});

  const ProcessingReport report =
    submit_with_failure(bench, FULL_BATCH, std::string(NAV_2_STAGE) + "NOT_SENT_SHUTDOWN");

  expect_record_stop(bench, report, "SEND_STAGE", ORDER_2, NAV_2);
  expect_stopped_reply(report, NOT_SENT);
  EXPECT_EQ(record_of(bench, NAV_2).unsent_reason, UnsentReason::SHUTDOWN_BLOCKED);
  EXPECT_EQ(record_of(bench, EXTRA_LOAD).unsent_reason, UnsentReason::SHUTDOWN_BLOCKED);
  wcs::server::OrderEventStream stream(RUN_ID);
  const std::vector<OrderEvent> events = stream.take(report).events;
  ASSERT_GE(events.size(), 2u);
  EXPECT_EQ(events.at(events.size() - 2).kind, OrderEventKind::SYSTEM);
  EXPECT_EQ(events.back().trigger, "SystemStopped");
}

TEST(RecordFailure, SystemStatus_ExactStopReason)
{
  Bench bench;
  submit_with_failure(bench, FULL_BATCH, NAV_2_BEGIN);
  const wcs::server::OrderEventStream events(RUN_ID);
  wcs::server::SystemStatusFeed feed(RUN_ID);

  const std::optional<wcs::server::SystemStatus> status = feed.update(bench.stop_state, events);

  EXPECT_EQ(status.value().stop_reason, "核对日志写入失败：记录种类 SEND_BEGIN");
}

TEST(RecordFailure, AfterStop_NoRecordNoCallNoSecondAlarm)
{
  Bench bench;
  submit_with_failure(bench, FULL_BATCH, std::string(NAV_2_STAGE) + "CALLED");
  bench.script.calls.clear();
  bench.script.timeline.clear();
  bench.script.failing_record.clear();

  std::vector<ProcessingReport> reports;
  for (const ShellFact & fact : std::vector<ShellFact>{
    GoalAccepted{NAV_2}, wcs::core::DeviceOffline{"robot1"},
    wcs::core::TimerFired{"cancel-ORD-000001", 2}})
  {
    reports.push_back(bench.processor.handle_fact(fact));
  }
  reports.push_back(bench.processor.handle_request(CancelRequested{ORDER_1}));
  reports.push_back(bench.processor.handle_response_timeout(NAV_1));

  for (const ProcessingReport & report : reports) {
    EXPECT_EQ(report.outcome, ProcessingOutcome::RECORDED_ONLY);
    EXPECT_TRUE(report.shell_alarms.empty());
  }
  EXPECT_TRUE(bench.script.timeline.empty());
  EXPECT_EQ(record_of(bench, NAV_2).stage, SendStage::ACCEPTED);
}
