// 订单快照取样时点的测试：每个内核事件正常处理完时写一份，写不进时停止受理
// （04 第 8 节“取样时点”，第 4.6 节第 6 项）。快照的内容由 test_check_log_snapshot 核对。

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/check_log_snapshot.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/service_reply.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::CancelNav;
using wcs::core::CancelRequested;
using wcs::core::CargoLocation;
using wcs::core::Event;
using wcs::core::InvariantViolation;
using wcs::core::OrderSubmitted;
using wcs::core::RaiseAlarm;
using wcs::core::ReleaseAmrRequested;
using wcs::core::ResolveRequested;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::core::StartTimer;
using wcs::core::TimerFired;
using wcs::server::ActionStatus;
using wcs::server::CheckLogRecord;
using wcs::server::GoalAccepted;
using wcs::server::NavResultReceived;
using wcs::server::OrderEvent;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::SendStage;
using wcs::server::StationResultReceived;
using wcs::server::StopCause;
using wcs::server::StopTrigger;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char * const KERNEL_REPLY_2 = "内核原来的应答：接受，订单号 ORD-000002";

// 与 submit 提交的内容相同。
const OrderSubmitted SUBMIT_1{"request-1", "station_1", "station_2", "cargo_1"};
const OrderSubmitted SUBMIT_2{"request-2", "station_3", "station_4", "cargo_2"};

// 两个目标、一个取消、一个定时器、一个报警。定时器是最后一次对外调用。
const std::vector<wcs::core::Command> FULL_BATCH = {
  SendNav{NAV_2, "robot2", "station_3"},
  SendStationOp{EXTRA_LOAD, "station_3", "robot2", wcs::core::OpType::LOAD, "cargo_2"},
  CancelNav{NAV_1}, StartTimer{"cancel-ORD-000001", 5, 2}, RaiseAlarm{ORDER_2, "注入的报警"}};

std::string encode(const CheckLogRecord & record)
{
  return wcs::server::encode_record(1, 2, RUN_ID, record.kind, record.fields);
}

/// 已经写成功的快照，编码成整行。
Lines snapshot_lines(const Bench & bench)
{
  Lines lines;
  for (const CheckLogRecord & record : bench.script.records) {
    if (record.kind == "SNAPSHOT") {
      lines.push_back(encode(record));
    }
  }
  return lines;
}

/// 用刚处理完的内核状态直接生成的快照。
std::string expected_snapshot(
  const Bench & bench, const Event & event, const ProcessingReport & report)
{
  return encode(
    wcs::server::make_snapshot_record(
      event, report.result.value().changes, wcs::core::copy_core_state(bench.orchestrator)));
}

void clear_script(Bench & bench)
{
  bench.script.records.clear();
  bench.script.timeline.clear();
}

/// 因快照写不进而停止，现场是 order_id 和 op_id。
/// 快照恰好试过一次，并且是最后一件事：不重取，之后也没有调用。
void expect_snapshot_stop(
  const Bench & bench, const ProcessingReport & report, const std::string & order_id,
  const std::string & op_id)
{
  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  ASSERT_TRUE(bench.stop_state.is_stopped());
  const StopCause cause = bench.stop_state.first_cause().value();
  EXPECT_EQ(cause.trigger, StopTrigger::CHECK_LOG_FAILED);
  EXPECT_EQ(cause.reason, "记录种类 SNAPSHOT");
  EXPECT_EQ(cause.step, "写订单快照");
  EXPECT_EQ(cause.order_id, order_id);
  EXPECT_EQ(cause.op_id, op_id);
  EXPECT_EQ(alarm_lines(report), (Lines{"stopped " + op_id}));
  const Lines & timeline = bench.script.timeline;
  ASSERT_FALSE(timeline.empty());
  EXPECT_EQ(timeline.back(), "log-failed SNAPSHOT");
  EXPECT_EQ(std::count(timeline.begin(), timeline.end(), "log-failed SNAPSHOT"), 1);
  EXPECT_EQ(std::count(timeline.begin(), timeline.end(), "copy after"), 1);
  EXPECT_TRUE(snapshot_lines(bench).empty());
}

