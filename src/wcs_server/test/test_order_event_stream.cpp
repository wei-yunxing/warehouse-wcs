// 事件流的测试：种类、触发源、顺序、seq 和停止标记（05 第 1.3 节 OrderEvent）。
// 每条事件写成一行文字，包含全部字段，逐条精确比对。

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::CancelRequested;
using wcs::core::DeviceOffline;
using wcs::core::EventRecord;
using wcs::core::HandleResult;
using wcs::core::OrderState;
using wcs::core::RaiseAlarm;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::server::ActionStatus;
using wcs::server::CancelReplied;
using wcs::server::EventBatch;
using wcs::server::EventProcessor;
using wcs::server::GoalAccepted;
using wcs::server::LogLevel;
using wcs::server::NavResultReceived;
using wcs::server::OrderEvent;
using wcs::server::OrderEventKind;
using wcs::server::OrderEventStream;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::RaiseShellAlarm;
using wcs::server::SendCall;
using wcs::server::ShellAlarmKind;
using wcs::server::StationResultReceived;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char * const NAV_1_CALL = "nav ORD-000001-01-NAV_SOURCE ORD-000001 robot1 station_1";
const char * const NOTICE = " SYSTEM [] [] -> [] ShuttingDown [] 系统正在关闭，不再处理新的请求";

const SendNav SEND_NAV_2{NAV_2, "robot2", "station_3"};
const SendStationOp SEND_EXTRA_LOAD{
  EXTRA_LOAD, "station_3", "robot2", wcs::core::OpType::LOAD, "cargo_2"};

const char * kind_name(OrderEventKind kind)
{
  switch (kind) {
    case OrderEventKind::STATE_CHANGE:
      return "STATE_CHANGE";
    case OrderEventKind::RECORD:
      return "RECORD";
    case OrderEventKind::ALARM:
      return "ALARM";
    case OrderEventKind::SYSTEM:
      return "SYSTEM";
  }
  return "未知种类";
}

/// 写成“seq 种类 [订单] [原状态] -> [新状态] 触发源 [操作] 原因”，带停止标记时末尾加“ #停止”。
std::string to_line(const OrderEvent & event)
{
  EXPECT_EQ(event.run_id, RUN_ID);
  return std::to_string(event.seq) + " " + kind_name(event.kind) + " [" + event.order_id +
         "] [" + event.from_state + "] -> [" + event.to_state + "] " + event.trigger + " [" +
         event.trigger_op_id + "] " + event.reason +
         (event.is_stop_triggering_batch ? " #停止" : "");
}

Lines to_lines(const EventBatch & batch)
{
  Lines lines;
  for (const OrderEvent & event : batch.events) {
    lines.push_back(to_line(event));
  }
  return lines;
}

Lines log_lines(const EventBatch & batch)
{
  Lines lines;
  for (const auto & log : batch.logs) {
    EXPECT_EQ(log.level, LogLevel::WARNING);
    lines.push_back(log.text);
  }
  return lines;
}

/// 停止受理报警的原因。condition 是“触发条件：……；首个原因：……”和可能有的内核原应答。
std::string stop_reason(const std::string & condition)
{
  return "系统停止受理。" + condition + "。在途和已放弃的操作仍可能在执行，须核实设备和货物";
}

/// 收到没有登记过的操作 ORD-000009-01-LOAD 的受理时，停止受理报警的原因。
std::string unknown_op_stop_reason()
{
  return stop_reason(
    "触发条件：处理步骤抛出异常；首个原因：外壳没有操作 ORD-000009-01-LOAD 的记录");
}

void throw_injected()
{
  throw std::runtime_error("注入的内部错误");
}

/// 一条与设备有关的内核记录。
EventRecord device_record(const std::string & trigger, const std::string & reason)
{
  EventRecord record;
  record.trigger = trigger;
  record.reason = reason;
  return record;
}

/// 只含一条内核记录的正常报告。
ProcessingReport report_with(const EventRecord & record)
{
  ProcessingReport report;
  report.is_handle_called = true;
  report.result = HandleResult{};
  report.result.value().changes.events.push_back(record);
  return report;
}

RaiseShellAlarm pending_alarm()
{
  return RaiseShellAlarm{ShellAlarmKind::GOAL_RESPONSE_PENDING, ORDER_1, NAV_1, "等待受理"};
}

