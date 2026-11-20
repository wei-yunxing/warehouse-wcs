// 定时器的测试（任务 1.6 批次 B3a-1）：编号解析、订单不存在、E3（代次不同记为“过期”），
// 以及退避到期后的重发（T06 的“到期后用新操作号下发”），
// 以及取消超时：T24 与车辆隔离（V03）、隔离先于收尾调度（Q26）、转移表中没有对应行时记录并报警、
// 检查不通过时什么都不写。
// 每个测试都断言代次（E3、Q29）。程序错误的测试借助 OrchestratorTestAccess 构造内部不一致。

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <variant>

#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"
#include "orchestrator_test_support.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀
using namespace wcs_test;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace
{

// ORD-000001 的导航操作：01 由调度（T03）下发，02、03 是退避到期后的重发
constexpr char NAV_OP_01[] = "ORD-000001-01-NAV_SOURCE";
constexpr char NAV_OP_02[] = "ORD-000001-02-NAV_SOURCE";
constexpr char NAV_OP_03[] = "ORD-000001-03-NAV_SOURCE";
// ORD-000001 的退避定时器编号（03 第 4.3 节）
constexpr char BACKOFF_TIMER_ID[] = "backoff-ORD-000001";

// 布置 S+1：全部设备上线并就绪，提交 req-1（A->B，CARGO-01），同一次 handle 中被调度：
// ORD-000001 为 TO_SOURCE，当前操作 01（NAV_SOURCE），代次 1。
// 需要改参数时，调用方先 configure 再调用它（configure 只能在第一个事件之前）。
void setup_one_dispatched_order(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  ASSERT_EQ(order->state, OrderState::TO_SOURCE);
  ASSERT_EQ(order->active_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(order->timer_generation, 1);
}

// 布置“S，但 A 未就绪”：robot1、STATION_B、C、D 上线并就绪，STATION_A 只上线不就绪。
// 以 A 为取货站的订单拿不到 A，停在 QUEUED。
void setup_source_a_not_ready(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  for (const char * id : {"robot1", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "STATION_A");
}

HandleResult send_nav_result(
  Orchestrator & orchestrator, const std::string & op_id, NavResult nav_result)
{
  NavFinished event;
  event.op_id = op_id;
  event.result = nav_result;
  return orchestrator.handle(event);
}

HandleResult send_cancel(Orchestrator & orchestrator, const std::string & order_id)
{
  CancelRequested event;
  event.order_id = order_id;
  return orchestrator.handle(event);
}

HandleResult send_timer(
  Orchestrator & orchestrator, const std::string & timer_id, int generation)
{
  TimerFired event;
  event.timer_id = timer_id;
  event.generation = generation;
  return orchestrator.handle(event);
}

// 取订单。不存在时让测试失败，并返回一个默认的订单，后面的断言不会解引用空值。
Order find_order_or_fail(const Orchestrator & orchestrator, const std::string & order_id)
{
  const auto order = orchestrator.find_order(order_id);
  if (!order.has_value()) {
    ADD_FAILURE() << "订单不存在：" << order_id;
    return Order{};
  }
  return *order;
}

// 取操作。不存在时让测试失败，并返回一个默认的操作。
Operation find_operation_or_fail(const Orchestrator & orchestrator, const std::string & op_id)
{
  const auto operation = orchestrator.find_operation(op_id);
  if (!operation.has_value()) {
    ADD_FAILURE() << "操作不存在：" << op_id;
    return Operation{};
  }
  return *operation;
}

bool has_send_nav(const HandleResult & result)
{
  for (const Command & command : result.commands) {
    if (std::get_if<SendNav>(&command) != nullptr) {
      return true;
    }
  }
  return false;
}

// 布置“等待重试”：S+1，再收到 01 导航失败（T06）。ORD-000001 仍为 TO_SOURCE，代次 1，
// 当前操作号仍是 01（FAILED），已发出 StartTimer{backoff-ORD-000001, 2, 1}。
void setup_waiting_retry(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  const HandleResult failed = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);
  ASSERT_EQ(failed.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&failed.commands[0]);
  ASSERT_NE(timer, nullptr);
  ASSERT_EQ(timer->timer_id, BACKOFF_TIMER_ID);
  ASSERT_EQ(timer->generation, 1);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(order.state, OrderState::TO_SOURCE);
  ASSERT_EQ(order.timer_generation, 1);
  ASSERT_EQ(order.active_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(find_operation_or_fail(orchestrator, NAV_OP_01).status, OperationStatus::FAILED);
}

// 定时器事件只记录、不改状态的约定（解析失败、订单不存在、E3、种类与状态不符）：
// 状态描述前后相同；不写订单、操作、资源、车辆；恰好一条事件记录，触发源 TimerFired，
// 关联 expected_order_id（为空表示不关联订单），原因含 reason_part，不带 trigger_op_id；
// expect_alarm 为 true 时唯一的命令是关联同一订单的报警，否则没有任何命令；
// 没有应答；不是程序错误。
void expect_timer_recorded_only(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before,
  const std::optional<std::string> & expected_order_id, const std::string & reason_part,
  bool expect_alarm)
{
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.trigger, "TimerFired");
  EXPECT_EQ(record.order_id, expected_order_id);
  EXPECT_NE(record.reason.find(reason_part), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_FALSE(record.trigger_op_id.has_value());
  if (expect_alarm) {
    ASSERT_EQ(result.commands.size(), 1u);
    const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
    ASSERT_NE(alarm, nullptr);
    EXPECT_EQ(alarm->order_id, expected_order_id.value_or(""));
  } else {
    EXPECT_TRUE(result.commands.empty());
  }
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

// 退避重发发现内核自身不一致、什么都没写的约定（PE2、PE3、PE7 和两项一致性检查）：
// program_error 为 true；没有应答；一条事件记录、一条报警，没有 SendNav 或其他命令；
// 不写订单、操作、资源、车辆，状态描述前后相同；订单仍为 TO_SOURCE，代次仍为 1；
// 失败的操作 01 状态为 expected_op01_status（构造时没改就是 FAILED），终结结果仍为 FAILED；
// 没有生成新操作 02；robot1 仍为 ASSIGNED、归 ORD-000001。
void expect_backoff_program_error_nothing_written(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before,
  OperationStatus expected_op01_status)
{
  EXPECT_TRUE(result.program_error);
  EXPECT_FALSE(result.reply.has_value());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "TimerFired");
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
  EXPECT_FALSE(has_send_nav(result));
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, expected_op01_status);
  EXPECT_EQ(nav.terminal_result, TerminalResult::FAILED);
  EXPECT_FALSE(orchestrator.find_operation(NAV_OP_02).has_value());
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

// ORD-000001 的取消超时定时器编号（03 第 4.3 节）
constexpr char CANCEL_TIMER_ID[] = "cancel-ORD-000001";

// 布置“到 CANCELING”：S+1，再取消 ORD-000001（T08）。订单为 CANCELING，代次 1 -> 2，
// 当前操作仍是 01（ISSUED），已发出 StartTimer{cancel-ORD-000001, 10, 2}。
void setup_canceling(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  const HandleResult cancel = send_cancel(orchestrator, "ORD-000001");
  ASSERT_TRUE(cancel.reply.has_value() && cancel.reply->accepted);
  ASSERT_EQ(cancel.commands.size(), 2u);
  const StartTimer * timer = std::get_if<StartTimer>(&cancel.commands[1]);
  ASSERT_NE(timer, nullptr);
  ASSERT_EQ(timer->timer_id, CANCEL_TIMER_ID);
  ASSERT_EQ(timer->generation, 2);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(order.state, OrderState::CANCELING);
  ASSERT_EQ(order.timer_generation, 2);
  ASSERT_EQ(order.active_op_id, std::string(NAV_OP_01));
}

// T24 已执行的约定：订单 ORD-000001 为 CANCELED，代次为 expected_generation，
// changes.orders 中的 ORD-000001 相同；robot1 为 QUARANTINED、quarantine_op_id 为 01、没有持有者，
// changes.vehicles 中的 robot1 相同；A、B 都没有持有者，changes.holdings 中 ORD-000001 为空结构；
// 第一条记录为 CANCELING -> CANCELED、触发源 TimerFired；命令恰好一条，是关联 ORD-000001 的报警
// （因此没有 CancelNav、CancelTimer、StartTimer、SendNav）；01 仍为 ISSUED、没有终结结果（Q2）；
// 没有应答；不是程序错误。
void expect_t24_applied(
  const Orchestrator & orchestrator, const HandleResult & result, int expected_generation)
{
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELED);
  EXPECT_EQ(order.timer_generation, expected_generation);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::CANCELED);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, expected_generation);

  const ResourceManager & resources = orchestrator.resources();
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::QUARANTINED);
  EXPECT_EQ(vehicle->quarantine_op_id, std::string(NAV_OP_01));
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::QUARANTINED);
  EXPECT_EQ(result.changes.vehicles.at("robot1").quarantine_op_id, std::string(NAV_OP_01));

  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  ASSERT_EQ(result.changes.holdings.count("ORD-000001"), 1u);
  EXPECT_FALSE(result.changes.holdings.at("ORD-000001").amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at("ORD-000001").station_ids.empty());

  ASSERT_GE(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::CANCELING);
  EXPECT_EQ(record.to_state, OrderState::CANCELED);
  EXPECT_EQ(record.trigger, "TimerFired");

  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, "ORD-000001");

  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());

  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

