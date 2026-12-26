// 驱动回调中的异常使系统停止受理的测试（04 第 4.6 节第 3 项，07 第 1 节“驱动中的错误归类”）。
// 五种事实各在入队之前、入队之后抛出一次。

#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_log_verify.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"

using wcs::server::ActionStatus;
using wcs::server::CallbackKind;
using wcs::server::CancelReplied;
using wcs::server::CheckLogRecord;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecord;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::SendStage;
using wcs::server::ShellFact;
using wcs::server::StationResultReceived;
using wcs::server::StopCause;
using wcs::server::StopTrigger;

namespace
{

/// 一种事实：到达之前的准备、怎样上报，以及没有处理它时核实清单应有的内容。
struct FactCase
{
  std::string name;
  CallbackKind kind;
  std::string callback;  // 停止原因中的回调种类
  std::string op_id;
  std::function<void(Bench &)> prepare;
  std::function<void(Bench &)> report;
  std::string record_kind;
  std::string send_state;  // SHELL_OP 的 send_state
  std::string attempt;     // CANCEL 的 attempt；没有取消时为空
  SendStage stage;
};

void prepare_load(Bench & bench)
{
  accept_order(bench);
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  bench.processor.handle_fact(GoalAccepted{LOAD_1});
}

void prepare_cancel(Bench & bench)
{
  accept_order(bench);
  bench.processor.handle_request(wcs::core::CancelRequested{ORDER_1});
}

const std::vector<FactCase> FACT_CASES = {
  {"受理", CallbackKind::GOAL_RESPONSE, "受理应答", NAV_1, start_order,
    [](Bench & bench) {bench.sink.report(GoalAccepted{NAV_1});},
    "GOAL_RESPONSE", "WAITING_ACCEPTANCE", "", SendStage::WAITING_ACCEPT},
  {"拒绝", CallbackKind::GOAL_RESPONSE, "受理应答", NAV_1, start_order,
    [](Bench & bench) {bench.sink.report(GoalRejected{NAV_1});},
    "GOAL_RESPONSE", "WAITING_ACCEPTANCE", "", SendStage::WAITING_ACCEPT},
  {"取消回包", CallbackKind::CANCEL_REPLY, "取消回包", NAV_1, prepare_cancel,
    [](Bench & bench) {bench.sink.report(CancelReplied{NAV_1, 0, true});},
    "CANCEL_REPLY", "ACCEPTED_NO_RESULT", "CALLED_NO_REPLY", SendStage::ACCEPTED},
  {"导航结果", CallbackKind::NAV_RESULT, "导航结果", NAV_1, accept_order,
    [](Bench & bench) {bench.sink.report(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});},
    "RAW_RESULT", "ACCEPTED_NO_RESULT", "", SendStage::ACCEPTED},
  {"装卸结果", CallbackKind::STATION_RESULT, "装卸结果", LOAD_1, prepare_load,
    [](Bench & bench) {
      bench.sink.report(StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 0, ""});
    }, "RAW_RESULT", "ACCEPTED_NO_RESULT", "", SendStage::ACCEPTED}};

/// 在回调中上报事实（is_queued 为 false 时不上报），然后抛出异常。之前的调用记录清掉。
void throw_in_callback(Bench & bench, const FactCase & fact_case, bool is_queued)
{
  bench.script.calls.clear();
  bench.sink.run_callback(
    fact_case.kind, fact_case.op_id, [&bench, &fact_case, is_queued]() {
      if (is_queued) {
        fact_case.report(bench);
      }
      throw std::runtime_error("注入的回调错误");
    });
}

/// 像执行循环那样，在回调返回之后处理锁存的失败。
std::optional<ProcessingReport> handle_failure(Bench & bench)
{
  return bench.processor.handle_callback_failure(bench.sink.take_callback_failure());
}

