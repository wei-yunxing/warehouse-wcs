// 停止受理之后各种输入的测试（04 第 4.6 节“停止受理期间”）。

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"

using wcs::core::CancelRequested;
using wcs::core::DeviceOffline;
using wcs::core::DeviceOnline;
using wcs::core::DeviceReadyChanged;
using wcs::core::Event;
using wcs::core::HandleResult;
using wcs::core::OrderState;
using wcs::core::OrderSubmitted;
using wcs::core::ReleaseAmrRequested;
using wcs::core::ResolveRequested;
using wcs::core::TimerFired;
using wcs::server::ActionStatus;
using wcs::server::CancelReplied;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecord;
using wcs::server::PollRoundEnded;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::SendStage;
using wcs::server::ServerCheck;
using wcs::server::ShellFact;
using wcs::server::StationResultReceived;
using wcs::server::StopTrigger;

namespace
{

const char * const CANCEL_TIMER = "cancel-ORD-000001";

/// 订单 1 正在装货，装货目标等待受理。
void start_loading(Bench & bench)
{
  accept_order(bench);
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  bench.script.calls.clear();
}

/// 已停止时处理一个事实：只记录，没有任何内核或设备、定时器调用，也没有报警。
void expect_recorded_only(Bench & bench, const ShellFact & fact)
{
  const ProcessingReport report = bench.processor.handle_fact(fact);
  EXPECT_EQ(report.outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_FALSE(report.is_handle_called);
  EXPECT_TRUE(report.shell_alarms.empty());
  EXPECT_FALSE(report.logs.empty());
  EXPECT_TRUE(bench.script.calls.empty());
}

}  // namespace

TEST(EventProcessor, StopWhileDraining_RestRecordedRequestNotProcessed)
{
  Bench bench;
  accept_order(bench);
  submit(bench, 2);  // 订单 2 的导航等待受理
  bench.script.calls.clear();
  bench.kernel.change_result = [](HandleResult & result) {result.program_error = true;};
  bench.queue.push(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  bench.queue.push(DeviceOffline{"robot1"});
  bench.queue.push(GoalRejected{NAV_2});

  ProcessingReport request;
  bench.loop.drain_then_run(
    [&]() {
      request = bench.processor.handle_request(
        OrderSubmitted{"request-3", "station_1", "station_2", "cargo_3"});
    });

  EXPECT_EQ(bench.script.calls, (Lines{"copy before", "handle NavFinished"}));
  ASSERT_EQ(bench.reports.size(), 3u);
  EXPECT_EQ(bench.reports.at(0).outcome, ProcessingOutcome::STOPPED);
  EXPECT_EQ(alarm_lines(bench.reports.at(0)), (Lines{std::string("stopped ") + NAV_1}));
  for (const ProcessingReport & later : {bench.reports.at(1), bench.reports.at(2), request}) {
    EXPECT_EQ(later.outcome, ProcessingOutcome::RECORDED_ONLY);
    EXPECT_FALSE(later.is_handle_called);
    EXPECT_FALSE(later.result.has_value());
    EXPECT_TRUE(later.shell_alarms.empty());
    EXPECT_EQ(later.logs.size(), 1u);
  }
  // 后两条只更新记录：内核仍认为 robot1 在线，拒绝没有代投失败。
  EXPECT_EQ(bench.observations.find("robot1").value().is_online, false);
  EXPECT_TRUE(bench.orchestrator.resources().find_vehicle("robot1").value().online);
  EXPECT_EQ(record_of(bench, NAV_2).stage, SendStage::REJECTED);
  EXPECT_EQ(order_state(bench, ORDER_2), OrderState::TO_SOURCE);
  EXPECT_FALSE(bench.orchestrator.find_order("ORD-000003").has_value());
  EXPECT_TRUE(bench.queue.is_empty());
}

TEST(AfterStop, QueuedFacts_RecordedOnly)
{
  // 服务器不可用，代投失败已经排进队列，这时系统停止。
  Bench bench;
  bring_up(bench);
  bench.script.check_result = ServerCheck::NOT_READY;
  submit(bench, 1);
  ASSERT_FALSE(bench.queue.is_empty());
  stop_system(bench);

  bench.loop.drain();

  ASSERT_EQ(bench.reports.size(), 1u);
  EXPECT_EQ(bench.reports.front().outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_EQ(order_state(bench, ORDER_1), OrderState::TO_SOURCE);
}

TEST(AfterStop, AnyInput_NoHandleNoCommand)
{
  Bench bench;
  start_loading(bench);
  stop_system(bench);

  for (const ShellFact & fact : std::vector<ShellFact>{
    GoalAccepted{LOAD_1},
    StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 0, ""},
    NavResultReceived{NAV_1, ActionStatus::SUCCEEDED}, TimerFired{CANCEL_TIMER, 1},
    DeviceOnline{"robot1"}, DeviceOffline{"robot1"}, DeviceReadyChanged{"robot1", true}})
  {
    SCOPED_TRACE(fact.index());
    expect_recorded_only(bench, fact);
  }
  // 一轮结束的标记同样只记录，但没有内容可写。
  const ProcessingReport round_end = bench.processor.handle_fact(PollRoundEnded{});
  EXPECT_EQ(round_end.outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_FALSE(round_end.is_handle_called);
  EXPECT_TRUE(round_end.shell_alarms.empty());
  EXPECT_TRUE(round_end.logs.empty());
  for (const Event & request : std::vector<Event>{
    OrderSubmitted{"request-3", "station_3", "station_4", "cargo_3"}, CancelRequested{ORDER_1},
    ResolveRequested{}, ReleaseAmrRequested{}})
  {
    SCOPED_TRACE(request.index());
    const ProcessingReport report = bench.processor.handle_request(request);
    EXPECT_EQ(report.outcome, ProcessingOutcome::RECORDED_ONLY);
    EXPECT_FALSE(report.is_handle_called);
    EXPECT_FALSE(report.result.has_value());
    EXPECT_EQ(report.logs.size(), 1u);
  }
  EXPECT_TRUE(bench.script.calls.empty());
}

TEST(AfterStop, Facts_UpdateOperationRecords)
{
  Bench bench;
  start_loading(bench);
  stop_system(bench);

  bench.processor.handle_fact(GoalAccepted{LOAD_1});
  EXPECT_EQ(record_of(bench, LOAD_1).stage, SendStage::ACCEPTED);

  bench.processor.handle_fact(
    StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 0, "说明"});
  EXPECT_EQ(record_of(bench, LOAD_1).stage, SendStage::ENDED);
  EXPECT_EQ(record_of(bench, LOAD_1).raw_results.size(), 1u);
  // 内核中的订单不变。
  EXPECT_EQ(order_state(bench, ORDER_1), OrderState::LOADING);

  bench.processor.handle_fact(DeviceReadyChanged{"robot1", false});
  EXPECT_EQ(bench.observations.find("robot1").value().is_ready, false);
}

TEST(AfterStop, LateAccept_CancelRecordedUnsent)
{
  Bench bench;
  start_order(bench);
  bench.processor.handle_request(CancelRequested{ORDER_1});
  ASSERT_TRUE(record_of(bench, NAV_1).has_cancel_intent);
  stop_system(bench);

  const ProcessingReport report = bench.processor.handle_fact(GoalAccepted{NAV_1});

  EXPECT_EQ(report.outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_TRUE(bench.script.calls.empty());
  const OperationRecord record = record_of(bench, NAV_1);
  EXPECT_EQ(record.stage, SendStage::ACCEPTED);
  EXPECT_EQ(record.unsent_cancel_reason, wcs::server::UnsentReason::STOP_BLOCKED);
  EXPECT_FALSE(record.is_cancel_attempted);
}

TEST(AfterStop, TimerExpired_RegistrationUntouched)
{
  Bench bench;
  start_order(bench);
  bench.processor.handle_request(CancelRequested{ORDER_1});
  stop_system(bench);

  expect_recorded_only(bench, TimerFired{CANCEL_TIMER, 2});

  EXPECT_TRUE(bench.timers.is_registered(CANCEL_TIMER, 2));
  EXPECT_EQ(order_state(bench, ORDER_1), OrderState::CANCELING);
}

TEST(AfterStop, PendingAndContractAlarms_StillRaised)
{
  Bench bench;
  start_loading(bench);
  stop_system(bench);

  // 仍在等待受理：报一次。
  const ProcessingReport pending = bench.processor.handle_response_timeout(LOAD_1);
  EXPECT_EQ(pending.outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_EQ(alarm_lines(pending), (Lines{std::string("pending ") + LOAD_1}));
  EXPECT_TRUE(bench.processor.handle_response_timeout(LOAD_1).shell_alarms.empty());
  // 已经不在等待：不报。
  EXPECT_TRUE(bench.processor.handle_response_timeout(NAV_1).shell_alarms.empty());

  // 不符合契约的装卸结果：报一次。
  const StationResultReceived bad{LOAD_1, ActionStatus::ABORTED, false, 0, ""};
  EXPECT_EQ(
    alarm_lines(bench.processor.handle_fact(bad)), (Lines{std::string("contract ") + LOAD_1}));
  EXPECT_TRUE(bench.processor.handle_fact(bad).shell_alarms.empty());
  EXPECT_TRUE(bench.script.calls.empty());
}

TEST(AfterStop, RecordError_OnlyLoggedFirstCauseKept)
{
  Bench bench;
  start_order(bench);
  stop_system(bench);

  // 没有尝试过取消，却收到取消回包：记录矛盾。
  const ProcessingReport report =
    bench.processor.handle_fact(CancelReplied{NAV_1, 0, true});

  EXPECT_EQ(report.outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_TRUE(report.shell_alarms.empty());
  ASSERT_EQ(report.logs.size(), 1u);
  EXPECT_NE(report.logs.front().text.find("首个原因不变"), std::string::npos);
  EXPECT_EQ(
    bench.stop_state.first_cause().value().trigger, StopTrigger::PROGRAM_ERROR);
}
