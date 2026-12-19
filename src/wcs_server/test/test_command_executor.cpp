// 命令执行的测试（04 第 4.5 节的目标请求表和取消请求表，第 4.6、4.7 节）。

#include <gtest/gtest.h>

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "fake_ports.hpp"
#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/command_executor.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::CancelNav;
using wcs::core::CancelTimer;
using wcs::core::Command;
using wcs::core::OpType;
using wcs::core::RaiseAlarm;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::core::StartTimer;
using wcs::core::TimerFired;
using wcs::server::CommandExecutor;
using wcs::server::CommandProgress;
using wcs::server::ExecutionReport;
using wcs::server::ExecutionStop;
using wcs::server::GoalAccepted;
using wcs::server::LogLevel;
using wcs::server::SendCall;
using wcs::server::SendStage;
using wcs::server::ServerCheck;
using wcs::server::ShellAlarmKind;
using wcs::server::ShellFact;
using wcs::server::SubstituteFailure;
using wcs::server::UnsentReason;

namespace
{

// 三个目标各属不同的设备。订单号与操作号的前缀不同，见 ORDER_ID 的用法。
const char * const ORDER_ID = "ORD-000777";
const char * const NAV_OP = "ORD-000001-01-NAV_SOURCE";
const char * const LOAD_OP = "ORD-000002-02-LOAD";
const char * const NAV_OP_2 = "ORD-000003-01-NAV_SOURCE";
const char * const TIMER_ID = "backoff-ORD-000001";

const char * const NAV_CALL = "nav ORD-000001-01-NAV_SOURCE ORD-000777 robot1 station_1";
const char * const LOAD_CALL =
  "station ORD-000002-02-LOAD ORD-000777 3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b "
  "station_2 robot1 LOAD cargo_1";
const char * const NAV_CALL_2 = "nav ORD-000003-01-NAV_SOURCE ORD-000777 robot2 station_1";
const char * const NAV_RESPONSE = "response ORD-000001-01-NAV_SOURCE";
const char * const LOAD_RESPONSE = "response ORD-000002-02-LOAD";
const char * const CANCEL_CALL = "cancel ORD-000001-01-NAV_SOURCE";
const char * const TIMER_CALL = "timer backoff-ORD-000001 5s gen2";

const SendNav NAV{NAV_OP, "robot1", "station_1"};
const SendStationOp LOAD{LOAD_OP, "station_2", "robot1", OpType::LOAD, "cargo_1"};
const SendNav NAV_2{NAV_OP_2, "robot2", "station_1"};
const StartTimer TIMER{TIMER_ID, 5, 2};

using Lines = std::vector<std::string>;
using Progress = std::vector<CommandProgress>;

/// 命令执行和它的全部依赖，驱动和计时器都是假的。
struct Bench
{
  wcs::core::CoreStateCopy state;
  wcs::server::FactQueue queue;
  wcs::server::OperationRecords records;
  PortScript script;
  FakeTimers timer_port{script};
  wcs::server::BusinessTimers timers{queue, timer_port};
  FakeResponseTimers response_timers{script};
  FakeAmrDriver amr_driver{script};
  FakeStationDriver station_driver{script};
  bool is_shutdown = false;
  CommandExecutor executor{
    queue, records, timers, response_timers, amr_driver, station_driver,
    "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b", [this]() {return is_shutdown;}};
  ExecutionReport report;
};

void add_operation(
  Bench & bench, const std::string & op_id, const std::string & device_id, OpType op_type)
{
  wcs::core::Operation operation;
  operation.op_id = op_id;
  operation.order_id = ORDER_ID;
  operation.device_id = device_id;
  operation.op_type = op_type;
  bench.state.operations[op_id] = operation;
}

void fill(Bench & bench)
{
  wcs::core::Order order;
  order.order_id = ORDER_ID;
  bench.state.orders[ORDER_ID] = order;
  add_operation(bench, NAV_OP, "robot1", OpType::NAV_SOURCE);
  add_operation(bench, LOAD_OP, "station_2", OpType::LOAD);
  add_operation(bench, NAV_OP_2, "robot2", OpType::NAV_SOURCE);
}

void execute(Bench & bench, const std::vector<Command> & commands)
{
  bench.executor.execute(commands, bench.state, bench.report);
}

SendStage stage_of(const Bench & bench, const std::string & op_id)
{
  return bench.records.find(op_id).value().stage;
}

/// 报告中的报警应当全是这些目标的等待受理报警，顺序相同。
std::vector<std::string> pending_alarm_ops(const ExecutionReport & report)
{
  std::vector<std::string> op_ids;
  for (const auto & alarm : report.shell_alarms) {
    EXPECT_EQ(alarm.kind, ShellAlarmKind::GOAL_RESPONSE_PENDING);
    op_ids.push_back(alarm.op_id);
  }
  return op_ids;
}

/// 让指定的那一次调用执行 action，其他调用照常。
void on_line(Bench & bench, const std::string & target, const std::function<void()> & action)
{
  bench.script.on_call = [target, action](const std::string & line) {
      if (line == target) {
        action();
      }
    };
}

void throw_injected()
{
  throw std::runtime_error("注入的内部错误");
}

/// 导航已经发出并受理，可以取消。
void accept_nav(Bench & bench)
{
  execute(bench, {NAV});
  bench.records.handle_accepted(GoalAccepted{NAV_OP});
  bench.script.calls.clear();
}

}  // namespace

