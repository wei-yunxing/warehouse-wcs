// 核实清单所需的数据来源：没有交给内核的事件、停止或关闭之后处理到的设备结果、
// 被关闭拦截的内核结果（04 第 4.6、4.7 节）。三项都比对条数、次序和全部字段。

#include <gtest/gtest.h>

#include <functional>
#include <optional>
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
#include "wcs_server/event_processor.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::CancelNav;
using wcs::core::CancelRequested;
using wcs::core::Command;
using wcs::core::DeviceOffline;
using wcs::core::Event;
using wcs::core::EventRecord;
using wcs::core::HandleResult;
using wcs::core::NavFinished;
using wcs::core::OrderState;
using wcs::core::OrderSubmitted;
using wcs::core::RaiseAlarm;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::core::StartTimer;
using wcs::core::StationFinished;
using wcs::core::TimerFired;
using wcs::server::ActionStatus;
using wcs::server::LateResult;
using wcs::server::NavResultReceived;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::StationResultReceived;
using wcs::server::SubstituteFailure;

namespace
{

const char * const CANCEL_TIMER = "cancel-ORD-000001";
const char * const UNKNOWN_LOAD = "ORD-000009-02-LOAD";  // 外壳没有登记过

const NavResultReceived NAV_1_SUCCEEDED{NAV_1, ActionStatus::SUCCEEDED};

// 两个目标、一个取消、一个定时器、一个报警。
const std::vector<Command> FULL_BATCH = {
  SendNav{NAV_2, "robot2", "station_3"},
  SendStationOp{EXTRA_LOAD, "station_3", "robot2", wcs::core::OpType::LOAD, "cargo_2"},
  CancelNav{NAV_1}, StartTimer{CANCEL_TIMER, 5, 2}, RaiseAlarm{ORDER_2, "注入的报警"}};

void throw_injected()
{
  throw std::runtime_error("注入的内部错误");
}

// ---------- 写成文字再比对，每个字段都写出 ----------

/// 本文件用到的几种事件；出现其他种类时只写种类名，比对必然不符。
std::string event_text(const Event & event)
{
  std::string text = wcs::core::event_type_name(event);
  if (std::holds_alternative<OrderSubmitted>(event)) {
    const OrderSubmitted submitted = std::get<OrderSubmitted>(event);
    text += "|" + submitted.client_request_id + "|" + submitted.source_station + "|" +
      submitted.dest_station + "|" + submitted.cargo_id;
  } else if (std::holds_alternative<NavFinished>(event)) {
    const NavFinished nav = std::get<NavFinished>(event);
    text += "|" + nav.op_id + "|" + std::to_string(static_cast<int>(nav.result)) + "|" +
      nav.reason;
  } else if (std::holds_alternative<StationFinished>(event)) {
    const StationFinished station = std::get<StationFinished>(event);
    text += "|" + station.op_id + "|" + std::to_string(static_cast<int>(station.code)) + "|" +
      station.detail;
  } else if (std::holds_alternative<TimerFired>(event)) {
    const TimerFired timer = std::get<TimerFired>(event);
    text += "|" + timer.timer_id + "|" + std::to_string(timer.generation);
  } else if (std::holds_alternative<DeviceOffline>(event)) {
    text += "|" + std::get<DeviceOffline>(event).device_id;
  }
  return text;
}

Lines event_lines(const Bench & bench)
{
  Lines lines;
  for (const Event & event : bench.processor.unfinished_work().events_not_handed) {
    lines.push_back(event_text(event));
  }
  return lines;
}

std::string late_text(const LateResult & late)
{
  std::string text;
  if (std::holds_alternative<NavResultReceived>(late.result)) {
    const NavResultReceived nav = std::get<NavResultReceived>(late.result);
    text = "nav|" + nav.op_id + "|" + std::to_string(static_cast<int>(nav.status));
  } else {
    const StationResultReceived station = std::get<StationResultReceived>(late.result);
    text = "station|" + station.op_id + "|" + std::to_string(static_cast<int>(station.status)) +
      "|" + (station.has_result ? "有结果体" : "没有结果体") + "|" +
      std::to_string(static_cast<int>(station.code)) + "|" + station.detail;
  }
  return text + (late.is_after_stop ? "|已停止" : "") +
         (late.is_after_shutdown ? "|已请求关闭" : "");
}

Lines late_lines(const Bench & bench)
{
  Lines lines;
  for (const LateResult & late : bench.processor.unfinished_work().late_results) {
    lines.push_back(late_text(late));
  }
  return lines;
}

std::string command_text(const Command & command)
{
  if (std::holds_alternative<SendNav>(command)) {
    const SendNav nav = std::get<SendNav>(command);
    return "SendNav|" + nav.op_id + "|" + nav.amr_id + "|" + nav.target;
  }
  if (std::holds_alternative<SendStationOp>(command)) {
    const SendStationOp station = std::get<SendStationOp>(command);
    return "SendStationOp|" + station.op_id + "|" + station.station_id + "|" + station.amr_id +
           "|" + std::to_string(static_cast<int>(station.op_type)) + "|" + station.cargo_id;
  }
  if (std::holds_alternative<CancelNav>(command)) {
    return "CancelNav|" + std::get<CancelNav>(command).op_id;
  }
  if (std::holds_alternative<StartTimer>(command)) {
    const StartTimer timer = std::get<StartTimer>(command);
    return "StartTimer|" + timer.timer_id + "|" + std::to_string(timer.duration_sec) + "|" +
           std::to_string(timer.generation);
  }
  if (std::holds_alternative<RaiseAlarm>(command)) {
    const RaiseAlarm alarm = std::get<RaiseAlarm>(command);
    return "RaiseAlarm|" + alarm.order_id + "|" + alarm.reason;
  }
  return "CancelTimer|" + std::get<wcs::core::CancelTimer>(command).timer_id;
}

std::string state_text(const std::optional<OrderState> & state)
{
  return state.has_value() ? std::to_string(static_cast<int>(state.value())) : "无";
}

std::string record_text(const EventRecord & record)
{
  return record.order_id.value_or("无") + "|" + state_text(record.from_state) + "|" +
         state_text(record.to_state) + "|" + record.trigger + "|" +
         record.trigger_op_id.value_or("无") + "|" + record.reason;
}

/// 结果中按顺序排列的部分：命令、事件记录、下一个订单序号、应答、程序错误标志。
Lines ordered_lines(const HandleResult & result)
{
  Lines lines;
  for (const Command & command : result.commands) {
    lines.push_back(command_text(command));
  }
  for (const EventRecord & record : result.changes.events) {
    lines.push_back(record_text(record));
  }
  lines.push_back("序号 " + std::to_string(result.changes.next_order_seq.value_or(-1)));
  if (result.reply.has_value()) {
    const wcs::core::Reply reply = result.reply.value();
    lines.push_back(
      std::string(reply.accepted ? "接受|" : "不接受|") + reply.order_id.value_or("无") + "|" +
      std::to_string(static_cast<int>(reply.reason)));
  }
  lines.push_back(result.program_error ? "程序错误" : "没有程序错误");
  return lines;
}

/// 两份内核结果的变更、命令和应答完全相同。
void expect_same_result(const HandleResult & actual, const HandleResult & expected)
{
  EXPECT_EQ(ordered_lines(actual), ordered_lines(expected));
  // 四张表的比法相同：编号一致，每一项没有不同的字段。
  const auto expect_same_map =
    [](const auto & left, const auto & right, const auto & differing_fields) {
      ASSERT_EQ(left.size(), right.size());
      for (const auto & entry : right) {
        ASSERT_EQ(left.count(entry.first), 1u) << entry.first;
        EXPECT_TRUE(differing_fields(left.at(entry.first), entry.second).empty()) << entry.first;
      }
    };
  expect_same_map(
    actual.changes.orders, expected.changes.orders, wcs::core::differing_order_fields);
  expect_same_map(
    actual.changes.operations, expected.changes.operations,
    wcs::core::differing_operation_fields);
  expect_same_map(
    actual.changes.holdings, expected.changes.holdings,
    wcs::core::differing_held_resources_fields);
  expect_same_map(
    actual.changes.vehicles, expected.changes.vehicles, wcs::core::differing_vehicle_fields);
}

void expect_nothing_kept(const Bench & bench)
{
  EXPECT_EQ(event_lines(bench), Lines{});
  EXPECT_EQ(late_lines(bench), Lines{});
  EXPECT_FALSE(bench.processor.unfinished_work().blocked_result.has_value());
}

}  // namespace

