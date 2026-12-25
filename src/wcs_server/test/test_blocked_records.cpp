// 没有执行的设备命令同样写出发送记录的测试（06 第 7.4 节，04 第 4.6、4.7 节）。
// 记录编码成整行后逐字节比对，条数和次序也一起比对。

#include <gtest/gtest.h>

#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/service_reply.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"

using wcs::core::CancelNav;
using wcs::core::CancelRequested;
using wcs::core::Command;
using wcs::core::HandleResult;
using wcs::core::InvariantViolation;
using wcs::core::OpType;
using wcs::core::RaiseAlarm;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::core::StartTimer;
using wcs::server::CheckLogRecord;
using wcs::server::GoalAccepted;
using wcs::server::OperationRecord;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::SendStage;
using wcs::server::ServiceReply;
using wcs::server::StopCause;
using wcs::server::StopTrigger;
using wcs::server::UnsentReason;
using wcs::server::WriteLog;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char * const NAV_2_CALL = "nav ORD-000002-01-NAV_SOURCE ORD-000002 robot2 station_3";

/// 一条设备命令应得的记录：begin 是 SEND_BEGIN 公共字段之后的全部内容。
struct ExpectedCommand
{
  std::string op_id;
  std::string command;
  std::string begin;
};

const ExpectedCommand EXPECTED_NAV_2{
  NAV_2, "SEND_NAV",
  R"("op_id":"ORD-000002-01-NAV_SOURCE","command":"SEND_NAV","cancel_source":null,)"
  R"("order_id":"ORD-000002","amr_id":"robot2","station_id":null,"op_type":"NAV_SOURCE",)"
  R"("cargo_id":null,"from_location":null,"to_location":"station_3")"};
const ExpectedCommand EXPECTED_LOAD{
  EXTRA_LOAD, "SEND_STATION_OP",
  R"("op_id":"ORD-000002-77-LOAD","command":"SEND_STATION_OP","cancel_source":null,)"
  R"("order_id":"ORD-000002","amr_id":"robot2","station_id":"station_3","op_type":"LOAD",)"
  R"("cargo_id":"cargo_2","from_location":"station_3","to_location":"robot2")"};
const ExpectedCommand EXPECTED_CANCEL{
  NAV_1, "CANCEL_NAV",
  R"("op_id":"ORD-000001-01-NAV_SOURCE","command":"CANCEL_NAV","cancel_source":"COMMAND",)"
  R"("order_id":"ORD-000001","amr_id":"robot1","station_id":null,"op_type":"NAV_SOURCE",)"
  R"("cargo_id":null,"from_location":null,"to_location":null)"};
const ExpectedCommand EXPECTED_DEFERRED_CANCEL{
  NAV_1, "CANCEL_NAV",
  R"("op_id":"ORD-000001-01-NAV_SOURCE","command":"CANCEL_NAV","cancel_source":"DEFERRED",)"
  R"("order_id":"ORD-000001","amr_id":"robot1","station_id":null,"op_type":"NAV_SOURCE",)"
  R"("cargo_id":null,"from_location":null,"to_location":null)"};

const SendNav SEND_NAV_2{NAV_2, "robot2", "station_3"};
const SendStationOp SEND_EXTRA_LOAD{EXTRA_LOAD, "station_3", "robot2", OpType::LOAD, "cargo_2"};
// 完整的一批：两个目标、一个取消、一个定时器、一个报警。
const std::vector<Command> FULL_BATCH = {
  SEND_NAV_2, SEND_EXTRA_LOAD, CancelNav{NAV_1}, StartTimer{"cancel-ORD-000001", 5, 2},
  RaiseAlarm{ORDER_2, "注入的报警"}};

std::string make_line(const std::string & kind, const std::string & fields)
{
  return std::string(R"({"seq":1,"mono_ns":2,"run_id":")") + RUN_ID + R"(","kind":")" + kind +
         R"(","replaced":[],)" + fields + "}\n";
}

/// 在 lines 后面接上一条命令的一对记录。
void add_pair(Lines & lines, const ExpectedCommand & expected, const std::string & stage)
{
  lines.push_back(make_line("SEND_BEGIN", expected.begin));
  lines.push_back(
    make_line(
      "SEND_STAGE", R"("op_id":")" + expected.op_id + R"(","command":")" + expected.command +
      R"(","stage":")" + stage + "\""));
}

