// 应答类别、代码和特有字段的测试（05 第 1.3 节，04 第 4.6、4.7 节的应答表）。
// 除最后一组外，处理报告都由真实的处理路径给出，不手工拼。

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/service_reply.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"

using wcs::core::CancelRequested;
using wcs::core::CargoLocation;
using wcs::core::HandleResult;
using wcs::core::Order;
using wcs::core::OrderState;
using wcs::core::OrderSubmitted;
using wcs::core::RaiseAlarm;
using wcs::core::ReleaseAmrRequested;
using wcs::core::ReplyReason;
using wcs::core::ResolveRequested;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::core::StartTimer;
using wcs::server::ActionStatus;
using wcs::server::LogLevel;
using wcs::server::NavResultReceived;
using wcs::server::PollRoundEnded;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::ReplyOutcome;
using wcs::server::ResolveReply;
using wcs::server::SendCall;
using wcs::server::ServiceReply;
using wcs::server::StationResultReceived;
using wcs::server::StopTrigger;
using wcs::server::SubmitReply;
using wcs::server::make_not_reached_reply;
using wcs::server::make_resolve_reply;
using wcs::server::make_service_reply;
using wcs::server::make_submit_reply;

namespace
{

const char * const NAV_1_CALL = "nav ORD-000001-01-NAV_SOURCE ORD-000001 robot1 station_1";
const char * const NAV_2_CALL = "nav ORD-000002-01-NAV_SOURCE ORD-000002 robot2 station_3";
const char * const CANCEL_TIMER_CALL = "timer cancel-ORD-000001 10s gen2";

const SendNav SEND_NAV_2{NAV_2, "robot2", "station_3"};
const SendStationOp SEND_EXTRA_LOAD{
  EXTRA_LOAD, "station_3", "robot2", wcs::core::OpType::LOAD, "cargo_2"};

// 04 第 4.6、4.7 节应答表的原文。
const char * const STOPPED_TEXT = "系统已停止受理，本次请求未处理";
const char * const SHUTDOWN_TEXT = "系统正在关闭，本次请求未处理";
const char * const STOPPED_NOT_SENT_TEXT =
  "处理本次请求时系统停止受理，结果不确定，本次的设备命令没有发出";
const char * const STOPPED_MAY_BE_SENT_TEXT =
  "处理本次请求时系统停止受理，结果不确定，设备命令可能已发出，须核实";
const char * const SHUTDOWN_NOT_SENT_TEXT =
  "处理本次请求时系统关闭，结果不确定，本次的设备命令没有发出";
const char * const SHUTDOWN_MAY_BE_SENT_TEXT =
  "处理本次请求时系统关闭，结果不确定，设备命令可能已发出，须核实";

/// 核对共同应答字段的全部内容。
void expect_reply(
  const ServiceReply & reply, ReplyOutcome outcome, bool is_accepted, const std::string & code,
  const std::string & reason)
{
  EXPECT_EQ(reply.outcome, outcome);
  EXPECT_EQ(reply.accepted, is_accepted);
  EXPECT_EQ(reply.reason_code, code);
  EXPECT_EQ(reply.reason, reason);
}

void expect_stopped_not_processed(const ServiceReply & reply)
{
  expect_reply(reply, ReplyOutcome::NOT_PROCESSED, false, "SYSTEM_STOPPED", STOPPED_TEXT);
}

void expect_shutdown_not_processed(const ServiceReply & reply)
{
  expect_reply(reply, ReplyOutcome::NOT_PROCESSED, false, "SHUTTING_DOWN", SHUTDOWN_TEXT);
}

void expect_stopped_uncertain(const ServiceReply & reply, const std::string & reason)
{
  expect_reply(
    reply, ReplyOutcome::UNCERTAIN, false, "STOPPED_DURING_PROCESSING", reason);
}

void expect_shutdown_uncertain(const ServiceReply & reply, const std::string & reason)
{
  expect_reply(
    reply, ReplyOutcome::UNCERTAIN, false, "SHUTDOWN_DURING_PROCESSING", reason);
}

void throw_injected()
{
  throw std::runtime_error("注入的内部错误");
}

/// 内核应答无法对外表达：按第 5 个条件停止，一条设备命令和定时器命令也没有执行。
void expect_reply_problem(
  const Bench & bench, const ProcessingReport & report, const std::string & reason)
{
  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  EXPECT_TRUE(port_calls(bench).empty());
  ASSERT_TRUE(bench.stop_state.is_stopped());
  EXPECT_EQ(bench.stop_state.first_cause().value().trigger, StopTrigger::BROKEN_ASSOCIATION);
  EXPECT_EQ(bench.stop_state.first_cause().value().step, "核对内核应答");
  EXPECT_EQ(bench.stop_state.first_cause().value().reason, reason);
  expect_stopped_uncertain(make_service_reply(report), STOPPED_NOT_SENT_TEXT);
}

/// 订单 1 装货返回 FAULT，进入人工核验（T13）。
void start_reconciliation(Bench & bench)
{
  accept_order(bench);
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  bench.processor.handle_fact(
    StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 3, "装货故障"});
  ASSERT_EQ(order_state(bench, ORDER_1), OrderState::NEEDS_RECONCILIATION);
}