RaiseShellAlarm stopped_alarm()
{
  return RaiseShellAlarm{ShellAlarmKind::SYSTEM_STOPPED, "", "", "停止受理"};
}

}  // namespace

// ---------- 种类和触发源 ----------

TEST(OrderEventStream, KindValues_MatchInterface)
{
  EXPECT_EQ(static_cast<int>(OrderEventKind::STATE_CHANGE), 1);
  EXPECT_EQ(static_cast<int>(OrderEventKind::RECORD), 2);
  EXPECT_EQ(static_cast<int>(OrderEventKind::ALARM), 3);
  EXPECT_EQ(static_cast<int>(OrderEventKind::SYSTEM), 4);
}

TEST(OrderEventStream, KernelRecord_StateChangeOrRecord)
{
  Bench bench;
  bring_up(bench);
  OrderEventStream stream(RUN_ID);

  // T01 没有原状态，也算状态变化；T03 的触发源是调度轮询。
  const std::vector<OrderEvent> created = stream.take(submit(bench, 1)).events;
  ASSERT_EQ(created.size(), 2u);
  EXPECT_EQ(
    to_line(created.at(0)),
    "1 STATE_CHANGE [ORD-000001] [] -> [QUEUED] OrderSubmitted [] T01：受理新订单");
  EXPECT_EQ(created.at(1).seq, 2u);
  EXPECT_EQ(created.at(1).kind, OrderEventKind::STATE_CHANGE);
  EXPECT_EQ(created.at(1).from_state, "QUEUED");
  EXPECT_EQ(created.at(1).to_state, "TO_SOURCE");
  EXPECT_EQ(created.at(1).trigger, "SchedulePoll");
  EXPECT_EQ(created.at(1).trigger_op_id, "");

  // 原样重发（T02）：状态不变，只是记录。
  EXPECT_EQ(
    to_lines(stream.take(submit(bench, 1))),
    (Lines{
    "3 RECORD [ORD-000001] [TO_SOURCE] -> [TO_SOURCE] OrderSubmitted [] "
    "T02：重复提交，返回原订单号"}));

  // 成功推进（T05）带触发它的操作号，不是推进之后的当前操作号。
  const std::vector<OrderEvent> arrived = stream.take(
    bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED})).events;
  ASSERT_EQ(arrived.size(), 1u);
  EXPECT_EQ(arrived.at(0).seq, 4u);
  EXPECT_EQ(arrived.at(0).kind, OrderEventKind::STATE_CHANGE);
  EXPECT_EQ(arrived.at(0).to_state, "LOADING");
  EXPECT_EQ(arrived.at(0).trigger_op_id, NAV_1);

  // 与订单无关的记录：订单号和前后状态都为空。
  const std::vector<OrderEvent> offline =
    stream.take(bench.processor.handle_fact(DeviceOffline{"robot2"})).events;
  ASSERT_EQ(offline.size(), 1u);
  EXPECT_EQ(offline.at(0).seq, 5u);
  EXPECT_EQ(offline.at(0).kind, OrderEventKind::RECORD);
  EXPECT_EQ(offline.at(0).order_id, "");
  EXPECT_EQ(offline.at(0).from_state, "");
  EXPECT_EQ(offline.at(0).to_state, "");
  EXPECT_EQ(offline.at(0).trigger, "DeviceOffline");
}

TEST(OrderEventStream, KernelAlarm_FixedTrigger)
{
  // 非法的导航结果：内核留一条记录，并报警。
  Bench bench;
  start_order(bench);
  const ProcessingReport report =
    bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::UNKNOWN});
  ASSERT_EQ(report.kernel_alarms.size(), 1u);

  OrderEventStream stream(RUN_ID);
  const EventBatch batch = stream.take(report);

  ASSERT_EQ(batch.events.size(), 2u);
  EXPECT_EQ(batch.events.at(0).kind, OrderEventKind::RECORD);
  EXPECT_EQ(
    to_line(batch.events.at(1)),
    "2 ALARM [" + report.kernel_alarms.front().order_id + "] [] -> [] RaiseAlarm [] " +
    report.kernel_alarms.front().reason);
}