// T24 检查不通过、什么都没写的约定：program_error 为 true；没有应答；命令恰好一条报警，
// 没有其他命令；一条事件记录，触发源 TimerFired，关联 ORD-000001；
// 不写订单、操作、资源、车辆，状态描述与构造后相同；订单仍为 CANCELING，代次仍为 2；
// robot1 没有被隔离，quarantine_op_id 为空。
void expect_cancel_timeout_program_error_nothing_written(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before)
{
  EXPECT_TRUE(result.program_error);
  EXPECT_FALSE(result.reply.has_value());
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "TimerFired");
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELING);
  EXPECT_EQ(order.timer_generation, 2);
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_NE(vehicle->state, VehicleState::QUARANTINED);
  EXPECT_FALSE(vehicle->quarantine_op_id.has_value());
}

// 检查不通过时，没有被构造破坏的资源都仍归 ORD-000001：A、B、robot1（ASSIGNED）。
void expect_all_three_still_held(const Orchestrator & orchestrator)
{
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
}

}  // namespace

// ---------- 退避到期后重发（T06） ----------

TEST(Timer, T06_BackoffFired_NavSourceReissuedNewOpId)
{
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  // 订单：仍为 TO_SOURCE，代次 1 -> 2（当前操作号变了），当前操作 02
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_02));
  EXPECT_EQ(order.next_op_seq, 3);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 2);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").active_op_id, std::string(NAV_OP_02));

  // 新操作 02：NAV_SOURCE，由 robot1 执行，第 1 轮第 2 次，ISSUED，还没有终结结果
  const Operation reissued = find_operation_or_fail(orchestrator, NAV_OP_02);
  EXPECT_EQ(reissued.order_id, "ORD-000001");
  EXPECT_EQ(reissued.op_type, OpType::NAV_SOURCE);
  EXPECT_EQ(reissued.device_id, "robot1");
  EXPECT_EQ(reissued.round, 1);
  EXPECT_EQ(reissued.attempt, 2);
  EXPECT_EQ(reissued.status, OperationStatus::ISSUED);
  EXPECT_FALSE(reissued.terminal_result.has_value());

  // 失败的 01 不改，不在本次变更里
  const Operation failed = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(failed.status, OperationStatus::FAILED);
  EXPECT_EQ(failed.terminal_result, TerminalResult::FAILED);
  EXPECT_EQ(result.changes.operations.size(), 1u);
  EXPECT_EQ(result.changes.operations.count(NAV_OP_02), 1u);

  // 只有一条命令：SendNav{02, robot1, STATION_A}
  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, NAV_OP_02);
  EXPECT_EQ(nav->amr_id, "robot1");
  EXPECT_EQ(nav->target, "STATION_A");

  // 一条前后状态相同的记录，被接受（不是过期），不带 trigger_op_id
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(record.to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(record.trigger, "TimerFired");
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_EQ(record.reason.find("过期"), std::string::npos);

  // 资源不变
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(Timer, T06T07_ThreeFailuresWithDefaultParams_FailedOnThird)
{
  // 默认参数（导航最多 3 次）：失败、到期、失败、到期、失败，第三次失败按 T07 结束订单
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);  // 01 失败，代次 1

  send_timer(orchestrator, BACKOFF_TIMER_ID, 1);  // 重发 02，代次 1 -> 2
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);

  // 02 失败（T06）：代次不变，退避定时器带当前代次 2
  const HandleResult second_failure =
    send_nav_result(orchestrator, NAV_OP_02, NavResult::FAILED);
  ASSERT_EQ(second_failure.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&second_failure.commands[0]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->generation, 2);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);

  send_timer(orchestrator, BACKOFF_TIMER_ID, 2);  // 重发 03，代次 2 -> 3
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
  EXPECT_EQ(
    find_order_or_fail(orchestrator, "ORD-000001").active_op_id, std::string(NAV_OP_03));

  // 03 失败：第 3 次尝试，用尽，T07
  const HandleResult last = send_nav_result(orchestrator, NAV_OP_03, NavResult::FAILED);

  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::FAILED);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_TRUE(last.commands.empty());  // 用尽后不再启动退避定时器

  // 三个操作：类型都是 NAV_SOURCE，第 1 轮，尝试次数依次为 1、2、3，都已失败
  const char * op_ids[] = {NAV_OP_01, NAV_OP_02, NAV_OP_03};
  for (int index = 0; index < 3; ++index) {
    SCOPED_TRACE(op_ids[index]);
    const Operation operation = find_operation_or_fail(orchestrator, op_ids[index]);
    EXPECT_EQ(operation.op_type, OpType::NAV_SOURCE);
    EXPECT_EQ(operation.round, 1);
    EXPECT_EQ(operation.attempt, index + 1);
    EXPECT_EQ(operation.status, OperationStatus::FAILED);
    EXPECT_EQ(operation.terminal_result, TerminalResult::FAILED);
  }

  // T07 释放全部资源，robot1 回到 AVAILABLE
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_B").has_value());
  EXPECT_FALSE(last.program_error);
}

