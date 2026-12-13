// 定时器的测试：编号解析、订单不存在、E3（代次不同记为“过期”）、种类与状态不符，
// 以及退避到期后的重发（T06、T11、T15、T18 的“到期后用新操作号下发”；三次失败后用尽（T07）、
// T25 作废的退避定时器、同一个退避定时器重复到期记为过期，T30 之后迟到的也一样），
// 以及取消超时：T24 与车辆隔离（V03）、T29 之后取消超时仍按 T24 处理、隔离先于收尾调度（Q26）、
// T09 之后到期的取消超时记为过期（E3）、TO_SOURCE 和 TO_DEST 中的取消超时在 M1 没有对应的转移
// （记录并报警）、检查不通过时什么都不写，
// 以及解除隔离（V04、E5 的例外、解除隔离请求；装卸结果不触发 E5 的例外）。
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
  return handle_and_check(orchestrator, event);
}

HandleResult send_cancel(Orchestrator & orchestrator, const std::string & order_id)
{
  CancelRequested event;
  event.order_id = order_id;
  return handle_and_check(orchestrator, event);
}

TimerFired make_timer(const std::string & timer_id, int generation)
{
  TimerFired event;
  event.timer_id = timer_id;
  event.generation = generation;
  return event;
}

HandleResult send_timer(
  Orchestrator & orchestrator, const std::string & timer_id, int generation)
{
  return handle_and_check(orchestrator, make_timer(timer_id, generation));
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

// 退避重发发现内核自身不一致、什么都没写的约定
// （当前操作号缺失或找不到、没有 amr_id、操作号生成失败，和两项一致性检查）：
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

// 布置第二辆车和一个排队订单：robot2 只上线、不就绪，订单 2（C->D）因此排队。
// 之后让 robot2 就绪（arm_spare_vehicle，不经 handle）：只要订单 1 的这次处理之后又做了一次
// 调度轮询，订单 2 就会被分给 robot2，所以“订单 2 仍排队”能证明没有发生收尾调度。
void setup_spare_vehicle_and_queued_order(Orchestrator & orchestrator)
{
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  send_online(orchestrator, "robot2");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  const Order queued = find_order_or_fail(orchestrator, "ORD-000002");
  ASSERT_EQ(queued.state, OrderState::QUEUED);
  ASSERT_FALSE(queued.amr_id.has_value());
}

void arm_spare_vehicle(Orchestrator & orchestrator)
{
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).set_device_ready("robot2", true),
    ResourceResult::OK);
  const ResourceManager & resources = orchestrator.resources();
  ASSERT_TRUE(resources.is_amr_available("robot2"));
  ASSERT_TRUE(resources.is_station_idle("STATION_C"));
  ASSERT_TRUE(resources.is_station_idle("STATION_D"));
}

// 订单状态不是合法取值时的约定：program_error 为 true；没有应答；一条事件记录
// （触发源 trigger，关联 ORD-000001，原因说明状态不是合法取值）、一条报警，没有其他命令；
// 不写订单、操作、资源、车辆，状态描述前后相同；
// 没有发生收尾调度：订单 2 仍排队，robot2 仍可用，没有给订单 2 生成任何操作。
void expect_invalid_state_program_error(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before,
  const std::string & trigger)
{
  EXPECT_TRUE(result.program_error);
  EXPECT_FALSE(result.reply.has_value());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, trigger);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_NE(result.changes.events[0].reason.find("订单状态不是合法取值"), std::string::npos)
    << "实际原因：" << result.changes.events[0].reason;
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  EXPECT_EQ(describe_state(orchestrator), before);
  const Order second = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(second.state, OrderState::QUEUED);
  EXPECT_FALSE(second.amr_id.has_value());
  EXPECT_FALSE(second.active_op_id.has_value());
  EXPECT_EQ(second.timer_generation, 0);
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot2").has_value());
  const auto spare = orchestrator.resources().find_vehicle("robot2");
  ASSERT_TRUE(spare.has_value());
  EXPECT_EQ(spare->state, VehicleState::AVAILABLE);
  EXPECT_FALSE(orchestrator.find_operation("ORD-000002-01-NAV_SOURCE").has_value());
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

TEST(Timer, BackoffInvalidStoredState_ProgramError)
{
  {
    SCOPED_TRACE("代次相符");
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_waiting_retry(orchestrator));
    ASSERT_NO_FATAL_FAILURE(setup_spare_vehicle_and_queued_order(orchestrator));
    // 只改订单状态：01 仍是 FAILED 的 NAV_SOURCE，代次仍为 1，三项资源都在
    OrchestratorTestAccess::order(orchestrator, "ORD-000001").state =
      static_cast<OrderState>(99);
    ASSERT_NO_FATAL_FAILURE(arm_spare_vehicle(orchestrator));
    const std::string before = describe_state(orchestrator);

    const HandleResult result = handle_exempt_after_fault_injection(
      orchestrator, make_timer(BACKOFF_TIMER_ID, 1));

    expect_invalid_state_program_error(orchestrator, result, before, "TimerFired");
    EXPECT_FALSE(has_send_nav(result));
    EXPECT_FALSE(orchestrator.find_operation(NAV_OP_02).has_value());
    expect_all_three_still_held(orchestrator);
  }
  {
    SCOPED_TRACE("代次不符：不能被记为过期");
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_waiting_retry(orchestrator));
    ASSERT_NO_FATAL_FAILURE(setup_spare_vehicle_and_queued_order(orchestrator));
    OrchestratorTestAccess::order(orchestrator, "ORD-000001").state =
      static_cast<OrderState>(99);
    ASSERT_NO_FATAL_FAILURE(arm_spare_vehicle(orchestrator));
    const std::string before = describe_state(orchestrator);

    // 订单状态合法时，代次不符是 E3 的“过期”，只记录；状态损坏时要先暴露损坏
    const HandleResult result = handle_exempt_after_fault_injection(
      orchestrator, make_timer(BACKOFF_TIMER_ID, 7));

    expect_invalid_state_program_error(orchestrator, result, before, "TimerFired");
    EXPECT_FALSE(has_send_nav(result));
  }
}

TEST(Timer, CancelTimeoutInvalidStoredState_ProgramError)
{
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_canceling(orchestrator));
  ASSERT_NO_FATAL_FAILURE(setup_spare_vehicle_and_queued_order(orchestrator));
  // 只改订单状态：01 仍是 ISSUED 的导航，代次仍为 2，三项资源都在，robot1 仍为 ASSIGNED
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").state = static_cast<OrderState>(99);
  ASSERT_NO_FATAL_FAILURE(arm_spare_vehicle(orchestrator));
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(CANCEL_TIMER_ID, 2));

  // 没有隔离 robot1，也没有释放两个站
  expect_invalid_state_program_error(orchestrator, result, before, "TimerFired");
  expect_all_three_still_held(orchestrator);
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_FALSE(vehicle->quarantine_op_id.has_value());
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
}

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
  // 布置中的 T06 写下了最近错误；过期的定时器只记录，不改它（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
}

TEST(EventValidity, E3_OldBackoffTimerAfterT30_Stale)
{
  // T06 的退避定时器（代次 1）到期后重发 02，02 被取消（T30）。同一个定时器事件迟到地再来一次：
  // 按 E3 记为过期，人工核验中的订单不会因此重发导航
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  send_timer(orchestrator, BACKOFF_TIMER_ID, 1);                  // 重发 02，代次 1 -> 2
  send_nav_result(orchestrator, NAV_OP_02, NavResult::CANCELED);  // T30：代次 2 -> 3
  const Order reconciling = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(reconciling.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(reconciling.timer_generation, 3);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 1);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "过期", false);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(
    result.changes.events[0].reason,
    "E3：过期，定时器代次 1 与订单当前代次 3 不同（编号：backoff-ORD-000001）");
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_02));
  EXPECT_FALSE(orchestrator.find_operation(NAV_OP_03).has_value());
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, "ORD-000001", "T30：去取货站的导航被取消（非内核发起），转人工核验"));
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
  // 等待重试的订单没有当前操作号
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id = std::nullopt;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(BACKOFF_TIMER_ID, 1));

  expect_backoff_program_error_nothing_written(
    orchestrator, result, before, OperationStatus::FAILED);
}

TEST(Timer, T06_BackoffActiveOpNotFound_ProgramError)
{
  // 当前操作号指向不存在的操作
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id =
    std::string("ORD-000001-09-NAV_SOURCE");
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(BACKOFF_TIMER_ID, 1));

  expect_backoff_program_error_nothing_written(
    orchestrator, result, before, OperationStatus::FAILED);
}