/// 几条命令各一对记录，阶段都是 stage。
Lines make_pairs(const std::vector<ExpectedCommand> & commands, const std::string & stage)
{
  Lines lines;
  for (const ExpectedCommand & command : commands) {
    add_pair(lines, command, stage);
  }
  return lines;
}

/// 已经写成功的全部记录，编码成整行。
Lines written_lines(const Bench & bench)
{
  Lines lines;
  for (const CheckLogRecord & record : bench.script.records) {
    lines.push_back(wcs::server::encode_record(1, 2, RUN_ID, record.kind, record.fields));
  }
  return lines;
}

/// 订单 1 的导航已受理，提交订单 2 时执行 commands。此前的核对日志记录已清掉。
void prepare_batch(Bench & bench, const std::vector<Command> & commands)
{
  accept_order(bench);
  replace_batch(bench, commands);
  bench.script.records.clear();
}

/// 订单 1 的取消意图已登记，正等待受理：受理一到就会补发定向取消。
void prepare_deferred_cancel(Bench & bench)
{
  start_order(bench);
  bench.processor.handle_request(CancelRequested{ORDER_1});
  bench.script.calls.clear();
  bench.script.records.clear();
}

/// 让内核在给出原来的结果时同时报告程序错误。
void inject_program_error(Bench & bench)
{
  const std::function<void(HandleResult &)> change = bench.kernel.change_result;
  bench.kernel.change_result = [change](HandleResult & result) {
      change(result);
      result.program_error = true;
    };
}

void throw_injected()
{
  throw std::runtime_error("注入的内部错误");
}

/// 两个目标都记为没有发出，原因是 reason；订单 1 的取消记为未发出，原导航仍是已受理。
void expect_batch_unsent(const Bench & bench, UnsentReason reason)
{
  for (const char * const op_id : {NAV_2, EXTRA_LOAD}) {
    EXPECT_EQ(record_of(bench, op_id).stage, SendStage::NOT_SENT) << op_id;
    EXPECT_EQ(record_of(bench, op_id).unsent_reason, reason) << op_id;
  }
  EXPECT_EQ(record_of(bench, NAV_1).unsent_cancel_reason, reason);
  EXPECT_FALSE(record_of(bench, NAV_1).is_cancel_attempted);
  EXPECT_EQ(record_of(bench, NAV_1).stage, SendStage::ACCEPTED);
}

/// 停止之后又出现写入失败时补的诊断日志。
Lines diagnostic_logs(const ProcessingReport & report)
{
  Lines lines;
  for (const WriteLog & log : report.logs) {
    if (log.text.rfind("系统已经停止受理，又出现一个原因", 0) == 0) {
      lines.push_back(log.text);
    }
  }
  return lines;
}

}  // namespace

// ---------- 整批没有执行 ----------

TEST(BlockedRecords, StoppedBeforeExecution_EachCommandHasPair)
{
  struct StopCase
  {
    std::string name;
    StopTrigger trigger;
    std::function<void(Bench &)> inject;
  };
  const std::vector<StopCase> cases = {
    {"内核程序错误", StopTrigger::PROGRAM_ERROR, inject_program_error},
    {"处理后复制抛出异常", StopTrigger::STEP_THREW,
      [](Bench & bench) {on_line(bench, "copy after", throw_injected);}},
    {"不变量违反", StopTrigger::INVARIANT_VIOLATED,
      [](Bench & bench) {
        bench.kernel.check_result = std::vector<InvariantViolation>{InvariantViolation{}};
      }},
    {"整批预检失败", StopTrigger::BROKEN_ASSOCIATION,
      [](Bench & bench) {bench.script.devices.erase("station_3");}}};
  for (const StopCase & stop_case : cases) {
    SCOPED_TRACE(stop_case.name);
    Bench bench;
    prepare_batch(bench, FULL_BATCH);
    stop_case.inject(bench);

    const ProcessingReport report = submit(bench, 2);

    EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
    ASSERT_TRUE(bench.stop_state.is_stopped());
    EXPECT_EQ(bench.stop_state.first_cause().value().trigger, stop_case.trigger);
    EXPECT_EQ(
      written_lines(bench),
      make_pairs({EXPECTED_NAV_2, EXPECTED_LOAD, EXPECTED_CANCEL}, "NOT_SENT_STOPPED"));
    EXPECT_TRUE(port_calls(bench).empty());
    expect_batch_unsent(bench, UnsentReason::STOP_BLOCKED);
    EXPECT_EQ(report.kernel_alarms.size(), 1u);
  }
}