/// 一个请求，以及它的快照写不进时停止原因应有的编号。
struct RequestCase
{
  std::string name;
  std::function<void(Bench &)> prepare;
  Event request;
  std::string order_id;
  std::string op_id;
};

/// 订单 1 正在装货。
void start_load(Bench & bench)
{
  accept_order(bench);
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
}

/// 订单 1 的装货返回 FAULT，订单进入人工核验。
void fail_load(Bench & bench)
{
  start_load(bench);
  bench.processor.handle_fact(
    StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 3, ""});  // FAULT
}

/// 订单 1 的取消超时，车辆被隔离。
void quarantine_vehicle(Bench & bench)
{
  start_order(bench);
  bench.processor.handle_request(CancelRequested{ORDER_1});
  bench.processor.handle_fact(TimerFired{"cancel-ORD-000001", 2});
}

/// 处理这个请求时快照写不进：核对请求是否被接受，以及停止原因中的编号。
void expect_request_scene(const RequestCase & item, bool is_accepted)
{
  SCOPED_TRACE(item.name);
  Bench bench;
  item.prepare(bench);
  clear_script(bench);
  bench.script.failing_record = "SNAPSHOT";

  const ProcessingReport report = bench.processor.handle_request(item.request);

  ASSERT_EQ(report.result.value().reply.value().accepted, is_accepted);
  expect_snapshot_stop(bench, report, item.order_id, item.op_id);
}

}  // namespace

TEST(SnapshotSampling, SubmitOrder_OneSnapshotAfterLastCall)
{
  Bench bench;
  bring_up(bench);
  clear_script(bench);

  const ProcessingReport report = submit(bench, 1);

  EXPECT_EQ(report.outcome, ProcessingOutcome::COMPLETED);
  EXPECT_EQ(snapshot_lines(bench), (Lines{expected_snapshot(bench, SUBMIT_1, report)}));
  EXPECT_EQ(
    bench.script.timeline, (Lines{
    "copy before", "handle OrderSubmitted", "copy after", "check",
    std::string("log SEND_BEGIN ") + NAV_1 + " SEND_NAV", "check robot1",
    std::string("nav ") + NAV_1 + " ORD-000001 robot1 station_1",
    std::string("response ") + NAV_1,
    std::string("log SEND_STAGE ") + NAV_1 + " SEND_NAV CALLED", "log SNAPSHOT"}));
}

TEST(SnapshotSampling, OnlyKernelEvents_OneSnapshotEach)
{
  struct Step
  {
    std::string name;
    std::function<ProcessingReport(Bench &)> act;
    std::optional<Event> event;  // 交给内核的事件；不交给内核时为空
  };
  const auto handle = [](const wcs::server::ShellFact & fact) {
      return [fact](Bench & bench) {return bench.processor.handle_fact(fact);};
    };
  const std::vector<Step> steps = {
    {"离线，没有命令", handle(wcs::core::DeviceOffline{"robot2"}),
      wcs::core::DeviceOffline{"robot2"}},
    {"提交", [](Bench & bench) {return submit(bench, 1);}, SUBMIT_1},
    {"受理计时到期",
      [](Bench & bench) {return bench.processor.handle_response_timeout(NAV_1);}, std::nullopt},
    {"受理", handle(GoalAccepted{NAV_1}), std::nullopt},
    {"一轮结束", handle(wcs::server::PollRoundEnded{}), std::nullopt},
    {"定时器已作废", handle(wcs::core::TimerFired{"没有登记", 1}), std::nullopt},
    {"请求被内核拒绝，没有命令",
      [](Bench & bench) {return bench.processor.handle_request(CancelRequested{"ORD-9"});},
      CancelRequested{"ORD-9"}},
    {"导航结果", handle(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED}),
      wcs::core::NavFinished{NAV_1, wcs::core::NavResult::SUCCEEDED, ""}}};
  Bench bench;
  bring_up(bench);
  for (const Step & step : steps) {
    SCOPED_TRACE(step.name);
    clear_script(bench);

    const ProcessingReport report = step.act(bench);

    EXPECT_EQ(report.outcome, ProcessingOutcome::COMPLETED);
    Lines expected;
    if (step.event.has_value()) {
      expected.push_back(expected_snapshot(bench, step.event.value(), report));
    }
    EXPECT_EQ(snapshot_lines(bench), expected);
  }
}