TEST(UnfinishedWork, NormalRun_NothingKept)
{
  Bench bench;
  accept_order(bench);
  bench.timers.start(StartTimer{CANCEL_TIMER, 5, 1});
  bench.timers.cancel(CANCEL_TIMER);
  bench.timers.start(StartTimer{CANCEL_TIMER, 5, 2});

  const std::vector<ProcessingReport> reports = {
    bench.processor.handle_fact(NAV_1_SUCCEEDED),
    bench.processor.handle_fact(
      StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 0, ""}),
    bench.processor.handle_fact(TimerFired{CANCEL_TIMER, 1}),  // 已经作废
    bench.processor.handle_fact(TimerFired{CANCEL_TIMER, 2}),
    bench.processor.handle_request(CancelRequested{"ORD-9"})};  // 被内核拒绝

  for (const ProcessingReport & report : reports) {
    EXPECT_EQ(report.outcome, ProcessingOutcome::COMPLETED);
  }
  EXPECT_FALSE(reports.at(2).is_handle_called);
  EXPECT_FALSE(reports.at(4).result.value().reply.value().accepted);
  expect_nothing_kept(bench);
}

// ---------- 没有交给内核的事件 ----------

TEST(UnfinishedWork, StoppedBeforeHandle_EventKept)
{
  for (const bool is_shutdown : {true, false}) {
    SCOPED_TRACE(is_shutdown ? "看到关闭请求" : "复制状态时抛出异常");
    Bench bench;
    accept_order(bench);
    on_line(
      bench, "copy before", [&bench, is_shutdown]() {
        if (!is_shutdown) {
          throw_injected();
        }
        bench.is_shutdown = true;
      });

    const ProcessingReport report = bench.processor.handle_fact(NAV_1_SUCCEEDED);

    EXPECT_EQ(
      report.outcome,
      is_shutdown ? ProcessingOutcome::SHUTDOWN_BLOCKED : ProcessingOutcome::STOPPED);
    EXPECT_FALSE(report.is_handle_called);
    EXPECT_EQ(event_lines(bench), (Lines{std::string("NavFinished|") + NAV_1 + "|0|"}));
    // 开始处理这个结果时还没有停止，也没有提出关闭。
    EXPECT_EQ(late_lines(bench), Lines{});
    EXPECT_FALSE(bench.processor.unfinished_work().blocked_result.has_value());
  }
}