// 重复的命令与原来那次的车辆、目标不同：命令自带的字段照命令写，订单号和类型取自原来的记录。
TEST(BlockedRecords, DuplicateOfEarlierGoal_UsesOriginalRecord)
{
  Bench bench;
  prepare_batch(bench, {SEND_NAV_2, SendNav{NAV_1, "robot2", "station_4"}, SEND_EXTRA_LOAD});

  submit(bench, 2);

  const ExpectedCommand duplicate{
    NAV_1, "SEND_NAV",
    R"("op_id":"ORD-000001-01-NAV_SOURCE","command":"SEND_NAV","cancel_source":null,)"
    R"("order_id":"ORD-000001","amr_id":"robot2","station_id":null,"op_type":"NAV_SOURCE",)"
    R"("cargo_id":null,"from_location":null,"to_location":"station_4")"};
  EXPECT_EQ(
    written_lines(bench),
    make_pairs({EXPECTED_NAV_2, duplicate, EXPECTED_LOAD}, "NOT_SENT_STOPPED"));
  EXPECT_EQ(bench.stop_state.first_cause().value().trigger, StopTrigger::DUPLICATE_GOAL);
  EXPECT_TRUE(port_calls(bench).empty());
  const OperationRecord original = record_of(bench, NAV_1);
  EXPECT_EQ(original.stage, SendStage::ACCEPTED);
  EXPECT_FALSE(original.unsent_reason.has_value());
  EXPECT_EQ(original.device_id, "robot1");
}

TEST(BlockedRecords, DuplicateInSameBatch_EachHasPair)
{
  Bench bench;
  prepare_batch(bench, {SEND_NAV_2, SEND_EXTRA_LOAD, SendNav{NAV_2, "robot1", "station_4"}});

  submit(bench, 2);

  const ExpectedCommand duplicate{
    NAV_2, "SEND_NAV",
    R"("op_id":"ORD-000002-01-NAV_SOURCE","command":"SEND_NAV","cancel_source":null,)"
    R"("order_id":"ORD-000002","amr_id":"robot1","station_id":null,"op_type":"NAV_SOURCE",)"
    R"("cargo_id":null,"from_location":null,"to_location":"station_4")"};
  EXPECT_EQ(
    written_lines(bench),
    make_pairs({EXPECTED_NAV_2, EXPECTED_LOAD, duplicate}, "NOT_SENT_STOPPED"));
  EXPECT_EQ(bench.stop_state.first_cause().value().trigger, StopTrigger::DUPLICATE_GOAL);
  EXPECT_TRUE(port_calls(bench).empty());
  EXPECT_EQ(record_of(bench, NAV_2).device_id, "robot2");
  EXPECT_EQ(record_of(bench, NAV_2).unsent_reason, UnsentReason::STOP_BLOCKED);
}