TEST(Timer, T06_BackoffAmrIdMissing_ProgramErrorNothingWritten)
{
  // 订单没有 amr_id（T03 一定会写入它）
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").amr_id = std::nullopt;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(BACKOFF_TIMER_ID, 1));

  expect_backoff_program_error_nothing_written(
    orchestrator, result, before, OperationStatus::FAILED);
}

TEST(Timer, T06_BackoffOpIdCannotBeMade_ProgramErrorNothingWritten)
{
  // 订单内操作序号不合法，重发的操作号生成失败
  Orchestrator orchestrator;
  setup_waiting_retry(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").next_op_seq = 0;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(BACKOFF_TIMER_ID, 1));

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

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(BACKOFF_TIMER_ID, 1));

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

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(BACKOFF_TIMER_ID, 1));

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

  // T24 是异常转移：最近错误与记录原因是同一句（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T24：取消超时，订单取消，释放取货站和放货站；车辆 robot1 隔离（V03），"
      "等待操作 ORD-000001-01-NAV_SOURCE 的终结结果或操作员解除（V04）"));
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

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(CANCEL_TIMER_ID, 2));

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

    const HandleResult result = handle_exempt_after_fault_injection(
      orchestrator, make_timer(CANCEL_TIMER_ID, 2));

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

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(CANCEL_TIMER_ID, 2));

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

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(CANCEL_TIMER_ID, 2));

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

    const HandleResult result = handle_exempt_after_fault_injection(
      orchestrator, make_timer(CANCEL_TIMER_ID, 2));

    expect_cancel_timeout_program_error_nothing_written(orchestrator, result, before);
    expect_all_three_still_held(orchestrator);
    // 01 保持构造后的样子
    const Operation after = find_operation_or_fail(orchestrator, NAV_OP_01);
    EXPECT_EQ(after.status, test_case.status);
    EXPECT_EQ(after.op_type, test_case.op_type);
    EXPECT_FALSE(after.terminal_result.has_value());
  }
}

TEST(Timer, T24_StationNotRegistered_ProgramErrorNothingChanged)
{
  // 订单的一个工作站没有登记，但持有者表里它仍归本订单。现有手段删不掉登记表中的站，
  // 所以这样构造：经公开接口释放原来的站，把订单的这个站改成一个从未登记的编号，
  // 再直接在持有者表中写入它归本订单。这样“订单名下恰好三项资源”仍成立，
  // 只有登记检查能发现；缺了这项检查，车辆会先被隔离，随后释放这个站时失败，留下改了一半的状态。
  struct Case
  {
    const char * name;
    bool replace_source;          // true 换掉取货站，false 换掉放货站
    const char * replaced_station;
    const char * kept_station;
  };
  const Case cases[] = {
    {"取货站没有登记", true, "STATION_A", "STATION_B"},
    {"放货站没有登记", false, "STATION_B", "STATION_A"},
  };
  const std::string ghost_station = "STATION_GHOST";

  for (const Case & test_case : cases) {
    SCOPED_TRACE(std::string("子情形：") + test_case.name);
    Orchestrator orchestrator;
    setup_canceling(orchestrator);
    ASSERT_EQ(
      OrchestratorTestAccess::resources(orchestrator).release_station(
        "ORD-000001", test_case.replaced_station),
      ResourceResult::OK);
    Order & stored = OrchestratorTestAccess::order(orchestrator, "ORD-000001");
    if (test_case.replace_source) {
      stored.source_station = ghost_station;
    } else {
      stored.dest_station = ghost_station;
    }
    OrchestratorTestAccess::set_station_owner(orchestrator, ghost_station, "ORD-000001");
    ASSERT_FALSE(orchestrator.resources().find_station(ghost_station).has_value());
    ASSERT_EQ(orchestrator.resources().station_owners().at(ghost_station), "ORD-000001");
    ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
    const std::string before = describe_state(orchestrator);

    const HandleResult result = handle_exempt_after_fault_injection(
      orchestrator, make_timer(CANCEL_TIMER_ID, 2));

    expect_cancel_timeout_program_error_nothing_written(orchestrator, result, before);
    ASSERT_EQ(result.changes.events.size(), 1u);
    EXPECT_EQ(
      result.changes.events[0].reason,
      std::string(reply_reason_text(ReplyReason::INTERNAL_ERROR)) + "：订单的工作站没有登记：" +
      ghost_station);
    // 车辆没有隔离，仍归本订单；两个站（未登记的那个只在持有者表中）仍归本订单。
    // describe_state 只列已登记的站，未登记站的持有者项单独核对
    const ResourceManager & resources = orchestrator.resources();
    EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
    const auto vehicle = resources.find_vehicle("robot1");
    ASSERT_TRUE(vehicle.has_value());
    EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
    EXPECT_EQ(resources.owner_of_station(test_case.kept_station), std::string("ORD-000001"));
    ASSERT_EQ(resources.station_owners().count(ghost_station), 1u);
    EXPECT_EQ(resources.station_owners().at(ghost_station), "ORD-000001");
    EXPECT_FALSE(resources.owner_of_station(test_case.replaced_station).has_value());
  }
}

TEST(Timer, T24_ActiveOpOfAnotherOrder_ProgramErrorNothingChanged)
{
  // 两张订单：ORD-000001 取消中（robot1、A、B），ORD-000002 正在去取货站（robot2、C、D）。
  // 把 ORD-000001 的当前操作号改成 ORD-000002 的导航：它同样是处于 ISSUED 的导航，
  // 只有归属检查能发现；缺了这项检查，robot1 会按别人的操作隔离。
  const std::string other_nav_op = "ORD-000002-01-NAV_SOURCE";
  Orchestrator orchestrator;
  setup_canceling(orchestrator);
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  bring_up(orchestrator, "robot2");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  const Order other_before = find_order_or_fail(orchestrator, "ORD-000002");
  ASSERT_EQ(other_before.state, OrderState::TO_SOURCE);
  ASSERT_EQ(other_before.amr_id, std::string("robot2"));
  ASSERT_EQ(other_before.active_op_id, other_nav_op);
  const Operation other_op_before = find_operation_or_fail(orchestrator, other_nav_op);
  ASSERT_EQ(other_op_before.status, OperationStatus::ISSUED);
  ASSERT_EQ(other_op_before.op_type, OpType::NAV_SOURCE);
  const Operation own_op_before = find_operation_or_fail(orchestrator, NAV_OP_01);

  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id = other_nav_op;
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_timer(CANCEL_TIMER_ID, 2));

  // ORD-000001 不变、robot1 不隔离、A、B 仍归它（含在下面两个约定中）
  expect_cancel_timeout_program_error_nothing_written(orchestrator, result, before);
  expect_all_three_still_held(orchestrator);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(
    result.changes.events[0].reason,
    std::string(reply_reason_text(ReplyReason::INTERNAL_ERROR)) +
    "：当前操作不属于本订单（操作号：" + other_nav_op + "，所属订单：ORD-000002）");
  // ORD-000002 和它的操作、车辆、工作站都不变
  const Order other_after = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(other_after.state, other_before.state);
  EXPECT_EQ(other_after.timer_generation, other_before.timer_generation);
  EXPECT_EQ(other_after.active_op_id, other_before.active_op_id);
  const Operation other_op_after = find_operation_or_fail(orchestrator, other_nav_op);
  EXPECT_EQ(other_op_after.status, OperationStatus::ISSUED);
  EXPECT_FALSE(other_op_after.terminal_result.has_value());
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot2"), std::string("ORD-000002"));
  const auto robot2 = resources.find_vehicle("robot2");
  ASSERT_TRUE(robot2.has_value());
  EXPECT_EQ(robot2->state, VehicleState::ASSIGNED);
  EXPECT_FALSE(robot2->quarantine_op_id.has_value());
  EXPECT_EQ(resources.owner_of_station("STATION_C"), std::string("ORD-000002"));
  EXPECT_EQ(resources.owner_of_station("STATION_D"), std::string("ORD-000002"));
  // ORD-000001 自己的导航 01 也不变
  const Operation own_op_after = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(own_op_after.status, own_op_before.status);
  EXPECT_FALSE(own_op_after.terminal_result.has_value());
}

// ---------- 解除隔离（V04、E5 的例外、解除隔离请求） ----------