TEST(OrderEventStream, EachShellAlarm_FixedTrigger)
{
  OrderEventStream stream(RUN_ID);

  // 等待受理超时，不经过内核，也按同一个计数器编号。
  Bench pending;
  start_order(pending);
  EXPECT_EQ(
    to_lines(stream.take(pending.processor.handle_response_timeout(NAV_1))),
    (Lines{
    "1 ALARM [ORD-000001] [] -> [] GoalResponsePending [ORD-000001-01-NAV_SOURCE] "
    "设备 robot1：目标 ORD-000001-01-NAV_SOURCE 已发送，超过时限仍没有收到受理应答"}));

  // 装卸结果不符合契约。
  Bench contract;
  accept_order(contract);
  contract.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  EXPECT_EQ(
    to_lines(
      stream.take(
        contract.processor.handle_fact(
          StationResultReceived{LOAD_1, ActionStatus::ABORTED, false, 0, ""}))),
    (Lines{
    "2 ALARM [ORD-000001] [] -> [] StationResultContract [ORD-000001-02-LOAD] "
    "设备 station_1：目标 ORD-000001-02-LOAD 的装卸结果不符合契约：动作外层状态 6，没有结果体"}));

  // 停止受理，不能核实到具体操作。
  Bench stopped;
  bring_up(stopped);
  EXPECT_EQ(
    to_lines(
      stream.take(stopped.processor.handle_fact(GoalAccepted{"ORD-000009-01-LOAD"}))),
    (Lines{
    "3 ALARM [] [] -> [] SystemStopped [] " +
    unknown_op_stop_reason() + " #停止"}));
}

// 系统状态已不可信时才会出现：检查器按 I3 拦下，或内核报告程序错误。
TEST(OrderEventStream, IllegalOrderState_RawValueWrittenAndLogged)
{
  EventRecord record = device_record("NavFinished", "原因");
  record.order_id = ORDER_1;
  record.from_state = static_cast<OrderState>(99);
  record.to_state = OrderState::LOADING;
  OrderEventStream stream(RUN_ID);

  const EventBatch changed = stream.take(report_with(record));
  EXPECT_EQ(
    to_lines(changed),
    (Lines{"1 STATE_CHANGE [ORD-000001] [INVALID_99] -> [LOADING] NavFinished [] 原因"}));
  EXPECT_EQ(
    log_lines(changed),
    (Lines{"订单 ORD-000001 的事件记录中，订单状态不是合法取值，原值 99"}));

  // 种类比较的是内核的原始取值：前后都是同一个非法值，就没有变化。
  record.to_state = record.from_state;
  const EventBatch unchanged = stream.take(report_with(record));
  EXPECT_EQ(
    to_lines(unchanged),
    (Lines{"2 RECORD [ORD-000001] [INVALID_99] -> [INVALID_99] NavFinished [] 原因"}));
  EXPECT_EQ(unchanged.logs.size(), 2u);
}

// ---------- 顺序、seq 和停止标记 ----------

// 05 第 1.3 节的编号示例：设备记录、调度错误记录、内核报警、停止受理报警。
TEST(OrderEventStream, StopExample_SeqNPlus1ToNPlus4)
{
  Bench bench;
  start_order(bench);
  OrderEventStream stream(RUN_ID);
  EventBatch earlier = stream.take(bench.processor.handle_fact(DeviceOffline{"robot2"}));
  ASSERT_EQ(earlier.events.size(), 1u);  // n 为 1
  EXPECT_EQ(stream.stop_event_seq(), 0u);

  bench.kernel.change_result = [](HandleResult & result) {
      result.changes.events = {
        device_record("DeviceOffline", "设备离线"), device_record("SchedulePoll", "调度出错")};
      result.commands = {RaiseAlarm{"", "调度报警"}};
      result.program_error = true;
    };
  const EventBatch batch =
    stream.take(bench.processor.handle_fact(DeviceOffline{"station_4"}));

  EXPECT_EQ(
    to_lines(batch),
    (Lines{
    "2 RECORD [] [] -> [] DeviceOffline [] 设备离线 #停止",
    "3 RECORD [] [] -> [] SchedulePoll [] 调度出错 #停止",
    "4 ALARM [] [] -> [] RaiseAlarm [] 调度报警 #停止",
    "5 ALARM [] [] -> [] SystemStopped [] " +
    stop_reason("触发条件：内核报告程序自身错误；首个原因：调度出错") + " #停止"}));
  EXPECT_EQ(stream.stop_event_seq(), 5u);
  EXPECT_TRUE(batch.logs.empty());
}