// ---------- E3：代次不同，记为“过期” ----------

TEST(EventValidity, E3_SameBackoffTimerTwice_SecondStale)
{
  // 07 第 3 节的例子：同一个退避定时器事件到达两次
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  send_timer(orchestrator, BACKOFF_TIMER_ID, 1);  // 第一次：重发 02，代次 1 -> 2
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  const std::string before = describe_state(orchestrator);

  // 第二次：仍带代次 1，与当前代次 2 不同
  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "过期", false);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_02));
  EXPECT_FALSE(orchestrator.find_operation(NAV_OP_03).has_value());
}

TEST(Cancel, T25_VoidedBackoffTimerFiresLater_RecordedStale)
{
  // T25 让代次加一，旧的退避定时器因此作废（不发 CancelTimer）；它之后到期，按 E3 记为“过期”
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  const HandleResult cancel = send_cancel(orchestrator, "ORD-000001");  // T25：代次 1 -> 2
  ASSERT_TRUE(cancel.reply.has_value() && cancel.reply->accepted);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::CANCELED);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "过期", false);
  EXPECT_FALSE(has_send_nav(result));
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELED);
  EXPECT_EQ(order.timer_generation, 2);
}

// ---------- 种类与状态不符（外部输入异常，不是程序错误） ----------