TEST(BlockedRecords, UnknownOperations_MissingFieldsAreNullRestWritten)
{
  Bench bench;
  prepare_batch(
    bench, {
    CancelNav{"OP-A"}, SendNav{"OP-B", "robot2", "station_3"},
    SendStationOp{"OP-C", "station_4", "robot2", OpType::UNLOAD, "cargo_2"}, SEND_NAV_2});

  const ProcessingReport report = submit(bench, 2);

  const ExpectedCommand cancel{
    "OP-A", "CANCEL_NAV",
    R"("op_id":"OP-A","command":"CANCEL_NAV","cancel_source":"COMMAND","order_id":null,)"
    R"("amr_id":null,"station_id":null,"op_type":null,"cargo_id":null,)"
    R"("from_location":null,"to_location":null)"};
  const ExpectedCommand nav{
    "OP-B", "SEND_NAV",
    R"("op_id":"OP-B","command":"SEND_NAV","cancel_source":null,"order_id":null,)"
    R"("amr_id":"robot2","station_id":null,"op_type":null,"cargo_id":null,)"
    R"("from_location":null,"to_location":"station_3")"};
  const ExpectedCommand unload{
    "OP-C", "SEND_STATION_OP",
    R"("op_id":"OP-C","command":"SEND_STATION_OP","cancel_source":null,"order_id":null,)"
    R"("amr_id":"robot2","station_id":"station_4","op_type":"UNLOAD","cargo_id":"cargo_2",)"
    R"("from_location":"robot2","to_location":"station_4")"};
  EXPECT_EQ(
    written_lines(bench), make_pairs({cancel, nav, unload, EXPECTED_NAV_2}, "NOT_SENT_STOPPED"));
  EXPECT_EQ(bench.stop_state.first_cause().value().trigger, StopTrigger::BROKEN_ASSOCIATION);
  EXPECT_EQ(diagnostic_logs(report).size(), 3u);  // 三条登记失败各一条
  EXPECT_FALSE(bench.records.find("OP-B").has_value());
  EXPECT_EQ(record_of(bench, NAV_2).unsent_reason, UnsentReason::STOP_BLOCKED);
}

TEST(BlockedRecords, ShutdownBeforeFirstCommand_EachCommandHasPair)
{
  Bench bench;
  prepare_batch(bench, FULL_BATCH);
  on_line(bench, "check", [&bench]() {bench.is_shutdown = true;});

  const ProcessingReport report = submit(bench, 2);

  EXPECT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);
  EXPECT_FALSE(bench.stop_state.is_stopped());
  EXPECT_EQ(
    written_lines(bench),
    make_pairs({EXPECTED_NAV_2, EXPECTED_LOAD, EXPECTED_CANCEL}, "NOT_SENT_SHUTDOWN"));
  EXPECT_TRUE(port_calls(bench).empty());
  expect_batch_unsent(bench, UnsentReason::SHUTDOWN_BLOCKED);
}

// ---------- 执行到一半 ----------

TEST(BlockedRecords, HaltAtFirstCommand_EachCommandHasExactlyOnePair)
{
  struct HaltCase
  {
    bool is_send;   // 在发送调用中发生，否则在可用性检查时
    bool is_throw;  // 抛出异常，否则提出关闭请求
    std::string first_stage;
  };
  const std::vector<HaltCase> cases = {
    {false, true, "NOT_SENT_STOPPED"},
    {true, true, "CALL_EXCEPTION"},
    {false, false, "NOT_SENT_SHUTDOWN"},
    {true, false, "CALLED"}};
  for (const HaltCase & halt : cases) {
    SCOPED_TRACE(
      std::string(halt.is_send ? "发送调用中" : "可用性检查时") +
      (halt.is_throw ? "抛出异常" : "提出关闭请求"));
    Bench bench;
    prepare_batch(bench, FULL_BATCH);
    on_line(
      bench, halt.is_send ? NAV_2_CALL : "check robot2", [&bench, &halt]() {
        if (halt.is_throw) {
          throw_injected();
        }
        bench.is_shutdown = true;
      });

    submit(bench, 2);

    const std::string rest_stage = halt.is_throw ? "NOT_SENT_STOPPED" : "NOT_SENT_SHUTDOWN";
    Lines expected;
    add_pair(expected, EXPECTED_NAV_2, halt.first_stage);
    add_pair(expected, EXPECTED_LOAD, rest_stage);
    add_pair(expected, EXPECTED_CANCEL, rest_stage);
    EXPECT_EQ(written_lines(bench), expected);
    Lines calls{"check robot2"};
    if (halt.is_send) {
      calls.push_back(NAV_2_CALL);
      if (!halt.is_throw) {
        calls.push_back(std::string("response ") + NAV_2);
      }
    }
    EXPECT_EQ(port_calls(bench), calls);
    EXPECT_EQ(bench.stop_state.is_stopped(), halt.is_throw);
    EXPECT_EQ(
      record_of(bench, EXTRA_LOAD).unsent_reason,
      halt.is_throw ? UnsentReason::STOP_BLOCKED : UnsentReason::SHUTDOWN_BLOCKED);
  }
}