/// 针对订单 1 的核验：货在取货站。
ResolveRequested resolve_request(bool device_stopped, bool abort)
{
  return ResolveRequested{
    ORDER_1, LOAD_1, CargoLocation::SOURCE, device_stopped, abort, "备注"};
}

/// 按节点的用法处理一次核验：处理完再从内核读订单。
ResolveReply resolve(Bench & bench, const ResolveRequested & request)
{
  const ProcessingReport report = bench.processor.handle_request(request);
  return make_resolve_reply(report, bench.orchestrator.find_order(request.order_id));
}

}  // namespace

// ---------- 类别 1：正常 ----------

TEST(ServiceReply, AllCommandsDone_Processed)
{
  Bench bench;
  bring_up(bench);

  const SubmitReply reply = make_submit_reply(submit(bench, 1));

  EXPECT_EQ(port_calls(bench).size(), 3u);  // 检查、发送、受理计时
  expect_reply(reply.common, ReplyOutcome::PROCESSED, true, "NONE", "");
  EXPECT_EQ(reply.order_id, ORDER_1);
}

TEST(ServiceReply, NoCommands_Processed)
{
  Bench bench;
  start_order(bench);

  // 原样重发（T02）：返回原订单号。
  const SubmitReply repeated = make_submit_reply(submit(bench, 1));
  expect_reply(repeated.common, ReplyOutcome::PROCESSED, true, "NONE", "");
  EXPECT_EQ(repeated.order_id, ORDER_1);

  // 业务拒绝也是正常处理完成。
  const SubmitReply rejected = make_submit_reply(
    bench.processor.handle_request(OrderSubmitted{"", "station_1", "station_2", "cargo_1"}));
  expect_reply(
    rejected.common, ReplyOutcome::PROCESSED, false, "A3_EMPTY_FIELD", "请求号或货物号为空");
  EXPECT_TRUE(rejected.order_id.empty());

  const ServiceReply release =
    make_service_reply(bench.processor.handle_request(ReleaseAmrRequested{"robot9", "", ""}));
  expect_reply(release, ReplyOutcome::PROCESSED, false, "AMR_NOT_FOUND", "车辆不存在");
  EXPECT_TRUE(port_calls(bench).empty());
}

TEST(ServiceReply, T29_RepeatedCancel_AcceptedWithCode)
{
  Bench bench;
  start_order(bench);

  expect_reply(
    make_service_reply(bench.processor.handle_request(CancelRequested{ORDER_1})),
    ReplyOutcome::PROCESSED, true, "NONE", "");
  expect_reply(
    make_service_reply(bench.processor.handle_request(CancelRequested{ORDER_1})),
    ReplyOutcome::PROCESSED, true, "T29_CANCEL_IN_PROGRESS", "正在取消");
}

