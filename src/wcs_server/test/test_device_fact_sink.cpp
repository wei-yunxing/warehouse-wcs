// 动作回调上报事实的测试：先写核对日志再入队，写不进时停止受理；接住并锁存回调中的异常
// （06 第 7.4 节，04 第 4.6 节第 3、6 项，03 第 7 节）。

#include <gtest/gtest.h>

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/service_reply.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::DeviceOffline;
using wcs::server::ActionStatus;
using wcs::server::CallbackFailure;
using wcs::server::CallbackKind;
using wcs::server::CancelReplied;
using wcs::server::CheckLogRecord;
using wcs::server::DeviceFactSink;
using wcs::server::FactQueue;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::LogLevel;
using wcs::server::NavResultReceived;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::ServiceReply;
using wcs::server::ShellFact;
using wcs::server::StationResultReceived;
using wcs::server::StopCause;
using wcs::server::StopTrigger;
using wcs::server::WriteLog;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

/// 一种事实：怎样上报，队列中应得什么，日志中应得什么。
struct FactCase
{
  std::string name;
  std::function<void(DeviceFactSink &)> report;
  std::string queued;  // describe_fact 的写法
  std::string op_id;
  std::string kind;
  std::string fields;  // 公共字段之后、除 op_id 以外的部分
};

/// 五种事实各一例。导航的四种属于 nav_op，装卸结果属于 station_op。
std::vector<FactCase> make_cases(const std::string & nav_op, const std::string & station_op)
{
  const CancelReplied reply{nav_op, 2, false};
  const NavResultReceived nav_result{nav_op, ActionStatus::CANCELED};
  const StationResultReceived station_result{
    station_op, ActionStatus::SUCCEEDED, true, 2, "DETAIL-1"};
  return {
    {"受理", [nav_op](DeviceFactSink & sink) {sink.report(GoalAccepted{nav_op});},
      "accepted " + nav_op, nav_op, "GOAL_RESPONSE", R"("accepted":true)"},
    {"拒绝", [nav_op](DeviceFactSink & sink) {sink.report(GoalRejected{nav_op});},
      "rejected " + nav_op, nav_op, "GOAL_RESPONSE", R"("accepted":false)"},
    {"取消回包", [reply](DeviceFactSink & sink) {sink.report(reply);},
      "cancel-reply " + nav_op + " 2 0", nav_op, "CANCEL_REPLY",
      R"("return_code":2,"detail":"返回的目标列表不含该目标")"},
    {"导航结果", [nav_result](DeviceFactSink & sink) {sink.report(nav_result);},
      "nav-result " + nav_op + " 5", nav_op, "RAW_RESULT",
      R"("action":"NAVIGATE","status":5,"has_result":null,"code":null,"detail":null)"},
    {"装卸结果", [station_result](DeviceFactSink & sink) {sink.report(station_result);},
      "station-result " + station_op + " 4 1 2 DETAIL-1", station_op, "RAW_RESULT",
      R"("action":"STATION","status":4,"has_result":true,"code":2,"detail":"DETAIL-1")"}};
}

std::string expected_line(const FactCase & fact_case)
{
  return std::string(R"({"seq":1,"mono_ns":2,"run_id":")") + RUN_ID + R"(","kind":")" +
         fact_case.kind + R"(","replaced":[],"op_id":")" + fact_case.op_id + R"(",)" +
         fact_case.fields + "}\n";
}

Lines written_lines(const Bench & bench)
{
  Lines lines;
  for (const CheckLogRecord & record : bench.script.records) {
    lines.push_back(wcs::server::encode_record(1, 2, RUN_ID, record.kind, record.fields));
  }
  return lines;
}

/// 把事实的种类和全部字段写成一行。只认识本文件用到的六种。
std::string describe_fact(const ShellFact & fact)
{
  if (const auto * accepted = std::get_if<GoalAccepted>(&fact)) {
    return "accepted " + accepted->op_id;
  }
  if (const auto * rejected = std::get_if<GoalRejected>(&fact)) {
    return "rejected " + rejected->op_id;
  }
  if (const auto * reply = std::get_if<CancelReplied>(&fact)) {
    return "cancel-reply " + reply->op_id + " " + std::to_string(reply->return_code) + " " +
           std::to_string(reply->is_goal_listed);
  }
  if (const auto * nav = std::get_if<NavResultReceived>(&fact)) {
    return "nav-result " + nav->op_id + " " + std::to_string(static_cast<int>(nav->status));
  }
  if (const auto * station = std::get_if<StationResultReceived>(&fact)) {
    return "station-result " + station->op_id + " " +
           std::to_string(static_cast<int>(station->status)) + " " +
           std::to_string(station->has_result) + " " + std::to_string(station->code) + " " +
           station->detail;
  }
  return "offline " + std::get<DeviceOffline>(fact).device_id;
}