TEST(Timer, BackoffTimerWhileOpIssued_RecordedAlarmed)
{
  // S+1：01 还在执行（ISSUED），却收到代次相符的退避事件：不重发，记录并报警
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "仍在执行", true);
  EXPECT_FALSE(has_send_nav(result));
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.timer_generation, 1);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  EXPECT_EQ(find_operation_or_fail(orchestrator, NAV_OP_01).status, OperationStatus::ISSUED);
}

TEST(Timer, BackoffTimerWhileQueued_RecordedAlarmed)
{
  // 排队中的订单（代次 0）收到代次相符的退避事件：QUEUED 没有退避重发，记录并报警
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 0);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 0);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "不在等待重试的状态", true);
  EXPECT_FALSE(has_send_nav(result));
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::QUEUED);
  EXPECT_EQ(order.timer_generation, 0);
  EXPECT_TRUE(orchestrator.operations().empty());
}

// ---------- 编号无法解析、订单不存在（外部输入异常，不是程序错误） ----------

TEST(Timer, UnparsableTimerId_RecordedAlarmedNotProgramError)
{
  // 前缀不是 backoff- 或 cancel-；另做一次空串
  for (const char * timer_id : {"xyz", ""}) {
    SCOPED_TRACE(std::string("编号：") + timer_id);
    Orchestrator orchestrator;
    setup_one_dispatched_order(orchestrator);
    const std::string before = describe_state(orchestrator);

    const HandleResult result = send_timer(orchestrator, timer_id, 1);

    // 没有订单可关联：记录和报警都不关联订单
    expect_timer_recorded_only(orchestrator, result, before, std::nullopt, "无法识别", true);
    EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 1);
  }
}