TEST(SnapshotSampling, StoppedOrShutdownBlocked_NoSnapshot)
{
  struct BlockCase
  {
    std::string name;
    ProcessingOutcome outcome;
    std::function<void(Bench &)> inject;
  };
  const std::vector<BlockCase> cases = {
    {"程序错误", ProcessingOutcome::STOPPED,
      [](Bench & bench) {
        bench.kernel.change_result = [](wcs::core::HandleResult & result) {
            result.program_error = true;
          };
      }},
    {"不变量违反", ProcessingOutcome::STOPPED,
      [](Bench & bench) {
        bench.kernel.check_result = std::vector<InvariantViolation>{InvariantViolation{}};
      }},
    {"预检失败", ProcessingOutcome::STOPPED,
      [](Bench & bench) {bench.script.devices.erase("station_3");}},
    {"执行中抛出异常", ProcessingOutcome::STOPPED,
      [](Bench & bench) {
        on_line(bench, "check station_3", []() {throw std::runtime_error("注入的内部错误");});
      }},
    {"调用内核之前看到关闭", ProcessingOutcome::SHUTDOWN_BLOCKED,
      [](Bench & bench) {on_line(bench, "copy before", [&bench]() {bench.is_shutdown = true;});}},
    {"命令执行之前看到关闭", ProcessingOutcome::SHUTDOWN_BLOCKED,
      [](Bench & bench) {on_line(bench, "check", [&bench]() {bench.is_shutdown = true;});}},
    {"发送阶段记录写不进", ProcessingOutcome::STOPPED,
      [](Bench & bench) {
        bench.script.failing_record = std::string("SEND_STAGE ") + NAV_2 + " SEND_NAV CALLED";
      }}};
  for (const BlockCase & block : cases) {
    SCOPED_TRACE(block.name);
    Bench bench;
    accept_order(bench);
    replace_batch(bench, FULL_BATCH);
    clear_script(bench);
    block.inject(bench);

    const ProcessingReport report = submit(bench, 2);

    EXPECT_EQ(report.outcome, block.outcome);
    EXPECT_TRUE(snapshot_lines(bench).empty());
  }
}

TEST(SnapshotSampling, ShutdownAfterLastCall_StillSampled)
{
  Bench bench;
  accept_order(bench);
  replace_batch(bench, FULL_BATCH);
  clear_script(bench);
  on_line(
    bench, "timer cancel-ORD-000001 5s gen2", [&bench]() {bench.is_shutdown = true;});

  const ProcessingReport report = submit(bench, 2);

  EXPECT_TRUE(bench.is_shutdown);
  EXPECT_EQ(report.outcome, ProcessingOutcome::COMPLETED);
  EXPECT_EQ(snapshot_lines(bench), (Lines{expected_snapshot(bench, SUBMIT_2, report)}));
  EXPECT_EQ(bench.script.timeline.back(), "log SNAPSHOT");
}

TEST(SnapshotSampling, RequestSnapshotFails_StoppedDuringProcessing)
{
  Bench bench;
  accept_order(bench);
  clear_script(bench);
  bench.script.failing_record = "SNAPSHOT";

  const ProcessingReport report = submit(bench, 2);

  expect_snapshot_stop(bench, report, ORDER_2, "");
  const wcs::server::ServiceReply reply = make_service_reply(report);
  EXPECT_EQ(reply.outcome, wcs::server::ReplyOutcome::UNCERTAIN);
  EXPECT_EQ(reply.reason_code, "STOPPED_DURING_PROCESSING");
  EXPECT_EQ(
    reply.reason, "处理本次请求时系统停止受理，结果不确定，设备命令可能已发出，须核实");
  ASSERT_FALSE(report.shell_alarms.empty());
  EXPECT_NE(report.shell_alarms.back().reason.find(KERNEL_REPLY_2), std::string::npos);
  ASSERT_EQ(report.logs.size(), 1u);
  EXPECT_EQ(report.logs.front().text, KERNEL_REPLY_2);

  wcs::server::OrderEventStream stream(RUN_ID);
  const std::vector<OrderEvent> events = stream.take(report).events;
  ASSERT_GE(events.size(), 2u);  // 至少有内核记录和停止报警
  for (const OrderEvent & event : events) {
    EXPECT_TRUE(event.is_stop_triggering_batch) << event.trigger;
  }
  EXPECT_EQ(events.back().trigger, "SystemStopped");

  EXPECT_EQ(record_of(bench, NAV_2).stage, SendStage::WAITING_ACCEPT);
  EXPECT_FALSE(record_of(bench, NAV_2).unsent_reason.has_value());
}