TEST(OrderEventStream, SeveralOfEachKind_OriginalOrderKept)
{
  ProcessingReport report = report_with(device_record("第一条记录", "a"));
  report.result.value().changes.events.push_back(device_record("第二条记录", "b"));
  report.kernel_alarms = {RaiseAlarm{ORDER_2, "c"}, RaiseAlarm{"", "d"}};
  report.shell_alarms = {
    pending_alarm(), {ShellAlarmKind::STATION_RESULT_CONTRACT, ORDER_1, LOAD_1, "e"}};

  EXPECT_EQ(
    to_lines(OrderEventStream(RUN_ID).take(report)),
    (Lines{
    "1 RECORD [] [] -> [] 第一条记录 [] a", "2 RECORD [] [] -> [] 第二条记录 [] b",
    "3 ALARM [ORD-000002] [] -> [] RaiseAlarm [] c", "4 ALARM [] [] -> [] RaiseAlarm [] d",
    "5 ALARM [ORD-000001] [] -> [] GoalResponsePending [ORD-000001-01-NAV_SOURCE] 等待受理",
    "6 ALARM [ORD-000001] [] -> [] StationResultContract [ORD-000001-02-LOAD] e"}));
}

TEST(OrderEventStream, StopBatch_AllMarkedExceptShutdownNotice)
{
  // 执行中途出错：内核记录、内核报警、补发的等待受理报警和停止受理报警都带标记。
  Bench bench;
  accept_order(bench);
  replace_batch(bench, {SEND_NAV_2, RaiseAlarm{ORDER_2, "内核报警"}});
  on_line(
    bench, "nav ORD-000002-01-NAV_SOURCE ORD-000002 robot2 station_3", throw_injected);
  ProcessingReport report = submit(bench, 2);
  ASSERT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  report.shutdown_seen_at = 1;  // 同一次处理中也看到了关闭请求

  Lines triggers;
  for (const OrderEvent & event : OrderEventStream(RUN_ID).take(report).events) {
    triggers.push_back(event.trigger);
    EXPECT_EQ(event.is_stop_triggering_batch, event.trigger != "ShuttingDown") << event.trigger;
  }
  EXPECT_EQ(
    triggers,
    (Lines{
    "OrderSubmitted", "SchedulePoll", "RaiseAlarm", "GoalResponsePending", "ShuttingDown",
    "SystemStopped"}));
}

TEST(OrderEventStream, HandleThrows_NoRecordMadeUp)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, "handle OrderSubmitted", throw_injected);

  EXPECT_EQ(
    to_lines(OrderEventStream(RUN_ID).take(submit(bench, 1))),
    (Lines{
    "1 ALARM [] [] -> [] SystemStopped [] " +
    stop_reason("触发条件：处理步骤抛出异常；首个原因：注入的内部错误") + " #停止"}));
}

// 事件只能由处理完的报告生成：全部设备命令和定时器命令都在第一条事件之前。
TEST(OrderEventStream, BeforeCommandsFinish_NothingPublished)
{
  Bench bench;
  accept_order(bench);
  replace_batch(bench, {RaiseAlarm{ORDER_2, "内核报警"}, SEND_NAV_2, SEND_EXTRA_LOAD});
  OrderEventStream stream(RUN_ID);

  for (const OrderEvent & event : stream.take(submit(bench, 2)).events) {
    bench.script.calls.push_back("publish " + event.trigger);
  }

  // 报警是批中的第一条命令，也要等后面两个目标都发出。
  EXPECT_EQ(
    port_calls(bench),
    (Lines{
    "check robot2", "nav ORD-000002-01-NAV_SOURCE ORD-000002 robot2 station_3",
    "response ORD-000002-01-NAV_SOURCE", "check station_3",
    "station ORD-000002-77-LOAD ORD-000002 3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b station_3 robot2 "
    "LOAD cargo_2",
    "response ORD-000002-77-LOAD", "publish OrderSubmitted",
    "publish SchedulePoll", "publish RaiseAlarm"}));
}

// ---------- 正常关闭 ----------