namespace
{

// ORD-000002 由调度（T03）下发的导航操作
constexpr char ORD2_NAV_OP_01[] = "ORD-000002-01-NAV_SOURCE";
// ORD-000002 的取消超时定时器编号（03 第 4.3 节）
constexpr char ORD2_CANCEL_TIMER_ID[] = "cancel-ORD-000002";
// 解除隔离请求里的操作员备注
constexpr char RELEASE_NOTE[] = "现场确认 robot1 已停止";

ReleaseAmrRequested make_release_amr(
  const std::string & amr_id, const std::string & quarantine_op_id, const std::string & note)
{
  ReleaseAmrRequested event;
  event.amr_id = amr_id;
  event.quarantine_op_id = quarantine_op_id;
  event.note = note;
  return event;
}

// 显式给出请求中的隔离操作号：考察操作号的用例必须用它。
HandleResult send_release_amr(
  Orchestrator & orchestrator, const std::string & amr_id, const std::string & quarantine_op_id,
  const std::string & note)
{
  return handle_and_check(orchestrator, make_release_amr(amr_id, quarantine_op_id, note));
}

// 自动填写：取车辆当前记录的隔离操作号；车辆不存在或没有隔离操作号时填空串。
// 只用于不考察操作号的用例（它们要的是“针对本次隔离的正确请求”或与操作号无关的拒绝）。
HandleResult send_release_amr_auto(
  Orchestrator & orchestrator, const std::string & amr_id, const std::string & note)
{
  const std::optional<Vehicle> vehicle = orchestrator.resources().find_vehicle(amr_id);
  const std::string quarantine_op_id =
    vehicle.has_value() ? vehicle->quarantine_op_id.value_or("") : "";
  return send_release_amr(orchestrator, amr_id, quarantine_op_id, note);
}

// 布置“到隔离”：到 CANCELING，再收到取消超时（代次 2，T24）。
// ORD-000001 为 CANCELED，代次 3；robot1 为 QUARANTINED，quarantine_op_id 为 01；01 仍为 ISSUED。
void setup_quarantined(Orchestrator & orchestrator)
{
  setup_canceling(orchestrator);
  send_timer(orchestrator, CANCEL_TIMER_ID, 2);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(order.state, OrderState::CANCELED);
  ASSERT_EQ(order.timer_generation, 3);
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  ASSERT_EQ(vehicle->state, VehicleState::QUARANTINED);
  ASSERT_EQ(vehicle->quarantine_op_id, std::string(NAV_OP_01));
}

// 布置“到隔离，并有订单 2 排队”：订单 1 已分配，订单 2（C->D，CARGO-02）排队；
// 取消订单 1（T08），取消超时（T24）。之后 ORD-000001 为 CANCELED、代次 3，robot1 隔离；
// ORD-000002 仍为 QUEUED、代次 0，挡住它的只是被隔离的车。
void setup_quarantined_with_queued_order(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  send_cancel(orchestrator, "ORD-000001");
  send_timer(orchestrator, CANCEL_TIMER_ID, 2);
  const Order order1 = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(order1.state, OrderState::CANCELED);
  ASSERT_EQ(order1.timer_generation, 3);
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  ASSERT_EQ(order2.state, OrderState::QUEUED);
  ASSERT_EQ(order2.timer_generation, 0);
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  ASSERT_EQ(vehicle->state, VehicleState::QUARANTINED);
  ASSERT_EQ(vehicle->quarantine_op_id, std::string(NAV_OP_01));
}

// robot1 已解除隔离：AVAILABLE，quarantine_op_id 为空，没有持有者，在线、就绪不变，因此可用。
void expect_robot1_released(const Orchestrator & orchestrator)
{
  const ResourceManager & resources = orchestrator.resources();
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  EXPECT_FALSE(vehicle->quarantine_op_id.has_value());
  EXPECT_TRUE(vehicle->online);
  EXPECT_TRUE(vehicle->ready);
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  EXPECT_TRUE(resources.is_amr_available("robot1"));
}

// 订单 1 在解除隔离前后不变：CANCELED，代次 3，不在 changes.orders 中；01 不改，仍为 ISSUED、
// 没有终结结果（Q2）。
void expect_order1_unchanged_after_release(
  const Orchestrator & orchestrator, const HandleResult & result)
{
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELED);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(result.changes.orders.count("ORD-000001"), 0u);
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
  EXPECT_EQ(result.changes.operations.count(NAV_OP_01), 0u);
}

// 解除隔离请求被拒、车辆不存在的约定：应答被拒，原因 AMR_NOT_FOUND；
// 不写事件记录，没有命令，变更集全空，状态描述前后相同；不是程序错误。
void expect_release_amr_not_found(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before)
{
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::AMR_NOT_FOUND);
  EXPECT_FALSE(result.reply->order_id.has_value());
  EXPECT_TRUE(result.changes.events.empty());
  EXPECT_TRUE(result.commands.empty());
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_FALSE(result.program_error);
}

// 终态订单 ORD-000001 收到导航结果、E5 只记录的约定：状态描述前后相同；变更集只有一条记录
// （关联 ORD-000001，CANCELED -> CANCELED，触发源 NavFinished，原因含“E5”、不含“V04”，
// 不带 trigger_op_id）；车辆不在 changes.vehicles 中；没有命令、没有应答；不是程序错误。
void expect_e5_recorded_only(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before)
{
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::CANCELED);
  EXPECT_EQ(record.to_state, OrderState::CANCELED);
  EXPECT_EQ(record.trigger, "NavFinished");
  EXPECT_NE(record.reason.find("E5"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_EQ(record.reason.find("V04"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

// 解除隔离后，收尾轮询把订单 2 分配给 robot1 的约定（Q26）：事件记录两条，
// 第二条是 ORD-000002 的 T03（SchedulePoll，QUEUED -> TO_SOURCE）；唯一的命令是去 C 的 SendNav；
// ORD-000002 为 TO_SOURCE、车为 robot1、代次 0 -> 1；robot1 为 ASSIGNED、归 ORD-000002，
// changes.vehicles 中是它的最终内容；不是程序错误。
void expect_order2_dispatched_after_release(
  const Orchestrator & orchestrator, const HandleResult & result)
{
  ASSERT_EQ(result.changes.events.size(), 2u);
  const EventRecord & poll_record = result.changes.events[1];
  EXPECT_EQ(poll_record.trigger, "SchedulePoll");
  EXPECT_EQ(poll_record.order_id, std::string("ORD-000002"));
  EXPECT_EQ(poll_record.from_state, OrderState::QUEUED);
  EXPECT_EQ(poll_record.to_state, OrderState::TO_SOURCE);

  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, ORD2_NAV_OP_01);
  EXPECT_EQ(nav->amr_id, "robot1");
  EXPECT_EQ(nav->target, "STATION_C");

  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order2.amr_id, std::string("robot1"));
  EXPECT_EQ(order2.timer_generation, 1);
  ASSERT_EQ(result.changes.orders.count("ORD-000002"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000002").timer_generation, 1);

  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000002"));
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::ASSIGNED);
  EXPECT_FALSE(result.program_error);
}

}  // namespace

TEST(Vehicle, V04_NavResultAfterT24_AvailableOrderStaysCanceled)
{
  // 隔离时记下的导航操作 01 的终结结果到达：成功、失败、已取消都算终结结果（04 第 3.1 节 E5），
  // 每种各用一个新的 Orchestrator
  struct Case
  {
    const char * name;
    NavResult result;
  };
  const Case cases[] = {
    {"导航成功", NavResult::SUCCEEDED},
    {"导航失败", NavResult::FAILED},
    {"导航已取消", NavResult::CANCELED},
  };

  for (const Case & test_case : cases) {
    SCOPED_TRACE(std::string("子情形：") + test_case.name);
    Orchestrator orchestrator;
    setup_quarantined(orchestrator);

    const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, test_case.result);

    // 车辆解除隔离，并进入变更集
    expect_robot1_released(orchestrator);
    ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
    EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);
    EXPECT_FALSE(result.changes.vehicles.at("robot1").quarantine_op_id.has_value());

    // 原订单保持终态，代次不变；01 不改；没有资源变化
    expect_order1_unchanged_after_release(orchestrator, result);
    EXPECT_TRUE(result.changes.orders.empty());
    EXPECT_TRUE(result.changes.operations.empty());
    EXPECT_TRUE(result.changes.holdings.empty());

    // 一条记录，关联原订单，前后状态都是 CANCELED，不是成功推进（I4）
    ASSERT_EQ(result.changes.events.size(), 1u);
    const EventRecord & record = result.changes.events[0];
    EXPECT_EQ(record.order_id, std::string("ORD-000001"));
    EXPECT_EQ(record.from_state, OrderState::CANCELED);
    EXPECT_EQ(record.to_state, OrderState::CANCELED);
    EXPECT_EQ(record.trigger, "NavFinished");
    EXPECT_NE(record.reason.find("V04"), std::string::npos) << "实际原因：" << record.reason;
    EXPECT_NE(record.reason.find("robot1"), std::string::npos) << "实际原因：" << record.reason;
    EXPECT_FALSE(record.trigger_op_id.has_value());

    // 不报警，没有任何命令
    EXPECT_TRUE(result.commands.empty());
    EXPECT_FALSE(result.reply.has_value());
    EXPECT_FALSE(result.program_error);
  }
}