// 请求被接受之后停止，现场带上请求涉及的编号；核验和解除隔离按操作号找到订单号。
TEST(SnapshotSampling, AcceptedRequestSnapshotFails_SceneHasRequestIds)
{
  const std::vector<RequestCase> cases = {
    {"取消", accept_order, CancelRequested{ORDER_1}, ORDER_1, ""},
    {"人工核验", fail_load,
      ResolveRequested{ORDER_1, LOAD_1, CargoLocation::SOURCE, true, false, ""}, ORDER_1, LOAD_1},
    {"解除隔离", quarantine_vehicle, ReleaseAmrRequested{"robot1", NAV_1, ""}, ORDER_1, NAV_1}};
  for (const RequestCase & item : cases) {
    expect_request_scene(item, true);
  }
}

// 被拒绝的请求同样只看编号对不对得上：调用方给错的不写，即使外壳记得这个操作号。
TEST(SnapshotSampling, RejectedRequestSnapshotFails_SceneHasOnlyVerifiedIds)
{
  const std::vector<RequestCase> cases = {
    {"取消，订单不存在", accept_order, CancelRequested{"ORD-9"}, "", ""},
    {"取消，订单正在装货", start_load, CancelRequested{ORDER_1}, ORDER_1, ""},
    {"人工核验，没有确认设备停止", fail_load,
      ResolveRequested{ORDER_1, LOAD_1, CargoLocation::SOURCE, false, false, ""}, ORDER_1, LOAD_1},
    {"人工核验，操作号不是当前的", fail_load,
      ResolveRequested{ORDER_1, NAV_1, CargoLocation::SOURCE, true, false, ""}, ORDER_1, ""},
    {"解除隔离，车辆没有隔离", accept_order, ReleaseAmrRequested{"robot1", NAV_1, ""}, "", ""},
    {"解除隔离，操作号不对", quarantine_vehicle,
      ReleaseAmrRequested{"robot1", LOAD_1, ""}, "", ""}};
  for (const RequestCase & item : cases) {
    expect_request_scene(item, false);
  }
}

// 调用内核之后的任何一步出错，现场都带上能核实的编号，不用等到执行命令。
TEST(SnapshotSampling, RequestStepThrows_SceneHasVerifiedIds)
{
  const std::vector<RequestCase> cases = {
    {"取消", accept_order, CancelRequested{ORDER_1}, ORDER_1, ""},
    {"人工核验", fail_load,
      ResolveRequested{ORDER_1, LOAD_1, CargoLocation::SOURCE, true, false, ""}, ORDER_1, LOAD_1},
    {"人工核验，操作号不是当前的", fail_load,
      ResolveRequested{ORDER_1, NAV_1, CargoLocation::SOURCE, true, false, ""}, ORDER_1, ""},
    {"解除隔离", quarantine_vehicle, ReleaseAmrRequested{"robot1", NAV_1, ""}, ORDER_1, NAV_1}};
  for (const RequestCase & item : cases) {
    const Lines steps = {
      "handle " + wcs::core::event_type_name(item.request), "copy after", "check"};
    for (const std::string & line : steps) {
      SCOPED_TRACE(item.name + "，" + line);
      Bench bench;
      item.prepare(bench);
      on_line(bench, line, []() {throw std::runtime_error("注入的内部错误");});

      bench.processor.handle_request(item.request);

      ASSERT_TRUE(bench.stop_state.is_stopped());
      const StopCause cause = bench.stop_state.first_cause().value();
      EXPECT_EQ(cause.reason, "注入的内部错误");
      EXPECT_EQ(cause.order_id, item.order_id);
      EXPECT_EQ(cause.op_id, item.op_id);
    }
  }
}