/// 队列中的全部事实。参数是副本，原队列不变。
Lines queued_facts(FactQueue queue)
{
  Lines lines;
  std::optional<ShellFact> fact = queue.take_next();
  while (fact.has_value()) {
    lines.push_back(describe_fact(fact.value()));
    fact = queue.take_next();
  }
  return lines;
}

/// 五种事实都能合法到达：NAV_1 已受理并发出过取消，LOAD_1 已发出。
/// 队列中已有一条设备离线；调用和记录已清掉。
void prepare(Bench & bench)
{
  start_order(bench);
  bench.processor.handle_request(wcs::core::CancelRequested{ORDER_1});
  bench.processor.handle_fact(GoalAccepted{NAV_1});
  bench.records.register_operation(
    {LOAD_1, ORDER_1, "station_1", wcs::core::OpType::LOAD, 1, 1,
      wcs::core::OperationStatus::ISSUED, std::nullopt});
  bench.records.mark_send_called(LOAD_1);
  bench.queue.push(DeviceOffline{"robot2"});
  bench.script.calls.clear();
  bench.script.records.clear();
}

/// 上报一个事实，它的记录写不进。
void report_with_failure(Bench & bench, const FactCase & fact_case)
{
  bench.script.failing_record = fact_case.kind + " " + fact_case.op_id;
  fact_case.report(bench.sink);
}

/// 取走锁存的失败，写成“种类|操作号|说明|有没有入队”；没有时为空串。
std::string take_failure_text(DeviceFactSink & sink)
{
  const std::optional<CallbackFailure> failure = sink.take_callback_failure();
  if (!failure.has_value()) {
    return "";
  }
  return wcs::server::describe_callback(failure.value().kind) + "|" + failure.value().op_id +
         "|" + failure.value().reason + (failure.value().is_fact_queued ? "|已入队" : "|没有入队");
}

/// 运行日志的文字，级别都应当是错误。
Lines error_texts(const std::vector<WriteLog> & logs)
{
  Lines lines;
  for (const WriteLog & log : logs) {
    EXPECT_EQ(log.level, LogLevel::ERROR);
    lines.push_back(log.text);
  }
  return lines;
}

void throw_injected()
{
  throw std::runtime_error("注入的回调错误");
}

}  // namespace

TEST(DeviceFactSink, WriteOk_OneRecordAndFactQueued)
{
  for (const FactCase & fact_case : make_cases(NAV_1, LOAD_1)) {
    SCOPED_TRACE(fact_case.name);
    Bench bench;

    fact_case.report(bench.sink);

    EXPECT_EQ(written_lines(bench), (Lines{expected_line(fact_case)}));
    EXPECT_EQ(queued_facts(bench.queue), (Lines{fact_case.queued}));
    EXPECT_TRUE(bench.script.calls.empty());
    EXPECT_FALSE(bench.processor.handle_callback_failure(std::nullopt).has_value());
    EXPECT_FALSE(bench.stop_state.is_stopped());
  }
}

TEST(DeviceFactSink, RecordIsWrittenBeforeFactIsQueued)
{
  for (const FactCase & fact_case : make_cases(NAV_1, LOAD_1)) {
    SCOPED_TRACE(fact_case.name);
    FactQueue queue;
    std::vector<bool> is_empty_at_write;
    wcs::server::CheckRecorder recorder([&queue, &is_empty_at_write](const CheckLogRecord &) {
        is_empty_at_write.push_back(queue.is_empty());
        return true;
      });
    DeviceFactSink sink(recorder, queue, [](const WriteLog &) {});

    fact_case.report(sink);

    EXPECT_EQ(is_empty_at_write, (std::vector<bool>{true}));
    EXPECT_EQ(queued_facts(queue), (Lines{fact_case.queued}));
  }
}