TEST(Timer, TimerForUnknownOrder_RecordedAlarmed)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, "backoff-ORD-000099", 0);

  expect_timer_recorded_only(orchestrator, result, before, std::nullopt, "不存在", true);
  EXPECT_FALSE(orchestrator.find_order("ORD-000099").has_value());
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 1);
}

// ---------- 程序自身错误（借助测试专用友元构造内部不一致） ----------

TEST(Timer, T06_BackoffActiveOpMissing_ProgramError)
{
  // PE7：等待重试的订单没有当前操作号
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id = std::nullopt;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  expect_backoff_program_error_nothing_written(
    orchestrator, result, before, OperationStatus::FAILED);
}

TEST(Timer, T06_BackoffActiveOpNotFound_ProgramError)
{
  // PE7：当前操作号指向不存在的操作
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id =
    std::string("ORD-000001-09-NAV_SOURCE");
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  expect_backoff_program_error_nothing_written(
    orchestrator, result, before, OperationStatus::FAILED);
}

TEST(Timer, T06_BackoffAmrIdMissing_ProgramErrorNothingWritten)
{
  // PE3：订单没有 amr_id（T03 一定会写入它）
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").amr_id = std::nullopt;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  expect_backoff_program_error_nothing_written(
    orchestrator, result, before, OperationStatus::FAILED);
}

TEST(Timer, T06_BackoffOpIdCannotBeMade_ProgramErrorNothingWritten)
{
  // PE2：订单内操作序号不合法，重发的操作号生成失败
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").next_op_seq = 0;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  expect_backoff_program_error_nothing_written(
    orchestrator, result, before, OperationStatus::FAILED);
}

TEST(Timer, T06_BackoffOpTypeNotMatchingState_ProgramError)
{
  // 一致性检查：订单在 TO_SOURCE，失败的当前操作却是 LOAD。不能在去取货站途中重发装货
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::operation(orchestrator, NAV_OP_01).op_type = OpType::LOAD;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  expect_backoff_program_error_nothing_written(
    orchestrator, result, before, OperationStatus::FAILED);
  EXPECT_EQ(find_operation_or_fail(orchestrator, NAV_OP_01).op_type, OpType::LOAD);
}

TEST(Timer, T06_BackoffOpNotFailed_ProgramError)
{
  // 一致性检查：等待重试的当前操作不是 FAILED（构造为 SUCCEEDED）。已成功的操作不能被重发
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::operation(orchestrator, NAV_OP_01).status = OperationStatus::SUCCEEDED;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  // 01 保持构造后的 SUCCEEDED，终结结果仍为 FAILED（构造时没改）
  expect_backoff_program_error_nothing_written(
    orchestrator, result, before, OperationStatus::SUCCEEDED);
}

// ---------- 取消超时：T24 与车辆隔离（V03） ----------

TEST(Timer, T24_CancelTimeout_CanceledStationsReleasedAlarm)
{
  Orchestrator orchestrator;
  setup_canceling(orchestrator);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

  // 公共断言：CANCELED，代次 2 -> 3；A、B 释放；robot1 隔离；只报警；01 仍为 ISSUED
  expect_t24_applied(orchestrator, result, 3);

  // amr_id、当前操作号、货物位置保留
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.amr_id, std::string("robot1"));
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);

  // 不改任何操作；只有一条转移记录，原因带 T24，不是成功推进，不带 trigger_op_id（I4）
  EXPECT_TRUE(result.changes.operations.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_NE(result.changes.events[0].reason.find("T24"), std::string::npos);
  EXPECT_FALSE(result.changes.events[0].trigger_op_id.has_value());
}