// 报警不是设备命令，也不是定时器命令，关闭不拦截它（04 第 4.7 节应答表）。
TEST(ServiceReply, OnlyAlarmsLeftAtShutdown_Processed)
{
  for (const std::string & line : {std::string("check"), std::string(NAV_2_CALL)}) {
    SCOPED_TRACE(line);
    Bench bench;
    accept_order(bench);
    std::vector<wcs::core::Command> commands = {RaiseAlarm{ORDER_2, "内核报警"}};
    if (line == NAV_2_CALL) {
      commands.insert(commands.begin(), SEND_NAV_2);
    }
    replace_batch(bench, commands);
    on_line(bench, line, [&bench]() {bench.is_shutdown = true;});

    const ProcessingReport report = submit(bench, 2);

    ASSERT_TRUE(bench.is_shutdown);
    const SubmitReply reply = make_submit_reply(report);
    expect_reply(reply.common, ReplyOutcome::PROCESSED, true, "NONE", "");
    EXPECT_EQ(reply.order_id, ORDER_2);
    ASSERT_EQ(report.kernel_alarms.size(), 1u);
    EXPECT_EQ(report.kernel_alarms.front().reason, "内核报警");
  }
}

// ---------- 停止受理 ----------

TEST(ServiceReply, CopyBeforeFails_NotProcessed)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, "copy before", throw_injected);

  expect_stopped_not_processed(make_service_reply(submit(bench, 1)));
  // 停止之后到达的请求也是未处理。
  expect_stopped_not_processed(make_service_reply(submit(bench, 2)));
}

TEST(ServiceReply, HandleThrows_UncertainNothingSent)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, "handle OrderSubmitted", throw_injected);

  const ProcessingReport report = submit(bench, 1);

  expect_stopped_uncertain(make_service_reply(report), STOPPED_NOT_SENT_TEXT);
  EXPECT_TRUE(report.logs.empty());  // 没有内核应答可写
  EXPECT_EQ(
    report.shell_alarms.back().reason.find("内核原来的应答"), std::string::npos);
}

TEST(ServiceReply, PreflightFails_UncertainNothingSent)
{
  Bench bench;
  bring_up(bench);
  bench.script.devices.erase("robot1");  // 驱动不认识内核分配的车

  expect_stopped_uncertain(make_service_reply(submit(bench, 1)), STOPPED_NOT_SENT_TEXT);
}

TEST(ServiceReply, StopAfterSend_UncertainMayBeSent)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, NAV_1_CALL, throw_injected);

  expect_stopped_uncertain(make_service_reply(submit(bench, 1)), STOPPED_MAY_BE_SENT_TEXT);
}

TEST(ServiceReply, StopAfterTimerOnly_UncertainMayBeSent)
{
  Bench bench;
  start_order(bench);  // 导航还在等待受理，取消只启动取消超时
  on_line(bench, CANCEL_TIMER_CALL, throw_injected);

  const ProcessingReport report = bench.processor.handle_request(CancelRequested{ORDER_1});

  EXPECT_FALSE(report.execution.value().has_device_call);
  expect_stopped_uncertain(make_service_reply(report), STOPPED_MAY_BE_SENT_TEXT);
}

TEST(ServiceReply, StopWhileDraining_NotProcessed)
{
  Bench bench;
  accept_order(bench);
  bench.kernel.change_result = [](HandleResult & result) {result.program_error = true;};
  bench.queue.push(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});

  std::optional<SubmitReply> reply;
  const bool is_run =
    bench.loop.drain_then_run([&]() {reply = make_submit_reply(submit(bench, 2));});

  ASSERT_TRUE(is_run);
  expect_stopped_not_processed(reply.value().common);
  EXPECT_TRUE(reply.value().order_id.empty());
}

// ---------- 正常关闭：三个检查点 ----------