// ---------- 正常执行 ----------

TEST(CommandExecutor, FullBatch_CalledInOrder)
{
  Bench bench;
  fill(bench);
  SendStage stage_in_call = SendStage::NOT_SENT;
  on_line(bench, NAV_CALL, [&]() {stage_in_call = stage_of(bench, NAV_OP);});

  execute(bench, {NAV, TIMER, LOAD, RaiseAlarm{"ORD-000001", "测试报警"}, CancelTimer{TIMER_ID}});

  EXPECT_EQ(
    bench.script.calls,
    (Lines{
    "check robot1", NAV_CALL, NAV_RESPONSE, TIMER_CALL, "check station_2", LOAD_CALL,
    LOAD_RESPONSE, "cancel-timer backoff-ORD-000001"}));
  EXPECT_EQ(bench.report.stop, ExecutionStop::COMPLETED);
  EXPECT_EQ(bench.report.stopped_at, 5u);
  EXPECT_EQ(bench.report.preflight_reason, "");
  EXPECT_EQ(
    bench.report.progress,
    (Progress{
    CommandProgress::CALLED, CommandProgress::CALLED, CommandProgress::CALLED,
    CommandProgress::NO_CALL_NEEDED, CommandProgress::CALLED}));
  EXPECT_TRUE(bench.report.has_device_call);
  EXPECT_TRUE(bench.report.has_timer_started);
  ASSERT_EQ(bench.report.kernel_alarms.size(), 1u);
  EXPECT_EQ(bench.report.kernel_alarms.front().order_id, "ORD-000001");
  EXPECT_EQ(bench.report.kernel_alarms.front().reason, "测试报警");
  EXPECT_TRUE(bench.report.shell_alarms.empty());
  EXPECT_TRUE(bench.report.logs.empty());
  EXPECT_TRUE(bench.queue.is_empty());
  // 调用发送的那一刻就已经记为“已调用”。
  EXPECT_EQ(stage_in_call, SendStage::WAITING_ACCEPT);
  EXPECT_EQ(bench.records.find(NAV_OP).value().order_id, ORDER_ID);
  EXPECT_EQ(bench.records.find(LOAD_OP).value().device_id, "station_2");
  EXPECT_EQ(stage_of(bench, LOAD_OP), SendStage::WAITING_ACCEPT);
}