TEST(Vehicle, V03_CancelTimeout_Quarantined)
{
  Orchestrator orchestrator;
  setup_canceling(orchestrator);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

  expect_t24_applied(orchestrator, result, 3);

  // 隔离的车不属于任何订单（I1），也不能被分配（04 第 2.1 节）；V03 只改状态，不改在线、就绪标志
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(resources.is_amr_available("robot1"));
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_TRUE(vehicle->online);
  EXPECT_TRUE(vehicle->ready);
  // 隔离记下的是取消超时的那个导航操作 01，之后靠它的终结结果解除（V04）
  EXPECT_EQ(vehicle->quarantine_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_TRUE(result.changes.vehicles.at("robot1").online);
  EXPECT_TRUE(result.changes.vehicles.at("robot1").ready);
}

TEST(Schedule, T24_QuarantineBeforePoll_QueuedOrderNotDispatched)
{
  // 订单 1 占着 robot1，订单 2（C->D）排队。T24 释放 A、B 并隔离 robot1；
  // 收尾轮询时 robot1 已是 QUARANTINED，订单 2 不会被分配（Q26）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  send_cancel(orchestrator, "ORD-000001");  // T08：订单 1 代次 1 -> 2
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").timer_generation, 0);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

  // 订单 1：T24，代次 2 -> 3
  expect_t24_applied(orchestrator, result, 3);

  // 订单 2：仍为 QUEUED，代次仍为 0，没有车、没有操作
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::QUEUED);
  EXPECT_EQ(order2.timer_generation, 0);
  EXPECT_FALSE(order2.amr_id.has_value());
  EXPECT_FALSE(order2.active_op_id.has_value());
  EXPECT_EQ(result.changes.orders.count("ORD-000002"), 0u);

  // 没有 T03 记录，没有 SendNav；C、D 空闲，挡住订单 2 的只是被隔离的车
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_FALSE(has_send_nav(result));
  EXPECT_TRUE(orchestrator.resources().is_station_idle("STATION_C"));
  EXPECT_TRUE(orchestrator.resources().is_station_idle("STATION_D"));
}

TEST(Timer, T29ThenCancelTimeout_StillHandledAsT24)
{
  // 重复取消（T29）不重设、不延长原来的取消超时：原定时器（代次 2）到期时仍按 T24 处理
  Orchestrator orchestrator;
  setup_canceling(orchestrator);

  const HandleResult repeated = send_cancel(orchestrator, "ORD-000001");
  ASSERT_TRUE(repeated.reply.has_value());
  EXPECT_TRUE(repeated.reply->accepted);
  EXPECT_EQ(repeated.reply->reason, ReplyReason::T29_CANCEL_IN_PROGRESS);
  EXPECT_TRUE(repeated.commands.empty());  // 没有 CancelNav，也没有 StartTimer
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

  expect_t24_applied(orchestrator, result, 3);
}

TEST(DeviceResult, Illegal_CancelTimeoutInToSource_RecordedAlarmedNotProgramError)
{
  // S+1：TO_SOURCE 中收到代次相符的取消超时。M1 中转移表没有这一行（T27 属于 M4），
  // 记录并报警，不是程序错误，不改任何状态
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 1);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "转移表中没有这一行", true);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_FALSE(vehicle->quarantine_op_id.has_value());
  EXPECT_EQ(find_operation_or_fail(orchestrator, NAV_OP_01).status, OperationStatus::ISSUED);
}

TEST(EventValidity, E3_CancelTimeoutAfterT09_Stale)
{
  // T09 让代次 2 -> 3，原来的取消超时（代次 2）因此作废；它之后到期，按 E3 记为“过期”
  Orchestrator orchestrator;
  setup_canceling(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);  // T09
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::CANCELED);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "过期", false);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELED);
  EXPECT_EQ(order.timer_generation, 3);
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  EXPECT_FALSE(vehicle->quarantine_op_id.has_value());
}

// ---------- 取消超时的程序自身错误（借助测试专用友元构造内部不一致） ----------