TEST(ServiceReply, ShutdownBeforeDequeue_NotProcessed)
{
  Bench bench;
  bring_up(bench);
  bench.queue.push(PollRoundEnded{});
  bench.is_shutdown = true;

  bool is_own_run = false;
  const bool is_run = bench.loop.drain_then_run([&is_own_run]() {is_own_run = true;});

  ASSERT_FALSE(is_run);
  EXPECT_FALSE(is_own_run);
  expect_shutdown_not_processed(make_not_reached_reply(bench.stop_state.is_stopped()));
}

TEST(ServiceReply, ShutdownBeforeHandle_NotProcessed)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, "copy before", [&bench]() {bench.is_shutdown = true;});

  expect_shutdown_not_processed(make_service_reply(submit(bench, 1)));
  EXPECT_EQ(handle_count(bench), 0u);
}

TEST(ServiceReply, ShutdownBeforeCommand_Uncertain)
{
  // 一条命令都没有执行。
  Bench none_sent;
  bring_up(none_sent);
  on_line(none_sent, "check", [&none_sent]() {none_sent.is_shutdown = true;});
  expect_shutdown_uncertain(
    make_service_reply(submit(none_sent, 1)), SHUTDOWN_NOT_SENT_TEXT);

  // 第 1 条发出后拦下第 2 条。
  Bench one_sent;
  accept_order(one_sent);
  replace_batch(one_sent, {SEND_NAV_2, SEND_EXTRA_LOAD});
  on_line(one_sent, NAV_2_CALL, [&one_sent]() {one_sent.is_shutdown = true;});
  expect_shutdown_uncertain(
    make_service_reply(submit(one_sent, 2)), SHUTDOWN_MAY_BE_SENT_TEXT);

  // 只启动了定时器，就拦下第 2 条。
  Bench timer_only;
  accept_order(timer_only);
  replace_batch(timer_only, {StartTimer{"cancel-ORD-000001", 10, 2}, SEND_EXTRA_LOAD});
  on_line(timer_only, CANCEL_TIMER_CALL, [&timer_only]() {timer_only.is_shutdown = true;});
  const ProcessingReport report = submit(timer_only, 2);
  EXPECT_FALSE(report.execution.value().has_device_call);
  expect_shutdown_uncertain(make_service_reply(report), SHUTDOWN_MAY_BE_SENT_TEXT);
}

// 发送因通信上下文关闭未能完成。
TEST(ServiceReply, ContextClosedInShutdown_UncertainMayBeSent)
{
  Bench bench;
  bring_up(bench);
  bench.script.send_result = SendCall::CONTEXT_CLOSED;
  on_line(bench, NAV_1_CALL, [&bench]() {bench.is_shutdown = true;});

  expect_shutdown_uncertain(make_service_reply(submit(bench, 1)), SHUTDOWN_MAY_BE_SENT_TEXT);
}

// ---------- 停止与关闭重叠：用停止的代码 ----------

TEST(ServiceReply, StopAndShutdown_UsesStopCode)
{
  // 关闭提出之后，同一次处理又因无关的错误停止。
  Bench before_handle;
  bring_up(before_handle);
  const auto shut_down_and_throw = [](Bench & bench) {
      bench.is_shutdown = true;
      throw_injected();
    };
  on_line(before_handle, "copy before", [&]() {shut_down_and_throw(before_handle);});
  expect_stopped_not_processed(make_service_reply(submit(before_handle, 1)));

  Bench after_send;
  bring_up(after_send);
  on_line(after_send, NAV_1_CALL, [&]() {shut_down_and_throw(after_send);});
  expect_stopped_uncertain(make_service_reply(submit(after_send, 1)), STOPPED_MAY_BE_SENT_TEXT);

  // 先停止，再提出关闭。
  Bench stopped_first;
  bring_up(stopped_first);
  stop_system(stopped_first);
  stopped_first.is_shutdown = true;
  expect_stopped_not_processed(make_service_reply(submit(stopped_first, 1)));
}