TEST(CommandExecutor, EmptyBatch_CompletedAndOldReportCleared)
{
  Bench bench;
  fill(bench);
  execute(bench, {NAV, TIMER, RaiseAlarm{"ORD-000001", "测试报警"}});

  execute(bench, {});

  EXPECT_EQ(bench.report.stop, ExecutionStop::COMPLETED);
  EXPECT_EQ(bench.report.stopped_at, 0u);
  EXPECT_TRUE(bench.report.progress.empty());
  EXPECT_TRUE(bench.report.kernel_alarms.empty());
  EXPECT_FALSE(bench.report.has_device_call);
  EXPECT_FALSE(bench.report.has_timer_started);
}

TEST(CommandExecutor, OnlyZeroDurationTimer_TimerStartedNoDeviceCall)
{
  Bench bench;
  fill(bench);

  execute(bench, {StartTimer{TIMER_ID, 0, 2}});

  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_TRUE(bench.report.has_timer_started);
  EXPECT_FALSE(bench.report.has_device_call);
  const std::optional<ShellFact> fact = bench.queue.take_next();
  ASSERT_TRUE(fact.has_value());
  EXPECT_EQ(std::get<TimerFired>(fact.value()).timer_id, TIMER_ID);
  EXPECT_EQ(std::get<TimerFired>(fact.value()).generation, 2);
}

// ---------- 预检失败 ----------

TEST(CommandExecutor, PreflightFails_NothingCalled)
{
  Bench bench;
  fill(bench);

  // 前三条都没有问题，问题在最后一条。
  execute(bench, {NAV, TIMER, RaiseAlarm{"ORD-000001", "测试报警"}, LOAD, NAV});

  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_TRUE(bench.queue.is_empty());
  EXPECT_FALSE(bench.timers.is_registered(TIMER_ID, 2));
  EXPECT_FALSE(bench.records.find(NAV_OP).has_value());
  EXPECT_FALSE(bench.records.find(LOAD_OP).has_value());
  EXPECT_EQ(bench.report.stop, ExecutionStop::PREFLIGHT_FAILED);
  EXPECT_EQ(bench.report.stopped_at, 4u);
  EXPECT_NE(bench.report.preflight_reason.find("目标命令重复"), std::string::npos);
  EXPECT_TRUE(bench.report.has_duplicate_goal);
  EXPECT_EQ(bench.report.progress, Progress(5, CommandProgress::NOT_CALLED));
  EXPECT_FALSE(bench.report.has_device_call);
  EXPECT_FALSE(bench.report.has_timer_started);
  // RaiseAlarm 照常输出（04 第 4.6 节）。
  EXPECT_EQ(bench.report.kernel_alarms.size(), 1u);

  // 其他原因的预检失败不带这个标记，上一次的值也要清掉。
  execute(bench, {CancelTimer{""}});
  EXPECT_EQ(bench.report.stop, ExecutionStop::PREFLIGHT_FAILED);
  EXPECT_FALSE(bench.report.has_duplicate_goal);
}

// ---------- 目标请求表 ----------

TEST(CommandExecutor, ServerNotReady_FailureQueuedNotSent)
{
  Bench bench;
  fill(bench);
  bench.script.check_result = ServerCheck::NOT_READY;

  execute(bench, {NAV, LOAD});

  EXPECT_EQ(bench.script.calls, (Lines{"check robot1", "check station_2"}));
  EXPECT_EQ(bench.report.stop, ExecutionStop::COMPLETED);
  EXPECT_EQ(bench.report.progress, Progress(2, CommandProgress::FAILURE_QUEUED));
  EXPECT_FALSE(bench.report.has_device_call);
  EXPECT_EQ(stage_of(bench, NAV_OP), SendStage::NOT_SENT);
  EXPECT_EQ(bench.records.find(NAV_OP).value().unsent_reason, UnsentReason::SERVER_UNAVAILABLE);
  EXPECT_EQ(
    bench.records.find(LOAD_OP).value().unsent_reason, UnsentReason::SERVER_UNAVAILABLE);
  for (const char * op_id : {NAV_OP, LOAD_OP}) {
    const std::optional<ShellFact> fact = bench.queue.take_next();
    ASSERT_TRUE(fact.has_value());
    EXPECT_EQ(std::get<SubstituteFailure>(fact.value()).op_id, op_id);
    EXPECT_EQ(
      std::get<SubstituteFailure>(fact.value()).detail, "外壳：动作服务器不可用，目标未发送");
  }
  EXPECT_TRUE(bench.queue.is_empty());
}