// 停在第二条：前两条的记录由执行过程写出，只补最后一条。
TEST(BlockedRecords, HaltAtSecondCommand_OnlyRestIsAdded)
{
  Bench bench;
  prepare_batch(bench, FULL_BATCH);
  on_line(bench, "check station_3", throw_injected);

  submit(bench, 2);

  Lines expected;
  add_pair(expected, EXPECTED_NAV_2, "CALLED");
  add_pair(expected, EXPECTED_LOAD, "NOT_SENT_STOPPED");
  add_pair(expected, EXPECTED_CANCEL, "NOT_SENT_STOPPED");
  EXPECT_EQ(written_lines(bench), expected);
}

// ---------- 迟到受理后的定向取消 ----------

TEST(BlockedRecords, DeferredCancelBlocked_StopTakesPrecedence)
{
  struct BlockCase
  {
    bool is_stopped;
    bool is_shutdown;
    std::string stage;
    ProcessingOutcome outcome;
  };
  const std::vector<BlockCase> cases = {
    {true, false, "NOT_SENT_STOPPED", ProcessingOutcome::RECORDED_ONLY},
    {false, true, "NOT_SENT_SHUTDOWN", ProcessingOutcome::SHUTDOWN_BLOCKED},
    {true, true, "NOT_SENT_STOPPED", ProcessingOutcome::RECORDED_ONLY}};
  for (const BlockCase & block : cases) {
    SCOPED_TRACE(
      std::string(block.is_stopped ? "已停止 " : "") + (block.is_shutdown ? "已请求关闭" : ""));
    Bench bench;
    prepare_deferred_cancel(bench);
    if (block.is_stopped) {
      stop_system(bench);
    }
    bench.is_shutdown = block.is_shutdown;

    const ProcessingReport report = bench.processor.handle_fact(GoalAccepted{NAV_1});

    EXPECT_EQ(report.outcome, block.outcome);
    EXPECT_EQ(written_lines(bench), make_pairs({EXPECTED_DEFERRED_CANCEL}, block.stage));
    EXPECT_TRUE(port_calls(bench).empty());
    EXPECT_EQ(
      record_of(bench, NAV_1).unsent_cancel_reason,
      block.is_stopped ? UnsentReason::STOP_BLOCKED : UnsentReason::SHUTDOWN_BLOCKED);
    EXPECT_FALSE(record_of(bench, NAV_1).is_cancel_attempted);
  }
}

// ---------- 被拦截的记录写不进 ----------

TEST(BlockedRecords, ShutdownBatchWriteFails_StopsAndKeepsReason)
{
  for (const bool is_begin : {true, false}) {
    SCOPED_TRACE(is_begin ? "第二条的开始记录写不进" : "第二条的阶段记录写不进");
    Bench bench;
    prepare_batch(bench, FULL_BATCH);
    on_line(bench, "check", [&bench]() {bench.is_shutdown = true;});
    bench.script.failing_record = is_begin ?
      "SEND_BEGIN ORD-000002-77-LOAD SEND_STATION_OP" :
      "SEND_STAGE ORD-000002-77-LOAD SEND_STATION_OP NOT_SENT_SHUTDOWN";

    const ProcessingReport report = submit(bench, 2);

    EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
    ASSERT_TRUE(bench.stop_state.is_stopped());
    const StopCause cause = bench.stop_state.first_cause().value();
    EXPECT_EQ(cause.trigger, StopTrigger::CHECK_LOG_FAILED);
    EXPECT_EQ(cause.reason, is_begin ? "记录种类 SEND_BEGIN" : "记录种类 SEND_STAGE");
    EXPECT_EQ(cause.op_id, EXTRA_LOAD);
    EXPECT_EQ(alarm_lines(report), (Lines{std::string("stopped ") + EXTRA_LOAD}));

    Lines expected = make_pairs({EXPECTED_NAV_2}, "NOT_SENT_SHUTDOWN");
    if (!is_begin) {
      expected.push_back(make_line("SEND_BEGIN", EXPECTED_LOAD.begin));
    }
    EXPECT_EQ(written_lines(bench), expected);
    // 失败的那一条之后既没有记录，也没有调用。
    EXPECT_EQ(bench.script.timeline.back(), "log-failed " + bench.script.failing_record);
    EXPECT_TRUE(port_calls(bench).empty());
    expect_batch_unsent(bench, UnsentReason::SHUTDOWN_BLOCKED);

    const ServiceReply reply = make_service_reply(report);
    EXPECT_EQ(reply.outcome, wcs::server::ReplyOutcome::UNCERTAIN);
    EXPECT_EQ(reply.reason_code, "STOPPED_DURING_PROCESSING");
    EXPECT_EQ(
      reply.reason, "处理本次请求时系统停止受理，结果不确定，本次的设备命令没有发出");
  }
}