TEST(UnfinishedWork, RequestSeesShutdownBeforeHandle_RequestKept)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, "copy before", [&bench]() {bench.is_shutdown = true;});

  const ProcessingReport report = submit(bench, 1);

  EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
  EXPECT_EQ(
    event_lines(bench), (Lines{"OrderSubmitted|request-1|station_1|station_2|cargo_1"}));
  EXPECT_EQ(late_lines(bench), Lines{});
  EXPECT_FALSE(bench.processor.unfinished_work().blocked_result.has_value());
}

TEST(UnfinishedWork, KernelThrows_EventCountsAsHanded)
{
  Bench bench;
  accept_order(bench);
  on_line(bench, "handle NavFinished", throw_injected);

  const ProcessingReport report = bench.processor.handle_fact(NAV_1_SUCCEEDED);

  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  EXPECT_TRUE(bench.stop_state.is_stopped());
  EXPECT_TRUE(report.is_handle_called);
  EXPECT_FALSE(report.result.has_value());
  expect_nothing_kept(bench);
}

// ---------- 停止受理或关闭请求提出之后 ----------

TEST(UnfinishedWork, AfterStop_OnlyResultsAndTimersKept)
{
  Bench bench;
  accept_order(bench);
  bench.timers.start(StartTimer{CANCEL_TIMER, 5, 2});
  bench.script.check_result = wcs::server::ServerCheck::NOT_READY;
  submit(bench, 2);  // 订单 2 的导航没有发出，可以代投失败
  stop_system(bench);
  expect_nothing_kept(bench);

  bench.processor.handle_fact(NAV_1_SUCCEEDED);
  bench.is_shutdown = true;
  bench.processor.handle_fact(
    StationResultReceived{UNKNOWN_LOAD, ActionStatus::ABORTED, true, 3, "夹爪故障"});
  bench.processor.handle_fact(TimerFired{CANCEL_TIMER, 2});
  bench.processor.handle_fact(TimerFired{CANCEL_TIMER, 1});  // 没有登记，已经作废
  bench.processor.handle_fact(DeviceOffline{"robot1"});
  bench.processor.handle_fact(SubstituteFailure{NAV_2, "外壳：动作服务器不可用，目标未发送"});
  bench.processor.handle_request(CancelRequested{ORDER_1});

  EXPECT_FALSE(bench.records.find(UNKNOWN_LOAD).has_value());
  EXPECT_EQ(
    late_lines(bench), (Lines{
    std::string("nav|") + NAV_1 + "|4|已停止",
    std::string("station|") + UNKNOWN_LOAD + "|6|有结果体|3|夹爪故障|已停止|已请求关闭"}));
  EXPECT_EQ(event_lines(bench), (Lines{std::string("TimerFired|") + CANCEL_TIMER + "|2"}));
  EXPECT_FALSE(bench.processor.unfinished_work().blocked_result.has_value());
}