// 操作号登记过的，现场写出操作号和订单号；没有登记过的，两项都为空，不写推测的内容。
TEST(DeviceFactSink, WriteFails_StopsBeforeNextWorkAndFactsOnlyRecorded)
{
  std::vector<FactCase> cases = make_cases(NAV_1, LOAD_1);
  const std::vector<FactCase> unknown_cases = make_cases("OP-UNKNOWN", "OP-UNKNOWN");
  cases.insert(cases.end(), unknown_cases.begin(), unknown_cases.end());
  for (const FactCase & fact_case : cases) {
    SCOPED_TRACE(fact_case.name + " " + fact_case.op_id);
    const bool is_known = fact_case.op_id != "OP-UNKNOWN";
    Bench bench;
    prepare(bench);

    report_with_failure(bench, fact_case);

    EXPECT_FALSE(bench.stop_state.is_stopped());
    EXPECT_EQ(queued_facts(bench.queue), (Lines{"offline robot2", fact_case.queued}));

    const std::optional<ProcessingReport> stop =
      bench.processor.handle_callback_failure(std::nullopt);

    ASSERT_TRUE(stop.has_value());
    EXPECT_EQ(stop.value().outcome, ProcessingOutcome::STOPPED);
    ASSERT_TRUE(bench.stop_state.is_stopped());
    const StopCause cause = bench.stop_state.first_cause().value();
    EXPECT_EQ(cause.trigger, StopTrigger::CHECK_LOG_FAILED);
    EXPECT_EQ(cause.reason, "记录种类 " + fact_case.kind);
    EXPECT_EQ(cause.input, "驱动回调");
    EXPECT_EQ(cause.step, "写核对日志");
    EXPECT_EQ(cause.op_id, is_known ? fact_case.op_id : "");
    EXPECT_EQ(cause.order_id, is_known ? ORDER_1 : "");
    EXPECT_EQ(alarm_lines(stop.value()), (Lines{"stopped " + cause.op_id}));
    EXPECT_FALSE(bench.processor.handle_callback_failure(std::nullopt).has_value());

    // 下一项业务处理是服务请求：先清队列，再轮到它自己。
    bench.reports.clear();
    ProcessingReport own;
    EXPECT_TRUE(bench.loop.drain_then_run([&bench, &own]() {own = submit(bench, 2);}));

    ASSERT_EQ(bench.reports.size(), 2u);
    for (const ProcessingReport & report : bench.reports) {
      EXPECT_EQ(report.outcome, ProcessingOutcome::RECORDED_ONLY);
      EXPECT_TRUE(report.shell_alarms.empty());
      EXPECT_FALSE(report.is_handle_called);
    }
    const ServiceReply reply = make_service_reply(own);
    EXPECT_EQ(reply.outcome, wcs::server::ReplyOutcome::NOT_PROCESSED);
    EXPECT_EQ(reply.reason_code, "SYSTEM_STOPPED");
    EXPECT_TRUE(bench.script.calls.empty());  // 内核和设备都没有调用
    EXPECT_TRUE(written_lines(bench).empty());
  }
}

TEST(DeviceFactSink, WriteFailsAfterShutdownRequest_StoppedBeforeClosing)
{
  Bench bench;
  prepare(bench);
  bench.is_shutdown = true;
  const FactCase accepted = make_cases(NAV_1, LOAD_1).front();

  report_with_failure(bench, accepted);
  const std::optional<ProcessingReport> stop =
    bench.processor.handle_callback_failure(std::nullopt);

  ASSERT_TRUE(stop.has_value());
  EXPECT_EQ(stop.value().outcome, ProcessingOutcome::STOPPED);
  EXPECT_EQ(bench.stop_state.first_cause().value().trigger, StopTrigger::CHECK_LOG_FAILED);

  bench.reports.clear();
  EXPECT_FALSE(bench.loop.drain_then_run([&bench]() {submit(bench, 2);}));

  const ServiceReply reply = wcs::server::make_not_reached_reply(bench.stop_state.is_stopped());
  EXPECT_EQ(reply.reason_code, "SYSTEM_STOPPED");
  EXPECT_TRUE(bench.reports.empty());
  EXPECT_EQ(queued_facts(bench.queue), (Lines{"offline robot2", accepted.queued}));
  EXPECT_TRUE(bench.script.calls.empty());
}

TEST(DeviceFactSink, WriteFailsAfterStop_FirstCauseKeptOneDiagnostic)
{
  Bench bench;
  prepare(bench);
  stop_system(bench);
  const StopCause before = bench.stop_state.first_cause().value();

  report_with_failure(bench, make_cases(NAV_1, LOAD_1).front());
  const std::optional<ProcessingReport> report =
    bench.processor.handle_callback_failure(std::nullopt);

  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report.value().outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_TRUE(report.value().shell_alarms.empty());
  ASSERT_EQ(report.value().logs.size(), 1u);
  EXPECT_EQ(
    report.value().logs.front().text,
    "系统已经停止受理，又出现一个原因，首个原因不变。本次：核对日志写入失败，"
    "输入“驱动回调”，步骤“写核对日志”，记录种类 GOAL_RESPONSE");
  const StopCause after = bench.stop_state.first_cause().value();
  EXPECT_EQ(after.trigger, StopTrigger::PROGRAM_ERROR);
  EXPECT_EQ(after.reason, before.reason);
  EXPECT_EQ(after.input, before.input);
}