TEST(Schedule, V04_QuarantineReleasedByNavResult_QueuedOrderDispatched)
{
  // 01 的结果解除隔离后，同一次 handle 的收尾轮询把排队的订单 2 分给 robot1（Q26）
  Orchestrator orchestrator;
  setup_quarantined_with_queued_order(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);

  // 原事件的记录在前（E5 的例外），T03 记录在后
  ASSERT_GE(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_NE(result.changes.events[0].reason.find("V04"), std::string::npos);
  expect_order2_dispatched_after_release(orchestrator, result);

  // 订单 1：代次仍为 3，不在变更集中
  expect_order1_unchanged_after_release(orchestrator, result);
}

TEST(Vehicle, V04_ReleaseAmrRequest_AvailableNoteRecorded)
{
  // 操作员确认车辆已停止，解除隔离（V04 第二种情况，05 ReleaseAmr）
  Orchestrator orchestrator;
  setup_quarantined(orchestrator);

  const HandleResult result = send_release_amr_auto(orchestrator, "robot1", RELEASE_NOTE);

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);
  EXPECT_FALSE(result.reply->order_id.has_value());

  expect_robot1_released(orchestrator);
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(result.changes.vehicles.at("robot1").quarantine_op_id.has_value());

  // 一条记录，不关联订单；原因写车辆编号、隔离时记下的操作号和备注
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_FALSE(record.order_id.has_value());
  EXPECT_FALSE(record.from_state.has_value());
  EXPECT_FALSE(record.to_state.has_value());
  EXPECT_EQ(record.trigger, "ReleaseAmrRequested");
  EXPECT_NE(record.reason.find("V04"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_NE(record.reason.find("robot1"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_NE(record.reason.find(NAV_OP_01), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_NE(record.reason.find(RELEASE_NOTE), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_FALSE(record.trigger_op_id.has_value());

  // 原订单和它的操作不变；不报警，没有命令，没有资源变化
  expect_order1_unchanged_after_release(orchestrator, result);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
}

TEST(Schedule, V04_QuarantineReleasedByOperator_QueuedOrderDispatched)
{
  // 操作员解除隔离后，同一次 handle 的收尾轮询把排队的订单 2 分给 robot1（Q26）
  Orchestrator orchestrator;
  setup_quarantined_with_queued_order(orchestrator);

  const HandleResult result = send_release_amr_auto(orchestrator, "robot1", RELEASE_NOTE);

  // 应答保留为接受
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  // 原请求的记录在前，T03 记录在后
  ASSERT_GE(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "ReleaseAmrRequested");
  EXPECT_FALSE(result.changes.events[0].order_id.has_value());
  expect_order2_dispatched_after_release(orchestrator, result);

  // 订单 1：代次仍为 3，不在变更集中
  expect_order1_unchanged_after_release(orchestrator, result);
}

TEST(ReleaseAmr, UnknownAmr_RejectedAmrNotFound)
{
  // 未登记的编号、工作站的编号都不是车辆；每种各用一个新的 Orchestrator，
  // 都在 robot1 隔离中时发出，robot1 不能被误放出来
  const char * const amr_ids[] = {"robot9", "STATION_A"};

  for (const char * amr_id : amr_ids) {
    SCOPED_TRACE(std::string("子情形：车辆编号为 ") + amr_id);
    Orchestrator orchestrator;
    setup_quarantined(orchestrator);
    const std::string before = describe_state(orchestrator);

    const HandleResult result = send_release_amr_auto(orchestrator, amr_id, RELEASE_NOTE);

    expect_release_amr_not_found(orchestrator, result, before);
    EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
  }
}

TEST(ReleaseAmr, EmptyAmrId_RejectedAmrNotFound)
{
  // 编号为空与编号不存在用同一个原因
  Orchestrator orchestrator;
  setup_quarantined(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_release_amr_auto(orchestrator, "", RELEASE_NOTE);

  expect_release_amr_not_found(orchestrator, result, before);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
}

TEST(ReleaseAmr, AmrNotQuarantined_RejectedStateUnchanged)
{
  // 05 ReleaseAmr：只对隔离中的车辆有效。robot1 为 AVAILABLE（全部设备上线就绪、没有订单）、
  // 为 ASSIGNED（S+1，归 ORD-000001）各用一个新的 Orchestrator
  struct Case
  {
    const char * name;
    bool with_order;
    VehicleState state;
  };
  const Case cases[] = {
    {"车辆为 AVAILABLE", false, VehicleState::AVAILABLE},
    {"车辆为 ASSIGNED", true, VehicleState::ASSIGNED},
  };

  for (const Case & test_case : cases) {
    SCOPED_TRACE(std::string("子情形：") + test_case.name);
    Orchestrator orchestrator;
    if (test_case.with_order) {
      setup_one_dispatched_order(orchestrator);
    } else {
      register_scheduling_devices(orchestrator);
      bring_up_all(orchestrator);
    }
    const auto vehicle_before = orchestrator.resources().find_vehicle("robot1");
    ASSERT_TRUE(vehicle_before.has_value());
    ASSERT_EQ(vehicle_before->state, test_case.state);
    const std::string before = describe_state(orchestrator);

    const HandleResult result = send_release_amr_auto(orchestrator, "robot1", RELEASE_NOTE);

    ASSERT_TRUE(result.reply.has_value());
    EXPECT_FALSE(result.reply->accepted);
    EXPECT_EQ(result.reply->reason, ReplyReason::AMR_NOT_QUARANTINED);
    EXPECT_EQ(describe_state(orchestrator), before);

    // 车辆存在，留一条不关联订单的记录；不报警，不改任何状态
    ASSERT_EQ(result.changes.events.size(), 1u);
    const EventRecord & record = result.changes.events[0];
    EXPECT_FALSE(record.order_id.has_value());
    EXPECT_EQ(record.trigger, "ReleaseAmrRequested");
    // 逐字比对：被拒的请求也要留下操作员备注（05 ReleaseAmr 的 note 写入事件记录），
    // 只查车辆编号时漏掉备注也发现不了
    EXPECT_EQ(
      record.reason, std::string("车辆不在隔离中，不解除：robot1；备注：") + RELEASE_NOTE);
    EXPECT_TRUE(result.commands.empty());
    EXPECT_TRUE(result.changes.orders.empty());
    EXPECT_TRUE(result.changes.operations.empty());
    EXPECT_TRUE(result.changes.holdings.empty());
    EXPECT_TRUE(result.changes.vehicles.empty());
    EXPECT_FALSE(result.program_error);

    if (test_case.with_order) {
      EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
      EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 1);
    }
  }
}

TEST(EventValidity, E5_DuplicateNavResultAfterV04_VehicleUnchanged)
{
  // 01 的第一个结果已经解除了隔离；同一操作的第二个结果不能再改车辆（Q18），只按 E5 记录
  Orchestrator orchestrator;
  setup_quarantined(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);  // V04
  expect_robot1_released(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);

  expect_e5_recorded_only(orchestrator, result, before);
  expect_robot1_released(orchestrator);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
}

TEST(EventValidity, E5_OldNavResultAfterReassign_NewOrderUnaffected)
{
  // 操作员解除隔离后 robot1 分给了订单 2；订单 1 的 01 迟到的结果不能改这台车（Q18）
  Orchestrator orchestrator;
  setup_quarantined_with_queued_order(orchestrator);
  send_release_amr_auto(orchestrator, "robot1", RELEASE_NOTE);  // V04，收尾轮询分配订单 2
  ASSERT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000002"));
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").timer_generation, 1);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);

  expect_e5_recorded_only(orchestrator, result, before);
  const ResourceManager & resources = orchestrator.resources();
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000002"));
  // 订单 2 和它的导航操作不受影响；两个订单的代次都不变
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order2.timer_generation, 1);
  EXPECT_EQ(find_operation_or_fail(orchestrator, ORD2_NAV_OP_01).status, OperationStatus::ISSUED);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
}

TEST(EventValidity, E5_OldOpWhileQuarantinedForAnotherOp_StaysQuarantined)
{
  // robot1 因订单 2 的操作再次隔离；订单 1 的 01 迟到的结果与本次隔离记下的操作号不同，
  // 不能解除隔离（E5 须核对本次隔离的操作号，Q18）
  Orchestrator orchestrator;
  setup_quarantined_with_queued_order(orchestrator);
  send_release_amr_auto(orchestrator, "robot1", RELEASE_NOTE);  // V04，订单 2 分配到 robot1，代次 1
  send_cancel(orchestrator, "ORD-000002");                  // T08：订单 2 代次 1 -> 2
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").timer_generation, 2);
  send_timer(orchestrator, ORD2_CANCEL_TIMER_ID, 2);        // T24：订单 2 代次 2 -> 3
  const auto quarantined = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(quarantined.has_value());
  ASSERT_EQ(quarantined->state, VehicleState::QUARANTINED);
  ASSERT_EQ(quarantined->quarantine_op_id, std::string(ORD2_NAV_OP_01));
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);

  expect_e5_recorded_only(orchestrator, result, before);
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::QUARANTINED);
  EXPECT_EQ(vehicle->quarantine_op_id, std::string(ORD2_NAV_OP_01));
  // 两个订单的代次都不变
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::CANCELED);
  EXPECT_EQ(order2.timer_generation, 3);
}

// ---------- 解除隔离请求的操作号核对（04 第 3.4 节） ----------

namespace
{

// 布置“robot1 第二次被隔离”：ORD-000001 取消超时，robot1 隔离，记 01；01 的导航终结结果到达，
// 按 V04（E5）解除，收尾轮询把排队的订单 2 分给 robot1；订单 2 取消超时（T24），
// robot1 再次隔离，记 ORD-000002-01-NAV_SOURCE。订单 1、订单 2 都是 CANCELED。
void setup_quarantined_twice(Orchestrator & orchestrator)
{
  ASSERT_NO_FATAL_FAILURE(setup_quarantined_with_queued_order(orchestrator));
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);  // V04（E5），订单 2 分给 robot1
  ASSERT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000002"));
  send_cancel(orchestrator, "ORD-000002");                  // T08
  send_timer(orchestrator, ORD2_CANCEL_TIMER_ID, 2);        // T24
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  ASSERT_EQ(vehicle->state, VehicleState::QUARANTINED);
  ASSERT_EQ(vehicle->quarantine_op_id, std::string(ORD2_NAV_OP_01));
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::CANCELED);
}

// 布置“robot1 隔离，另一台车和排队订单让轮询有事可做”：robot2 可用，订单 2（C->D）排队，
// 挡住它的只有 robot2 的就绪标志（布置时未就绪，最后不经 handle 设为就绪）。
// 只要某次处理之后做了收尾轮询，订单 2 就会被分给 robot2。
void setup_quarantined_with_dispatchable_order(Orchestrator & orchestrator)
{
  ASSERT_NO_FATAL_FAILURE(setup_one_dispatched_order(orchestrator));
  ASSERT_NO_FATAL_FAILURE(setup_spare_vehicle_and_queued_order(orchestrator));
  send_cancel(orchestrator, "ORD-000001");
  send_timer(orchestrator, CANCEL_TIMER_ID, 2);  // T24
  ASSERT_NO_FATAL_FAILURE(arm_spare_vehicle(orchestrator));
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  ASSERT_EQ(vehicle->state, VehicleState::QUARANTINED);
  ASSERT_EQ(vehicle->quarantine_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
}

// 操作号不一致被拒的约定（04 第 3.4 节），不含收尾调度的效果：
// 应答被拒、原因 QUARANTINE_OP_MISMATCH、不带订单号；车辆仍是 QUARANTINED，
// 隔离操作号为 expected_op_id；
// 状态描述前后相同（订单、操作、持有关系、代次都不变）；变更集只有一条事件记录，
// 不关联订单（订单号和前后状态都为空），trigger_op_id 为空，触发源 ReleaseAmrRequested，
// 原因逐字等于 expected_reason；没有报警、没有命令；变更集中没有订单、操作、持有关系、
// 车辆的变更，next_order_seq 没有变更；不是程序错误。
void expect_release_op_mismatch_rejected(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before,
  const std::string & expected_op_id, const std::string & expected_reason)
{
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::QUARANTINE_OP_MISMATCH);
  EXPECT_FALSE(result.reply->order_id.has_value());

  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::QUARANTINED);
  EXPECT_EQ(vehicle->quarantine_op_id, expected_op_id);
  EXPECT_EQ(describe_state(orchestrator), before);

  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_FALSE(record.order_id.has_value());
  EXPECT_FALSE(record.from_state.has_value());
  EXPECT_FALSE(record.to_state.has_value());
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_EQ(record.trigger, "ReleaseAmrRequested");
  EXPECT_EQ(record.reason, expected_reason);
  EXPECT_TRUE(result.commands.empty());
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.changes.next_order_seq.has_value());
  EXPECT_FALSE(result.program_error);
}

}  // namespace