TEST(CommandExecutor, CheckFails_FailureQueuedNotSent)
{
  Bench bench;
  fill(bench);
  bench.script.check_result = ServerCheck::CHECK_FAILED;

  execute(bench, {NAV});

  EXPECT_EQ(bench.script.calls, (Lines{"check robot1"}));
  EXPECT_EQ(bench.report.progress, (Progress{CommandProgress::FAILURE_QUEUED}));
  EXPECT_FALSE(bench.report.has_device_call);
  EXPECT_EQ(stage_of(bench, NAV_OP), SendStage::NOT_SENT);
  EXPECT_EQ(bench.records.find(NAV_OP).value().unsent_reason, UnsentReason::SERVER_UNAVAILABLE);
  const std::optional<ShellFact> fact = bench.queue.take_next();
  ASSERT_TRUE(fact.has_value());
  EXPECT_EQ(std::get<SubstituteFailure>(fact.value()).op_id, NAV_OP);
  EXPECT_EQ(
    std::get<SubstituteFailure>(fact.value()).detail, "外壳：动作服务器不可用，目标未发送");
  ASSERT_EQ(bench.report.logs.size(), 1u);
  EXPECT_EQ(bench.report.logs.front().level, LogLevel::WARNING);
  EXPECT_NE(bench.report.logs.front().text.find("检查报错"), std::string::npos);
}

TEST(CommandExecutor, SendCallFails_AlarmAtOnceAndBatchContinues)
{
  Bench bench;
  fill(bench);
  bench.script.send_result = SendCall::CALL_FAILED;

  execute(bench, {NAV, TIMER});

  // 已经报过警，不再启动受理计时；通信异常不影响后面的命令。
  EXPECT_EQ(bench.script.calls, (Lines{"check robot1", NAV_CALL, TIMER_CALL}));
  EXPECT_EQ(bench.report.stop, ExecutionStop::COMPLETED);
  EXPECT_EQ(
    bench.report.progress,
    (Progress{CommandProgress::RESULT_UNKNOWN, CommandProgress::CALLED}));
  EXPECT_TRUE(bench.report.has_device_call);
  ASSERT_EQ(bench.report.shell_alarms.size(), 1u);
  EXPECT_EQ(bench.report.shell_alarms.front().kind, ShellAlarmKind::GOAL_RESPONSE_PENDING);
  EXPECT_EQ(bench.report.shell_alarms.front().op_id, NAV_OP);
  EXPECT_EQ(bench.report.shell_alarms.front().order_id, ORDER_ID);
  EXPECT_EQ(stage_of(bench, NAV_OP), SendStage::WAITING_ACCEPT);
  // 不能证明没有发出，所以不代投失败。
  EXPECT_TRUE(bench.queue.is_empty());
}

// ---------- 取消和定时器 ----------

TEST(CommandExecutor, CancelAcceptedNav_DriverCalledOnce)
{
  Bench bench;
  fill(bench);
  accept_nav(bench);

  execute(bench, {CancelNav{NAV_OP}, CancelNav{NAV_OP}});

  EXPECT_EQ(bench.script.calls, (Lines{CANCEL_CALL}));
  EXPECT_EQ(
    bench.report.progress,
    (Progress{CommandProgress::CALLED, CommandProgress::NO_CALL_NEEDED}));
  EXPECT_TRUE(bench.report.has_device_call);
  EXPECT_EQ(bench.report.logs.size(), 1u);
}

TEST(CommandExecutor, CancelWhileWaiting_NoDeviceCall)
{
  Bench bench;
  fill(bench);
  execute(bench, {NAV});
  bench.script.calls.clear();

  execute(bench, {CancelNav{NAV_OP}});

  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_EQ(bench.report.progress, (Progress{CommandProgress::NO_CALL_NEEDED}));
  EXPECT_FALSE(bench.report.has_device_call);
  EXPECT_TRUE(bench.records.find(NAV_OP).value().has_cancel_intent);
}