// ---------- 接住回调中的异常（04 第 4.6 节第 3 项） ----------

TEST(CallbackGuard, NoException_NothingLatchedNorLogged)
{
  Bench bench;

  bench.sink.run_callback(
    CallbackKind::GOAL_RESPONSE, NAV_1, [&bench]() {bench.sink.report(GoalAccepted{NAV_1});});

  EXPECT_EQ(queued_facts(bench.queue), (Lines{std::string("accepted ") + NAV_1}));
  EXPECT_EQ(take_failure_text(bench.sink), "");
  EXPECT_TRUE(bench.callback_logs.empty());
}

TEST(CallbackGuard, TwoExceptions_FirstLatchedBothLogged)
{
  Bench bench;

  bench.sink.run_callback(
    CallbackKind::GOAL_RESPONSE, NAV_1, [&bench]() {
      bench.sink.report(GoalAccepted{NAV_1});
      throw_injected();
    });
  bench.sink.run_callback(CallbackKind::STATION_RESULT, LOAD_1, []() {throw 42;});

  EXPECT_EQ(
    take_failure_text(bench.sink), std::string("受理应答|") + NAV_1 + "|注入的回调错误|已入队");
  EXPECT_EQ(take_failure_text(bench.sink), "");  // 已经取走
  EXPECT_EQ(
    error_texts(bench.callback_logs),
    (Lines{
    std::string("驱动回调“受理应答”抛出异常，操作 ") + NAV_1 + "：注入的回调错误",
    std::string("驱动回调“装卸结果”抛出异常，操作 ") + LOAD_1 +
    "：抛出的不是标准异常；这条事实没有入队，可能缺失"}));
}

// 取走之后系统已经停止受理，再出现的异常还要交给处理路径补一条诊断。
TEST(CallbackGuard, ExceptionAfterTaken_LatchedAgain)
{
  Bench bench;
  bench.sink.run_callback(CallbackKind::CANCEL_REPLY, NAV_1, throw_injected);
  bench.sink.take_callback_failure();

  bench.sink.run_callback(CallbackKind::NAV_RESULT, NAV_2, []() {throw 42;});

  EXPECT_EQ(
    take_failure_text(bench.sink),
    std::string("导航结果|") + NAV_2 + "|抛出的不是标准异常|没有入队");
}

TEST(CallbackGuard, LogFunctionThrows_StillLatched)
{
  Bench bench;
  int log_calls = 0;
  DeviceFactSink sink(
    bench.recorder, bench.queue, [&log_calls](const WriteLog &) {
      ++log_calls;
      throw_injected();
    });

  EXPECT_NO_THROW(sink.run_callback(CallbackKind::NAV_RESULT, NAV_1, []() {throw 42;}));

  EXPECT_EQ(log_calls, 1);
  EXPECT_EQ(
    take_failure_text(sink), std::string("导航结果|") + NAV_1 + "|抛出的不是标准异常|没有入队");
}

TEST(CallbackGuard, FactQueuedByEarlierCallback_NotCountedForThisOne)
{
  Bench bench;
  bench.sink.run_callback(
    CallbackKind::GOAL_RESPONSE, NAV_1, [&bench]() {bench.sink.report(GoalAccepted{NAV_1});});

  bench.sink.run_callback(CallbackKind::NAV_RESULT, NAV_1, throw_injected);

  EXPECT_EQ(
    take_failure_text(bench.sink), std::string("导航结果|") + NAV_1 + "|注入的回调错误|没有入队");
}

TEST(CallbackGuard, DescribeCallback_AllKinds)
{
  EXPECT_EQ(wcs::server::describe_callback(CallbackKind::GOAL_RESPONSE), "受理应答");
  EXPECT_EQ(wcs::server::describe_callback(CallbackKind::CANCEL_REPLY), "取消回包");
  EXPECT_EQ(wcs::server::describe_callback(CallbackKind::NAV_RESULT), "导航结果");
  EXPECT_EQ(wcs::server::describe_callback(CallbackKind::STATION_RESULT), "装卸结果");
  EXPECT_EQ(wcs::server::describe_callback(static_cast<CallbackKind>(99)), "未知回调");
}