TEST(ReleaseAmr, V04_OpIdMismatch_RejectedStaysQuarantined)
{
  // robot1 第二次隔离（本次记 ORD-000002-01-NAV_SOURCE）时，针对上一次隔离的旧请求、
  // 空串请求，以及与本次隔离操作号相近的三种字符串（同订单的其他操作号、少一个字符、
  // 末尾多一个空格）都被拒绝：必须整串相等才一致。车辆保持隔离，不会被收尾轮询分出去
  // （没有排队的订单，轮询无事可做）；被入口拒绝，不能被资源层拦下后误报为程序错误
  struct Case
  {
    const char * name;
    std::string requested_op_id;
    std::string requested_text;  // 写进记录原因的请求值
  };
  const Case cases[] = {
    {"旧操作号", NAV_OP_01, NAV_OP_01},
    {"空串", "", "（空）"},
    {"同订单的其他操作号", "ORD-000002-02-LOAD", "ORD-000002-02-LOAD"},
    {"少一个字符", "ORD-000002-01-NAV_SOURC", "ORD-000002-01-NAV_SOURC"},
    {"末尾多一个空格", "ORD-000002-01-NAV_SOURCE ", "ORD-000002-01-NAV_SOURCE "},
  };

  for (const Case & test_case : cases) {
    SCOPED_TRACE(std::string("子情形：") + test_case.name);
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_quarantined_twice(orchestrator));
    const std::string before = describe_state(orchestrator);

    const HandleResult result =
      send_release_amr(orchestrator, "robot1", test_case.requested_op_id, RELEASE_NOTE);

    expect_release_op_mismatch_rejected(
      orchestrator, result, before, ORD2_NAV_OP_01,
      "请求的隔离操作号不是车辆本次隔离的操作号，不解除：robot1（请求的操作号：" +
      test_case.requested_text + "，隔离操作号：" + ORD2_NAV_OP_01 + "）；备注：" + RELEASE_NOTE);
    // 恰好一条记录，没有任何命令（没有报警、没有分配）
    EXPECT_EQ(result.changes.events.size(), 1u);
    EXPECT_TRUE(result.commands.empty());
    EXPECT_TRUE(result.changes.orders.empty());
    EXPECT_TRUE(result.changes.operations.empty());
    EXPECT_FALSE(result.program_error);
    // 两个订单都保持终态、代次不变
    EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
    const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
    EXPECT_EQ(order2.state, OrderState::CANCELED);
    EXPECT_EQ(order2.timer_generation, 3);
    EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
  }
}