TEST(CommandExecutor, CancelCallFails_WarnedAndBatchContinues)
{
  Bench bench;
  fill(bench);
  accept_nav(bench);
  bench.script.send_result = SendCall::CALL_FAILED;

  execute(bench, {CancelNav{NAV_OP}, TIMER});

  EXPECT_EQ(bench.script.calls, (Lines{CANCEL_CALL, TIMER_CALL}));
  EXPECT_EQ(bench.report.stop, ExecutionStop::COMPLETED);
  EXPECT_EQ(
    bench.report.progress,
    (Progress{CommandProgress::RESULT_UNKNOWN, CommandProgress::CALLED}));
  EXPECT_TRUE(bench.records.find(NAV_OP).value().is_cancel_call_failed);
  ASSERT_EQ(bench.report.logs.size(), 1u);
  EXPECT_EQ(bench.report.logs.front().level, LogLevel::WARNING);
  EXPECT_TRUE(bench.report.shell_alarms.empty());
}

TEST(CommandExecutor, CancelTimer_RemovesPending)
{
  Bench bench;
  fill(bench);
  execute(bench, {TIMER});
  EXPECT_TRUE(bench.timers.is_registered(TIMER_ID, 2));

  execute(bench, {CancelTimer{TIMER_ID}});

  EXPECT_FALSE(bench.timers.take_expired(TimerFired{TIMER_ID, 2}));
  EXPECT_EQ(bench.script.calls, (Lines{TIMER_CALL, "cancel-timer backoff-ORD-000001"}));
  // 作废不算“启动了定时器”。
  EXPECT_FALSE(bench.report.has_timer_started);
}

// ---------- 迟到受理后补发的定向取消 ----------

TEST(CommandExecutor, SendCancelAlone_CalledAndReportAppended)
{
  Bench bench;
  fill(bench);
  execute(bench, {NAV});
  // 受理之前就要求取消，受理时操作记录给出要补发的定向取消。
  execute(bench, {CancelNav{NAV_OP}});
  bench.records.handle_accepted(GoalAccepted{NAV_OP});
  bench.script.calls.clear();
  bench.script.send_result = SendCall::CALL_FAILED;
  ExecutionReport report;
  report.logs.push_back({LogLevel::INFO, "已有内容"});
  CommandProgress progress = CommandProgress::NOT_CALLED;

  EXPECT_TRUE(bench.executor.send_cancel(NAV_OP, progress, report));

  EXPECT_EQ(bench.script.calls, (Lines{CANCEL_CALL}));
  EXPECT_EQ(progress, CommandProgress::RESULT_UNKNOWN);
  EXPECT_TRUE(report.has_device_call);
  ASSERT_EQ(report.logs.size(), 2u);
  EXPECT_EQ(report.logs.front().text, "已有内容");
  EXPECT_EQ(report.logs.back().level, LogLevel::WARNING);
  EXPECT_TRUE(bench.records.find(NAV_OP).value().is_cancel_call_failed);
}

TEST(CommandExecutor, SendCancelAlone_ContextClosedByShutdownOrNot)
{
  Bench shutdown;
  fill(shutdown);
  accept_nav(shutdown);
  shutdown.records.request_cancel(NAV_OP);
  shutdown.script.send_result = SendCall::CONTEXT_CLOSED;
  shutdown.is_shutdown = true;
  ExecutionReport report;
  CommandProgress progress = CommandProgress::NOT_CALLED;
  EXPECT_FALSE(shutdown.executor.send_cancel(NAV_OP, progress, report));
  EXPECT_EQ(progress, CommandProgress::RESULT_UNKNOWN);

  Bench running;
  fill(running);
  accept_nav(running);
  running.records.request_cancel(NAV_OP);
  running.script.send_result = SendCall::CONTEXT_CLOSED;
  EXPECT_THROW(running.executor.send_cancel(NAV_OP, progress, report), std::runtime_error);
}