TEST(OrderEventStream, ShutdownNotice_OnlyOnce)
{
  OrderEventStream stream(RUN_ID);
  EXPECT_FALSE(stream.is_shutdown_noted());

  const std::optional<OrderEvent> first = stream.note_shutdown();

  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(to_line(first.value()), std::string("1") + NOTICE);
  EXPECT_TRUE(stream.is_shutdown_noted());
  EXPECT_FALSE(stream.note_shutdown().has_value());

  // 之后的处理又看到关闭请求：不再通知，也不占用 seq。
  ProcessingReport report;
  report.outcome = ProcessingOutcome::SHUTDOWN_BLOCKED;
  report.shutdown_seen_at = 0;
  EXPECT_TRUE(stream.take(report).events.empty());
  ProcessingReport alarmed;
  alarmed.shell_alarms = {pending_alarm()};
  EXPECT_EQ(stream.take(alarmed).events.at(0).seq, 2u);

  // 反过来，处理中通知过的，单独调用也不再通知。
  OrderEventStream other(RUN_ID);
  EXPECT_EQ(to_lines(other.take(report)), (Lines{std::string("1") + NOTICE}));
  EXPECT_FALSE(other.note_shutdown().has_value());
}

TEST(OrderEventStream, ShutdownIntercepted_OnlyKernelItemsHeldBack)
{
  // 第 1 个目标的发送调用报错（外壳报警），检查第 2 个目标时看到关闭请求。
  Bench bench;
  accept_order(bench);
  OrderEventStream stream(RUN_ID);
  replace_batch(bench, {SEND_NAV_2, RaiseAlarm{ORDER_2, "内核报警"}, SEND_EXTRA_LOAD});
  bench.script.send_result = SendCall::CALL_FAILED;
  on_line(bench, "check station_3", [&bench]() {bench.is_shutdown = true;});
  const ProcessingReport report = submit(bench, 2);
  ASSERT_EQ(report.outcome, ProcessingOutcome::SHUTDOWN_BLOCKED);

  const EventBatch batch = stream.take(report);

  // 被压下的内容不占用 seq。
  EXPECT_EQ(
    to_lines(batch),
    (Lines{
    "1 ALARM [ORD-000002] [] -> [] GoalResponsePending [ORD-000002-01-NAV_SOURCE] "
    "设备 robot2：目标 ORD-000002-01-NAV_SOURCE 的发送调用报错，不能证明没有发出",
    std::string("2") + NOTICE}));
  const std::string prefix = "系统正在关闭，命令被拦截，以下内容不发布：触发源 ";
  const std::vector<EventRecord> & records = report.result.value().changes.events;
  ASSERT_EQ(records.size(), 2u);
  EXPECT_EQ(
    log_lines(batch),
    (Lines{
    prefix + "OrderSubmitted，订单 ORD-000002，状态 （无） -> QUEUED，原因：T01：受理新订单",
    prefix + "SchedulePoll，订单 ORD-000002，状态 QUEUED -> TO_SOURCE，原因：" +
    records.at(1).reason,
    prefix + "RaiseAlarm，订单 ORD-000002，原因：内核报警"}));
}

// 成功推进的记录被压下时，日志保留触发它的操作号。
TEST(OrderEventStream, ShutdownInterceptedAdvance_OpIdKeptInLog)
{
  Bench bench;
  accept_order(bench);
  on_line(bench, "check", [&bench]() {bench.is_shutdown = true;});

  const EventBatch batch = OrderEventStream(RUN_ID).take(
    bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED}));

  EXPECT_EQ(to_lines(batch), (Lines{std::string("1") + NOTICE}));
  ASSERT_EQ(batch.logs.size(), 1u);
  EXPECT_NE(
    batch.logs.front().text.find("状态 TO_SOURCE -> LOADING，操作 ORD-000001-01-NAV_SOURCE，"),
    std::string::npos) << batch.logs.front().text;
}

// 还没交给内核就看到关闭请求：没有记录，只有通知。
TEST(OrderEventStream, ShutdownBeforeHandle_NoticeOnly)
{
  Bench bench;
  bring_up(bench);
  on_line(bench, "copy before", [&bench]() {bench.is_shutdown = true;});

  const EventBatch batch = OrderEventStream(RUN_ID).take(submit(bench, 1));

  EXPECT_EQ(to_lines(batch), (Lines{std::string("1") + NOTICE}));
  EXPECT_TRUE(batch.logs.empty());
}