TEST(ReleaseAmr, V04_CheckOrder_UnknownAmrAndNotQuarantinedBeforeOpId)
{
  // 检查顺序：车辆存在 → 处于隔离 → 内核数据 → 操作号。请求带错的操作号时，
  // 车辆不存在、车辆不在隔离中仍报原有的原因，不报操作号不一致
  const std::string wrong_op_id = "ORD-000009-01-NAV_SOURCE";

  {
    SCOPED_TRACE("车辆不存在");
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_quarantined(orchestrator));
    const std::string before = describe_state(orchestrator);

    const HandleResult result =
      send_release_amr(orchestrator, "robot9", wrong_op_id, RELEASE_NOTE);

    expect_release_amr_not_found(orchestrator, result, before);
  }

  struct Case
  {
    const char * name;
    bool with_order;
  };
  const Case cases[] = {
    {"车辆为 AVAILABLE", false},
    {"车辆为 ASSIGNED", true},
  };
  for (const Case & test_case : cases) {
    SCOPED_TRACE(std::string("车辆不在隔离中：") + test_case.name);
    Orchestrator orchestrator;
    if (test_case.with_order) {
      ASSERT_NO_FATAL_FAILURE(setup_one_dispatched_order(orchestrator));
    } else {
      ASSERT_NO_FATAL_FAILURE(register_scheduling_devices(orchestrator));
      bring_up_all(orchestrator);
    }
    const std::string before = describe_state(orchestrator);

    const HandleResult result =
      send_release_amr(orchestrator, "robot1", wrong_op_id, RELEASE_NOTE);

    ASSERT_TRUE(result.reply.has_value());
    EXPECT_FALSE(result.reply->accepted);
    EXPECT_EQ(result.reply->reason, ReplyReason::AMR_NOT_QUARANTINED);
    EXPECT_EQ(describe_state(orchestrator), before);
    ASSERT_EQ(result.changes.events.size(), 1u);
    EXPECT_EQ(
      result.changes.events[0].reason,
      std::string("车辆不在隔离中，不解除：robot1；备注：") + RELEASE_NOTE);
    EXPECT_FALSE(result.changes.events[0].order_id.has_value());
    EXPECT_TRUE(result.commands.empty());
    EXPECT_FALSE(result.program_error);
  }
}

TEST(ReleaseAmr, V04_KernelQuarantineOpIdInvalid_ProgramErrorNotMismatchNoPoll)
{
  // 内核自己的隔离操作号有错：按程序错误处理，不当成请求的操作号不一致，不解除；
  // 也不执行收尾轮询，否则订单 2 会被分给 robot2（对照 V04_OpIdMismatch_RejectedStillDispatched）。
  // 请求带的是注入前的原操作号；“请求和记录都是空串”一例证明缺失的数据不会让空串比对通过
  struct Case
  {
    const char * name;
    std::optional<std::string> kernel_op_id;  // 注入的隔离操作号
    std::string requested_op_id;
  };
  const Case cases[] = {
    {"缺失", std::nullopt, NAV_OP_01},
    {"空串", std::string(), NAV_OP_01},
    {"请求和记录都是空串", std::string(), ""},
  };
  const std::string expected_detail = "隔离中的车辆没有隔离操作号：robot1";

  for (const Case & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_quarantined_with_dispatchable_order(orchestrator));
    OrchestratorTestAccess::set_vehicle_quarantine_op_id(
      orchestrator, "robot1", test_case.kernel_op_id);
    const std::string before = describe_state(orchestrator);

    const HandleResult result = handle_exempt_after_fault_injection(
      orchestrator, make_release_amr("robot1", test_case.requested_op_id, RELEASE_NOTE));

    // 应答、程序错误
    ASSERT_TRUE(result.reply.has_value());
    EXPECT_FALSE(result.reply->accepted);
    EXPECT_EQ(result.reply->reason, ReplyReason::INTERNAL_ERROR);
    EXPECT_TRUE(result.program_error);
    // 恰好一条记录、唯一的命令是报警：没有业务写入，也没有轮询产生的记录和命令
    ASSERT_EQ(result.changes.events.size(), 1u);
    EXPECT_EQ(result.changes.events[0].trigger, "ReleaseAmrRequested");
    EXPECT_FALSE(result.changes.events[0].order_id.has_value());
    EXPECT_EQ(result.changes.events[0].reason, "内部错误：" + expected_detail);
    ASSERT_EQ(result.commands.size(), 1u);
    const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
    ASSERT_NE(alarm, nullptr);
    EXPECT_EQ(alarm->reason, "ReleaseAmrRequested：内部错误：" + expected_detail);
    EXPECT_TRUE(result.changes.orders.empty());
    EXPECT_TRUE(result.changes.operations.empty());
    EXPECT_TRUE(result.changes.holdings.empty());
    EXPECT_TRUE(result.changes.vehicles.empty());
    // 车辆仍是隔离，隔离操作号保持注入的值；整体状态不变；订单 2 仍排队
    const auto vehicle = orchestrator.resources().find_vehicle("robot1");
    ASSERT_TRUE(vehicle.has_value());
    EXPECT_EQ(vehicle->state, VehicleState::QUARANTINED);
    EXPECT_EQ(vehicle->quarantine_op_id, test_case.kernel_op_id);
    EXPECT_EQ(describe_state(orchestrator), before);
    EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  }
}

TEST(Vehicle, V04_TwoQuarantines_OldOpIdRejectedNewAccepted)
{
  // 同一台车两次隔离：第一次记 ORD-000001-01-NAV_SOURCE，该导航的终结结果到达后按 V04（E5）解除，
  // 车分给订单 2，订单 2 取消超时后再次隔离，记 ORD-000002-01-NAV_SOURCE（两次的值不同）。
  // 带第一次操作号的解除请求被拒，带第二次操作号的被受理
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_quarantined_with_queued_order(orchestrator));
  const auto first = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(first.has_value());
  ASSERT_EQ(first->quarantine_op_id, std::string(NAV_OP_01));

  // 导航结果解除第一次隔离，订单 2 被分给 robot1
  const HandleResult by_nav = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);
  expect_order2_dispatched_after_release(orchestrator, by_nav);
  send_cancel(orchestrator, "ORD-000002");
  send_timer(orchestrator, ORD2_CANCEL_TIMER_ID, 2);  // T24
  const auto second = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(second.has_value());
  ASSERT_EQ(second->state, VehicleState::QUARANTINED);
  ASSERT_EQ(second->quarantine_op_id, std::string(ORD2_NAV_OP_01));
  ASSERT_NE(first->quarantine_op_id, second->quarantine_op_id);
  const std::string before = describe_state(orchestrator);

  // 旧操作号：被拒，车保持隔离
  const HandleResult rejected = send_release_amr(orchestrator, "robot1", NAV_OP_01, RELEASE_NOTE);
  expect_release_op_mismatch_rejected(
    orchestrator, rejected, before, ORD2_NAV_OP_01,
    std::string("请求的隔离操作号不是车辆本次隔离的操作号，不解除：robot1（请求的操作号：") +
    NAV_OP_01 + "，隔离操作号：" + ORD2_NAV_OP_01 + "）；备注：" + RELEASE_NOTE);

  // 新操作号：被受理，记录写明本次隔离的操作号
  const HandleResult accepted =
    send_release_amr(orchestrator, "robot1", ORD2_NAV_OP_01, RELEASE_NOTE);
  ASSERT_TRUE(accepted.reply.has_value());
  EXPECT_TRUE(accepted.reply->accepted);
  EXPECT_EQ(accepted.reply->reason, ReplyReason::NONE);
  expect_robot1_released(orchestrator);
  ASSERT_EQ(accepted.changes.events.size(), 1u);
  EXPECT_EQ(
    accepted.changes.events[0].reason,
    std::string("V04：操作员确认车辆已停止，车辆 robot1 解除隔离（隔离时记下的操作号：") +
    ORD2_NAV_OP_01 + "）；备注：" + RELEASE_NOTE);
  EXPECT_FALSE(accepted.program_error);
}