// 清队列时先触发停止，又看到关闭请求：请求没有轮到，仍用停止的代码。
TEST(ServiceReply, ShutdownBeforeDequeueAfterStop_UsesStopCode)
{
  Bench bench;
  accept_order(bench);
  bench.kernel.change_result = [&bench](HandleResult & result) {
      result.program_error = true;
      bench.is_shutdown = true;
    };
  bench.queue.push(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});

  const bool is_run = bench.loop.drain_then_run([]() {});

  ASSERT_FALSE(is_run);
  expect_stopped_not_processed(make_not_reached_reply(bench.stop_state.is_stopped()));
}

// ---------- 内核应答无法对外表达：执行命令之前停止 ----------

TEST(ServiceReply, KernelGivesNoReply_StopsAndUncertain)
{
  Bench bench;
  bring_up(bench);
  bench.kernel.change_result = [](HandleResult & result) {result.reply.reset();};

  const ProcessingReport report = submit(bench, 1);

  expect_reply_problem(bench, report, "内核应答无法对外表达：没有应答");
  EXPECT_TRUE(report.logs.empty());
}

TEST(ReasonCode, UndefinedReason_StopsAndUncertain)
{
  // 内部错误的原因只应与程序错误同时出现；单独出现时同样没有对外代码。
  for (const ReplyReason reason : {static_cast<ReplyReason>(99), ReplyReason::INTERNAL_ERROR}) {
    const std::string value = std::to_string(static_cast<int>(reason));
    SCOPED_TRACE(value);
    Bench bench;
    bring_up(bench);
    bench.kernel.change_result = [reason](HandleResult & result) {
        result.reply.value().reason = reason;
      };

    expect_reply_problem(
      bench, submit(bench, 1), "内核应答无法对外表达：原因没有对外代码，取值 " + value);
  }
}

TEST(ServiceReply, AcceptedWithoutOrderId_StopsAndUncertain)
{
  for (const std::optional<std::string> & order_id :
    {std::optional<std::string>(), std::optional<std::string>("")})
  {
    SCOPED_TRACE(order_id.has_value());
    Bench bench;
    bring_up(bench);
    bench.kernel.change_result = [order_id](HandleResult & result) {
        result.reply.value().order_id = order_id;
      };

    expect_reply_problem(
      bench, submit(bench, 1), "内核应答无法对外表达：提交被接受却没有订单号");
  }
}

// 只有提交才要求订单号；设备事实本来就没有应答，不核对。
TEST(ServiceReply, OtherInputsWithoutOrderId_NotStopped)
{
  Bench bench;
  accept_order(bench);

  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  EXPECT_EQ(order_state(bench, ORDER_1), OrderState::LOADING);
  submit(bench, 2);
  const ProcessingReport cancel = bench.processor.handle_request(CancelRequested{ORDER_2});

  EXPECT_FALSE(cancel.result.value().reply.value().order_id.has_value());
  EXPECT_EQ(make_service_reply(cancel).outcome, ReplyOutcome::PROCESSED);
  EXPECT_FALSE(bench.stop_state.is_stopped());
}

// ---------- 内核原来的应答只写日志和报警 ----------

TEST(ServiceReply, AcceptedThenStop_KernelReplyOnlyLogged)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, NAV_1_CALL, throw_injected);

  const ProcessingReport report = submit(bench, 1);

  const SubmitReply reply = make_submit_reply(report);
  expect_stopped_uncertain(reply.common, STOPPED_MAY_BE_SENT_TEXT);
  EXPECT_TRUE(reply.order_id.empty());
  ASSERT_EQ(report.logs.size(), 1u);
  EXPECT_EQ(report.logs.front().level, LogLevel::WARNING);
  EXPECT_EQ(report.logs.front().text, "内核原来的应答：接受，订单号 ORD-000001");
  // 等待受理报警在前，只有停止受理报警带原应答。
  ASSERT_EQ(alarm_lines(report), (Lines{std::string("pending ") + NAV_1, "stopped "}));
  EXPECT_EQ(
    report.shell_alarms.front().reason.find("内核原来的应答"), std::string::npos);
  EXPECT_EQ(
    report.shell_alarms.back().reason,
    "系统停止受理。触发条件：处理步骤抛出异常；首个原因：注入的内部错误。"
    "内核原来的应答：接受，订单号 ORD-000001。"
    "在途和已放弃的操作仍可能在执行，须核实设备和货物");
}

