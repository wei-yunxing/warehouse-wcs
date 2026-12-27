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
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/command_executor.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/preflight.hpp"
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
using wcs::server::ActionStatus;
using wcs::server::CancelSource;
using wcs::server::CheckLogRecord;
using wcs::server::CheckRecorder;
using wcs::server::CommandExecutor;
using wcs::server::CommandProgress;
using wcs::server::ExecutionReport;
using wcs::server::ExecutionStop;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::LogLevel;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecord;
using wcs::server::RecordFailure;
using wcs::server::SendCall;
using wcs::server::SendStage;
using wcs::server::ServerCheck;
using wcs::server::ShellAlarmKind;
using wcs::server::ShellFact;
using wcs::server::StationGoal;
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
  bool has_context = true;  // 通信上下文有效
  CheckRecorder recorder{
    [this](const CheckLogRecord & record) {return script.write_record(record);}};
  CommandExecutor executor{
    queue, records, timers, response_timers, amr_driver, station_driver, recorder,
    "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b", [this]() {return is_shutdown;},
    [this]() {return has_context;}};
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

/// 清掉准备阶段的调用和记录，后面只核对被测的那一次。
void clear_script(Bench & bench)
{
  bench.script.calls.clear();
  bench.script.records.clear();
  bench.script.timeline.clear();
}

/// 一条开始发送记录的描述，写法见 PortScript。
std::string begin_of(const std::string & op_id, const std::string & command)
{
  return "SEND_BEGIN " + op_id + " " + command;
}

/// 一条发送阶段记录的描述。
std::string stage_line(
  const std::string & op_id, const std::string & command, const std::string & stage)
{
  return "SEND_STAGE " + op_id + " " + command + " " + stage;
}

/// 编码成一行再比较，每个字段都核对到。
std::string to_line(const CheckLogRecord & record)
{
  return wcs::server::encode_record(1, 0, "", record.kind, record.fields);
}

/// 调用驱动之前要查通信上下文的四种发送。
struct ContextCase
{
  std::string situation;
  Command command;
  std::string op_id;
  std::string name;  // 记录中的命令种类
  bool is_deferred;  // 迟到受理后补发的取消，不经过 execute
};

const std::vector<ContextCase> CONTEXT_CASES = {
  {"导航", NAV, NAV_OP, "SEND_NAV", false},
  {"装卸", LOAD, LOAD_OP, "SEND_STATION_OP", false},
  {"内核的取消", CancelNav{NAV_OP}, NAV_OP, "CANCEL_NAV", false},
  {"迟到受理后的取消", CancelNav{NAV_OP}, NAV_OP, "CANCEL_NAV", true}};

/// 准备好这一种发送：取消要有已受理的导航，补发的取消还要已经记为“已尝试”。
void prepare_case(Bench & bench, const ContextCase & context_case)
{
  fill(bench);
  if (context_case.name == "CANCEL_NAV") {
    accept_nav(bench);
  }
  if (context_case.is_deferred) {
    bench.records.request_cancel(NAV_OP);
  }
  clear_script(bench);
}

/// 执行这一次发送，经过 execute 的后面还有一个目标。@return 异常的说明，没有抛出时为空
std::string run_case(Bench & bench, const ContextCase & context_case)
{
  try {
    if (context_case.is_deferred) {
      bench.report = ExecutionReport{};
      bench.report.progress = {CommandProgress::NOT_CALLED};
      bench.report.stop = bench.executor.send_deferred_cancel(
        NAV_OP, bench.report.progress.front(), bench.report);
    } else {
      execute(bench, {context_case.command, NAV_2});
    }
  } catch (const std::runtime_error & error) {
    return error.what();
  }
  return "";
}