TEST(ReleaseAmr, V04_OpIdMismatch_RejectedStillDispatched)
{
  // 操作号不一致是业务拒绝，收尾轮询照常执行（04 第 6 节）：
  // 同一次处理中，排队的订单 2 被分给另一台可用的车 robot2；被拒的 robot1 仍隔离
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_quarantined_with_dispatchable_order(orchestrator));
  const std::string wrong_op_id = "ORD-000009-01-NAV_SOURCE";

  const HandleResult result = send_release_amr(orchestrator, "robot1", wrong_op_id, RELEASE_NOTE);

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::QUARANTINE_OP_MISMATCH);
  // 原请求的记录在前，T03 记录在后
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].trigger, "ReleaseAmrRequested");
  EXPECT_FALSE(result.changes.events[0].order_id.has_value());
  EXPECT_EQ(
    result.changes.events[0].reason,
    std::string("请求的隔离操作号不是车辆本次隔离的操作号，不解除：robot1（请求的操作号：") +
    wrong_op_id + "，隔离操作号：" + NAV_OP_01 + "）；备注：" + RELEASE_NOTE);
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.events[1].from_state, OrderState::QUEUED);
  EXPECT_EQ(result.changes.events[1].to_state, OrderState::TO_SOURCE);
  // 唯一的命令属于订单 2，发给 robot2
  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, ORD2_NAV_OP_01);
  EXPECT_EQ(nav->amr_id, "robot2");
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order2.amr_id, std::string("robot2"));
  // 被拒的车仍隔离，隔离操作号不变，也没有持有者
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::QUARANTINED);
  EXPECT_EQ(vehicle->quarantine_op_id, std::string(NAV_OP_01));
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(ReleaseAmr, V04_ResendAcceptedRequest_NotQuarantinedThenOpIdMismatch)
{
  // 被受理的请求再次提交（保存并重用同一个事件对象）：车辆已不在隔离中，得到 AMR_NOT_QUARANTINED；
  // 之后同一辆车因订单 2 再次被隔离，同一个旧事件再次提交，得到 QUARANTINE_OP_MISMATCH
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_quarantined(orchestrator));
  const ReleaseAmrRequested saved = make_release_amr("robot1", NAV_OP_01, RELEASE_NOTE);

  const HandleResult first = handle_and_check(orchestrator, saved);
  ASSERT_TRUE(first.reply.has_value());
  ASSERT_TRUE(first.reply->accepted);
  expect_robot1_released(orchestrator);

  // 第一次重发：车辆是 AVAILABLE
  const HandleResult second = handle_and_check(orchestrator, saved);
  ASSERT_TRUE(second.reply.has_value());
  EXPECT_FALSE(second.reply->accepted);
  EXPECT_EQ(second.reply->reason, ReplyReason::AMR_NOT_QUARANTINED);
  expect_robot1_released(orchestrator);

  // robot1 分给订单 2（C->D），订单 2 取消超时，再次隔离
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  ASSERT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000002"));
  send_cancel(orchestrator, "ORD-000002");
  send_timer(orchestrator, ORD2_CANCEL_TIMER_ID, 2);  // T24
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  ASSERT_EQ(vehicle->state, VehicleState::QUARANTINED);
  ASSERT_EQ(vehicle->quarantine_op_id, std::string(ORD2_NAV_OP_01));
  const std::string before = describe_state(orchestrator);

  // 第二次重发：车辆又在隔离中，但操作号是旧的
  const HandleResult third = handle_and_check(orchestrator, saved);
  expect_release_op_mismatch_rejected(
    orchestrator, third, before, ORD2_NAV_OP_01,
    std::string("请求的隔离操作号不是车辆本次隔离的操作号，不解除：robot1（请求的操作号：") +
    NAV_OP_01 + "，隔离操作号：" + ORD2_NAV_OP_01 + "）；备注：" + RELEASE_NOTE);
}

TEST(HandleResult, V04_ReplyReasonText_MatchesInterface)
{
  // 05 ReleaseAmr.srv 中 reason 的示例原文
  EXPECT_EQ(reply_reason_text(ReplyReason::AMR_NOT_FOUND), "车辆不存在");
  EXPECT_EQ(reply_reason_text(ReplyReason::AMR_NOT_QUARANTINED), "车辆不在隔离中");
  // 04 第 3.4 节：操作号不一致的拒绝原因
  EXPECT_EQ(
    reply_reason_text(ReplyReason::QUARANTINE_OP_MISMATCH),
    "请求的隔离操作号不是车辆本次隔离的操作号");
}

// ---------- E5：装卸结果不解除隔离 ----------

namespace
{

HandleResult send_station_result(
  Orchestrator & orchestrator, const std::string & op_id, StationResultCode code)
{
  StationFinished event;
  event.op_id = op_id;
  event.code = code;
  return handle_and_check(orchestrator, event);
}

}  // namespace

TEST(EventValidity, E5_StationResultWithQuarantineOpId_StaysQuarantined)
{
  // E5 的例外只对导航终结结果：即使操作号正是本次隔离记下的 01，装卸结果也只记录，不解除隔离
  Orchestrator orchestrator;
  setup_quarantined(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, NAV_OP_01, StationResultCode::SUCCEEDED);

  // 只记录：状态不变，不写任何表，不报警
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::CANCELED);
  EXPECT_EQ(record.to_state, OrderState::CANCELED);
  EXPECT_EQ(record.trigger, "StationFinished");
  EXPECT_NE(record.reason.find("E5"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_EQ(record.reason.find("V04"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);

  // robot1 仍隔离，记下的操作号仍是 01；原订单代次不变
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::QUARANTINED);
  EXPECT_EQ(vehicle->quarantine_op_id, std::string(NAV_OP_01));
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELED);
  EXPECT_EQ(order.timer_generation, 3);
}

// ---------- 装货退避到期后重发（T11） ----------

namespace
{

constexpr char LOAD_OP_02[] = "ORD-000001-02-LOAD";
constexpr char LOAD_OP_03[] = "ORD-000001-03-LOAD";

// 布置“装货等待重试”：S+1，01 导航成功（T05，代次 2），02 被拒（T11，代次仍为 2）。
// 已发出 StartTimer{backoff-ORD-000001, 2, 2}。
void setup_load_waiting_retry(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);
  StationFinished event;
  event.op_id = LOAD_OP_02;
  event.code = StationResultCode::REJECTED;
  handle_and_check(orchestrator, event);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(order.state, OrderState::LOADING);
  ASSERT_EQ(order.timer_generation, 2);
}

}  // namespace

TEST(Timer, T11_BackoffFired_LoadReissuedNewOpId)
{
  Orchestrator orchestrator;
  setup_load_waiting_retry(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 2);

  // 订单：仍为 LOADING，代次 2 -> 3，当前操作 03
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.active_op_id, std::string(LOAD_OP_03));
  EXPECT_EQ(order.next_op_seq, 4);

  // 新操作 03：LOAD，设备是取货站，第 1 轮第 2 次；02 不变
  const Operation reissued = find_operation_or_fail(orchestrator, LOAD_OP_03);
  EXPECT_EQ(reissued.op_type, OpType::LOAD);
  EXPECT_EQ(reissued.device_id, "STATION_A");
  EXPECT_EQ(reissued.round, 1);
  EXPECT_EQ(reissued.attempt, 2);
  EXPECT_EQ(reissued.status, OperationStatus::ISSUED);
  EXPECT_FALSE(reissued.terminal_result.has_value());
  const Operation failed = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(failed.status, OperationStatus::FAILED);
  EXPECT_EQ(failed.terminal_result, TerminalResult::REJECTED);
  EXPECT_EQ(result.changes.operations.size(), 1u);

  // 只有一条命令：SendStationOp{03, STATION_A, robot1, LOAD, CARGO-01}
  ASSERT_EQ(result.commands.size(), 1u);
  const SendStationOp * station_op = std::get_if<SendStationOp>(&result.commands[0]);
  ASSERT_NE(station_op, nullptr);
  EXPECT_EQ(station_op->op_id, LOAD_OP_03);
  EXPECT_EQ(station_op->station_id, "STATION_A");
  EXPECT_EQ(station_op->amr_id, "robot1");
  EXPECT_EQ(station_op->op_type, OpType::LOAD);
  EXPECT_EQ(station_op->cargo_id, "CARGO-01");

  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "TimerFired");
  EXPECT_EQ(result.changes.events[0].reason.find("过期"), std::string::npos);
  EXPECT_FALSE(result.program_error);
}

TEST(EventValidity, E3_SameLoadBackoffTimerTwice_SecondStale)
{
  Orchestrator orchestrator;
  setup_load_waiting_retry(orchestrator);
  send_timer(orchestrator, BACKOFF_TIMER_ID, 2);  // 第一次：重发 03，代次 2 -> 3
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
  const std::string before = describe_state(orchestrator);

  // 第二次：仍带代次 2，与当前代次 3 不同
  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 2);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "过期", false);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.active_op_id, std::string(LOAD_OP_03));
}

// ---------- 去放货站途中的取消超时（M1 中没有对应的转移） ----------

TEST(DeviceResult, Illegal_CancelTimeoutInToDest_RecordedAlarmedNotProgramError)
{
  // 到 TO_DEST（代次 3）：代次相符的取消超时。M1 中转移表没有这一行（T28 属于 M4），
  // 记录并报警，不是程序错误，不改任何状态
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);                // T05
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);  // T10
  const Order to_dest = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(to_dest.state, OrderState::TO_DEST);
  ASSERT_EQ(to_dest.timer_generation, 3);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_timer(orchestrator, CANCEL_TIMER_ID, 3);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "转移表中没有这一行", true);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_DEST);
  EXPECT_EQ(order.timer_generation, 3);
  // 车辆没有被隔离，去放货站的导航仍在执行
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_FALSE(vehicle->quarantine_op_id.has_value());
  EXPECT_EQ(
    find_operation_or_fail(orchestrator, "ORD-000001-03-NAV_DEST").status,
    OperationStatus::ISSUED);
}