TEST(Timer, T24_AmrNotHeldByOrder_ProgramErrorNothingChanged)
{
  // 先检查、后写入：车不归本订单时，不隔离，也不释放任何工作站
  Orchestrator orchestrator;
  setup_canceling(orchestrator);
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_amr("ORD-000001", "robot1"),
    ResourceResult::OK);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

  expect_cancel_timeout_program_error_nothing_written(orchestrator, result, before);
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
}

TEST(Timer, T24_StationNotHeldByOrder_ProgramErrorNothingChanged)
{
  // 取货站、放货站各破坏一次，每次只释放其中一个；状态应与构造后相同
  struct Case
  {
    const char * name;
    const char * released_station;
    const char * kept_station;
  };
  const Case cases[] = {
    {"取货站不归本订单", "STATION_A", "STATION_B"},
    {"放货站不归本订单", "STATION_B", "STATION_A"},
  };

  for (const Case & test_case : cases) {
    SCOPED_TRACE(std::string("子情形：") + test_case.name);
    Orchestrator orchestrator;
    setup_canceling(orchestrator);
    ASSERT_EQ(
      OrchestratorTestAccess::resources(orchestrator).release_station(
        "ORD-000001", test_case.released_station),
      ResourceResult::OK);
    ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
    const std::string before = describe_state(orchestrator);

    const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

    expect_cancel_timeout_program_error_nothing_written(orchestrator, result, before);
    const ResourceManager & resources = orchestrator.resources();
    EXPECT_FALSE(resources.owner_of_station(test_case.released_station).has_value());
    EXPECT_EQ(resources.owner_of_station(test_case.kept_station), std::string("ORD-000001"));
    EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
    const auto vehicle = resources.find_vehicle("robot1");
    ASSERT_TRUE(vehicle.has_value());
    EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  }
}

TEST(Timer, T24_ActiveOpMissing_ProgramErrorNothingChanged)
{
  // 取消中的订单没有当前操作号：不知道该记下哪个导航操作，不能隔离
  Orchestrator orchestrator;
  setup_canceling(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id = std::nullopt;
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

  expect_cancel_timeout_program_error_nothing_written(orchestrator, result, before);
  expect_all_three_still_held(orchestrator);
}

TEST(Timer, T24_ActiveOpNotFound_ProgramErrorNothingChanged)
{
  // 当前操作号指向不存在的操作
  Orchestrator orchestrator;
  setup_canceling(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id =
    std::string("ORD-000001-09-NAV_SOURCE");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

  expect_cancel_timeout_program_error_nothing_written(orchestrator, result, before);
  expect_all_three_still_held(orchestrator);
}

TEST(Timer, T24_ActiveOpNotIssuedNav_ProgramErrorNothingChanged)
{
  // 条件是“处于 ISSUED 且是导航”，两个子条件各破坏一次：
  // 01 已不在 ISSUED（构造为 SUCCEEDED，类型不动）；01 不是导航（构造为 LOAD，状态仍为 ISSUED）
  struct Case
  {
    const char * name;
    OperationStatus status;
    OpType op_type;
  };
  const Case cases[] = {
    {"当前操作不处于 ISSUED", OperationStatus::SUCCEEDED, OpType::NAV_SOURCE},
    {"当前操作不是导航", OperationStatus::ISSUED, OpType::LOAD},
  };

  for (const Case & test_case : cases) {
    SCOPED_TRACE(std::string("子情形：") + test_case.name);
    Orchestrator orchestrator;
    setup_canceling(orchestrator);
    Operation & nav = OrchestratorTestAccess::operation(orchestrator, NAV_OP_01);
    nav.status = test_case.status;
    nav.op_type = test_case.op_type;
    ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
    const std::string before = describe_state(orchestrator);

    const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 2);

    expect_cancel_timeout_program_error_nothing_written(orchestrator, result, before);
    expect_all_three_still_held(orchestrator);
    // 01 保持构造后的样子
    const Operation after = find_operation_or_fail(orchestrator, NAV_OP_01);
    EXPECT_EQ(after.status, test_case.status);
    EXPECT_EQ(after.op_type, test_case.op_type);
    EXPECT_FALSE(after.terminal_result.has_value());
  }
}