/// 核实清单中这个操作在某一类别里的一个字段；没有这一条时返回“没有列出”。
std::string verify_field(
  const Bench & bench, const std::string & category, const std::string & op_id,
  const std::string & name)
{
  const wcs::core::CoreStateCopy state = wcs::core::copy_core_state(bench.orchestrator);
  const std::map<std::string, wcs::core::Station> stations;  // 用到的两类与工作站无关
  const std::vector<CheckLogRecord> list = wcs::server::make_verify_records(
    {state, stations, bench.records, bench.queue, bench.observations,
      bench.processor.unfinished_work(), bench.stop_state, std::nullopt});
  for (const CheckLogRecord & record : list) {
    std::map<std::string, std::string> texts;
    for (const wcs::server::RecordField & field : record.fields) {
      if (std::holds_alternative<std::string>(field.value)) {
        texts[field.name] = std::get<std::string>(field.value);
      }
    }
    if (texts["category"] == category && texts["op_id"] == op_id) {
      return texts[name];
    }
  }
  return "没有列出";
}

/// 队列中事实的条数。参数是副本，原队列不变。
int count_facts(wcs::server::FactQueue queue)
{
  int count = 0;
  while (queue.take_next().has_value()) {
    ++count;
  }
  return count;
}

/// 下一项业务是服务请求：先清队列，再轮到它自己，全部只记录，不调用内核和设备。
void expect_next_work_only_recorded(Bench & bench)
{
  bench.reports.clear();
  ProcessingReport own;
  EXPECT_TRUE(bench.loop.drain_then_run([&bench, &own]() {own = submit(bench, 2);}));
  bench.reports.push_back(own);
  for (const ProcessingReport & report : bench.reports) {
    EXPECT_EQ(report.outcome, ProcessingOutcome::RECORDED_ONLY);
    EXPECT_FALSE(report.is_handle_called);
    EXPECT_TRUE(report.shell_alarms.empty());
  }
  EXPECT_TRUE(bench.queue.is_empty());
  EXPECT_TRUE(bench.script.calls.empty());
}

}  // namespace

TEST(CallbackFailure, EachFactBeforeAndAfterQueued_StopsAndStaysInVerifyList)
{
  for (const FactCase & fact_case : FACT_CASES) {
    for (const bool is_queued : {false, true}) {
      SCOPED_TRACE(fact_case.name + (is_queued ? " 入队之后" : " 入队之前"));
      Bench bench;
      fact_case.prepare(bench);

      throw_in_callback(bench, fact_case, is_queued);

      EXPECT_FALSE(bench.stop_state.is_stopped());  // 回调里只锁存
      const std::optional<ProcessingReport> report = handle_failure(bench);
      ASSERT_TRUE(report.has_value());
      EXPECT_EQ(report.value().outcome, ProcessingOutcome::STOPPED);
      ASSERT_TRUE(bench.stop_state.is_stopped());
      const StopCause cause = bench.stop_state.first_cause().value();
      EXPECT_EQ(cause.trigger, StopTrigger::STEP_THREW);
      EXPECT_EQ(
        cause.reason,
        "回调“" + fact_case.callback + "”抛出异常：注入的回调错误；操作 " + fact_case.op_id +
        "，订单 " + ORDER_1 + (is_queued ? "" : "；这条事实没有入队，可能缺失"));
      EXPECT_EQ(cause.input, "驱动回调");
      EXPECT_EQ(cause.step, fact_case.callback);
      EXPECT_EQ(cause.op_id, fact_case.op_id);
      EXPECT_EQ(cause.order_id, ORDER_1);
      EXPECT_EQ(alarm_lines(report.value()), (Lines{"stopped " + fact_case.op_id}));
      EXPECT_FALSE(handle_failure(bench).has_value());  // 只处理一次

      EXPECT_EQ(count_facts(bench.queue), is_queued ? 1 : 0);
      EXPECT_EQ(
        verify_field(bench, "SHELL_OP", fact_case.op_id, "send_state"), fact_case.send_state);
      EXPECT_EQ(
        verify_field(bench, "CANCEL", fact_case.op_id, "attempt"),
        fact_case.attempt.empty() ? "没有列出" : fact_case.attempt);

      expect_next_work_only_recorded(bench);
    }
  }
}

// 关闭请求已经提出：先停止受理，再进入关闭分支，事实留在队列中。
TEST(CallbackFailure, ShutdownAlreadyRequested_StoppedBeforeClosing)
{
  Bench bench;
  start_order(bench);
  bench.is_shutdown = true;
  throw_in_callback(bench, FACT_CASES.front(), true);

  const std::optional<ProcessingReport> report = handle_failure(bench);

  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report.value().outcome, ProcessingOutcome::STOPPED);
  EXPECT_EQ(bench.stop_state.first_cause().value().trigger, StopTrigger::STEP_THREW);
  EXPECT_FALSE(bench.loop.drain_then_run([&bench]() {submit(bench, 2);}));
  EXPECT_EQ(count_facts(bench.queue), 1);
  EXPECT_TRUE(bench.script.calls.empty());
}