/// 这一次发送没有调用任何驱动：写了一对记录，没有代投，取消不算尝试过。
void expect_not_called(
  const Bench & bench, const ContextCase & context_case, const std::string & stage_record,
  UnsentReason cancel_reason)
{
  EXPECT_EQ(
    bench.script.timeline,
    (Lines{"log " + begin_of(context_case.op_id, context_case.name), stage_record}));
  EXPECT_EQ(
    bench.report.progress,
    Progress(context_case.is_deferred ? 1 : 2, CommandProgress::NOT_CALLED));
  EXPECT_FALSE(bench.report.has_device_call);
  EXPECT_TRUE(bench.report.shell_alarms.empty());
  EXPECT_TRUE(bench.report.logs.empty());
  EXPECT_TRUE(bench.queue.is_empty());
  const bool is_cancel = context_case.name == "CANCEL_NAV";
  const OperationRecord record = bench.records.find(context_case.op_id).value();
  EXPECT_EQ(record.stage, is_cancel ? SendStage::ACCEPTED : SendStage::NOT_SENT);
  EXPECT_FALSE(record.unsent_reason.has_value());
  EXPECT_EQ(record.has_cancel_intent, is_cancel);
  EXPECT_FALSE(record.is_cancel_attempted);
  EXPECT_EQ(
    record.unsent_cancel_reason,
    is_cancel ? std::optional<UnsentReason>(cancel_reason) : std::nullopt);
}