// 关闭通知排在看到关闭请求的位置，后面可以再有任意条外壳报警。
TEST(OrderEventStream, ShutdownSeenAtEachPosition_NoticeInserted)
{
  ProcessingReport report;
  report.outcome = ProcessingOutcome::STOPPED;
  report.shell_alarms = {pending_alarm(), pending_alarm(), stopped_alarm()};
  for (std::size_t position = 0; position <= report.shell_alarms.size(); ++position) {
    SCOPED_TRACE(position);
    report.shutdown_seen_at = position;
    Lines expected = {"GoalResponsePending", "GoalResponsePending", "SystemStopped"};
    expected.insert(expected.begin() + static_cast<std::ptrdiff_t>(position), "ShuttingDown");
    OrderEventStream stream(RUN_ID);

    const EventBatch batch = stream.take(report);

    Lines triggers;
    for (std::size_t index = 0; index < batch.events.size(); ++index) {
      triggers.push_back(batch.events.at(index).trigger);
      EXPECT_EQ(batch.events.at(index).seq, index + 1);
    }
    EXPECT_EQ(triggers, expected);
    EXPECT_EQ(stream.stop_event_seq(), position == 3 ? 3u : 4u);
  }
}

// ---------- 停止与关闭的先后 ----------

TEST(OrderEventStream, StopThenShutdown_NoticeAfterStopUnmarked)
{
  Bench bench;
  start_order(bench);
  OrderEventStream stream(RUN_ID);
  on_line(bench, "copy before", throw_injected);
  Lines lines = to_lines(stream.take(submit(bench, 2)));
  bench.is_shutdown = true;
  bench.loop.drain();  // 清队列之前看到关闭请求，没有处理报告
  lines.push_back(to_line(stream.note_shutdown().value()));
  // 之后的等待受理报警照常，不带标记。
  for (const std::string & line :
    to_lines(stream.take(bench.processor.handle_response_timeout(NAV_1))))
  {
    lines.push_back(line);
  }

  EXPECT_EQ(
    lines,
    (Lines{
    "1 ALARM [] [] -> [] SystemStopped [] " +
    stop_reason("触发条件：处理步骤抛出异常；首个原因：注入的内部错误") + " #停止",
    std::string("2") + NOTICE,
    "3 ALARM [ORD-000001] [] -> [] GoalResponsePending [ORD-000001-01-NAV_SOURCE] "
    "设备 robot1：目标 ORD-000001-01-NAV_SOURCE 已发送，超过时限仍没有收到受理应答"}));
  EXPECT_EQ(stream.stop_event_seq(), 1u);
}

TEST(OrderEventStream, ShutdownThenStop_StopAfterNotice)
{
  Bench bench;
  bring_up(bench);
  OrderEventStream stream(RUN_ID);
  on_line(bench, "check", [&bench]() {bench.is_shutdown = true;});
  Lines lines = to_lines(stream.take(submit(bench, 1)));
  // 关闭之后又发现与通信无关的错误，仍然停止受理（04 第 4.7 节）。
  for (const std::string & line :
    to_lines(stream.take(bench.processor.handle_fact(GoalAccepted{"ORD-000009-01-LOAD"}))))
  {
    lines.push_back(line);
  }

  EXPECT_EQ(
    lines,
    (Lines{
    std::string("1") + NOTICE,
    "2 ALARM [] [] -> [] SystemStopped [] " +
    unknown_op_stop_reason() + " #停止"}));
  EXPECT_EQ(stream.stop_event_seq(), 2u);
}

// 同一次处理中先看到关闭请求，后停止受理，走真实的处理路径。
TEST(OrderEventStream, StopAfterShutdownSeen_NoticeBeforeStop)
{
  Bench bench;
  start_order(bench);
  bench.processor.handle_request(CancelRequested{ORDER_1});
  // 迟到的受理要补发取消。查关闭标志的同时让操作记录出现矛盾（取消没有发出却有回包），
  // 于是先看到关闭请求，接着撤掉取消尝试时抛出异常。
  const auto see_shutdown_and_break_record = [&bench]() {
      bench.records.handle_cancel_replied(CancelReplied{NAV_1, 0, true});
      return true;
    };
  EventProcessor processor(
    bench.kernel, bench.records, bench.timers, bench.executor, bench.recorder, bench.stop_state,
    bench.observations, see_shutdown_and_break_record);

  const ProcessingReport report = processor.handle_fact(GoalAccepted{NAV_1});

  EXPECT_EQ(report.outcome, ProcessingOutcome::STOPPED);
  EXPECT_EQ(report.shutdown_seen_at, 0u);
  OrderEventStream stream(RUN_ID);
  EXPECT_EQ(
    to_lines(stream.take(report)),
    (Lines{
    std::string("1") + NOTICE,
    "2 ALARM [ORD-000001] [] -> [] SystemStopped [ORD-000001-01-NAV_SOURCE] " +
    stop_reason(
      "触发条件：处理步骤抛出异常；首个原因："
      "操作 ORD-000001-01-NAV_SOURCE 没有可以撤掉的取消尝试") + " #停止"}));
  EXPECT_EQ(stream.stop_event_seq(), 2u);
}