// 操作号不能核实时，停止原因和报警里都不写。
TEST(CallbackFailure, UnknownOperation_IdNotInReason)
{
  Bench bench;
  start_order(bench);
  bench.sink.run_callback(CallbackKind::NAV_RESULT, "OP-UNKNOWN", []() {throw 42;});

  const std::optional<ProcessingReport> report = handle_failure(bench);

  ASSERT_TRUE(report.has_value());
  const StopCause cause = bench.stop_state.first_cause().value();
  EXPECT_EQ(
    cause.reason, "回调“导航结果”抛出异常：抛出的不是标准异常；这条事实没有入队，可能缺失");
  EXPECT_EQ(cause.op_id, "");
  EXPECT_EQ(cause.order_id, "");
  EXPECT_EQ(alarm_lines(report.value()), (Lines{"stopped "}));
}

// 同一个回调中先写核对日志失败、后抛出异常。日志已经停写，核对外壳的记录和队列。
TEST(CallbackFailure, RecordFailsThenThrows_RecordFailureIsFirstCause)
{
  for (const FactCase & fact_case : FACT_CASES) {
    SCOPED_TRACE(fact_case.name);
    Bench bench;
    fact_case.prepare(bench);
    bench.script.failing_record = fact_case.record_kind + " " + fact_case.op_id;

    throw_in_callback(bench, fact_case, true);
    const std::optional<ProcessingReport> report = handle_failure(bench);

    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report.value().outcome, ProcessingOutcome::STOPPED);
    const StopCause cause = bench.stop_state.first_cause().value();
    EXPECT_EQ(cause.trigger, StopTrigger::CHECK_LOG_FAILED);
    EXPECT_EQ(cause.reason, "记录种类 " + fact_case.record_kind);
    EXPECT_EQ(cause.step, "写核对日志");
    EXPECT_EQ(cause.op_id, fact_case.op_id);
    EXPECT_EQ(alarm_lines(report.value()), (Lines{"stopped " + fact_case.op_id}));
    ASSERT_EQ(report.value().logs.size(), 1u);
    EXPECT_EQ(
      report.value().logs.front().text,
      "系统已经停止受理，又出现一个原因，首个原因不变。本次：处理步骤抛出异常，"
      "输入“驱动回调”，步骤“" + fact_case.callback + "”，回调“" + fact_case.callback +
      "”抛出异常：注入的回调错误；操作 " + fact_case.op_id + "，订单 " + ORDER_1);

    const OperationRecord record = record_of(bench, fact_case.op_id);
    EXPECT_EQ(record.stage, fact_case.stage);
    EXPECT_EQ(record.is_cancel_attempted, !fact_case.attempt.empty());
    EXPECT_FALSE(record.cancel_return_code.has_value());
    EXPECT_EQ(count_facts(bench.queue), 1);
    // 停写之后不再写任何记录。
    EXPECT_FALSE(bench.recorder.write(CheckLogRecord{"SNAPSHOT", {}}, ""));
    expect_next_work_only_recorded(bench);
  }
}

TEST(CallbackFailure, AlreadyStopped_FirstCauseKeptNoSecondAlarm)
{
  Bench bench;
  start_order(bench);
  stop_system(bench);
  const StopCause before = bench.stop_state.first_cause().value();
  throw_in_callback(bench, FACT_CASES.front(), false);

  const std::optional<ProcessingReport> report = handle_failure(bench);

  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report.value().outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_TRUE(report.value().shell_alarms.empty());
  EXPECT_EQ(report.value().logs.size(), 1u);
  const StopCause after = bench.stop_state.first_cause().value();
  EXPECT_EQ(after.trigger, StopTrigger::PROGRAM_ERROR);
  EXPECT_EQ(after.reason, before.reason);
  EXPECT_EQ(after.input, before.input);
  EXPECT_EQ(after.op_id, before.op_id);
}