TEST(BlockedRecords, ShutdownDeferredCancelBeginFails_StopsWithoutCall)
{
  Bench bench;
  prepare_deferred_cancel(bench);
  bench.is_shutdown = true;
  bench.script.failing_record = "SEND_BEGIN ORD-000001-01-NAV_SOURCE CANCEL_NAV";

  const ProcessingReport report = bench.processor.handle_fact(GoalAccepted{NAV_1});

  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  ASSERT_TRUE(bench.stop_state.is_stopped());
  const StopCause cause = bench.stop_state.first_cause().value();
  EXPECT_EQ(cause.trigger, StopTrigger::CHECK_LOG_FAILED);
  EXPECT_EQ(cause.reason, "记录种类 SEND_BEGIN");
  EXPECT_EQ(alarm_lines(report), (Lines{std::string("stopped ") + NAV_1}));
  EXPECT_TRUE(written_lines(bench).empty());
  EXPECT_TRUE(port_calls(bench).empty());
  EXPECT_EQ(record_of(bench, NAV_1).unsent_cancel_reason, UnsentReason::SHUTDOWN_BLOCKED);
  EXPECT_FALSE(record_of(bench, NAV_1).is_cancel_attempted);
}

TEST(BlockedRecords, WriteFailsWhileStopping_FirstCauseKeptOneDiagnostic)
{
  Bench bench;
  prepare_batch(bench, FULL_BATCH);
  inject_program_error(bench);
  bench.script.failing_record = "SEND_BEGIN ORD-000002-01-NAV_SOURCE SEND_NAV";

  const ProcessingReport report = submit(bench, 2);

  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  ASSERT_TRUE(bench.stop_state.is_stopped());
  const StopCause cause = bench.stop_state.first_cause().value();
  EXPECT_EQ(cause.trigger, StopTrigger::PROGRAM_ERROR);
  EXPECT_EQ(alarm_lines(report), (Lines{"stopped "}));
  EXPECT_EQ(
    diagnostic_logs(report), (Lines{
    "系统已经停止受理，又出现一个原因，首个原因不变。本次：核对日志写入失败，输入“" +
    cause.input + "”，步骤“内核处理”，记录种类 SEND_BEGIN"}));
  EXPECT_TRUE(written_lines(bench).empty());
  expect_batch_unsent(bench, UnsentReason::STOP_BLOCKED);
}

TEST(BlockedRecords, WriteFailsAfterStop_FirstCauseKeptOneDiagnostic)
{
  Bench bench;
  prepare_deferred_cancel(bench);
  stop_system(bench);
  const StopCause before = bench.stop_state.first_cause().value();
  bench.script.failing_record = "SEND_BEGIN ORD-000001-01-NAV_SOURCE CANCEL_NAV";

  const ProcessingReport report = bench.processor.handle_fact(GoalAccepted{NAV_1});

  EXPECT_EQ(report.outcome, ProcessingOutcome::RECORDED_ONLY);
  const StopCause after = bench.stop_state.first_cause().value();
  EXPECT_EQ(after.trigger, StopTrigger::PROGRAM_ERROR);
  EXPECT_EQ(after.reason, before.reason);
  EXPECT_EQ(after.input, before.input);
  EXPECT_TRUE(report.shell_alarms.empty());
  EXPECT_EQ(
    diagnostic_logs(report), (Lines{
    std::string(
      "系统已经停止受理，又出现一个原因，首个原因不变。本次：核对日志写入失败，"
      "输入“收到受理 ") + NAV_1 + "”，步骤“定向取消”，记录种类 SEND_BEGIN"}));
  EXPECT_TRUE(written_lines(bench).empty());
  EXPECT_TRUE(port_calls(bench).empty());
}