/// 锁存的失败恰好是这一条。
void expect_failure(Bench & bench, const std::string & kind, const std::string & op_id)
{
  const std::optional<RecordFailure> failure = bench.recorder.take_failure();
  ASSERT_TRUE(failure.has_value());
  EXPECT_EQ(failure.value().kind, kind);
  EXPECT_EQ(failure.value().op_id, op_id);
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
  EXPECT_TRUE(bench.records.find(NAV_OP).value().is_send_returned);
  EXPECT_TRUE(bench.records.find(LOAD_OP).value().is_send_returned);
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
  ASSERT_FALSE(bench.script.timeline.empty());
  EXPECT_EQ(
    bench.script.timeline.back(),
    std::string("log SEND_STAGE ") + NAV_OP + " SEND_NAV NOT_SENT_UNAVAILABLE");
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
  EXPECT_FALSE(bench.records.find(NAV_OP).value().is_send_returned);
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

  EXPECT_EQ(
    bench.executor.send_deferred_cancel(NAV_OP, progress, report), ExecutionStop::COMPLETED);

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
  // 调用发生时才提出关闭：之前提出的话，复查就拦下了，不会调用。
  on_line(shutdown, CANCEL_CALL, [&shutdown]() {shutdown.is_shutdown = true;});
  ExecutionReport report;
  CommandProgress progress = CommandProgress::NOT_CALLED;
  EXPECT_EQ(
    shutdown.executor.send_deferred_cancel(NAV_OP, progress, report),
    ExecutionStop::SHUTDOWN_REQUESTED);
  EXPECT_EQ(progress, CommandProgress::RESULT_UNKNOWN);
  // 同样是调用报错：核实清单据此写 CALL_FAILED，不写成“已调用、没有回包”。
  EXPECT_TRUE(shutdown.records.find(NAV_OP).value().is_cancel_call_failed);
  ASSERT_EQ(report.logs.size(), 1u);
  EXPECT_EQ(report.logs.front().level, LogLevel::WARNING);

  Bench running;
  fill(running);
  accept_nav(running);
  running.records.request_cancel(NAV_OP);
  running.script.send_result = SendCall::CONTEXT_CLOSED;
  EXPECT_THROW(
    running.executor.send_deferred_cancel(NAV_OP, progress, report), std::runtime_error);
  EXPECT_TRUE(running.records.find(NAV_OP).value().is_cancel_call_failed);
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
  EXPECT_FALSE(send.records.find(NAV_OP).value().is_send_returned);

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

// ---------- 调用之前通信上下文已经失效（04 第 4.6、4.7 节） ----------

TEST(CommandExecutor, ContextInvalid_NotCheckedNotCalledThrows)
{
  for (const ContextCase & context_case : CONTEXT_CASES) {
    // 阶段记录写不进时，仍然抛出同一个异常：它先发现。
    for (const bool is_written : {true, false}) {
      SCOPED_TRACE(context_case.situation + (is_written ? "" : " 阶段记录写不进"));
      Bench bench;
      prepare_case(bench, context_case);
      const std::string stage =
        stage_line(context_case.op_id, context_case.name, "NOT_SENT_STOPPED");
      bench.script.failing_record = is_written ? "" : stage;
      bench.has_context = false;

      const std::string message = run_case(bench, context_case);

      EXPECT_EQ(message, "没有关闭请求，通信上下文却已关闭，操作 " + context_case.op_id);
      EXPECT_EQ(bench.report.stop, ExecutionStop::INTERNAL_ERROR);
      EXPECT_EQ(bench.report.stopped_at, 0u);
      expect_not_called(
        bench, context_case, (is_written ? "log " : "log-failed ") + stage,
        UnsentReason::STOP_BLOCKED);
      EXPECT_EQ(bench.recorder.take_failure().has_value(), !is_written);
    }
  }
}

// 写开始发送记录期间提出关闭：不论上下文是否还有效，都算关闭拦截，不抛异常。
TEST(CommandExecutor, ShutdownWhileWritingBegin_BlockedByShutdown)
{
  for (const ContextCase & context_case : CONTEXT_CASES) {
    for (const bool has_context : {false, true}) {
      SCOPED_TRACE(context_case.situation + (has_context ? " 上下文有效" : " 上下文失效"));
      Bench bench;
      prepare_case(bench, context_case);
      bench.has_context = has_context;
      bench.recorder = CheckRecorder{[&bench](const CheckLogRecord & record) {
          bench.is_shutdown = true;
          return bench.script.write_record(record);
        }};

      EXPECT_EQ(run_case(bench, context_case), "");

      EXPECT_EQ(bench.report.stop, ExecutionStop::SHUTDOWN_REQUESTED);
      expect_not_called(
        bench, context_case,
        "log " + stage_line(context_case.op_id, context_case.name, "NOT_SENT_SHUTDOWN"),
        UnsentReason::SHUTDOWN_BLOCKED);
    }
  }
}

// 可用性检查期间才失效的不另外复查，照检查结果发送，到下一条命令之前才停下
// （04 第 4.6 节的已知局限）。
TEST(CommandExecutor, ContextLostDuringCheck_CaughtBeforeNextCommand)
{
  Bench bench;
  fill(bench);
  on_line(bench, "check robot1", [&bench]() {bench.has_context = false;});

  EXPECT_THROW(execute(bench, {NAV, LOAD, TIMER}), std::runtime_error);

  EXPECT_EQ(bench.script.calls, (Lines{"check robot1", NAV_CALL, NAV_RESPONSE}));
  EXPECT_EQ(bench.report.stopped_at, 1u);
  EXPECT_EQ(
    bench.report.progress,
    (Progress{
    CommandProgress::CALLED, CommandProgress::NOT_CALLED, CommandProgress::NOT_CALLED}));
  EXPECT_FALSE(bench.report.has_timer_started);
  EXPECT_EQ(stage_of(bench, LOAD_OP), SendStage::NOT_SENT);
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
  EXPECT_TRUE(bench.records.find(NAV_OP).value().is_send_returned);
  EXPECT_FALSE(bench.records.find(LOAD_OP).value().is_send_returned);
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
  EXPECT_FALSE(send.records.find(NAV_OP).value().is_send_returned);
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

// ---------- 核对日志的发送记录（06 第 7.4 节，04 第 4.6 节第 6 项） ----------

TEST(CommandRecords, MixedBatch_BeginBeforeCheckStageBeforeNext)
{
  Bench bench;
  fill(bench);

  execute(bench, {NAV, TIMER, LOAD, RaiseAlarm{"ORD-000001", "测试报警"}, CancelTimer{TIMER_ID}});

  // 定时器和报警没有记录。
  EXPECT_EQ(
    bench.script.timeline,
    (Lines{
    "log " + begin_of(NAV_OP, "SEND_NAV"), "check robot1", NAV_CALL, NAV_RESPONSE,
    "log " + stage_line(NAV_OP, "SEND_NAV", "CALLED"), TIMER_CALL,
    "log " + begin_of(LOAD_OP, "SEND_STATION_OP"), "check station_2", LOAD_CALL, LOAD_RESPONSE,
    "log " + stage_line(LOAD_OP, "SEND_STATION_OP", "CALLED"),
    "cancel-timer backoff-ORD-000001"}));
  EXPECT_FALSE(bench.recorder.take_failure().has_value());
}

TEST(CommandRecords, BeginContent_SameAsRecordBuilder)
{
  Bench bench;
  fill(bench);

  execute(bench, {NAV, LOAD});

  const wcs::server::ResolvedNav nav{
    bench.state.operations.at(NAV_OP), {NAV_OP, ORDER_ID, "robot1", "station_1"}};
  const wcs::server::ResolvedStationOp load{
    bench.state.operations.at(LOAD_OP),
    StationGoal{
      LOAD_OP, ORDER_ID, "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b", "station_2", "robot1", OpType::LOAD,
      "cargo_1"}};
  ASSERT_EQ(bench.script.records.size(), 4u);
  EXPECT_EQ(
    to_line(bench.script.records.at(0)), to_line(wcs::server::make_send_begin_record(nav)));
  EXPECT_EQ(
    to_line(bench.script.records.at(2)), to_line(wcs::server::make_send_begin_record(load)));
}

TEST(CommandRecords, BeginFails_NothingCalledStoppedHere)
{
  struct Sample
  {
    Command command;
    std::string op_id;
    std::string name;
  };
  const std::vector<Sample> samples = {
    {NAV, NAV_OP, "SEND_NAV"},
    {LOAD, LOAD_OP, "SEND_STATION_OP"},
    {CancelNav{NAV_OP}, NAV_OP, "CANCEL_NAV"}};
  for (const Sample & sample : samples) {
    SCOPED_TRACE(sample.name);
    const bool is_cancel = sample.name == "CANCEL_NAV";
    Bench bench;
    fill(bench);
    if (is_cancel) {
      accept_nav(bench);
    }
    clear_script(bench);
    bench.script.failing_record = begin_of(sample.op_id, sample.name);

    execute(bench, {TIMER, sample.command, NAV_2, CancelTimer{TIMER_ID}});

    EXPECT_EQ(
      bench.script.timeline,
      (Lines{TIMER_CALL, "log-failed " + begin_of(sample.op_id, sample.name)}));
    EXPECT_EQ(bench.report.stop, ExecutionStop::RECORD_FAILED);
    EXPECT_EQ(bench.report.stopped_at, 1u);
    EXPECT_EQ(
      bench.report.progress,
      (Progress{
      CommandProgress::CALLED, CommandProgress::NOT_CALLED, CommandProgress::NOT_CALLED,
      CommandProgress::NOT_CALLED}));
    EXPECT_FALSE(bench.report.has_device_call);
    EXPECT_TRUE(bench.report.shell_alarms.empty());
    EXPECT_TRUE(bench.report.logs.empty());
    EXPECT_TRUE(bench.queue.is_empty());
    EXPECT_EQ(
      stage_of(bench, sample.op_id), is_cancel ? SendStage::ACCEPTED : SendStage::NOT_SENT);
    EXPECT_FALSE(bench.records.find(sample.op_id).value().has_cancel_intent);
    expect_failure(bench, "SEND_BEGIN", sample.op_id);
  }
}

// 外壳已有的事实不因阶段记录写不进而改变，只是后面的命令不再执行。
TEST(CommandRecords, StageFails_FactsKeptRestNotCalled)
{
  struct Sample
  {
    std::string stage;
    Command command;
    std::string name;
    bool is_accepted;  // 只用于取消：原导航已经受理，否则还在等待受理
    ServerCheck check_result;
    SendCall send_result;
    Lines calls;
    CommandProgress progress;
    SendStage stage_after;
    Lines alarmed_ops;
    bool is_failure_queued;
  };
  const CancelNav cancel{NAV_OP};
  const std::vector<Sample> samples = {
    {"CALLED", NAV, "SEND_NAV", false, ServerCheck::READY, SendCall::CALLED,
      {"check robot1", NAV_CALL, NAV_RESPONSE}, CommandProgress::CALLED,
      SendStage::WAITING_ACCEPT, {}, false},
    {"CALL_FAILED", NAV, "SEND_NAV", false, ServerCheck::READY, SendCall::CALL_FAILED,
      {"check robot1", NAV_CALL}, CommandProgress::RESULT_UNKNOWN,
      SendStage::WAITING_ACCEPT, {NAV_OP}, false},
    {"NOT_SENT_UNAVAILABLE", NAV, "SEND_NAV", false, ServerCheck::NOT_READY, SendCall::CALLED,
      {"check robot1"}, CommandProgress::FAILURE_QUEUED, SendStage::NOT_SENT, {}, true},
    {"INTENT_ONLY", cancel, "CANCEL_NAV", false, ServerCheck::READY, SendCall::CALLED,
      {}, CommandProgress::NO_CALL_NEEDED, SendStage::WAITING_ACCEPT, {}, false},
    {"CALLED", cancel, "CANCEL_NAV", true, ServerCheck::READY, SendCall::CALLED,
      {CANCEL_CALL}, CommandProgress::CALLED, SendStage::ACCEPTED, {}, false},
    {"CALL_FAILED", cancel, "CANCEL_NAV", true, ServerCheck::READY, SendCall::CALL_FAILED,
      {CANCEL_CALL}, CommandProgress::RESULT_UNKNOWN, SendStage::ACCEPTED, {}, false}};
  for (const Sample & sample : samples) {
    // 一批中的最后一条同样要停下，不能因为没有后续命令就算正常完成。
    for (const bool is_last : {false, true}) {
      SCOPED_TRACE(sample.name + " " + sample.stage + (is_last ? " 最后一条" : " 后面还有"));
      const bool is_cancel = sample.name == "CANCEL_NAV";
      Bench bench;
      fill(bench);
      if (is_cancel) {
        execute(bench, {NAV});
      }
      if (sample.is_accepted) {
        bench.records.handle_accepted(GoalAccepted{NAV_OP});
      }
      clear_script(bench);
      bench.script.check_result = sample.check_result;
      bench.script.send_result = sample.send_result;
      const std::string failing = stage_line(NAV_OP, sample.name, sample.stage);
      bench.script.failing_record = failing;

      if (is_last) {
        execute(bench, {TIMER, sample.command});
      } else {
        execute(bench, {sample.command, LOAD, TIMER});
      }

      Lines expected = sample.calls;
      expected.insert(expected.begin(), "log " + begin_of(NAV_OP, sample.name));
      expected.push_back("log-failed " + failing);
      if (is_last) {
        expected.insert(expected.begin(), TIMER_CALL);
      }
      EXPECT_EQ(bench.script.timeline, expected);
      EXPECT_EQ(bench.report.stop, ExecutionStop::RECORD_FAILED);
      EXPECT_EQ(bench.report.stopped_at, is_last ? 1u : 0u);
      EXPECT_EQ(bench.report.progress.at(is_last ? 1 : 0), sample.progress);
      EXPECT_EQ(stage_of(bench, NAV_OP), sample.stage_after);
      EXPECT_EQ(pending_alarm_ops(bench.report), sample.alarmed_ops);
      EXPECT_EQ(bench.queue.is_empty(), !sample.is_failure_queued);
      const OperationRecord record = bench.records.find(NAV_OP).value();
      EXPECT_EQ(record.unsent_reason.has_value(), sample.is_failure_queued);
      EXPECT_EQ(record.has_cancel_intent, is_cancel);
      EXPECT_EQ(record.is_cancel_attempted, sample.is_accepted);
      if (!is_last) {
        EXPECT_EQ(stage_of(bench, LOAD_OP), SendStage::NOT_SENT);
        EXPECT_FALSE(bench.report.has_timer_started);
      }
      expect_failure(bench, "SEND_STAGE", NAV_OP);
    }
  }
}

TEST(CommandRecords, CallThrows_StageWrittenAndSameException)
{
  struct Sample
  {
    Command command;
    std::string name;
    Lines calls;  // 最后一次调用抛出异常
  };
  const std::vector<Sample> samples = {
    {NAV, "SEND_NAV", {"check robot1", NAV_CALL}},
    {CancelNav{NAV_OP}, "CANCEL_NAV", {CANCEL_CALL}}};
  for (const Sample & sample : samples) {
    for (const bool is_written : {true, false}) {
      SCOPED_TRACE(sample.name + (is_written ? " 写成功" : " 写不进"));
      Bench bench;
      fill(bench);
      if (sample.name == "CANCEL_NAV") {
        accept_nav(bench);
      }
      clear_script(bench);
      const std::string stage = stage_line(NAV_OP, sample.name, "CALL_EXCEPTION");
      bench.script.failing_record = is_written ? "" : stage;
      on_line(bench, sample.calls.back(), throw_injected);

      std::string message;
      try {
        execute(bench, {sample.command, LOAD});
      } catch (const std::runtime_error & error) {
        message = error.what();
      }

      EXPECT_EQ(message, "注入的内部错误");
      Lines expected = sample.calls;
      expected.insert(expected.begin(), "log " + begin_of(NAV_OP, sample.name));
      expected.push_back((is_written ? "log " : "log-failed ") + stage);
      EXPECT_EQ(bench.script.timeline, expected);
      EXPECT_EQ(bench.report.stop, ExecutionStop::INTERNAL_ERROR);
      EXPECT_EQ(bench.recorder.take_failure().has_value(), !is_written);
    }
  }
}

TEST(CommandRecords, ErrorOutsideSend_StageTellsWhetherCalled)
{
  // 可用性检查抛出异常：还没有调用发送。
  Bench check;
  fill(check);
  on_line(check, "check robot1", throw_injected);
  EXPECT_THROW(execute(check, {NAV, LOAD}), std::runtime_error);
  EXPECT_EQ(
    check.script.timeline,
    (Lines{
    "log " + begin_of(NAV_OP, "SEND_NAV"), "check robot1",
    "log " + stage_line(NAV_OP, "SEND_NAV", "NOT_SENT_STOPPED")}));

  // 发送已经正常返回，出错的是受理计时。
  Bench response;
  fill(response);
  on_line(response, NAV_RESPONSE, throw_injected);
  EXPECT_THROW(execute(response, {NAV, LOAD}), std::runtime_error);
  EXPECT_EQ(
    response.script.timeline,
    (Lines{
    "log " + begin_of(NAV_OP, "SEND_NAV"), "check robot1", NAV_CALL, NAV_RESPONSE,
    "log " + stage_line(NAV_OP, "SEND_NAV", "CALLED")}));
  EXPECT_TRUE(response.records.find(NAV_OP).value().is_send_returned);
}

TEST(CommandRecords, ShutdownDuringCheck_ReasonKeptEvenIfStageFails)
{
  for (const bool is_written : {true, false}) {
    SCOPED_TRACE(is_written);
    Bench bench;
    fill(bench);
    const std::string stage = stage_line(NAV_OP, "SEND_NAV", "NOT_SENT_SHUTDOWN");
    bench.script.failing_record = is_written ? "" : stage;
    on_line(bench, "check robot1", [&bench]() {bench.is_shutdown = true;});

    execute(bench, {NAV, LOAD});

    EXPECT_EQ(
      bench.script.timeline,
      (Lines{
      "log " + begin_of(NAV_OP, "SEND_NAV"), "check robot1",
      (is_written ? "log " : "log-failed ") + stage}));
    EXPECT_EQ(bench.report.stop, ExecutionStop::SHUTDOWN_REQUESTED);
    EXPECT_EQ(bench.report.stopped_at, 0u);
    EXPECT_EQ(bench.report.progress, Progress(2, CommandProgress::NOT_CALLED));
    EXPECT_EQ(bench.recorder.take_failure().has_value(), !is_written);
  }
}

TEST(CommandRecords, ContextClosed_SameStageWithOrWithoutShutdown)
{
  for (const bool is_cancel : {false, true}) {
    for (const bool is_shutdown : {true, false}) {
      SCOPED_TRACE(std::string(is_cancel ? "取消" : "导航") + (is_shutdown ? " 有关闭请求" : ""));
      const Command command = is_cancel ? Command{CancelNav{NAV_OP}} : Command{NAV};
      const std::string name = is_cancel ? "CANCEL_NAV" : "SEND_NAV";
      Lines expected = is_cancel ? Lines{CANCEL_CALL} : Lines{"check robot1", NAV_CALL};
      Bench bench;
      fill(bench);
      if (is_cancel) {
        accept_nav(bench);
      }
      clear_script(bench);
      bench.script.send_result = SendCall::CONTEXT_CLOSED;
      on_line(
        bench, expected.back(), [&bench, is_shutdown]() {bench.is_shutdown = is_shutdown;});

      if (is_shutdown) {
        execute(bench, {command, LOAD});
        EXPECT_EQ(bench.report.stop, ExecutionStop::SHUTDOWN_REQUESTED);
      } else {
        EXPECT_THROW(execute(bench, {command, LOAD}), std::runtime_error);
        EXPECT_EQ(bench.report.stop, ExecutionStop::INTERNAL_ERROR);
      }

      expected.insert(expected.begin(), "log " + begin_of(NAV_OP, name));
      expected.push_back("log " + stage_line(NAV_OP, name, "CONTEXT_CLOSED"));
      EXPECT_EQ(bench.script.timeline, expected);
    }
  }
}

TEST(CommandRecords, CancelWithoutCall_StageTellsWhy)
{
  struct Sample
  {
    std::string situation;
    std::function<void(Bench &)> prepare;
    std::string stage;
  };
  const std::vector<Sample> samples = {
    {"等待受理", [](Bench & bench) {execute(bench, {NAV});}, "INTENT_ONLY"},
    {"从未发出", [](Bench & bench) {
        bench.script.check_result = ServerCheck::NOT_READY;
        execute(bench, {NAV});
      }, "NO_TARGET"},
    {"被拒绝受理", [](Bench & bench) {
        execute(bench, {NAV});
        bench.records.handle_rejected(GoalRejected{NAV_OP});
      }, "NO_TARGET"},
    {"已有结果", [](Bench & bench) {
        accept_nav(bench);
        bench.records.handle_nav_result(NavResultReceived{NAV_OP, ActionStatus::SUCCEEDED});
      }, "NO_TARGET"},
    {"已经尝试过取消", [](Bench & bench) {
        accept_nav(bench);
        execute(bench, {CancelNav{NAV_OP}});
      }, "NO_TARGET"}};
  for (const Sample & sample : samples) {
    SCOPED_TRACE(sample.situation);
    Bench bench;
    fill(bench);
    sample.prepare(bench);
    clear_script(bench);

    execute(bench, {CancelNav{NAV_OP}});

    EXPECT_EQ(
      bench.script.timeline,
      (Lines{
      "log " + begin_of(NAV_OP, "CANCEL_NAV"),
      "log " + stage_line(NAV_OP, "CANCEL_NAV", sample.stage)}));
    EXPECT_EQ(bench.report.progress, (Progress{CommandProgress::NO_CALL_NEEDED}));
  }
}

TEST(CommandRecords, CancelCalled_SourceAndStageWritten)
{
  for (const CancelSource source : {CancelSource::COMMAND, CancelSource::DEFERRED}) {
    for (const SendCall send_result : {SendCall::CALLED, SendCall::CALL_FAILED}) {
      SCOPED_TRACE(static_cast<int>(source) * 10 + static_cast<int>(send_result));
      Bench bench;
      fill(bench);
      accept_nav(bench);
      clear_script(bench);
      bench.script.send_result = send_result;
      const std::string expected = to_line(
        wcs::server::make_cancel_begin_record(NAV_OP, source, bench.records.find(NAV_OP)));
      CommandProgress progress = CommandProgress::NOT_CALLED;

      if (source == CancelSource::COMMAND) {
        execute(bench, {CancelNav{NAV_OP}});
      } else {
        bench.records.request_cancel(NAV_OP);
        bench.executor.send_deferred_cancel(NAV_OP, progress, bench.report);
      }

      ASSERT_EQ(bench.script.records.size(), 2u);
      EXPECT_EQ(to_line(bench.script.records.front()), expected);
      const std::string stage = send_result == SendCall::CALLED ? "CALLED" : "CALL_FAILED";
      EXPECT_EQ(
        bench.script.timeline,
        (Lines{
        "log " + begin_of(NAV_OP, "CANCEL_NAV"), CANCEL_CALL,
        "log " + stage_line(NAV_OP, "CANCEL_NAV", stage)}));
    }
  }
}

TEST(CommandRecords, DeferredCancelBeginFails_NotCalled)
{
  Bench bench;
  fill(bench);
  accept_nav(bench);
  bench.records.request_cancel(NAV_OP);
  clear_script(bench);
  bench.script.failing_record = begin_of(NAV_OP, "CANCEL_NAV");
  ExecutionReport report;
  CommandProgress progress = CommandProgress::NOT_CALLED;

  EXPECT_EQ(
    bench.executor.send_deferred_cancel(NAV_OP, progress, report), ExecutionStop::RECORD_FAILED);

  EXPECT_EQ(
    bench.script.timeline, (Lines{"log-failed " + begin_of(NAV_OP, "CANCEL_NAV")}));
  EXPECT_EQ(progress, CommandProgress::NOT_CALLED);
  EXPECT_FALSE(report.has_device_call);
  expect_failure(bench, "SEND_BEGIN", NAV_OP);
}