// ---------- 去放货站的导航退避到期后重发（T15） ----------

namespace
{

constexpr char NAV_DEST_OP_03[] = "ORD-000001-03-NAV_DEST";
constexpr char NAV_DEST_OP_04[] = "ORD-000001-04-NAV_DEST";

// 布置“去放货站等待重试”：到 TO_DEST（T05、T10，代次 3），03 导航失败（T15，代次仍为 3）。
// 已发出 StartTimer{backoff-ORD-000001, 2, 3}。
void setup_nav_dest_waiting_retry(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);
  const HandleResult failed = send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::FAILED);
  ASSERT_EQ(failed.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&failed.commands[0]);
  ASSERT_NE(timer, nullptr);
  ASSERT_EQ(timer->timer_id, BACKOFF_TIMER_ID);
  ASSERT_EQ(timer->generation, 3);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(order.state, OrderState::TO_DEST);
  ASSERT_EQ(order.timer_generation, 3);
  ASSERT_EQ(order.active_op_id, std::string(NAV_DEST_OP_03));
  ASSERT_EQ(find_operation_or_fail(orchestrator, NAV_DEST_OP_03).status, OperationStatus::FAILED);
}

}  // namespace

TEST(Timer, T15_BackoffFired_NavDestReissued)
{
  Orchestrator orchestrator;
  setup_nav_dest_waiting_retry(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 3);

  // 订单：仍为 TO_DEST，代次 3 -> 4，当前操作 04
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_DEST);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.active_op_id, std::string(NAV_DEST_OP_04));
  EXPECT_EQ(order.next_op_seq, 5);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 4);

  // 新操作 04：NAV_DEST，由 robot1 执行，第 1 轮第 2 次，ISSUED，还没有终结结果；03 不变
  const Operation reissued = find_operation_or_fail(orchestrator, NAV_DEST_OP_04);
  EXPECT_EQ(reissued.op_type, OpType::NAV_DEST);
  EXPECT_EQ(reissued.device_id, "robot1");
  EXPECT_EQ(reissued.round, 1);
  EXPECT_EQ(reissued.attempt, 2);
  EXPECT_EQ(reissued.status, OperationStatus::ISSUED);
  EXPECT_FALSE(reissued.terminal_result.has_value());
  const Operation failed = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(failed.status, OperationStatus::FAILED);
  EXPECT_EQ(failed.terminal_result, TerminalResult::FAILED);
  EXPECT_EQ(result.changes.operations.size(), 1u);
  EXPECT_EQ(result.changes.operations.count(NAV_DEST_OP_04), 1u);

  // 只有一条命令：SendNav{04, robot1, STATION_B}
  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, NAV_DEST_OP_04);
  EXPECT_EQ(nav->amr_id, "robot1");
  EXPECT_EQ(nav->target, "STATION_B");

  // 被接受（不是过期），资源不变
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "TimerFired");
  EXPECT_EQ(result.changes.events[0].reason.find("过期"), std::string::npos);
  EXPECT_FALSE(result.changes.events[0].trigger_op_id.has_value());
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(EventValidity, E3_SameNavDestBackoffTimerTwice_SecondStale)
{
  Orchestrator orchestrator;
  setup_nav_dest_waiting_retry(orchestrator);

  // 第一次：重发 04，代次 3 -> 4
  const HandleResult first = send_timer(orchestrator, BACKOFF_TIMER_ID, 3);
  const SendNav * nav = only_send_nav(first);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, NAV_DEST_OP_04);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 4);
  const std::string before = describe_state(orchestrator);

  // 第二次：仍带代次 3，与当前代次 4 不同
  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 3);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "过期", false);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.active_op_id, std::string(NAV_DEST_OP_04));
  EXPECT_FALSE(orchestrator.find_operation("ORD-000001-05-NAV_DEST").has_value());
}

// ---------- 卸货退避到期后重发（T18） ----------

namespace
{

constexpr char UNLOAD_OP_04[] = "ORD-000001-04-UNLOAD";
constexpr char UNLOAD_OP_05[] = "ORD-000001-05-UNLOAD";

// 布置“卸货等待重试”：到 UNLOADING（T05、T10、T14，代次 4），04 被拒（T18，代次仍为 4）。
// 已发出 StartTimer{backoff-ORD-000001, 2, 4}。
void setup_unload_waiting_retry(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);
  send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::SUCCEEDED);
  const HandleResult rejected =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::REJECTED);
  ASSERT_EQ(rejected.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&rejected.commands[0]);
  ASSERT_NE(timer, nullptr);
  ASSERT_EQ(timer->timer_id, BACKOFF_TIMER_ID);
  ASSERT_EQ(timer->generation, 4);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(order.state, OrderState::UNLOADING);
  ASSERT_EQ(order.timer_generation, 4);
  ASSERT_EQ(order.active_op_id, std::string(UNLOAD_OP_04));
  ASSERT_EQ(find_operation_or_fail(orchestrator, UNLOAD_OP_04).status, OperationStatus::FAILED);
}

}  // namespace

TEST(Timer, T18_BackoffFired_UnloadReissued)
{
  Orchestrator orchestrator;
  setup_unload_waiting_retry(orchestrator);

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 4);

  // 订单：仍为 UNLOADING，代次 4 -> 5，当前操作 05
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::UNLOADING);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.active_op_id, std::string(UNLOAD_OP_05));
  EXPECT_EQ(order.next_op_seq, 6);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 5);

  // 新操作 05：UNLOAD，设备是放货站，第 1 轮第 2 次，ISSUED；04 不变
  const Operation reissued = find_operation_or_fail(orchestrator, UNLOAD_OP_05);
  EXPECT_EQ(reissued.op_type, OpType::UNLOAD);
  EXPECT_EQ(reissued.device_id, "STATION_B");
  EXPECT_EQ(reissued.round, 1);
  EXPECT_EQ(reissued.attempt, 2);
  EXPECT_EQ(reissued.status, OperationStatus::ISSUED);
  EXPECT_FALSE(reissued.terminal_result.has_value());
  const Operation failed = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  EXPECT_EQ(failed.status, OperationStatus::FAILED);
  EXPECT_EQ(failed.terminal_result, TerminalResult::REJECTED);
  EXPECT_EQ(result.changes.operations.size(), 1u);
  EXPECT_EQ(result.changes.operations.count(UNLOAD_OP_05), 1u);

  // 只有一条命令：SendStationOp{05, STATION_B, robot1, UNLOAD, CARGO-01}
  ASSERT_EQ(result.commands.size(), 1u);
  const SendStationOp * station_op = std::get_if<SendStationOp>(&result.commands[0]);
  ASSERT_NE(station_op, nullptr);
  EXPECT_EQ(station_op->op_id, UNLOAD_OP_05);
  EXPECT_EQ(station_op->station_id, "STATION_B");
  EXPECT_EQ(station_op->amr_id, "robot1");
  EXPECT_EQ(station_op->op_type, OpType::UNLOAD);
  EXPECT_EQ(station_op->cargo_id, "CARGO-01");

  // 被接受（不是过期），资源不变
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "TimerFired");
  EXPECT_EQ(result.changes.events[0].reason.find("过期"), std::string::npos);
  EXPECT_FALSE(result.changes.events[0].trigger_op_id.has_value());
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(EventValidity, E3_SameUnloadBackoffTimerTwice_SecondStale)
{
  Orchestrator orchestrator;
  setup_unload_waiting_retry(orchestrator);

  // 第一次：重发 05，代次 4 -> 5
  const HandleResult first = send_timer(orchestrator, BACKOFF_TIMER_ID, 4);
  ASSERT_EQ(first.commands.size(), 1u);
  const SendStationOp * station_op = std::get_if<SendStationOp>(&first.commands[0]);
  ASSERT_NE(station_op, nullptr);
  EXPECT_EQ(station_op->op_id, UNLOAD_OP_05);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 5);
  const std::string before = describe_state(orchestrator);

  // 第二次：仍带代次 4，与当前代次 5 不同
  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 4);

  expect_timer_recorded_only(
    orchestrator, result, before, std::string("ORD-000001"), "过期", false);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.active_op_id, std::string(UNLOAD_OP_05));
  EXPECT_FALSE(orchestrator.find_operation("ORD-000001-06-UNLOAD").has_value());
}