TEST(UnfinishedWork, ResultsAfterShutdown_KeptAsResultAndEvent)
{
  Bench bench;
  accept_order(bench);
  bench.processor.handle_fact(NAV_1_SUCCEEDED);
  bench.is_shutdown = true;

  bench.processor.handle_fact(
    StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 0, "已装好"});
  bench.processor.handle_fact(NAV_1_SUCCEEDED);

  EXPECT_FALSE(bench.stop_state.is_stopped());
  EXPECT_EQ(
    late_lines(bench), (Lines{
    std::string("station|") + LOAD_1 + "|4|有结果体|0|已装好|已请求关闭",
    std::string("nav|") + NAV_1 + "|4|已请求关闭"}));
  EXPECT_EQ(
    event_lines(bench), (Lines{
    std::string("StationFinished|") + LOAD_1 + "|0|已装好",
    std::string("NavFinished|") + NAV_1 + "|0|"}));
  EXPECT_FALSE(bench.processor.unfinished_work().blocked_result.has_value());
}

// ---------- 被关闭拦截的内核结果 ----------

TEST(UnfinishedWork, BatchBlockedByShutdown_KernelResultKept)
{
  Bench bench;
  accept_order(bench);
  replace_batch(bench, FULL_BATCH);
  HandleResult given;  // 内核交给外壳的内容
  const std::function<void(HandleResult &)> change = bench.kernel.change_result;
  bench.kernel.change_result = [change, &given](HandleResult & result) {
      change(result);
      given = result;
    };
  on_line(bench, "check", [&bench]() {bench.is_shutdown = true;});

  const ProcessingReport report = submit(bench, 2);

  EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
  EXPECT_EQ(event_lines(bench), Lines{});
  EXPECT_EQ(late_lines(bench), Lines{});
  ASSERT_EQ(given.commands.size(), FULL_BATCH.size());
  ASSERT_FALSE(given.changes.events.empty());
  ASSERT_TRUE(given.reply.has_value());
  ASSERT_TRUE(bench.processor.unfinished_work().blocked_result.has_value());
  expect_same_result(bench.processor.unfinished_work().blocked_result.value(), given);

  // 之后没有交给内核的事件也算被关闭拦截，但没有内核结果，不能把上面那份冲掉。
  bench.processor.handle_fact(DeviceOffline{"robot2"});
  EXPECT_EQ(event_lines(bench), (Lines{"DeviceOffline|robot2"}));
  ASSERT_TRUE(bench.processor.unfinished_work().blocked_result.has_value());
  expect_same_result(bench.processor.unfinished_work().blocked_result.value(), given);
}

TEST(UnfinishedWork, BlockedBatchThenRecordFails_ResultNotKept)
{
  Bench bench;
  accept_order(bench);
  replace_batch(bench, FULL_BATCH);
  on_line(bench, "check", [&bench]() {bench.is_shutdown = true;});
  bench.script.failing_record = std::string("SEND_BEGIN ") + EXTRA_LOAD + " SEND_STATION_OP";

  const ProcessingReport report = submit(bench, 2);

  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  EXPECT_TRUE(report.result.has_value());
  EXPECT_TRUE(report.shutdown_seen_at.has_value());
  expect_nothing_kept(bench);
}

TEST(UnfinishedWork, ProgramError_TriggeringResultNotKept)
{
  Bench bench;
  accept_order(bench);
  bench.kernel.change_result = [](HandleResult & result) {result.program_error = true;};

  const ProcessingReport report = bench.processor.handle_fact(NAV_1_SUCCEEDED);

  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  EXPECT_TRUE(report.result.has_value());
  expect_nothing_kept(bench);
}