TEST(OrderEventStream, StopAndShutdownSameBatch_ExactEvents)
{
  // 处理中已有一条外壳报警，接着看到关闭请求，之后又停止受理。
  ProcessingReport report = report_with(device_record("DeviceOffline", "设备离线"));
  report.outcome = ProcessingOutcome::STOPPED;
  report.kernel_alarms = {RaiseAlarm{"", "内核报警"}};
  report.shell_alarms = {pending_alarm(), stopped_alarm()};
  report.shutdown_seen_at = 1;
  OrderEventStream seen_first(RUN_ID);
  const EventBatch batch = seen_first.take(report);
  EXPECT_EQ(
    to_lines(batch),
    (Lines{
    "1 RECORD [] [] -> [] DeviceOffline [] 设备离线 #停止",
    "2 ALARM [] [] -> [] RaiseAlarm [] 内核报警 #停止",
    "3 ALARM [ORD-000001] [] -> [] GoalResponsePending [ORD-000001-01-NAV_SOURCE] "
    "等待受理 #停止",
    std::string("4") + NOTICE,
    "5 ALARM [] [] -> [] SystemStopped [] 停止受理 #停止"}));
  EXPECT_EQ(seen_first.stop_event_seq(), 5u);
  EXPECT_TRUE(batch.logs.empty());

  // 发送中途出错的同时提出关闭，处理中没有看到：停止之后的检查点才通知。
  Bench bench;
  bring_up(bench);
  on_line(
    bench, NAV_1_CALL, [&bench]() {
      bench.is_shutdown = true;
      throw_injected();
    });
  const ProcessingReport unseen = submit(bench, 1);
  EXPECT_FALSE(unseen.shutdown_seen_at.has_value());
  OrderEventStream seen_later(RUN_ID);
  std::vector<OrderEvent> events = seen_later.take(unseen).events;
  events.push_back(seen_later.note_shutdown().value());
  Lines triggers;
  for (const OrderEvent & event : events) {
    triggers.push_back(
      std::to_string(event.seq) + " " + event.trigger +
      (event.is_stop_triggering_batch ? " #停止" : ""));
  }
  EXPECT_EQ(
    triggers,
    (Lines{
    "1 OrderSubmitted #停止", "2 SchedulePoll #停止", "3 GoalResponsePending #停止",
    "4 SystemStopped #停止", "5 ShuttingDown"}));
}

TEST(OrderEventStream, AfterStop_OnlyShellAlarmsAndShutdownNotice)
{
  Bench bench;
  accept_order(bench);
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  stop_system(bench);
  OrderEventStream stream(RUN_ID);

  // 只记录的事实、未处理的请求、记录矛盾：都不发布。
  EXPECT_TRUE(stream.take(bench.processor.handle_fact(DeviceOffline{"robot1"})).events.empty());
  EXPECT_TRUE(
    stream.take(bench.processor.handle_request(CancelRequested{ORDER_1})).events.empty());
  EXPECT_TRUE(
    stream.take(bench.processor.handle_fact(GoalAccepted{"ORD-000009-01-LOAD"})).events.empty());

  Lines lines = to_lines(stream.take(bench.processor.handle_response_timeout(LOAD_1)));
  for (const std::string & line : to_lines(
      stream.take(
        bench.processor.handle_fact(
          StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, false, 0, ""}))))
  {
    lines.push_back(line);
  }
  lines.push_back(to_line(stream.note_shutdown().value()));
  EXPECT_EQ(
    lines,
    (Lines{
    "1 ALARM [ORD-000001] [] -> [] GoalResponsePending [ORD-000001-02-LOAD] "
    "设备 station_1：目标 ORD-000001-02-LOAD 已发送，超过时限仍没有收到受理应答",
    "2 ALARM [ORD-000001] [] -> [] StationResultContract [ORD-000001-02-LOAD] "
    "设备 station_1：目标 ORD-000001-02-LOAD 的装卸结果不符合契约：动作外层状态 4，没有结果体",
    std::string("3") + NOTICE}));
}