TEST(ServiceReply, RejectedThenStop_KernelReplyOnlyLogged)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, "check", throw_injected);

  const ProcessingReport report =
    bench.processor.handle_request(CancelRequested{"ORD-000009"});

  expect_stopped_uncertain(make_service_reply(report), STOPPED_NOT_SENT_TEXT);
  ASSERT_EQ(report.logs.size(), 1u);
  EXPECT_EQ(report.logs.front().text, "内核原来的应答：不接受，原因“订单不存在”");
  EXPECT_NE(
    report.shell_alarms.back().reason.find("内核原来的应答：不接受，原因“订单不存在”。"),
    std::string::npos);
}

TEST(ServiceReply, AcceptedThenShutdown_KernelReplyLoggedNoAlarm)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, "check", [&bench]() {bench.is_shutdown = true;});

  const ProcessingReport report = submit(bench, 1);

  const SubmitReply reply = make_submit_reply(report);
  expect_shutdown_uncertain(reply.common, SHUTDOWN_NOT_SENT_TEXT);
  EXPECT_TRUE(reply.order_id.empty());
  EXPECT_TRUE(report.shell_alarms.empty());
  ASSERT_EQ(report.logs.size(), 1u);
  EXPECT_EQ(report.logs.front().level, LogLevel::WARNING);
  EXPECT_EQ(report.logs.front().text, "内核原来的应答：接受，订单号 ORD-000001");
}

// ---------- 核验的 new_state ----------

TEST(ResolveReply, Accepted_NewState)
{
  // 回到队列后，收尾的调度轮询立即又分配了车：取处理完成之后的状态，不是 QUEUED。
  Bench back;
  start_reconciliation(back);
  const ResolveReply requeued = resolve(back, resolve_request(true, false));
  expect_reply(requeued.common, ReplyOutcome::PROCESSED, true, "NONE", "");
  EXPECT_EQ(requeued.new_state, "TO_SOURCE");

  Bench aborted;
  start_reconciliation(aborted);
  EXPECT_EQ(resolve(aborted, resolve_request(true, true)).new_state, "FAILED");
}

TEST(ResolveReply, RejectedInReconciliation_ActualState)
{
  Bench bench;
  start_reconciliation(bench);

  const ResolveReply reply = resolve(bench, resolve_request(false, false));

  expect_reply(
    reply.common, ReplyOutcome::PROCESSED, false, "T26_DEVICE_NOT_STOPPED", "未确认设备已停止");
  EXPECT_EQ(reply.new_state, "NEEDS_RECONCILIATION");
}

TEST(ResolveReply, RejectedAfterEnd_FinalState)
{
  Bench bench;
  start_reconciliation(bench);
  resolve(bench, resolve_request(true, true));

  const ResolveReply reply = resolve(bench, resolve_request(true, true));

  expect_reply(
    reply.common, ReplyOutcome::PROCESSED, false, "ORDER_ALREADY_ENDED", "订单已结束");
  EXPECT_EQ(reply.new_state, "FAILED");
}

TEST(ResolveReply, OrderMissing_Empty)
{
  Bench bench;
  bring_up(bench);

  for (const std::string & order_id : {std::string(), std::string("ORD-000009")}) {
    SCOPED_TRACE(order_id);
    ResolveRequested request = resolve_request(true, false);
    request.order_id = order_id;
    const ResolveReply reply = resolve(bench, request);
    expect_reply(
      reply.common, ReplyOutcome::PROCESSED, false, "ORDER_NOT_FOUND", "订单不存在");
    EXPECT_TRUE(reply.new_state.empty());
  }
}

// ---------- 直接构造处理报告 ----------