// ---------- 关闭请求（04 第 4.7 节） ----------

TEST(CommandExecutor, ShutdownAfterFirstSend_RestNotCalled)
{
  Bench bench;
  fill(bench);
  on_line(bench, NAV_CALL, [&bench]() {bench.is_shutdown = true;});

  execute(bench, {NAV, LOAD, TIMER, RaiseAlarm{"ORD-000001", "测试报警"}});

  // 已经开始的发送按实际阶段记录，受理计时照常启动。
  EXPECT_EQ(bench.script.calls, (Lines{"check robot1", NAV_CALL, NAV_RESPONSE}));
  EXPECT_EQ(bench.report.stop, ExecutionStop::SHUTDOWN_REQUESTED);
  EXPECT_EQ(bench.report.stopped_at, 1u);
  EXPECT_EQ(
    bench.report.progress,
    (Progress{
    CommandProgress::CALLED, CommandProgress::NOT_CALLED, CommandProgress::NOT_CALLED,
    CommandProgress::NOT_CALLED}));
  EXPECT_EQ(stage_of(bench, NAV_OP), SendStage::WAITING_ACCEPT);
  EXPECT_EQ(stage_of(bench, LOAD_OP), SendStage::NOT_SENT);
  EXPECT_TRUE(bench.queue.is_empty());
  EXPECT_EQ(bench.report.kernel_alarms.size(), 1u);
}

TEST(CommandExecutor, ShutdownBeforeEachKind_NotCalled)
{
  Bench bench;
  fill(bench);
  accept_nav(bench);
  execute(bench, {TIMER});
  bench.script.calls.clear();
  bench.is_shutdown = true;

  for (const Command & command : std::vector<Command>{
    NAV_2, LOAD, CancelNav{NAV_OP}, StartTimer{TIMER_ID, 5, 9}, StartTimer{TIMER_ID, 0, 10},
    CancelTimer{TIMER_ID}})
  {
    execute(bench, {command});
    EXPECT_EQ(bench.report.stop, ExecutionStop::SHUTDOWN_REQUESTED);
    EXPECT_EQ(bench.report.stopped_at, 0u);
    EXPECT_EQ(bench.report.progress, (Progress{CommandProgress::NOT_CALLED}));
    EXPECT_FALSE(bench.report.has_device_call);
    EXPECT_FALSE(bench.report.has_timer_started);
  }
  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_TRUE(bench.queue.is_empty());
  // 取消没有尝试过，原来的定时器也还在。
  EXPECT_FALSE(bench.records.find(NAV_OP).value().is_cancel_attempted);
  EXPECT_TRUE(bench.timers.is_registered(TIMER_ID, 2));
}

TEST(CommandExecutor, ShutdownDuringCheck_NotSentNoSubstituteFailure)
{
  for (const ServerCheck check :
    {ServerCheck::READY, ServerCheck::NOT_READY, ServerCheck::CHECK_FAILED})
  {
    Bench bench;
    fill(bench);
    bench.script.check_result = check;
    on_line(bench, "check robot1", [&bench]() {bench.is_shutdown = true;});

    execute(bench, {NAV, LOAD});

    EXPECT_EQ(bench.script.calls, (Lines{"check robot1"}));
    EXPECT_EQ(bench.report.stop, ExecutionStop::SHUTDOWN_REQUESTED);
    EXPECT_EQ(bench.report.stopped_at, 0u);
    EXPECT_EQ(bench.report.progress, Progress(2, CommandProgress::NOT_CALLED));
    EXPECT_FALSE(bench.report.has_device_call);
    EXPECT_EQ(stage_of(bench, NAV_OP), SendStage::NOT_SENT);
    EXPECT_FALSE(bench.records.find(NAV_OP).value().unsent_reason.has_value());
    EXPECT_TRUE(bench.queue.is_empty());
  }
}