TEST(SnapshotSampling, DeviceResultSnapshotFails_SceneIsThatOperation)
{
  Bench bench;
  accept_order(bench);
  clear_script(bench);
  bench.script.failing_record = "SNAPSHOT";

  const ProcessingReport report =
    bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});

  expect_snapshot_stop(bench, report, ORDER_1, NAV_1);
  EXPECT_EQ(record_of(bench, LOAD_1).stage, SendStage::WAITING_ACCEPT);
}

TEST(SnapshotSampling, DamagedState_StopsWithoutSnapshot)
{
  Bench bench;
  accept_order(bench);
  clear_script(bench);
  // 订单 1 不在这一批中，预检查不到它，只有生成快照时才会发现。
  bench.kernel.change_after = [](wcs::core::CoreStateCopy & state) {
      state.orders.at(ORDER_1).active_op_id = "OP-MISSING";
    };
  bench.kernel.check_result = std::vector<InvariantViolation>{};

  const ProcessingReport report = submit(bench, 2);

  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  ASSERT_TRUE(bench.stop_state.is_stopped());
  const StopCause cause = bench.stop_state.first_cause().value();
  EXPECT_EQ(cause.trigger, StopTrigger::STEP_THREW);
  EXPECT_EQ(cause.step, "写订单快照");
  EXPECT_EQ(cause.reason.rfind("不能生成订单快照: ", 0), 0u) << cause.reason;
  EXPECT_EQ(alarm_lines(report), (Lines{"stopped "}));
  EXPECT_TRUE(snapshot_lines(bench).empty());
  EXPECT_EQ(record_of(bench, NAV_2).stage, SendStage::WAITING_ACCEPT);
}

// 刚经 T17 完成的订单在处理后的状态中已是终态，只能由变更集找出来，而且只收录这一次。
TEST(SnapshotSampling, T17_CompletedOrderSampledOnce)
{
  const char * const NAV_DEST_1 = "ORD-000001-03-NAV_DEST";
  const char * const UNLOAD_1 = "ORD-000001-04-UNLOAD";
  Bench bench;
  accept_order(bench);
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  bench.processor.handle_fact(
    StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 0, ""});
  bench.processor.handle_fact(NavResultReceived{NAV_DEST_1, ActionStatus::SUCCEEDED});
  ASSERT_EQ(order_state(bench, ORDER_1), wcs::core::OrderState::UNLOADING);
  clear_script(bench);

  const ProcessingReport unloaded = bench.processor.handle_fact(
    StationResultReceived{UNLOAD_1, ActionStatus::SUCCEEDED, true, 0, "已放下"});

  EXPECT_EQ(unloaded.outcome, ProcessingOutcome::COMPLETED);
  const wcs::core::StationFinished finished{
    UNLOAD_1, wcs::core::StationResultCode::SUCCEEDED, "已放下"};
  const Lines completed = snapshot_lines(bench);
  EXPECT_EQ(completed, (Lines{expected_snapshot(bench, finished, unloaded)}));
  ASSERT_EQ(completed.size(), 1u);
  EXPECT_NE(
    completed.front().find(
      R"("orders":[{"replaced":[],"order_id":"ORD-000001","state":"COMPLETED",)"),
    std::string::npos) << completed.front();
  clear_script(bench);

  const wcs::core::DeviceOffline unrelated{"robot2"};
  const ProcessingReport later = bench.processor.handle_fact(unrelated);

  const Lines after = snapshot_lines(bench);
  EXPECT_EQ(after, (Lines{expected_snapshot(bench, unrelated, later)}));
  ASSERT_EQ(after.size(), 1u);
  EXPECT_NE(after.front().find(R"("orders":[],)"), std::string::npos) << after.front();
}