namespace
{

/// 内核接受了请求，并给出订单号。
ProcessingReport make_report(ProcessingOutcome outcome, bool is_handle_called)
{
  ProcessingReport report;
  report.outcome = outcome;
  report.is_handle_called = is_handle_called;
  if (is_handle_called) {
    report.result = HandleResult{};
    report.result.value().reply = wcs::core::Reply{true, ORDER_1, ReplyReason::NONE};
  }
  return report;
}

Order make_order(OrderState state)
{
  Order order;
  order.order_id = ORDER_1;
  order.state = state;
  return order;
}

}  // namespace

TEST(ReasonCode, EachShellCase_MatchesTable)
{
  EXPECT_EQ(static_cast<int>(ReplyOutcome::PROCESSED), 1);
  EXPECT_EQ(static_cast<int>(ReplyOutcome::NOT_PROCESSED), 2);
  EXPECT_EQ(static_cast<int>(ReplyOutcome::UNCERTAIN), 3);

  expect_stopped_not_processed(
    make_service_reply(make_report(ProcessingOutcome::RECORDED_ONLY, false)));
  expect_stopped_not_processed(
    make_service_reply(make_report(ProcessingOutcome::STOPPED, false)));
  expect_shutdown_not_processed(
    make_service_reply(make_report(ProcessingOutcome::SHUTDOWN_BLOCKED, false)));
  expect_stopped_uncertain(
    make_service_reply(make_report(ProcessingOutcome::STOPPED, true)), STOPPED_NOT_SENT_TEXT);
  expect_shutdown_uncertain(
    make_service_reply(make_report(ProcessingOutcome::SHUTDOWN_BLOCKED, true)),
    SHUTDOWN_NOT_SENT_TEXT);
}

TEST(ServiceReply, NotNormal_ServiceFieldsEmpty)
{
  const std::vector<ProcessingReport> reports = {
    make_report(ProcessingOutcome::RECORDED_ONLY, false),
    make_report(ProcessingOutcome::STOPPED, false),
    make_report(ProcessingOutcome::SHUTDOWN_BLOCKED, false),
    make_report(ProcessingOutcome::STOPPED, true),
    make_report(ProcessingOutcome::SHUTDOWN_BLOCKED, true)};
  for (const ProcessingReport & report : reports) {
    SCOPED_TRACE(static_cast<int>(report.outcome));
    EXPECT_TRUE(make_submit_reply(report).order_id.empty());
    const ResolveReply resolved =
      make_resolve_reply(report, make_order(OrderState::NEEDS_RECONCILIATION));
    EXPECT_FALSE(resolved.common.accepted);
    EXPECT_TRUE(resolved.new_state.empty());
  }
}

TEST(ServiceReply, ImpossibleReports_Throw)
{
  std::vector<ProcessingReport> reports = {
    make_report(ProcessingOutcome::COMPLETED, false),
    make_report(ProcessingOutcome::RECORDED_ONLY, true),
    make_report(static_cast<ProcessingOutcome>(99), true)};
  ProcessingReport no_result = make_report(ProcessingOutcome::COMPLETED, true);
  no_result.result.reset();
  reports.push_back(no_result);
  ProcessingReport no_reply = make_report(ProcessingOutcome::COMPLETED, true);
  no_reply.result.value().reply.reset();
  reports.push_back(no_reply);
  ProcessingReport no_code = make_report(ProcessingOutcome::COMPLETED, true);
  no_code.result.value().reply.value().reason = ReplyReason::INTERNAL_ERROR;
  reports.push_back(no_code);

  for (std::size_t index = 0; index < reports.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_THROW(make_service_reply(reports.at(index)), std::logic_error);
    EXPECT_THROW(make_submit_reply(reports.at(index)), std::logic_error);
    EXPECT_THROW(make_resolve_reply(reports.at(index), std::nullopt), std::logic_error);
  }
}

TEST(ResolveReply, ImpossibleOrder_Throws)
{
  const ProcessingReport accepted = make_report(ProcessingOutcome::COMPLETED, true);
  EXPECT_THROW(make_resolve_reply(accepted, std::nullopt), std::logic_error);
  EXPECT_THROW(
    make_resolve_reply(accepted, make_order(static_cast<OrderState>(99))), std::logic_error);
}