TEST(CommandExecutor, OnlyAlarmsLeft_ShutdownDoesNotIntercept)
{
  Bench bench;
  fill(bench);
  on_line(bench, NAV_CALL, [&bench]() {bench.is_shutdown = true;});

  execute(bench, {NAV, RaiseAlarm{"ORD-000001", "测试报警"}});

  EXPECT_EQ(bench.report.stop, ExecutionStop::COMPLETED);
  EXPECT_EQ(bench.report.stopped_at, 2u);
}

TEST(CommandExecutor, ContextClosedAfterShutdown_StoppedWithoutAlarm)
{
  // 发送目标。
  Bench send;
  fill(send);
  send.script.send_result = SendCall::CONTEXT_CLOSED;
  on_line(send, NAV_CALL, [&send]() {send.is_shutdown = true;});
  execute(send, {NAV, TIMER});
  EXPECT_EQ(send.script.calls, (Lines{"check robot1", NAV_CALL}));
  EXPECT_EQ(send.report.stop, ExecutionStop::SHUTDOWN_REQUESTED);
  EXPECT_EQ(send.report.stopped_at, 0u);
  EXPECT_EQ(
    send.report.progress,
    (Progress{CommandProgress::RESULT_UNKNOWN, CommandProgress::NOT_CALLED}));
  EXPECT_TRUE(send.report.has_device_call);
  EXPECT_TRUE(send.report.shell_alarms.empty());
  EXPECT_EQ(stage_of(send, NAV_OP), SendStage::WAITING_ACCEPT);

  // 定向取消。
  Bench cancel;
  fill(cancel);
  accept_nav(cancel);
  cancel.script.send_result = SendCall::CONTEXT_CLOSED;
  on_line(cancel, CANCEL_CALL, [&cancel]() {cancel.is_shutdown = true;});
  execute(cancel, {CancelNav{NAV_OP}, TIMER});
  EXPECT_EQ(cancel.script.calls, (Lines{CANCEL_CALL}));
  EXPECT_EQ(cancel.report.stop, ExecutionStop::SHUTDOWN_REQUESTED);
  EXPECT_EQ(
    cancel.report.progress,
    (Progress{CommandProgress::RESULT_UNKNOWN, CommandProgress::NOT_CALLED}));
}

// ---------- 内部错误（04 第 4.6 节） ----------

TEST(CommandExecutor, ThrowsMidway_OnlyPrefixCalled)
{
  Bench bench;
  fill(bench);
  on_line(bench, LOAD_CALL, throw_injected);

  EXPECT_THROW(execute(bench, {NAV, LOAD, NAV_2, TIMER}), std::runtime_error);

  // 第 1 条的受理计时在第 2 条出错之前就已启动。
  EXPECT_EQ(
    bench.script.calls,
    (Lines{"check robot1", NAV_CALL, NAV_RESPONSE, "check station_2", LOAD_CALL}));
  EXPECT_EQ(bench.report.stop, ExecutionStop::INTERNAL_ERROR);
  EXPECT_EQ(bench.report.stopped_at, 1u);
  EXPECT_EQ(
    bench.report.progress,
    (Progress{
    CommandProgress::CALLED, CommandProgress::RESULT_UNKNOWN, CommandProgress::NOT_CALLED,
    CommandProgress::NOT_CALLED}));
  EXPECT_TRUE(bench.report.has_device_call);
  EXPECT_FALSE(bench.report.has_timer_started);
  EXPECT_EQ(stage_of(bench, NAV_OP), SendStage::WAITING_ACCEPT);
  EXPECT_EQ(stage_of(bench, LOAD_OP), SendStage::WAITING_ACCEPT);
  EXPECT_EQ(stage_of(bench, NAV_OP_2), SendStage::NOT_SENT);
  // 出错的目标没有受理计时，当场补报；第 1 条有计时，不补报。
  EXPECT_EQ(pending_alarm_ops(bench.report), (Lines{LOAD_OP}));
}

TEST(CommandExecutor, EachCallThrows_ProgressTellsWhetherCalled)
{
  struct Sample
  {
    std::string throwing_call;
    Command command;
    CommandProgress progress;
    bool has_device_call;
    bool has_timer_started;
    Lines alarmed_ops;
  };
  const std::vector<Sample> samples = {
    // 可用性检查抛出异常：还没有调用发送。
    {"check robot2", NAV_2, CommandProgress::NOT_CALLED, false, false, {}},
    {NAV_CALL_2, NAV_2, CommandProgress::RESULT_UNKNOWN, true, false, {NAV_OP_2}},
    // 发送已经正常返回，出错的是受理计时。
    {"response ORD-000003-01-NAV_SOURCE", NAV_2, CommandProgress::CALLED, true, false,
      {NAV_OP_2}},
    {CANCEL_CALL, CancelNav{NAV_OP}, CommandProgress::RESULT_UNKNOWN, true, false, {}},
    {TIMER_CALL, TIMER, CommandProgress::RESULT_UNKNOWN, false, true, {}}};
  for (const Sample & sample : samples) {
    SCOPED_TRACE(sample.throwing_call);
    Bench bench;
    fill(bench);
    accept_nav(bench);
    on_line(bench, sample.throwing_call, throw_injected);

    EXPECT_THROW(execute(bench, {sample.command, LOAD}), std::runtime_error);

    EXPECT_EQ(bench.script.calls.back(), sample.throwing_call);
    EXPECT_EQ(bench.report.stop, ExecutionStop::INTERNAL_ERROR);
    EXPECT_EQ(bench.report.stopped_at, 0u);
    EXPECT_EQ(bench.report.progress, (Progress{sample.progress, CommandProgress::NOT_CALLED}));
    EXPECT_EQ(bench.report.has_device_call, sample.has_device_call);
    EXPECT_EQ(bench.report.has_timer_started, sample.has_timer_started);
    EXPECT_EQ(pending_alarm_ops(bench.report), sample.alarmed_ops);
    EXPECT_EQ(stage_of(bench, LOAD_OP), SendStage::NOT_SENT);
  }
}

TEST(CommandExecutor, ContextClosedWithoutShutdown_InternalError)
{
  Bench send;
  fill(send);
  send.script.send_result = SendCall::CONTEXT_CLOSED;
  EXPECT_THROW(execute(send, {NAV, LOAD}), std::runtime_error);
  EXPECT_EQ(send.script.calls, (Lines{"check robot1", NAV_CALL}));
  EXPECT_EQ(send.report.stop, ExecutionStop::INTERNAL_ERROR);
  EXPECT_EQ(send.report.stopped_at, 0u);
  EXPECT_EQ(
    send.report.progress,
    (Progress{CommandProgress::RESULT_UNKNOWN, CommandProgress::NOT_CALLED}));
  EXPECT_TRUE(send.report.has_device_call);
  EXPECT_EQ(stage_of(send, NAV_OP), SendStage::WAITING_ACCEPT);
  EXPECT_EQ(pending_alarm_ops(send.report), (Lines{NAV_OP}));

  Bench cancel;
  fill(cancel);
  accept_nav(cancel);
  cancel.script.send_result = SendCall::CONTEXT_CLOSED;
  EXPECT_THROW(execute(cancel, {CancelNav{NAV_OP}, LOAD}), std::runtime_error);
  EXPECT_EQ(cancel.script.calls, (Lines{CANCEL_CALL}));
  EXPECT_EQ(cancel.report.stop, ExecutionStop::INTERNAL_ERROR);
}

TEST(CommandExecutor, UndefinedSendResult_InternalError)
{
  Bench bench;
  fill(bench);
  bench.script.send_result = static_cast<SendCall>(99);

  EXPECT_THROW(execute(bench, {NAV, LOAD}), std::logic_error);

  EXPECT_EQ(pending_alarm_ops(bench.report), (Lines{NAV_OP}));
  EXPECT_EQ(bench.script.calls, (Lines{"check robot1", NAV_CALL}));
  EXPECT_EQ(
    bench.report.progress,
    (Progress{CommandProgress::RESULT_UNKNOWN, CommandProgress::NOT_CALLED}));
}
