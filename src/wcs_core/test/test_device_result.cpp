// 设备结果的测试：导航结果的入口校验、有效性过滤（E1、E2、E5）、
// 转移表中没有的结果（ILLEGAL 不算接受终结结果），去取货站的导航（T05、T06、T07、T30），
// 以及取消中收到导航结果（T09）和资源释放后的收尾调度（Q26）；
// 装卸结果：无法识别的结果码按 FAULT 处理（09 第 2.5 节）、装货的结果（T10 成功、
// T11 被拒或失败后重试、T12 尝试用尽、T13 FAULT 转人工核验）、转人工之后的 E2，
// 以及结果与当前操作类型不符（ILLEGAL）；去放货站的导航（T14 成功、T15 失败后重试、
// T16 尝试用尽、T31 被取消，都转人工核验）；
// 卸货成功与完整主线（T17）、卸货被拒、失败与 FAULT（T18、T19）；
// 装卸结果码的取值范围，以及装卸结果的设备说明写入原因、最近错误和报警。
// 每个转移测试都断言代次（E3、Q29）。程序错误的测试借助 OrchestratorTestAccess 构造内部不一致。

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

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

// ORD-000001 被调度后的第一个操作，以及 T05 之后的装货操作
constexpr char NAV_OP_01[] = "ORD-000001-01-NAV_SOURCE";
constexpr char LOAD_OP_02[] = "ORD-000001-02-LOAD";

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

NavFinished make_nav_result(const std::string & op_id, NavResult nav_result)
{
  NavFinished event;
  event.op_id = op_id;
  event.result = nav_result;
  return event;
}

HandleResult send_nav_result(
  Orchestrator & orchestrator, const std::string & op_id, NavResult nav_result)
{
  return handle_and_check(orchestrator, make_nav_result(op_id, nav_result));
}

// 带设备说明（NavFinished::reason）的导航结果，用来核对说明是否进入原因和最近错误。
HandleResult send_nav_result_with_note(
  Orchestrator & orchestrator, const std::string & op_id, NavResult nav_result,
  const std::string & device_note)
{
  NavFinished event = make_nav_result(op_id, nav_result);
  event.reason = device_note;
  return handle_and_check(orchestrator, event);
}

HandleResult send_cancel(Orchestrator & orchestrator, const std::string & order_id)
{
  CancelRequested event;
  event.order_id = order_id;
  return handle_and_check(orchestrator, event);
}

StationFinished make_station_result(const std::string & op_id, StationResultCode code)
{
  StationFinished event;
  event.op_id = op_id;
  event.code = code;
  return event;
}

HandleResult send_station_result(
  Orchestrator & orchestrator, const std::string & op_id, StationResultCode code)
{
  return handle_and_check(orchestrator, make_station_result(op_id, code));
}

// 带设备说明（StationFinished::detail）的装卸结果，用来核对说明是否进入原因和最近错误。
HandleResult send_station_result_with_note(
  Orchestrator & orchestrator, const std::string & op_id, StationResultCode code,
  const std::string & device_note)
{
  StationFinished event = make_station_result(op_id, code);
  event.detail = device_note;
  return handle_and_check(orchestrator, event);
}

// 结果里恰好一条命令且是报警时，返回报警的原因全文。不是时让测试失败，并返回空串。
std::string only_alarm_reason_or_fail(const HandleResult & result)
{
  const RaiseAlarm * alarm = nullptr;
  if (result.commands.size() == 1u) {
    alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  }
  if (alarm == nullptr) {
    ADD_FAILURE() << "结果里没有恰好一条 RaiseAlarm 命令";
    return "";
  }
  return alarm->reason;
}

// 装卸结果码 99（不是合法取值）时，记录和报警的原因末尾追加的文字（04 第 3.1 节）。
// 测试用 99 作为非法结果码，取值写进文字里。
constexpr char INVALID_CODE_99_NOTE[] = "；结果码不是合法取值（取值：99），按 FAULT 参与判断";

// text 是否以 suffix 结尾。C++17 的 std::string 没有 ends_with，这里自己写。
bool ends_with(const std::string & text, const std::string & suffix)
{
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// part 在 text 中出现了几次（不重叠计数）。part 为空时返回 0，避免死循环。
int count_occurrences(const std::string & text, const std::string & part)
{
  if (part.empty()) {
    return 0;
  }
  int count = 0;
  std::size_t position = text.find(part);
  while (position != std::string::npos) {
    ++count;
    position = text.find(part, position + part.size());
  }
  return count;
}

// 布置“到 LOADING”：S+1，再收到 01 导航成功（T05）。ORD-000001 为 LOADING，代次 2，
// 当前操作 02（LOAD，ISSUED，没有终结结果）。
void setup_loading(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  ASSERT_EQ(order->state, OrderState::LOADING);
  ASSERT_EQ(order->active_op_id, std::string(LOAD_OP_02));
  ASSERT_EQ(order->timer_generation, 2);
}

// 布置 NR-L：到 LOADING，再收到 02 返回 FAULT（T13）。ORD-000001 为 NEEDS_RECONCILIATION，代次 3，
// 02 为 UNDETERMINED、终结结果为 FAULT。
void setup_needs_reconciliation_after_load_fault(Orchestrator & orchestrator)
{
  setup_loading(orchestrator);
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAULT);
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  ASSERT_EQ(order->state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(order->timer_generation, 3);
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

bool has_send_station_op(const HandleResult & result)
{
  for (const Command & command : result.commands) {
    if (std::get_if<SendStationOp>(&command) != nullptr) {
      return true;
    }
  }
  return false;
}

// 只记录、不改状态的约定（E1、E2、E5、ILLEGAL、非法结果值）：状态描述前后相同；
// 不写订单、操作、资源、车辆；恰好一条事件记录，触发源为 trigger，原因含 reason_part；
// expect_alarm 为 true 时唯一的命令是报警，它关联记录的订单，原因是“触发源：记录原因”，
// 否则没有任何命令；没有应答；不是程序错误。
// trigger 默认是导航结果；装卸结果的测试传 "StationFinished"。
void expect_recorded_only(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before,
  const std::string & reason_part, bool expect_alarm,
  const std::string & trigger = "NavFinished")
{
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, trigger);
  EXPECT_NE(result.changes.events[0].reason.find(reason_part), std::string::npos)
    << "实际原因：" << result.changes.events[0].reason;
  EXPECT_FALSE(result.changes.events[0].trigger_op_id.has_value());
  if (expect_alarm) {
    ASSERT_EQ(result.commands.size(), 1u);
    const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
    ASSERT_NE(alarm, nullptr);
    // 报警和记录说的是同一件事：关联同一订单（没有订单时为空串），原因是“触发源：记录原因”。
    // 只看有没有报警时，报警丢了订单号或原因也发现不了，人工核查就无从下手
    const EventRecord & record = result.changes.events[0];
    EXPECT_EQ(alarm->order_id, record.order_id.value_or(""));
    EXPECT_EQ(alarm->reason, trigger + "：" + record.reason);
  } else {
    EXPECT_TRUE(result.commands.empty());
  }
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

// 导航结果发现内核自身不一致、什么都没写的约定：
// program_error 为 true；没有应答；一条事件记录、一条报警，没有 SendStationOp 或其他命令；
// 不写订单、操作、资源、车辆，状态描述前后相同；订单状态、代次不变；
// 01 仍为 ISSUED、没有 terminal_result；robot1 仍为 ASSIGNED、归 ORD-000001。
void expect_program_error_nothing_written(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before,
  OrderState expected_state, int expected_generation)
{
  EXPECT_TRUE(result.program_error);
  EXPECT_FALSE(result.reply.has_value());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
  EXPECT_FALSE(has_send_station_op(result));
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, expected_state);
  EXPECT_EQ(order.timer_generation, expected_generation);
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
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

// T13 已执行的约定（到 LOADING 之后收到 02 的 FAULT 或无法识别的结果码）：
// 订单为 NEEDS_RECONCILIATION，代次 2 -> 3，货物位置 UNKNOWN，当前操作仍是 02，
// changes.orders 相同；
// 02 为 UNDETERMINED、终结结果 FAULT，changes.operations 相同；三项资源仍归 ORD-000001，
// robot1 仍为 ASSIGNED，holdings、vehicles 都不写；一条记录 LOADING -> NEEDS_RECONCILIATION，
// 触发源 StationFinished，不带 trigger_op_id；唯一的命令是关联 ORD-000001 的报警（没有设备命令、
// 没有 StartTimer）；没有应答；不是程序错误。
void expect_t13_applied(const Orchestrator & orchestrator, const HandleResult & result)
{
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.cargo_location, CargoLocation::UNKNOWN);
  EXPECT_EQ(order.active_op_id, std::string(LOAD_OP_02));
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 3);

  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::UNDETERMINED);
  EXPECT_EQ(load.terminal_result, TerminalResult::FAULT);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  ASSERT_EQ(result.changes.operations.count(LOAD_OP_02), 1u);
  EXPECT_EQ(result.changes.operations.at(LOAD_OP_02).status, OperationStatus::UNDETERMINED);

  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  EXPECT_FALSE(result.changes.events[0].trigger_op_id.has_value());

  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, "ORD-000001");
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

}  // namespace

// ---------- T05：到达取货站，下发装货 ----------

TEST(NavResult, T05_NavSourceSucceeded_LoadingAndLoadIssued)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);

  // 订单：LOADING，代次 1 -> 2（状态和当前操作号同时变化，只加一），当前操作 02
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.active_op_id, std::string(LOAD_OP_02));
  EXPECT_EQ(order.next_op_seq, 3);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::LOADING);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 2);

  // 01：SUCCEEDED，记下终结结果
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::SUCCEEDED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::SUCCEEDED);

  // 02：LOAD，在取货站 A，第 1 轮第 1 次，ISSUED，还没有终结结果
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.order_id, "ORD-000001");
  EXPECT_EQ(load.op_type, OpType::LOAD);
  EXPECT_EQ(load.device_id, "STATION_A");
  EXPECT_EQ(load.round, 1);
  EXPECT_EQ(load.attempt, 1);
  EXPECT_EQ(load.status, OperationStatus::ISSUED);
  EXPECT_FALSE(load.terminal_result.has_value());
  EXPECT_EQ(result.changes.operations.count(NAV_OP_01), 1u);
  EXPECT_EQ(result.changes.operations.count(LOAD_OP_02), 1u);

  // 只有一条命令：SendStationOp{02, STATION_A, robot1, LOAD, CARGO-01}
  ASSERT_EQ(result.commands.size(), 1u);
  const SendStationOp * station_op = std::get_if<SendStationOp>(&result.commands[0]);
  ASSERT_NE(station_op, nullptr);
  EXPECT_EQ(station_op->op_id, LOAD_OP_02);
  EXPECT_EQ(station_op->station_id, "STATION_A");
  EXPECT_EQ(station_op->amr_id, "robot1");
  EXPECT_EQ(station_op->op_type, OpType::LOAD);
  EXPECT_EQ(station_op->cargo_id, "CARGO-01");

  // 资源不变：取货站到 T10 才释放
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(NavResult, T05_RecordCarriesTriggerOpId)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);

  // I4：成功推进类转移的记录引用触发它的操作号
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(record.to_state, OrderState::LOADING);
  EXPECT_EQ(record.trigger, "NavFinished");
  EXPECT_EQ(record.trigger_op_id, std::string(NAV_OP_01));
}

// ---------- T06：导航失败，本轮还有尝试次数 ----------

TEST(NavResult, T06_NavSourceFailedAttemptsLeft_WaitingRetryTimerStarted)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);

  // 订单：仍为 TO_SOURCE，代次仍为 1，当前操作号仍是 01（等待重试，Q29）
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  EXPECT_EQ(order.next_op_seq, 2);
  // 只改了最近错误，订单照样进入 changes.orders；那里的状态、当前操作号、代次与内存相同，都没变
  // （04 第 2 节“最近错误”）。结果没带设备说明，原因末尾不加“；设备说明：”
  EXPECT_TRUE(
    last_error_written(orchestrator, result, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  const Order & changed = result.changes.orders.at("ORD-000001");
  EXPECT_EQ(changed.state, OrderState::TO_SOURCE);
  EXPECT_EQ(changed.active_op_id, std::string(NAV_OP_01));
  EXPECT_EQ(changed.timer_generation, 1);
  EXPECT_EQ(result.changes.events.at(0).reason.find("；设备说明："), std::string::npos);

  // 01：FAILED，终结结果 FAILED
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::FAILED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::FAILED);
  ASSERT_EQ(result.changes.operations.count(NAV_OP_01), 1u);
  EXPECT_EQ(result.changes.operations.at(NAV_OP_01).status, OperationStatus::FAILED);

  // 只有一条命令：StartTimer{backoff-ORD-000001, 2, 1}，带当前代次
  ASSERT_EQ(result.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&result.commands[0]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->timer_id, "backoff-ORD-000001");
  EXPECT_EQ(timer->duration_sec, 2);
  EXPECT_EQ(timer->generation, 1);

  // 一条前后状态相同的记录，不带 trigger_op_id（不是成功推进）
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(record.to_state, OrderState::TO_SOURCE);
  EXPECT_FALSE(record.trigger_op_id.has_value());

  // 资源不变
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.program_error);
}

TEST(NavResult, T06_ConfiguredBackoff_UsedInStartTimer)
{
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_backoff_sec = 5;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_one_dispatched_order(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);

  ASSERT_EQ(result.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&result.commands[0]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->duration_sec, 5);
  EXPECT_EQ(timer->generation, 1);
}

TEST(NavResult, T06_WithDeviceNote_NoteAppendedToReasonAndLastError)
{
  // 设备说明原文照搬，不截断、不过滤（04 第 2 节“最近错误”）：含空格和中英文标点也原样保留
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);

  const HandleResult result = send_nav_result_with_note(
    orchestrator, NAV_OP_01, NavResult::FAILED, "planner: no valid path（路径被货架挡住）");

  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T06：去取货站的导航失败，等待重试；设备说明：planner: no valid path（路径被货架挡住）"));
  // 写入说明不改变等待重试的其他行为：状态、当前操作号、代次不变，照常启动退避定时器
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  EXPECT_EQ(order.timer_generation, 1);
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<StartTimer>(&result.commands[0]), nullptr);
}

TEST(NavResult, T06_RepeatedWithSameReason_OrderInChangesGenerationUnchanged)
{
  // 原因相同的连续失败：T06 -> 退避重发 -> 新操作 T06。第二次 T06 的最近错误与原值相同，
  // 订单仍要进入变更集（04 第 2 节“最近错误”）；代次只在重发那次加一（E3）。
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string t06_reason = "T06：去取货站的导航失败，等待重试";

  const HandleResult first = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);
  ASSERT_TRUE(last_error_written(orchestrator, first, "ORD-000001", t06_reason));
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 1);

  TimerFired backoff;
  backoff.timer_id = "backoff-ORD-000001";
  backoff.generation = 1;
  const HandleResult reissue = handle_and_check(orchestrator, backoff);
  // 重发：当前操作号换成 02，代次 1 -> 2；最近错误不变
  EXPECT_TRUE(last_error_kept(orchestrator, reissue, "ORD-000001", t06_reason));
  const Order reissued = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(reissued.active_op_id, std::string("ORD-000001-02-NAV_SOURCE"));
  EXPECT_EQ(reissued.timer_generation, 2);

  const HandleResult second =
    send_nav_result(orchestrator, "ORD-000001-02-NAV_SOURCE", NavResult::FAILED);
  EXPECT_TRUE(last_error_written(orchestrator, second, "ORD-000001", t06_reason));
  // 第二次处理代次不变，变更集中的订单也是代次 2
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  ASSERT_EQ(second.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(second.changes.orders.at("ORD-000001").timer_generation, 2);
  ASSERT_EQ(second.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&second.commands[0]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->generation, 2);
}

// ---------- T07：导航失败，本轮尝试用尽 ----------

TEST(NavResult, T07_NavSourceFailedExhausted_FailedAllReleased)
{
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_one_dispatched_order(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);

  // 订单：FAILED，代次 1 -> 2，货物位置 SOURCE；amr_id、active_op_id 保留（资源归属以持有者表为准）
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::FAILED);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
  EXPECT_EQ(order.amr_id, std::string("robot1"));
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::FAILED);
  // 最近错误：内存、变更集、记录原因三处都是 T07 的原因全文（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001", "T07：去取货站的导航本轮尝试用尽，订单失败"));

  // 01：FAILED，终结结果 FAILED
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::FAILED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::FAILED);

  // 三项资源全部释放；holdings 为空结构
  const ResourceManager & resources = orchestrator.resources();
  const HeldResources held = resources.held_by("ORD-000001");
  EXPECT_FALSE(held.amr_id.has_value());
  EXPECT_TRUE(held.station_ids.empty());
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  ASSERT_EQ(result.changes.holdings.count("ORD-000001"), 1u);
  EXPECT_FALSE(result.changes.holdings.at("ORD-000001").amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at("ORD-000001").station_ids.empty());

  // robot1 回到 AVAILABLE，并出现在 changes.vehicles 中（V02）
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);

  // 没有 StartTimer，也没有其他命令
  EXPECT_TRUE(result.commands.empty());

  // 一条 TO_SOURCE -> FAILED 的记录
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::FAILED);
  EXPECT_FALSE(result.changes.events[0].trigger_op_id.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(NavResult, T07_WithDeviceNote_NoteAppendedToReasonAndLastError)
{
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_one_dispatched_order(orchestrator);

  const HandleResult result =
    send_nav_result_with_note(orchestrator, NAV_OP_01, NavResult::FAILED, "定位丢失");

  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T07：去取货站的导航本轮尝试用尽，订单失败；设备说明：定位丢失"));
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::FAILED);
}

// ---------- 入口校验（09 第 2.5 节） ----------

// ---------- T30：去取货站的导航被取消（非内核发起），转人工核验 ----------

namespace
{

// 一次 T30 或 T31 之后应有的内容，全部由测试写成字面量。
struct NavCanceledExpectation
{
  OrderState from_state;
  std::string nav_op_id;                 // 被取消的导航，之后仍是订单的当前操作
  CargoLocation cargo_location;          // 货物位置保持不变
  int generation;                        // 转移之后的代次
  int next_op_seq;                       // 没有生成新操作，序号不变
  std::vector<std::string> station_ids;  // 订单名下的工作站，前后一致
  std::string reason;                    // 事件记录原因的全文
};

// T30、T31 的共同约定（04 第 3.3 节）：订单 NEEDS_RECONCILIATION，代次加一，货物位置和当前操作号
// 不变；导航操作记为 CANCELED、终结结果为已取消，没有生成新操作；名下的车和工作站与处理前一致；
// 唯一的命令是关联本订单的报警，原因为“NavFinished：”加完整原因（没有设备命令，没有 StartTimer）；
// 记录原因和 last_error 都是完整原因。
void expect_nav_canceled_escalated(
  const Orchestrator & orchestrator, const HandleResult & result,
  const HeldResources & held_before, std::size_t operation_count_before,
  const NavCanceledExpectation & expected)
{
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(order.timer_generation, expected.generation);
  EXPECT_EQ(order.cargo_location, expected.cargo_location);
  EXPECT_EQ(order.active_op_id, expected.nav_op_id);
  EXPECT_EQ(order.next_op_seq, expected.next_op_seq);
  EXPECT_EQ(order.current_round, 1);
  EXPECT_EQ(order.amr_id, std::string("robot1"));
  ASSERT_EQ(result.changes.orders.size(), 1u);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);

  const Operation nav = find_operation_or_fail(orchestrator, expected.nav_op_id);
  EXPECT_EQ(nav.status, OperationStatus::CANCELED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::CANCELED);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  ASSERT_EQ(result.changes.operations.count(expected.nav_op_id), 1u);
  EXPECT_EQ(
    result.changes.operations.at(expected.nav_op_id).status, OperationStatus::CANCELED);
  EXPECT_EQ(orchestrator.operations().size(), operation_count_before);

  // 资源：先与处理前比较，再与字面量比较，防止布置本身就不对
  const HeldResources held = orchestrator.resources().held_by("ORD-000001");
  EXPECT_EQ(held.amr_id, held_before.amr_id);
  EXPECT_EQ(held.station_ids, held_before.station_ids);
  EXPECT_EQ(held.amr_id, std::string("robot1"));
  EXPECT_EQ(held.station_ids, expected.station_ids);
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_FALSE(vehicle->quarantine_op_id.has_value());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, expected.from_state);
  EXPECT_EQ(record.to_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(record.trigger, "NavFinished");
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_TRUE(last_error_written(orchestrator, result, "ORD-000001", expected.reason));

  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, "ORD-000001");
  EXPECT_EQ(alarm->reason, "NavFinished：" + expected.reason);
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

}  // namespace

TEST(NavResult, T30_NavSourceCanceled_NeedsReconciliationResourcesKept)
{
  // 默认上限 3，第 1 次尝试就被取消：还有剩余次数，也不自动重发
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const HeldResources held_before = orchestrator.resources().held_by("ORD-000001");
  const std::size_t operation_count = orchestrator.operations().size();

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);

  NavCanceledExpectation expected;
  expected.from_state = OrderState::TO_SOURCE;
  expected.nav_op_id = NAV_OP_01;
  expected.cargo_location = CargoLocation::SOURCE;
  expected.generation = 2;
  expected.next_op_seq = 2;
  expected.station_ids = {"STATION_A", "STATION_B"};
  expected.reason = "T30：去取货站的导航被取消（非内核发起），转人工核验";
  expect_nav_canceled_escalated(orchestrator, result, held_before, operation_count, expected);
}

TEST(NavResult, T30_WithDeviceNote_NoteInReasonLastErrorAndAlarm)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const HeldResources held_before = orchestrator.resources().held_by("ORD-000001");
  const std::size_t operation_count = orchestrator.operations().size();

  const HandleResult result = send_nav_result_with_note(
    orchestrator, NAV_OP_01, NavResult::CANCELED, "goal canceled by client");

  NavCanceledExpectation expected;
  expected.from_state = OrderState::TO_SOURCE;
  expected.nav_op_id = NAV_OP_01;
  expected.cargo_location = CargoLocation::SOURCE;
  expected.generation = 2;
  expected.next_op_seq = 2;
  expected.station_ids = {"STATION_A", "STATION_B"};
  expected.reason =
    "T30：去取货站的导航被取消（非内核发起），转人工核验；设备说明：goal canceled by client";
  expect_nav_canceled_escalated(orchestrator, result, held_before, operation_count, expected);
}

TEST(NavResult, InvalidResultEnum_RecordedAlarmedNotProgramError)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_nav_result(orchestrator, NAV_OP_01, static_cast<NavResult>(99));

  // 外部输入异常：记录并报警，不是程序错误；01 仍为 ISSUED
  expect_recorded_only(orchestrator, result, before, "不是合法取值", true);
  // 结果值非法时不再查操作，也就不关联订单；人工核查只能靠原因里的操作号找到是哪一次导航
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_FALSE(record.order_id.has_value());
  EXPECT_EQ(
    record.reason,
    std::string("导航结果不是合法取值，不处理，需要人工核查（操作号：") + NAV_OP_01 + "）");
  EXPECT_EQ(find_operation_or_fail(orchestrator, NAV_OP_01).status, OperationStatus::ISSUED);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 1);
}

// ---------- 事件有效性：E1、E2、E5 ----------

TEST(EventValidity, E1_UnknownOpId_RecordedStaleNoChange)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_nav_result(orchestrator, "ORD-000001-09-NAV_SOURCE", NavResult::SUCCEEDED);

  // 过期是正常现象，不报警；找不到操作，记录不关联订单
  expect_recorded_only(orchestrator, result, before, "过期", false);
  EXPECT_FALSE(result.changes.events[0].order_id.has_value());
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 1);
}

TEST(EventValidity, E1_EmptyOpId_RecordedStale)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, "", NavResult::SUCCEEDED);

  expect_recorded_only(orchestrator, result, before, "过期", false);
  EXPECT_FALSE(result.changes.events[0].order_id.has_value());
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 1);
}

TEST(EventValidity, E2_DuplicateNavFailure_NoSecondTimer)
{
  // 07 的例子：同一个失败结果到达两次，不扣第二次尝试次数，不启动第二个定时器
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);  // T06
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);

  expect_recorded_only(orchestrator, result, before, "重复", false);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(find_operation_or_fail(orchestrator, NAV_OP_01).attempt, 1);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 1);
}

TEST(EventValidity, E2_SuccessAfterFailure_RecordedDuplicate)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);  // T06
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);

  // 只接受第一个终结结果：仍为 TO_SOURCE，01 仍为 FAILED
  expect_recorded_only(orchestrator, result, before, "重复", false);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
  EXPECT_EQ(
    find_operation_or_fail(orchestrator, NAV_OP_01).terminal_result, TerminalResult::FAILED);
}

TEST(EventValidity, E2_OldNavResultAfterT05_RecordedDuplicate)
{
  // Q18：01 已不是当前操作，但 E2 排在 E1 前面，所以记为“重复”而不是“过期”
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);  // T05
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);

  expect_recorded_only(orchestrator, result, before, "重复", false);
  EXPECT_EQ(result.changes.events[0].reason.find("过期"), std::string::npos);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
}

TEST(EventValidity, E5_NavResultForEndedOrder_RecordedOnly)
{
  // Q18：订单已是终态时 E5 排在 E2 前面（01 此时也有终结结果，但记录的是 E5）
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);  // T07
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::FAILED);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);

  expect_recorded_only(orchestrator, result, before, "终态", false);
  EXPECT_EQ(result.changes.events[0].reason.find("重复"), std::string::npos);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::FAILED);
  EXPECT_EQ(order.timer_generation, 2);
}

// ---------- 转移表中没有的结果（ILLEGAL 不算接受终结结果） ----------

TEST(DeviceResult, Illegal_StationFaultInToSource_RecordedAlarmedNotProgramError)
{
  // 当前操作是去取货站的导航，却收到装卸的 FAULT：结果的种类与操作不符，转移表没有这一行。
  // 不能因为是 FAULT 就转人工核验（T13 只适用于装货）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, NAV_OP_01, StationResultCode::FAULT);

  // 辅助函数中的 ASSERT 失败只结束它自己；不在这里停下，下面就会越界读 commands[0]
  ASSERT_NO_FATAL_FAILURE(
    expect_recorded_only(
      orchestrator, result, before, "转移表中没有这一行", true, "StationFinished"));
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, "ORD-000001");
  // ILLEGAL 不算接受了终结结果，01 仍为 ISSUED，没有 terminal_result
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
}

TEST(DeviceResult, Illegal_ThenRealResult_StillAccepted)
{
  // ILLEGAL 之后同一操作真正的结果仍按 T05 处理，不会被 E2 当成重复
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  // 当前操作是导航，却收到装卸结果：ILLEGAL
  send_station_result(orchestrator, NAV_OP_01, StationResultCode::SUCCEEDED);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);

  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(
    find_operation_or_fail(orchestrator, NAV_OP_01).terminal_result, TerminalResult::SUCCEEDED);
  EXPECT_TRUE(has_send_station_op(result));
  EXPECT_FALSE(result.program_error);
}

// ---------- 程序自身错误（借助测试专用友元构造内部不一致） ----------

TEST(DeviceResult, OperationWithoutOrder_ProgramErrorNoReply)
{
  // 操作存在，它关联的订单不存在
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  OrchestratorTestAccess::operation(orchestrator, NAV_OP_01).order_id = "ORD-999999";
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));

  EXPECT_TRUE(result.program_error);
  EXPECT_FALSE(result.reply.has_value());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_EQ(describe_state(orchestrator), before);
}

TEST(NavResult, InvalidStoredState_ProgramError)
{
  {
    SCOPED_TRACE("当前操作 01 仍在进行");
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_one_dispatched_order(orchestrator));
    ASSERT_NO_FATAL_FAILURE(setup_spare_vehicle_and_queued_order(orchestrator));
    // 只改订单状态：当前操作号、操作 01、资源都不动
    OrchestratorTestAccess::order(orchestrator, "ORD-000001").state =
      static_cast<OrderState>(99);
    ASSERT_NO_FATAL_FAILURE(arm_spare_vehicle(orchestrator));
    const std::string before = describe_state(orchestrator);

    // 合法的导航成功结果：订单状态合法时这是 T05
    const HandleResult result = handle_exempt_after_fault_injection(
      orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));

    expect_invalid_state_program_error(orchestrator, result, before, "NavFinished");
    const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
    EXPECT_EQ(nav.status, OperationStatus::ISSUED);
    EXPECT_FALSE(nav.terminal_result.has_value());
  }
  {
    SCOPED_TRACE("01 已有终结结果：不能被记为重复");
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_one_dispatched_order(orchestrator));
    send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);  // T06：01 带终结结果 FAILED
    ASSERT_NO_FATAL_FAILURE(setup_spare_vehicle_and_queued_order(orchestrator));
    OrchestratorTestAccess::order(orchestrator, "ORD-000001").state =
      static_cast<OrderState>(99);
    ASSERT_NO_FATAL_FAILURE(arm_spare_vehicle(orchestrator));
    const std::string before = describe_state(orchestrator);

    // 订单状态合法时，这个结果是 E2 的“重复”，只记录；状态损坏时要先暴露损坏
    const HandleResult result = handle_exempt_after_fault_injection(
      orchestrator, make_nav_result(NAV_OP_01, NavResult::FAILED));

    expect_invalid_state_program_error(orchestrator, result, before, "NavFinished");
    const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
    EXPECT_EQ(nav.status, OperationStatus::FAILED);
    EXPECT_EQ(nav.terminal_result, TerminalResult::FAILED);
  }
}

TEST(NavResult, T05_OpIdCannotBeMade_ProgramErrorNothingWritten)
{
  // 订单内操作序号不合法，装货操作号生成失败
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").next_op_seq = 0;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));

  expect_program_error_nothing_written(orchestrator, result, before, OrderState::TO_SOURCE, 1);
}

TEST(NavResult, T05_AmrIdMissing_ProgramErrorNothingWritten)
{
  // 订单没有 amr_id（T03 一定会写入它）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").amr_id = std::nullopt;
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));

  expect_program_error_nothing_written(orchestrator, result, before, OrderState::TO_SOURCE, 1);
}

TEST(NavResult, T05_SourceNotHeld_ProgramErrorNothingWritten)
{
  // 取货站不归本订单（不经 handle 直接释放）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_station("ORD-000001", "STATION_A"),
    ResourceResult::OK);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));

  expect_program_error_nothing_written(orchestrator, result, before, OrderState::TO_SOURCE, 1);
  // 持有情况保持构造后的样子：A 没有持有者，B 仍归 ORD-000001
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
}

TEST(NavResult, T07_HoldingsNotAsExpected_ProgramErrorNothingWritten)
{
  // 尝试用尽，但订单名下不是恰好三项资源（不经 handle 直接释放放货站）
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_one_dispatched_order(orchestrator);
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_station("ORD-000001", "STATION_B"),
    ResourceResult::OK);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_nav_result(NAV_OP_01, NavResult::FAILED));

  expect_program_error_nothing_written(orchestrator, result, before, OrderState::TO_SOURCE, 1);
  // 先检查、后写入：取货站和车辆都没有被释放
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_B").has_value());
}

// ---------- T09：取消中收到导航结果 ----------

TEST(NavResult, T09_CancelingNavResult_CanceledAllReleased)
{
  // 成功、失败、已取消三种结果各布置一次；每轮都新建 Orchestrator，互不影响
  struct Case
  {
    const char * name;
    NavResult nav_result;
    OperationStatus expected_status;
    TerminalResult expected_terminal;
  };
  const Case cases[] = {
    {"成功", NavResult::SUCCEEDED, OperationStatus::SUCCEEDED, TerminalResult::SUCCEEDED},
    {"失败", NavResult::FAILED, OperationStatus::FAILED, TerminalResult::FAILED},
    {"已取消", NavResult::CANCELED, OperationStatus::CANCELED, TerminalResult::CANCELED},
  };

  for (const Case & test_case : cases) {
    SCOPED_TRACE(std::string("导航结果：") + test_case.name);
    Orchestrator orchestrator;
    setup_one_dispatched_order(orchestrator);
    ASSERT_TRUE(send_cancel(orchestrator, "ORD-000001").reply->accepted);  // T08
    const Order canceling = find_order_or_fail(orchestrator, "ORD-000001");
    ASSERT_EQ(canceling.state, OrderState::CANCELING);
    ASSERT_EQ(canceling.timer_generation, 2);

    const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, test_case.nav_result);

    // 订单：CANCELED，代次 2 -> 3（取消超时定时器因此作废）；货物位置、车辆、当前操作保持
    const Order order = find_order_or_fail(orchestrator, "ORD-000001");
    EXPECT_EQ(order.state, OrderState::CANCELED);
    EXPECT_EQ(order.timer_generation, 3);
    EXPECT_EQ(order.cargo_location, canceling.cargo_location);
    EXPECT_EQ(order.amr_id, std::string("robot1"));
    EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
    ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
    EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::CANCELED);
    EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 3);

    // 01：状态和终结结果与收到的结果一致
    const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
    EXPECT_EQ(nav.status, test_case.expected_status);
    EXPECT_EQ(nav.terminal_result, test_case.expected_terminal);
    ASSERT_EQ(result.changes.operations.count(NAV_OP_01), 1u);
    EXPECT_EQ(result.changes.operations.at(NAV_OP_01).status, test_case.expected_status);

    // 三项资源全部释放，robot1 回到 AVAILABLE
    const ResourceManager & resources = orchestrator.resources();
    EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
    EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
    EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
    const auto vehicle = resources.find_vehicle("robot1");
    ASSERT_TRUE(vehicle.has_value());
    EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
    ASSERT_EQ(result.changes.holdings.count("ORD-000001"), 1u);
    EXPECT_FALSE(result.changes.holdings.at("ORD-000001").amr_id.has_value());
    EXPECT_TRUE(result.changes.holdings.at("ORD-000001").station_ids.empty());
    ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
    EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);

    // 一条记录；没有任何命令（不发 CancelTimer，也不发 CancelNav）；没有应答
    ASSERT_EQ(result.changes.events.size(), 1u);
    EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
    EXPECT_EQ(result.changes.events[0].from_state, OrderState::CANCELING);
    EXPECT_EQ(result.changes.events[0].to_state, OrderState::CANCELED);
    EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
    EXPECT_TRUE(result.commands.empty());
    EXPECT_FALSE(result.reply.has_value());
    EXPECT_FALSE(result.program_error);
  }
}

TEST(EventValidity, E5_NavResultAfterT09_RecordedOnly)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_cancel(orchestrator, "ORD-000001");                              // T08
  send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);        // T09
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::CANCELED);
  const std::string before = describe_state(orchestrator);

  // 同一个操作再来一个结果：订单已是终态，E5 排在 E2 之前，记的是终态而不是重复
  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);

  expect_recorded_only(orchestrator, result, before, "终态", false);
  EXPECT_EQ(result.changes.events[0].reason.find("重复"), std::string::npos);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELED);
  EXPECT_EQ(order.timer_generation, 3);
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::CANCELED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::CANCELED);
}

TEST(NavResult, T09_HoldingsNotAsExpected_ProgramError)
{
  // 取消中的订单名下不是恰好三项资源（不经 handle 直接释放放货站）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_cancel(orchestrator, "ORD-000001");  // T08
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_station("ORD-000001", "STATION_B"),
    ResourceResult::OK);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));

  // 状态、代次（取消后为 2）、01（仍 ISSUED、无终结结果）、车辆都不变
  expect_program_error_nothing_written(orchestrator, result, before, OrderState::CANCELING, 2);
  // 先检查、后写入：取货站和车辆都没有被释放
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_B").has_value());
  EXPECT_FALSE(result.reply.has_value());
}

// ---------- 资源释放后的收尾调度（Q26） ----------

TEST(Schedule, T03_ResourceReleased_NextQueuedOrderDispatched)
{
  // 订单 1 占着 robot1，订单 2（C->D）排队；T08、T09 释放资源后，
  // 同一次 handle 的收尾轮询把 robot1 分给订单 2
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  send_cancel(orchestrator, "ORD-000001");  // T08：订单 1 代次 1 -> 2
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);

  // 订单 1：T09，代次 2 -> 3
  const Order order1 = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order1.state, OrderState::CANCELED);
  EXPECT_EQ(order1.timer_generation, 3);

  // 订单 2：T03，代次 0 -> 1，由 robot1 执行
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order2.timer_generation, 1);
  EXPECT_EQ(order2.amr_id, std::string("robot1"));
  EXPECT_EQ(order2.active_op_id, std::string("ORD-000002-01-NAV_SOURCE"));

  // 记录：T09 在前（触发源 NavFinished），T03 在后（触发源 SchedulePoll）
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::CANCELED);
  EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.events[1].from_state, OrderState::QUEUED);
  EXPECT_EQ(result.changes.events[1].to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");

  // 命令：只有订单 2 的 SendNav，目标是它的取货站 C
  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, "ORD-000002-01-NAV_SOURCE");
  EXPECT_EQ(nav->amr_id, "robot1");
  EXPECT_EQ(nav->target, "STATION_C");

  // 资源：订单 1 的 A、B 已空，robot1 和 C、D 归订单 2
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000002"));
  EXPECT_EQ(resources.owner_of_station("STATION_C"), std::string("ORD-000002"));
  EXPECT_EQ(resources.owner_of_station("STATION_D"), std::string("ORD-000002"));
  EXPECT_FALSE(result.program_error);
}

TEST(Schedule, T07_OrderFailed_NextQueuedOrderDispatched)
{
  // 导航上限设为 1：01 失败即 T07；释放资源后订单 2 在同一次 handle 中被分配
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_one_dispatched_order(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);

  // 订单 1：T07，代次 1 -> 2
  const Order order1 = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order1.state, OrderState::FAILED);
  EXPECT_EQ(order1.timer_generation, 2);

  // 订单 2：T03，代次 0 -> 1
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order2.timer_generation, 1);
  EXPECT_EQ(order2.amr_id, std::string("robot1"));

  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::FAILED);
  EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");

  // 最近错误（04 第 2 节“最近错误”）：同一次处理中有两张订单的记录，按订单号对应。
  // 订单 1 是它自己那条 T07 记录的原因；订单 2 只是被调度（T03），仍为空
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001", "T07：去取货站的导航本轮尝试用尽，订单失败"));
  EXPECT_TRUE(last_error_kept(orchestrator, result, "ORD-000002", std::nullopt));
  ASSERT_EQ(result.changes.orders.count("ORD-000002"), 1u);

  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, "ORD-000002-01-NAV_SOURCE");
  EXPECT_EQ(nav->target, "STATION_C");
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000002"));
  EXPECT_FALSE(result.program_error);
}

// ---------- 装卸结果：T13（装货返回 FAULT）与入口校验 ----------

TEST(StationResult, T13_LoadFault_NeedsReconciliationUndetermined)
{
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAULT);

  expect_t13_applied(orchestrator, result);
  // 合法的 FAULT 不带“结果码不合法”的说明
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].reason.find("结果码不是合法取值"), std::string::npos);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001", "T13：装货返回 FAULT，结果无法判定，转人工核验"));
}

TEST(StationResult, T13_UnknownResultCode_TreatedAsFault)
{
  // 09 第 2.5 节：无法识别的结果码按 FAULT 处理，得到与上一条相同的 T13；
  // 记录和报警的原因都以“结果码不是合法取值（取值：99）”的说明结尾；
  // 仍只有 T13 自己的一条报警，没有另外的“非法输入”报警
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, static_cast<StationResultCode>(99));

  expect_t13_applied(orchestrator, result);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_TRUE(ends_with(result.changes.events[0].reason, INVALID_CODE_99_NOTE))
    << "实际原因：" << result.changes.events[0].reason;
  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_TRUE(ends_with(alarm->reason, INVALID_CODE_99_NOTE)) << "实际原因：" << alarm->reason;

  // 这个结果实际触发了 T13：最近错误是含注明的完整原因（04 第 2 节“最近错误”）；
  // 注明随原因进入记录和报警，入口不再另外补一次，所以各只出现一次
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T13：装货返回 FAULT，结果无法判定，转人工核验；结果码不是合法取值（取值：99），"
      "按 FAULT 参与判断"));
  EXPECT_EQ(
    alarm->reason,
    "StationFinished：T13：装货返回 FAULT，结果无法判定，转人工核验；"
    "结果码不是合法取值（取值：99），按 FAULT 参与判断");
  EXPECT_EQ(count_occurrences(alarm->reason, INVALID_CODE_99_NOTE), 1);
  EXPECT_EQ(count_occurrences(result.changes.events[0].reason, INVALID_CODE_99_NOTE), 1);
}

TEST(EventValidity, E1_UnknownResultCodeForUnknownOp_RecordedStaleNotFaultHandled)
{
  // 结果码不是合法取值、操作号也找不到：按 FAULT 参与判断，但在 E1 就被拦下，
  // 并没有按 FAULT 处理。记录注明结果码不合法和它的取值，不能写成“按 FAULT 处理”；
  // E1 不报警，所以没有报警；订单和 02 都不变
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_station_result(
    orchestrator, "ORD-000001-99-LOAD", static_cast<StationResultCode>(99));

  expect_recorded_only(orchestrator, result, before, "E1：过期", false, "StationFinished");
  ASSERT_EQ(result.changes.events.size(), 1u);
  const std::string & reason = result.changes.events[0].reason;
  EXPECT_TRUE(ends_with(reason, INVALID_CODE_99_NOTE)) << "实际原因：" << reason;
  EXPECT_EQ(reason.find("按 FAULT 处理"), std::string::npos) << "实际原因：" << reason;
  EXPECT_FALSE(result.changes.events[0].order_id.has_value());
  for (const Command & command : result.commands) {
    EXPECT_EQ(std::get_if<RaiseAlarm>(&command), nullptr);
  }
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.active_op_id, std::string(LOAD_OP_02));
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::ISSUED);
  EXPECT_FALSE(load.terminal_result.has_value());
}

// ---------- 装卸结果：转人工之后的 E2 ----------

TEST(EventValidity, E2_ResultAfterFaultAccepted_RecordedDuplicateNotStale)
{
  // Q18：FAULT 是终结结果，已经接受过，之后同一操作的结果记为“重复”而不是“过期”；
  // 不额外报警（Q20 未决）
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);

  expect_recorded_only(orchestrator, result, before, "重复", false, "StationFinished");
  EXPECT_EQ(result.changes.events[0].reason.find("过期"), std::string::npos);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(order.timer_generation, 3);
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::UNDETERMINED);
  EXPECT_EQ(load.terminal_result, TerminalResult::FAULT);
}

TEST(EventValidity, E2_UndeterminedWithoutTerminalResult_RecordedStale)
{
  // Q18：E2 看是否已接受过终结结果，不看操作是否为 UNDETERMINED。
  // 清空 terminal_result 构造的是 M4 中“硬超时转人工”的合法状态（转人工、操作 UNDETERMINED、
  // 从未收到终结结果），不是内部不一致；此时迟到的结果按 E1 记为“过期”
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  OrchestratorTestAccess::operation(orchestrator, LOAD_OP_02).terminal_result = std::nullopt;
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);

  expect_recorded_only(orchestrator, result, before, "过期", false, "StationFinished");
  EXPECT_EQ(result.changes.events[0].reason.find("重复"), std::string::npos);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(order.timer_generation, 3);
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::UNDETERMINED);
  EXPECT_FALSE(load.terminal_result.has_value());
}

// ---------- 设备结果与操作类型不符（ILLEGAL） ----------

TEST(DeviceResult, Illegal_StationResultForNavOp_RecordedAlarmedNotProgramError)
{
  // TO_SOURCE 中当前操作是导航，却收到装卸结果：转移表中没有这一行，记录并报警，不是程序错误
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, NAV_OP_01, StationResultCode::SUCCEEDED);

  expect_recorded_only(orchestrator, result, before, "转移表中没有这一行", true, "StationFinished");
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
  // ILLEGAL 不算接受了终结结果
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
}

TEST(DeviceResult, Illegal_NavResultForLoadOp_RecordedAlarmed)
{
  // LOADING 中当前操作是装货，却收到导航结果：同上
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, LOAD_OP_02, NavResult::SUCCEEDED);

  expect_recorded_only(orchestrator, result, before, "转移表中没有这一行", true);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::ISSUED);
  EXPECT_FALSE(load.terminal_result.has_value());
}

// ---------- 装卸结果：T11、T12（装货被拒或失败） ----------

namespace
{

// 装卸参数与导航参数取不同的值：导航上限 1、退避 5，装卸上限 3、退避 7（默认上限为 3）。
// 用错参数组时，T11 会变成 T12，或退避时长变成 5。
CoreParams make_different_nav_and_station_params()
{
  CoreParams params;
  params.nav_max_attempts = 1;
  params.nav_backoff_sec = 5;
  params.station_max_attempts = 3;
  params.station_backoff_sec = 7;
  return params;
}

// T11 已执行的约定（到 LOADING 之后 02 被拒或失败，本轮还有尝试次数）：
// 订单仍为 LOADING，代次仍为 2，当前操作号仍是 02；订单只改了最近错误，照样进入 changes.orders，
// 那里的状态、当前操作号、代次同样没变（最近错误由调用处用 last_error_written 核对）；
// 02 为 FAILED、终结结果为 expected_terminal，changes.operations 中只有它；
// 唯一的命令是 StartTimer{backoff-ORD-000001, expected_backoff_sec, 2}（带当前代次）；
// 一条 LOADING -> LOADING 的记录，触发源 StationFinished，原因含 T11，不带 trigger_op_id；
// 三项资源不变，holdings、vehicles 都不写；没有应答；不是程序错误。
void expect_t11_applied(
  const Orchestrator & orchestrator, const HandleResult & result,
  TerminalResult expected_terminal, int expected_backoff_sec)
{
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.active_op_id, std::string(LOAD_OP_02));
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  const Order & changed = result.changes.orders.at("ORD-000001");
  EXPECT_EQ(changed.state, OrderState::LOADING);
  EXPECT_EQ(changed.active_op_id, std::string(LOAD_OP_02));
  EXPECT_EQ(changed.timer_generation, 2);

  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::FAILED);
  EXPECT_EQ(load.terminal_result, expected_terminal);
  EXPECT_EQ(load.attempt, 1);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  ASSERT_EQ(result.changes.operations.count(LOAD_OP_02), 1u);
  EXPECT_EQ(result.changes.operations.at(LOAD_OP_02).status, OperationStatus::FAILED);

  ASSERT_EQ(result.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&result.commands[0]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->timer_id, "backoff-ORD-000001");
  EXPECT_EQ(timer->duration_sec, expected_backoff_sec);
  EXPECT_EQ(timer->generation, 2);

  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  EXPECT_NE(result.changes.events[0].reason.find("T11"), std::string::npos);
  EXPECT_FALSE(result.changes.events[0].trigger_op_id.has_value());

  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

// T12 已执行（装卸上限设为 1，到 LOADING 之后 02 失败）的约定：
// 订单 FAILED，代次 2 -> 3，货物位置 SOURCE，changes.orders 相同；02 为 FAILED、终结结果 FAILED；
// 三项资源全部释放，holdings 中 ORD-000001 为空结构，
// robot1 回到 AVAILABLE 并在 changes.vehicles 中；
// 一条 LOADING -> FAILED 的记录，原因含 T12、不含 T07；没有任何命令（没有 StartTimer）；
// 没有应答；不是程序错误。
void expect_t12_applied(const Orchestrator & orchestrator, const HandleResult & result)
{
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::FAILED);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::FAILED);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 3);

  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::FAILED);
  EXPECT_EQ(load.terminal_result, TerminalResult::FAILED);
  ASSERT_EQ(result.changes.operations.count(LOAD_OP_02), 1u);

  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  ASSERT_EQ(result.changes.holdings.count("ORD-000001"), 1u);
  EXPECT_FALSE(result.changes.holdings.at("ORD-000001").amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at("ORD-000001").station_ids.empty());
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);

  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::FAILED);
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  EXPECT_NE(result.changes.events[0].reason.find("T12"), std::string::npos);
  EXPECT_EQ(result.changes.events[0].reason.find("T07"), std::string::npos);
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

// 装卸上限设为 1，到 LOADING，02 失败（T12）。用于 T12 之后的 E5 测试。
void setup_failed_after_load_exhausted(Orchestrator & orchestrator)
{
  CoreParams params;
  params.station_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_loading(orchestrator);
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAILED);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::FAILED);
}

}  // namespace

TEST(StationResult, T11_LoadRejectedAttemptsLeft_WaitingRetry)
{
  // 导航上限 1、退避 5；装卸上限 3、退避 7：定时器时长必须是装卸的 7，
  // 且第一次被拒不能因为用了导航上限而变成 T12
  Orchestrator orchestrator;
  ASSERT_TRUE(orchestrator.configure(make_different_nav_and_station_params()));
  setup_loading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::REJECTED);

  expect_t11_applied(orchestrator, result, TerminalResult::REJECTED, 7);
  EXPECT_TRUE(
    last_error_written(orchestrator, result, "ORD-000001", "T11：装货被拒或失败，等待重试"));
}

TEST(StationResult, T11_LoadFailedAttemptsLeft_WaitingRetry)
{
  // 默认参数：装卸退避 2；失败时终结结果为 FAILED
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAILED);

  expect_t11_applied(orchestrator, result, TerminalResult::FAILED, 2);
  EXPECT_TRUE(
    last_error_written(orchestrator, result, "ORD-000001", "T11：装货被拒或失败，等待重试"));
}

TEST(EventValidity, E2_DuplicateLoadRejected_NoSecondTimer)
{
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::REJECTED);  // T11
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::REJECTED);

  // 第二次：记为“重复”，没有 StartTimer，尝试次数和代次都不变
  expect_recorded_only(orchestrator, result, before, "重复", false, "StationFinished");
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(find_operation_or_fail(orchestrator, LOAD_OP_02).attempt, 1);
}

TEST(StationResult, T12_LoadFailedExhausted_FailedAllReleased)
{
  // 装卸上限 1，导航上限保持默认 3、退避 5：第一次失败就用尽，说明按装卸上限判断；
  // 导航上限为 3 时若用错参数组，这里会变成 T11
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 3;
  params.nav_backoff_sec = 5;
  params.station_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_loading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAILED);

  expect_t12_applied(orchestrator, result);
  EXPECT_TRUE(
    last_error_written(orchestrator, result, "ORD-000001", "T12：装货本轮尝试用尽，订单失败"));
}

TEST(StationResult, T12_LoadRejectedExhausted_FailedAllReleased)
{
  // 装卸上限 1：第一次被拒就用尽。与 T12_LoadFailedExhausted 的区别是设备给的是 REJECTED，
  // 终结结果必须记为 REJECTED（不是 FAILED），操作状态仍是 FAILED
  Orchestrator orchestrator;
  CoreParams params;
  params.station_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_loading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::REJECTED);

  // 订单：FAILED，代次 2 -> 3，货物位置仍在取货站
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::FAILED);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::FAILED);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 3);
  // 操作 02：状态 FAILED，终结结果 REJECTED，尝试次数 1；变更集里相同
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::FAILED);
  EXPECT_EQ(load.terminal_result, TerminalResult::REJECTED);
  EXPECT_EQ(load.attempt, 1);
  ASSERT_EQ(result.changes.operations.count(LOAD_OP_02), 1u);
  EXPECT_EQ(result.changes.operations.at(LOAD_OP_02).status, OperationStatus::FAILED);
  EXPECT_EQ(result.changes.operations.at(LOAD_OP_02).terminal_result, TerminalResult::REJECTED);
  // 三项资源全部释放，robot1 回到 AVAILABLE；没有重试：没有命令，也没有生成 03
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(orchestrator.find_operation("ORD-000001-03-LOAD").has_value());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::FAILED);
  EXPECT_NE(result.changes.events[0].reason.find("T12"), std::string::npos);
  EXPECT_FALSE(result.program_error);
}

TEST(EventValidity, E5_StationResultForEndedOrder_RecordedOnly)
{
  Orchestrator orchestrator;
  setup_failed_after_load_exhausted(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);

  // 订单已是终态：E5 排在 E2 之前，记的是终态而不是重复；不改任何状态，不动车辆
  expect_recorded_only(orchestrator, result, before, "终态", false, "StationFinished");
  EXPECT_EQ(result.changes.events[0].reason.find("重复"), std::string::npos);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::FAILED);
  EXPECT_EQ(order.timer_generation, 3);
}

TEST(EventValidity, E5_NavResultForStationOpOfEndedOrder_RecordedOnly)
{
  // T12 之后对装货操作 02 发导航结果：E5 先拦下，只记录，不报警，不解除任何隔离
  Orchestrator orchestrator;
  setup_failed_after_load_exhausted(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, LOAD_OP_02, NavResult::SUCCEEDED);

  expect_recorded_only(orchestrator, result, before, "终态", false);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::FAILED);
  EXPECT_EQ(order.timer_generation, 3);
}

// ---------- 装卸结果：T10（装货成功，释放取货站，下发去放货站的导航） ----------

namespace
{

constexpr char NAV_DEST_OP_03[] = "ORD-000001-03-NAV_DEST";

// T10 检查不通过、什么都没写的约定（到 LOADING 之后构造内部不一致，02 成功）：
// program_error 为 true；没有应答；一条记录、一条报警，没有 SendNav 或其他命令；
// 不写订单、操作、资源、车辆，状态描述与构造后相同；订单仍为 LOADING，代次 2；
// 02 仍为 ISSUED、没有终结结果；操作表里没有 03。
void expect_t10_program_error_nothing_written(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before)
{
  EXPECT_TRUE(result.program_error);
  EXPECT_FALSE(result.reply.has_value());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
  EXPECT_EQ(only_send_nav(result), nullptr);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::ISSUED);
  EXPECT_FALSE(load.terminal_result.has_value());
  EXPECT_FALSE(orchestrator.find_operation(NAV_DEST_OP_03).has_value());
}

}  // namespace

TEST(StationResult, T10_LoadSucceeded_ToDestSourceReleasedNavDestIssued)
{
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);

  // 订单：TO_DEST，代次 2 -> 3，货物位置 AMR，当前操作 03，序号加一
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_DEST);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);
  EXPECT_EQ(order.active_op_id, std::string(NAV_DEST_OP_03));
  EXPECT_EQ(order.next_op_seq, 4);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::TO_DEST);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 3);

  // 02：SUCCEEDED，终结结果 SUCCEEDED；03：NAV_DEST，robot1，第 1 轮第 1 次，ISSUED
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::SUCCEEDED);
  EXPECT_EQ(load.terminal_result, TerminalResult::SUCCEEDED);
  const Operation nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(nav.op_type, OpType::NAV_DEST);
  EXPECT_EQ(nav.device_id, "robot1");
  EXPECT_EQ(nav.round, 1);
  EXPECT_EQ(nav.attempt, 1);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
  EXPECT_EQ(result.changes.operations.size(), 2u);
  EXPECT_EQ(result.changes.operations.count(LOAD_OP_02), 1u);
  EXPECT_EQ(result.changes.operations.count(NAV_DEST_OP_03), 1u);

  // 资源：A 已释放，B 和 robot1 仍归 ORD-1；holdings 是 {robot1, [B]}；车辆没变，不进 vehicles
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  ASSERT_EQ(result.changes.holdings.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.holdings.at("ORD-000001").amr_id, std::string("robot1"));
  ASSERT_EQ(result.changes.holdings.at("ORD-000001").station_ids.size(), 1u);
  EXPECT_EQ(result.changes.holdings.at("ORD-000001").station_ids[0], "STATION_B");
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 唯一的命令：SendNav{03, robot1, STATION_B}
  const SendNav * send_nav = only_send_nav(result);
  ASSERT_NE(send_nav, nullptr);
  EXPECT_EQ(send_nav->op_id, NAV_DEST_OP_03);
  EXPECT_EQ(send_nav->amr_id, "robot1");
  EXPECT_EQ(send_nav->target, "STATION_B");

  // 记录 LOADING -> TO_DEST，I4：trigger_op_id 为 02
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::TO_DEST);
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  EXPECT_EQ(result.changes.events[0].trigger_op_id, std::string(LOAD_OP_02));
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(Schedule, T10_SourceReleased_OrderWaitingForSourceDispatched)
{
  // 两台车：ORD-1（A->B）由 robot1 执行，ORD-2（A->D）因 A 被占用而排队；
  // T10 只释放取货站 A，同一次 handle 的收尾轮询把 A 和 robot2 分给 ORD-2
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  bring_up_all(orchestrator);
  bring_up(orchestrator, "robot2");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_A", "STATION_D", "CARGO-02")),
    "ORD-000002");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);  // T05：ORD-1 代次 2
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::LOADING);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);

  // 记录：T10 在前，T03（SchedulePoll）在后
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::TO_DEST);
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.events[1].from_state, OrderState::QUEUED);
  EXPECT_EQ(result.changes.events[1].to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");

  // 命令依次：ORD-1 的 03 去 B，ORD-2 的 01 由 robot2 去 A
  ASSERT_EQ(result.commands.size(), 2u);
  const SendNav * first = std::get_if<SendNav>(&result.commands[0]);
  const SendNav * second = std::get_if<SendNav>(&result.commands[1]);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(first->op_id, NAV_DEST_OP_03);
  EXPECT_EQ(first->amr_id, "robot1");
  EXPECT_EQ(first->target, "STATION_B");
  EXPECT_EQ(second->op_id, "ORD-000002-01-NAV_SOURCE");
  EXPECT_EQ(second->amr_id, "robot2");
  EXPECT_EQ(second->target, "STATION_A");

  // 资源：A 归 ORD-2；代次 ORD-1 为 2 -> 3，ORD-2 为 0 -> 1
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000002"));
  EXPECT_EQ(resources.owner_of_amr("robot2"), std::string("ORD-000002"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order2.timer_generation, 1);
  EXPECT_EQ(order2.amr_id, std::string("robot2"));
  EXPECT_FALSE(result.program_error);
}

TEST(StationResult, T10_SourceNotHeld_ProgramErrorNothingWritten)
{
  // 取货站不归本订单（不经 handle 直接释放）
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_station("ORD-000001", "STATION_A"),
    ResourceResult::OK);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_station_result(LOAD_OP_02, StationResultCode::SUCCEEDED));

  expect_t10_program_error_nothing_written(orchestrator, result, before);
  // 持有情况保持构造后的样子：A 没有持有者，B 和 robot1 仍归 ORD-000001
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

TEST(StationResult, T10_AmrIdMissing_ProgramErrorNothingWritten)
{
  // 订单没有 amr_id（T03 一定会写入它）；取货站仍归本订单，所以失败的是这一项而不是取货站检查
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").amr_id = std::nullopt;
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string("ORD-000001"));
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_station_result(LOAD_OP_02, StationResultCode::SUCCEEDED));

  expect_t10_program_error_nothing_written(orchestrator, result, before);
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

TEST(StationResult, T10_OpIdCannotBeMade_ProgramErrorNothingWritten)
{
  // 订单内操作序号不合法，去放货站的导航操作号生成失败；取货站和 amr_id 都正常
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").next_op_seq = 0;
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string("ORD-000001"));
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_station_result(LOAD_OP_02, StationResultCode::SUCCEEDED));

  expect_t10_program_error_nothing_written(orchestrator, result, before);
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

// ---------- 导航结果：T14（到达放货站，下发卸货） ----------

namespace
{

constexpr char UNLOAD_OP_04[] = "ORD-000001-04-UNLOAD";

// 布置“到 TO_DEST”：到 LOADING，再收到 02 装货成功（T10）。ORD-000001 为 TO_DEST，代次 3，
// 当前操作 03（NAV_DEST，ISSUED，没有终结结果）；A 已释放，robot1 和 B 仍归 ORD-000001。
void setup_to_dest(Orchestrator & orchestrator)
{
  setup_loading(orchestrator);
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  ASSERT_EQ(order->state, OrderState::TO_DEST);
  ASSERT_EQ(order->active_op_id, std::string(NAV_DEST_OP_03));
  ASSERT_EQ(order->timer_generation, 3);
}

// T14 检查不通过、什么都没写的约定（到 TO_DEST 之后构造内部不一致，03 导航成功）：
// program_error 为 true；没有应答；一条记录、一条报警，没有 SendStationOp 或其他命令；
// 不写订单、操作、资源、车辆，状态描述与构造后相同；订单仍为 TO_DEST，代次 3；
// 03 仍为 ISSUED、没有终结结果；操作表里没有 04。
void expect_t14_program_error_nothing_written(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before)
{
  EXPECT_TRUE(result.program_error);
  EXPECT_FALSE(result.reply.has_value());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
  EXPECT_FALSE(has_send_station_op(result));
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_DEST);
  EXPECT_EQ(order.timer_generation, 3);
  const Operation nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
  EXPECT_FALSE(orchestrator.find_operation(UNLOAD_OP_04).has_value());
}

}  // namespace

TEST(NavResult, T14_NavDestSucceeded_UnloadingUnloadIssued)
{
  Orchestrator orchestrator;
  setup_to_dest(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::SUCCEEDED);

  // 订单：UNLOADING，代次 3 -> 4，货物位置仍为 AMR，当前操作 04，序号加一
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::UNLOADING);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);
  EXPECT_EQ(order.active_op_id, std::string(UNLOAD_OP_04));
  EXPECT_EQ(order.next_op_seq, 5);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::UNLOADING);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 4);

  // 03：SUCCEEDED，终结结果 SUCCEEDED；04：UNLOAD，设备是放货站 B，第 1 轮第 1 次，ISSUED
  const Operation nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(nav.status, OperationStatus::SUCCEEDED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::SUCCEEDED);
  const Operation unload = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  EXPECT_EQ(unload.order_id, "ORD-000001");
  EXPECT_EQ(unload.op_type, OpType::UNLOAD);
  EXPECT_EQ(unload.device_id, "STATION_B");
  EXPECT_EQ(unload.round, 1);
  EXPECT_EQ(unload.attempt, 1);
  EXPECT_EQ(unload.status, OperationStatus::ISSUED);
  EXPECT_FALSE(unload.terminal_result.has_value());
  EXPECT_EQ(result.changes.operations.size(), 2u);
  EXPECT_EQ(result.changes.operations.count(NAV_DEST_OP_03), 1u);
  EXPECT_EQ(result.changes.operations.count(UNLOAD_OP_04), 1u);

  // 唯一的命令：SendStationOp{04, STATION_B, robot1, UNLOAD, CARGO-01}
  ASSERT_EQ(result.commands.size(), 1u);
  const SendStationOp * station_op = std::get_if<SendStationOp>(&result.commands[0]);
  ASSERT_NE(station_op, nullptr);
  EXPECT_EQ(station_op->op_id, UNLOAD_OP_04);
  EXPECT_EQ(station_op->station_id, "STATION_B");
  EXPECT_EQ(station_op->amr_id, "robot1");
  EXPECT_EQ(station_op->op_type, OpType::UNLOAD);
  EXPECT_EQ(station_op->cargo_id, "CARGO-01");

  // T14 不释放任何资源：A 早已释放，B 和 robot1 仍归 ORD-1；holdings、vehicles 都不写
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 记录 TO_DEST -> UNLOADING，I4：trigger_op_id 为 03
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::TO_DEST);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::UNLOADING);
  EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
  EXPECT_EQ(result.changes.events[0].trigger_op_id, std::string(NAV_DEST_OP_03));
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(DeviceResult, Illegal_StationResultInToDest_RecordedAlarmedNotProgramError)
{
  // 当前操作是去放货站的导航，却收到装卸成功：结果的种类与操作不符，转移表没有这一行。
  // 不能当作卸货成功（T17）完成订单
  Orchestrator orchestrator;
  setup_to_dest(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, NAV_DEST_OP_03, StationResultCode::SUCCEEDED);

  // 辅助函数中的 ASSERT 失败只结束它自己；不在这里停下，下面就会越界读 commands[0]
  ASSERT_NO_FATAL_FAILURE(
    expect_recorded_only(
      orchestrator, result, before, "转移表中没有这一行", true, "StationFinished"));
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, "ORD-000001");
  // ILLEGAL 不算接受了终结结果：03 仍为 ISSUED，没有 terminal_result
  const Operation nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_DEST);
  EXPECT_EQ(order.timer_generation, 3);
}

TEST(NavResult, T14_DestNotHeld_ProgramErrorNothingWritten)
{
  // 放货站不归本订单（不经 handle 直接释放）
  Orchestrator orchestrator;
  setup_to_dest(orchestrator);
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_station("ORD-000001", "STATION_B"),
    ResourceResult::OK);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_nav_result(NAV_DEST_OP_03, NavResult::SUCCEEDED));

  expect_t14_program_error_nothing_written(orchestrator, result, before);
  // 持有情况保持构造后的样子：A、B 都没有持有者，robot1 仍归 ORD-000001
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_B").has_value());
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

TEST(NavResult, T14_AmrIdMissing_ProgramErrorNothingWritten)
{
  // 订单没有 amr_id（T03 一定会写入它）；放货站仍归本订单，所以失败的是这一项而不是放货站检查
  Orchestrator orchestrator;
  setup_to_dest(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").amr_id = std::nullopt;
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_nav_result(NAV_DEST_OP_03, NavResult::SUCCEEDED));

  expect_t14_program_error_nothing_written(orchestrator, result, before);
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

TEST(NavResult, T14_OpIdCannotBeMade_ProgramErrorNothingWritten)
{
  // 订单内操作序号不合法，卸货操作号生成失败；放货站和 amr_id 都正常
  Orchestrator orchestrator;
  setup_to_dest(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").next_op_seq = 0;
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_nav_result(NAV_DEST_OP_03, NavResult::SUCCEEDED));

  expect_t14_program_error_nothing_written(orchestrator, result, before);
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

// ---------- 导航结果：T15、T16（去放货站的导航失败） ----------

TEST(NavResult, T15_NavDestFailedAttemptsLeft_WaitingRetry)
{
  // 导航上限 3、退避 5；装卸上限 1、退避 7：定时器时长必须是导航的 5，
  // 且第一次失败不能因为用了装卸上限而变成 T16
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 3;
  params.nav_backoff_sec = 5;
  params.station_max_attempts = 1;
  params.station_backoff_sec = 7;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_to_dest(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::FAILED);

  // 订单：仍为 TO_DEST，代次仍为 3，当前操作号仍是 03（等待重试）
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_DEST);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.active_op_id, std::string(NAV_DEST_OP_03));
  EXPECT_EQ(order.next_op_seq, 4);
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);
  // 只改了最近错误，订单照样进入 changes.orders；那里的状态、当前操作号、代次都没变
  // （04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_written(orchestrator, result, "ORD-000001", "T15：去放货站的导航失败，等待重试"));
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  const Order & changed = result.changes.orders.at("ORD-000001");
  EXPECT_EQ(changed.state, OrderState::TO_DEST);
  EXPECT_EQ(changed.active_op_id, std::string(NAV_DEST_OP_03));
  EXPECT_EQ(changed.timer_generation, 3);

  // 03：FAILED，终结结果 FAILED；没有生成 04
  const Operation nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(nav.status, OperationStatus::FAILED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::FAILED);
  EXPECT_EQ(nav.attempt, 1);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  ASSERT_EQ(result.changes.operations.count(NAV_DEST_OP_03), 1u);
  EXPECT_EQ(result.changes.operations.at(NAV_DEST_OP_03).status, OperationStatus::FAILED);
  EXPECT_FALSE(orchestrator.find_operation("ORD-000001-04-NAV_DEST").has_value());

  // 唯一的命令：StartTimer{backoff-ORD-000001, 5, 3}，带当前代次
  ASSERT_EQ(result.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&result.commands[0]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->timer_id, "backoff-ORD-000001");
  EXPECT_EQ(timer->duration_sec, 5);
  EXPECT_EQ(timer->generation, 3);

  // 一条前后状态相同的记录，原因含 T15，不带 trigger_op_id（不是成功推进）
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::TO_DEST);
  EXPECT_EQ(record.to_state, OrderState::TO_DEST);
  EXPECT_EQ(record.trigger, "NavFinished");
  EXPECT_NE(record.reason.find("T15"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_FALSE(record.trigger_op_id.has_value());

  // 资源不变：A 早已释放，B 和 robot1 仍归 ORD-1
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(NavResult, T16_NavDestFailedExhausted_NeedsReconciliationAlarm)
{
  // 导航上限 1、装卸上限 3：第一次失败就用尽，说明按导航上限判断；
  // 用错参数组（装卸上限 3）时，这里会变成 T15
  Orchestrator orchestrator;
  ASSERT_TRUE(orchestrator.configure(make_different_nav_and_station_params()));
  setup_to_dest(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::FAILED);

  // 订单：NEEDS_RECONCILIATION，代次 3 -> 4，货物位置保持 AMR，当前操作号仍是 03
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);
  EXPECT_EQ(order.active_op_id, std::string(NAV_DEST_OP_03));
  EXPECT_EQ(order.next_op_seq, 4);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 4);

  // 03：FAILED（不是 UNDETERMINED），终结结果 FAILED；没有生成新操作
  const Operation nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(nav.status, OperationStatus::FAILED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::FAILED);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  ASSERT_EQ(result.changes.operations.count(NAV_DEST_OP_03), 1u);
  EXPECT_EQ(result.changes.operations.at(NAV_DEST_OP_03).status, OperationStatus::FAILED);
  EXPECT_FALSE(orchestrator.find_operation(UNLOAD_OP_04).has_value());
  EXPECT_FALSE(orchestrator.find_operation("ORD-000001-04-NAV_DEST").has_value());

  // 资源保持：robot1 和 B 仍归 ORD-1，A 早已释放；holdings、vehicles 都不写
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 命令只有一条 RaiseAlarm：没有 StartTimer、SendStationOp、SendNav
  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, "ORD-000001");

  // 一条 TO_DEST -> NEEDS_RECONCILIATION 的记录，原因含 T16，不带 trigger_op_id
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::TO_DEST);
  EXPECT_EQ(record.to_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(record.trigger, "NavFinished");
  EXPECT_NE(record.reason.find("T16"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);

  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T16：去放货站的导航本轮尝试用尽，货在车上，转人工核验"));
}

TEST(NavResult, T15_WithDeviceNote_NoteAppendedToReasonAndLastError)
{
  Orchestrator orchestrator;
  setup_to_dest(orchestrator);

  const HandleResult result = send_nav_result_with_note(
    orchestrator, NAV_DEST_OP_03, NavResult::FAILED, "goal rejected by controller");

  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T15：去放货站的导航失败，等待重试；设备说明：goal rejected by controller"));
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_DEST);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 3);
}

TEST(NavResult, T16_WithDeviceNote_NoteInReasonLastErrorAndAlarm)
{
  // 报警由原因构成（“触发源：原因”），设备说明随原因一并进入报警
  Orchestrator orchestrator;
  ASSERT_TRUE(orchestrator.configure(make_different_nav_and_station_params()));
  setup_to_dest(orchestrator);

  const HandleResult result =
    send_nav_result_with_note(orchestrator, NAV_DEST_OP_03, NavResult::FAILED, "急停按钮被按下");

  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T16：去放货站的导航本轮尝试用尽，货在车上，转人工核验；设备说明：急停按钮被按下"));
  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(
    alarm->reason,
    "NavFinished：T16：去放货站的导航本轮尝试用尽，货在车上，转人工核验；设备说明：急停按钮被按下");
}

// ---------- T31：去放货站的导航被取消（非内核发起），转人工核验 ----------

TEST(NavResult, T31_NavDestCanceled_NeedsReconciliationResourcesKept)
{
  // 默认上限 3，第 1 次尝试就被取消：还有剩余次数，也不自动重发
  Orchestrator orchestrator;
  setup_to_dest(orchestrator);
  const HeldResources held_before = orchestrator.resources().held_by("ORD-000001");
  const std::size_t operation_count = orchestrator.operations().size();

  const HandleResult result = send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::CANCELED);

  NavCanceledExpectation expected;
  expected.from_state = OrderState::TO_DEST;
  expected.nav_op_id = NAV_DEST_OP_03;
  expected.cargo_location = CargoLocation::AMR;
  expected.generation = 4;
  expected.next_op_seq = 4;
  expected.station_ids = {"STATION_B"};  // 取货站已在 T10 释放
  expected.reason = "T31：去放货站的导航被取消（非内核发起），货在车上，转人工核验";
  expect_nav_canceled_escalated(orchestrator, result, held_before, operation_count, expected);
}

TEST(NavResult, T31_WithDeviceNoteAttemptsExhausted_NotT16)
{
  // 导航上限 1：这次若是失败就会按 T16 处理。已取消仍按 T31，操作记为 CANCELED，
  // 原因也是 T31 的；设备说明进入原因、last_error 和报警
  Orchestrator orchestrator;
  ASSERT_TRUE(orchestrator.configure(make_different_nav_and_station_params()));
  setup_to_dest(orchestrator);
  const HeldResources held_before = orchestrator.resources().held_by("ORD-000001");
  const std::size_t operation_count = orchestrator.operations().size();

  const HandleResult result =
    send_nav_result_with_note(orchestrator, NAV_DEST_OP_03, NavResult::CANCELED, "操作员接管");

  NavCanceledExpectation expected;
  expected.from_state = OrderState::TO_DEST;
  expected.nav_op_id = NAV_DEST_OP_03;
  expected.cargo_location = CargoLocation::AMR;
  expected.generation = 4;
  expected.next_op_seq = 4;
  expected.station_ids = {"STATION_B"};
  expected.reason =
    "T31：去放货站的导航被取消（非内核发起），货在车上，转人工核验；设备说明：操作员接管";
  expect_nav_canceled_escalated(orchestrator, result, held_before, operation_count, expected);
}

// ---------- T30、T31 之后的有效性过滤（E2）和收尾调度 ----------

namespace
{

// 已按 T30 或 T31 转人工核验的订单，同一次导航再报成功、失败、已取消，三种都按 E2 记为“重复”：
// 状态描述前后相同、只有一条记录、没有命令；操作仍为 CANCELED，最近错误仍是原来的原因。
// 调用方已完成布置，订单为 NEEDS_RECONCILIATION。
void expect_later_nav_results_recorded_duplicate(
  Orchestrator & orchestrator, const std::string & op_id, const std::string & record_reason,
  const std::string & last_error)
{
  for (const NavResult nav_result :
    {NavResult::SUCCEEDED, NavResult::FAILED, NavResult::CANCELED})
  {
    SCOPED_TRACE("再次收到的导航结果取值：" + std::to_string(static_cast<int>(nav_result)));
    const std::string before = describe_state(orchestrator);

    const HandleResult result = send_nav_result(orchestrator, op_id, nav_result);

    expect_recorded_only(orchestrator, result, before, "重复", false);
    ASSERT_EQ(result.changes.events.size(), 1u);
    const EventRecord & record = result.changes.events[0];
    EXPECT_EQ(record.order_id, std::string("ORD-000001"));
    EXPECT_EQ(record.from_state, OrderState::NEEDS_RECONCILIATION);
    EXPECT_EQ(record.to_state, OrderState::NEEDS_RECONCILIATION);
    EXPECT_EQ(record.reason, record_reason);
    const Operation nav = find_operation_or_fail(orchestrator, op_id);
    EXPECT_EQ(nav.status, OperationStatus::CANCELED);
    EXPECT_EQ(nav.terminal_result, TerminalResult::CANCELED);
    EXPECT_TRUE(last_error_kept(orchestrator, result, "ORD-000001", last_error));
  }
}

}  // namespace

TEST(EventValidity, E2_NavResultAfterT30_RecordedDuplicate)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);  // T30：代次 2
  ASSERT_EQ(
    find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::NEEDS_RECONCILIATION);

  expect_later_nav_results_recorded_duplicate(
    orchestrator, NAV_OP_01, "E2：重复，该操作已有终结结果（操作号：ORD-000001-01-NAV_SOURCE）",
    "T30：去取货站的导航被取消（非内核发起），转人工核验");
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
}

TEST(EventValidity, E2_NavResultAfterT31_RecordedDuplicate)
{
  Orchestrator orchestrator;
  setup_to_dest(orchestrator);
  send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::CANCELED);  // T31：代次 4
  ASSERT_EQ(
    find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::NEEDS_RECONCILIATION);

  expect_later_nav_results_recorded_duplicate(
    orchestrator, NAV_DEST_OP_03,
    "E2：重复，该操作已有终结结果（操作号：ORD-000001-03-NAV_DEST）",
    "T31：去放货站的导航被取消（非内核发起），货在车上，转人工核验");
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 4);
}

TEST(EventValidity, E2_NavCanceledWhileWaitingRetry_RecordedDuplicateNotT30)
{
  // 01 失败后等待重试（T06），订单仍为 TO_SOURCE、当前操作号仍是 01。01 又报已取消：
  // 它已有终结结果，按 E2 拦下，不执行 T30，退避到期后照常重发
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);  // T06
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);

  expect_recorded_only(orchestrator, result, before, "重复", false);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(
    result.changes.events[0].reason,
    "E2：重复，该操作已有终结结果（操作号：ORD-000001-01-NAV_SOURCE）");
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
  const Operation nav = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(nav.status, OperationStatus::FAILED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::FAILED);
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
}

TEST(Schedule, T30_SpareVehicleAvailable_AlarmAndDispatchInSameHandle)
{
  // 04 第 3.3 节：T30 处理结束后仍执行收尾轮询。robot2 空闲、订单 2（C->D）在排队：
  // 同一次处理中，订单 1 转人工核验并报警，订单 2 分给 robot2。两个订单的命令分开核对：
  // 订单 1 只有一条报警，订单 2 只有一条导航
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_one_dispatched_order(orchestrator));
  ASSERT_NO_FATAL_FAILURE(setup_spare_vehicle_and_queued_order(orchestrator));
  ASSERT_NO_FATAL_FAILURE(arm_spare_vehicle(orchestrator));

  const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);

  // 命令：先是订单 1 的报警，后是订单 2 的导航，没有别的
  ASSERT_EQ(result.commands.size(), 2u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, "ORD-000001");
  EXPECT_EQ(
    alarm->reason, "NavFinished：T30：去取货站的导航被取消（非内核发起），转人工核验");
  const SendNav * nav_command = std::get_if<SendNav>(&result.commands[1]);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, "ORD-000002-01-NAV_SOURCE");
  EXPECT_EQ(nav_command->amr_id, "robot2");
  EXPECT_EQ(nav_command->target, "STATION_C");

  // 记录：T30 在前，T03（SchedulePoll）在后
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.events[1].to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T30：去取货站的导航被取消（非内核发起），转人工核验"));

  // 订单 1 保持 robot1、A、B；robot2、C、D 归订单 2。代次：订单 1 为 1 -> 2，订单 2 为 0 -> 1
  const HeldResources first_held = orchestrator.resources().held_by("ORD-000001");
  EXPECT_EQ(first_held.amr_id, std::string("robot1"));
  EXPECT_EQ(first_held.station_ids, (std::vector<std::string>{"STATION_A", "STATION_B"}));
  const HeldResources second_held = orchestrator.resources().held_by("ORD-000002");
  EXPECT_EQ(second_held.amr_id, std::string("robot2"));
  EXPECT_EQ(second_held.station_ids, (std::vector<std::string>{"STATION_C", "STATION_D"}));
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  const Order second = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(second.state, OrderState::TO_SOURCE);
  EXPECT_EQ(second.timer_generation, 1);
  EXPECT_FALSE(result.program_error);
}

TEST(Schedule, T31_SpareVehicleAvailable_AlarmAndDispatchInSameHandle)
{
  // 与上一个测试相同，只是订单 1 在去放货站途中被取消（T31，04 第 3.3 节、第 6 节）：
  // 同一次处理中，订单 1 转人工核验并报警，订单 2 分给 robot2
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_to_dest(orchestrator));
  ASSERT_NO_FATAL_FAILURE(setup_spare_vehicle_and_queued_order(orchestrator));
  ASSERT_NO_FATAL_FAILURE(arm_spare_vehicle(orchestrator));

  const HandleResult result = send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::CANCELED);

  // 命令：先是订单 1 的报警，后是订单 2 的导航，没有别的
  ASSERT_EQ(result.commands.size(), 2u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, "ORD-000001");
  EXPECT_EQ(
    alarm->reason,
    "NavFinished：T31：去放货站的导航被取消（非内核发起），货在车上，转人工核验");
  const SendNav * nav_command = std::get_if<SendNav>(&result.commands[1]);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, "ORD-000002-01-NAV_SOURCE");
  EXPECT_EQ(nav_command->amr_id, "robot2");
  EXPECT_EQ(nav_command->target, "STATION_C");

  // 记录：T31 在前，T03（SchedulePoll）在后
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::TO_DEST);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(result.changes.events[0].trigger, "NavFinished");
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.events[1].from_state, OrderState::QUEUED);
  EXPECT_EQ(result.changes.events[1].to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T31：去放货站的导航被取消（非内核发起），货在车上，转人工核验"));

  // 订单 1 保持 robot1 和 B（A 已在 T10 释放）；robot2、C、D 归订单 2。
  // 代次：订单 1 为 3 -> 4，订单 2 为 0 -> 1
  const HeldResources first_held = orchestrator.resources().held_by("ORD-000001");
  EXPECT_EQ(first_held.amr_id, std::string("robot1"));
  EXPECT_EQ(first_held.station_ids, std::vector<std::string>{"STATION_B"});
  const HeldResources second_held = orchestrator.resources().held_by("ORD-000002");
  EXPECT_EQ(second_held.amr_id, std::string("robot2"));
  EXPECT_EQ(second_held.station_ids, (std::vector<std::string>{"STATION_C", "STATION_D"}));
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 4);
  const Order second = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(second.state, OrderState::TO_SOURCE);
  EXPECT_EQ(second.timer_generation, 1);
  EXPECT_FALSE(result.program_error);
}

TEST(EventValidity, E2_DuplicateNavDestFailure_NoSecondTimer)
{
  // 07 的例子：同一个失败结果到达两次，不扣第二次尝试次数，不启动第二个定时器
  Orchestrator orchestrator;
  setup_to_dest(orchestrator);
  send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::FAILED);  // T15
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::FAILED);

  expect_recorded_only(orchestrator, result, before, "重复", false);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(find_operation_or_fail(orchestrator, NAV_DEST_OP_03).attempt, 1);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_DEST);
  EXPECT_EQ(order.timer_generation, 3);
}

// ---------- 装卸结果：T17（卸货成功，订单完成） ----------

namespace
{

// 布置“到 UNLOADING”：到 TO_DEST，再收到 03 导航成功（T14）。ORD-000001 为 UNLOADING，代次 4，
// 当前操作 04（UNLOAD，ISSUED，没有终结结果）；B 和 robot1 仍归 ORD-000001。
void setup_unloading(Orchestrator & orchestrator)
{
  setup_to_dest(orchestrator);
  send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::SUCCEEDED);
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  ASSERT_EQ(order->state, OrderState::UNLOADING);
  ASSERT_EQ(order->active_op_id, std::string(UNLOAD_OP_04));
  ASSERT_EQ(order->timer_generation, 4);
}

// 结果里恰好有一条命令且是 SendStationOp 时返回它，否则返回空指针。
const SendStationOp * only_send_station_op(const HandleResult & result)
{
  if (result.commands.size() != 1u) {
    return nullptr;
  }
  return std::get_if<SendStationOp>(&result.commands[0]);
}

// T17 检查不通过、什么都没写的约定（到 UNLOADING 之后构造内部不一致，04 卸货成功）：
// program_error 为 true；没有应答；一条记录、一条报警，没有其他命令；
// 不写订单、操作、资源、车辆，状态描述与构造后相同；订单仍为 UNLOADING，代次 4；
// 04 仍为 ISSUED、没有终结结果。
void expect_t17_program_error_nothing_written(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before)
{
  EXPECT_TRUE(result.program_error);
  EXPECT_FALSE(result.reply.has_value());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  EXPECT_FALSE(result.changes.events[0].trigger_op_id.has_value());
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::UNLOADING);
  EXPECT_EQ(order.timer_generation, 4);
  const Operation unload = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  EXPECT_EQ(unload.status, OperationStatus::ISSUED);
  EXPECT_FALSE(unload.terminal_result.has_value());
}

}  // namespace

TEST(StationResult, T17_UnloadSucceeded_CompletedReleased)
{
  Orchestrator orchestrator;
  setup_unloading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::SUCCEEDED);

  // 订单：COMPLETED，代次 4 -> 5，货物位置 DEST；amr_id、当前操作号保留，序号不变
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::COMPLETED);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.cargo_location, CargoLocation::DEST);
  EXPECT_EQ(order.amr_id, std::string("robot1"));
  EXPECT_EQ(order.active_op_id, std::string(UNLOAD_OP_04));
  EXPECT_EQ(order.next_op_seq, 5);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::COMPLETED);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 5);

  // 04：SUCCEEDED，终结结果 SUCCEEDED；03 不变；没有新操作
  const Operation unload = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  EXPECT_EQ(unload.status, OperationStatus::SUCCEEDED);
  EXPECT_EQ(unload.terminal_result, TerminalResult::SUCCEEDED);
  EXPECT_EQ(
    find_operation_or_fail(orchestrator, NAV_DEST_OP_03).status,
    OperationStatus::SUCCEEDED);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  ASSERT_EQ(result.changes.operations.count(UNLOAD_OP_04), 1u);
  EXPECT_FALSE(orchestrator.find_operation("ORD-000001-05-UNLOAD").has_value());

  // 资源：A、B、robot1 都没有持有者，robot1 回到 AVAILABLE（V02）；
  // holdings 中 ORD-000001 为空结构，vehicles 中有 robot1
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  ASSERT_EQ(result.changes.holdings.count("ORD-000001"), 1u);
  EXPECT_FALSE(result.changes.holdings.at("ORD-000001").amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at("ORD-000001").station_ids.empty());
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);

  // 记录 UNLOADING -> COMPLETED，I4：trigger_op_id 为 04；没有任何命令，没有报警
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::UNLOADING);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::COMPLETED);
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  EXPECT_EQ(result.changes.events[0].trigger_op_id, std::string(UNLOAD_OP_04));
  EXPECT_NE(result.changes.events[0].reason.find("T17"), std::string::npos);
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(StationResult, T17_HoldingsNotAsExpected_ProgramError)
{
  // 放货站不归本订单（不经 handle 直接释放）；车仍归本订单、amr_id 仍在，只有这一项检查失败
  Orchestrator orchestrator;
  setup_unloading(orchestrator);
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_station("ORD-000001", "STATION_B"),
    ResourceResult::OK);
  ASSERT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
  ASSERT_TRUE(find_order_or_fail(orchestrator, "ORD-000001").amr_id.has_value());
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_station_result(UNLOAD_OP_04, StationResultCode::SUCCEEDED));

  expect_t17_program_error_nothing_written(orchestrator, result, before);
  // 先检查、后写入：车没有被释放
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_B").has_value());
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

TEST(StationResult, T17_AmrNotHeldByOrder_ProgramError)
{
  // 车不归本订单（不经 handle 直接释放）；放货站仍归本订单、amr_id 仍在，只有这一项检查失败
  Orchestrator orchestrator;
  setup_unloading(orchestrator);
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_amr("ORD-000001", "robot1"),
    ResourceResult::OK);
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  ASSERT_TRUE(find_order_or_fail(orchestrator, "ORD-000001").amr_id.has_value());
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_station_result(UNLOAD_OP_04, StationResultCode::SUCCEEDED));

  expect_t17_program_error_nothing_written(orchestrator, result, before);
  // 先检查、后写入：放货站没有被释放
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
}

TEST(StationResult, T17_AmrIdMissing_ProgramError)
{
  // 订单没有 amr_id（T03 一定会写入它）；车和放货站仍归本订单，只有这一项检查失败
  Orchestrator orchestrator;
  setup_unloading(orchestrator);
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").amr_id = std::nullopt;
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  ASSERT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_station_result(UNLOAD_OP_04, StationResultCode::SUCCEEDED));

  expect_t17_program_error_nothing_written(orchestrator, result, before);
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

TEST(StationResult, T17_ExtraSourceStationHeld_ProgramError)
{
  // 订单名下多出取货站：车和放货站都归本订单、amr_id 仍在，只多了一项取货站。
  // ResourceManager 没有单独申请一个站的接口，用先 release_all、再 try_acquire_all 构造
  Orchestrator orchestrator;
  setup_unloading(orchestrator);
  ResourceManager & resources = OrchestratorTestAccess::resources(orchestrator);
  resources.release_all("ORD-000001");
  ASSERT_EQ(
    resources.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::OK);
  // 构造后先确认：只多了取货站，其余与布置时相同
  const HeldResources held = orchestrator.resources().held_by("ORD-000001");
  ASSERT_EQ(held.amr_id, std::string("robot1"));
  ASSERT_EQ(held.station_ids, (std::vector<std::string>{"STATION_A", "STATION_B"}));
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  ASSERT_EQ(vehicle->state, VehicleState::ASSIGNED);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(order.state, OrderState::UNLOADING);
  ASSERT_EQ(order.amr_id, std::string("robot1"));
  ASSERT_EQ(order.active_op_id, std::string(UNLOAD_OP_04));
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_station_result(UNLOAD_OP_04, StationResultCode::SUCCEEDED));

  expect_t17_program_error_nothing_written(orchestrator, result, before);
  // 先检查、后写入：三项资源都没有被释放
  const HeldResources after = orchestrator.resources().held_by("ORD-000001");
  EXPECT_EQ(after.amr_id, std::string("robot1"));
  EXPECT_EQ(after.station_ids, (std::vector<std::string>{"STATION_A", "STATION_B"}));
}

TEST(Schedule, T17_Completed_NextQueuedOrderDispatched)
{
  // 只有一台车 robot1：订单 2（C->B，CARGO-02）要等车和放货站 B 都被订单 1 释放才能分配
  Orchestrator orchestrator;
  setup_unloading(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_B", "CARGO-02")),
    "ORD-000002");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::SUCCEEDED);

  // 订单 1：T17，代次 4 -> 5
  const Order order1 = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order1.state, OrderState::COMPLETED);
  EXPECT_EQ(order1.timer_generation, 5);

  // 订单 2：T03，代次 0 -> 1，由 robot1 执行
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order2.timer_generation, 1);
  EXPECT_EQ(order2.amr_id, std::string("robot1"));
  EXPECT_EQ(order2.active_op_id, std::string("ORD-000002-01-NAV_SOURCE"));

  // 记录：T17 在前（触发源 StationFinished，带 trigger_op_id），T03 在后（触发源 SchedulePoll）
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::COMPLETED);
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  EXPECT_EQ(result.changes.events[0].trigger_op_id, std::string(UNLOAD_OP_04));
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.events[1].from_state, OrderState::QUEUED);
  EXPECT_EQ(result.changes.events[1].to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");

  // 命令：只有订单 2 的 SendNav，目标是它的取货站 C
  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, "ORD-000002-01-NAV_SOURCE");
  EXPECT_EQ(nav->amr_id, "robot1");
  EXPECT_EQ(nav->target, "STATION_C");

  // 资源：订单 1 名下已空，robot1 和 C、B 归订单 2
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000002"));
  EXPECT_EQ(resources.owner_of_station("STATION_C"), std::string("ORD-000002"));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000002"));
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(result.program_error);
}

// ---------- 完整主线 ----------

TEST(Orchestrator, T01ToT17_HappyPath_CommandSequence)
{
  // 只用公开的事件推进。robot1 先上线但不就绪：提交（T01）后订单留在 QUEUED，代次 0；
  // robot1 就绪时才被调度（T03），这样代次从 0 开始每一步都能看到
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * station : {"STATION_A", "STATION_B", "STATION_C", "STATION_D"}) {
    send_online(orchestrator, station);
    send_ready(orchestrator, station, true);
  }
  send_online(orchestrator, "robot1");

  // T01：QUEUED，代次 0，没有命令
  const HandleResult submitted =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  ASSERT_TRUE(submitted.reply.has_value());
  ASSERT_TRUE(submitted.reply->accepted);
  Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::QUEUED);
  EXPECT_EQ(order.timer_generation, 0);
  EXPECT_TRUE(submitted.commands.empty());

  // T03：操作 01，SendNav{01, robot1, STATION_A}，代次 1
  const HandleResult dispatched = send_ready(orchestrator, "robot1", true);
  order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  const SendNav * nav1 = only_send_nav(dispatched);
  ASSERT_NE(nav1, nullptr);
  EXPECT_EQ(nav1->op_id, NAV_OP_01);
  EXPECT_EQ(nav1->amr_id, "robot1");
  EXPECT_EQ(nav1->target, "STATION_A");

  // T05：操作 02，SendStationOp{02, STATION_A, robot1, LOAD, CARGO-01}，代次 2
  const HandleResult loading = send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);
  order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.active_op_id, std::string(LOAD_OP_02));
  const SendStationOp * load = only_send_station_op(loading);
  ASSERT_NE(load, nullptr);
  EXPECT_EQ(load->op_id, LOAD_OP_02);
  EXPECT_EQ(load->station_id, "STATION_A");
  EXPECT_EQ(load->amr_id, "robot1");
  EXPECT_EQ(load->op_type, OpType::LOAD);
  EXPECT_EQ(load->cargo_id, "CARGO-01");

  // T10：操作 03，SendNav{03, robot1, STATION_B}，代次 3
  const HandleResult to_dest =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);
  order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_DEST);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.active_op_id, std::string(NAV_DEST_OP_03));
  const SendNav * nav3 = only_send_nav(to_dest);
  ASSERT_NE(nav3, nullptr);
  EXPECT_EQ(nav3->op_id, NAV_DEST_OP_03);
  EXPECT_EQ(nav3->amr_id, "robot1");
  EXPECT_EQ(nav3->target, "STATION_B");

  // T14：操作 04，SendStationOp{04, STATION_B, robot1, UNLOAD, CARGO-01}，代次 4
  const HandleResult unloading =
    send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::SUCCEEDED);
  order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::UNLOADING);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.active_op_id, std::string(UNLOAD_OP_04));
  const SendStationOp * unload = only_send_station_op(unloading);
  ASSERT_NE(unload, nullptr);
  EXPECT_EQ(unload->op_id, UNLOAD_OP_04);
  EXPECT_EQ(unload->station_id, "STATION_B");
  EXPECT_EQ(unload->amr_id, "robot1");
  EXPECT_EQ(unload->op_type, OpType::UNLOAD);
  EXPECT_EQ(unload->cargo_id, "CARGO-01");

  // T17：COMPLETED，代次 5，没有命令；资源全部释放
  const HandleResult completed =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::SUCCEEDED);
  order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::COMPLETED);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.cargo_location, CargoLocation::DEST);
  EXPECT_TRUE(completed.commands.empty());
  EXPECT_FALSE(completed.program_error);
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_B").has_value());
}

// ---------- 装卸结果：T18、T19（卸货被拒、失败与 FAULT） ----------

namespace
{

// T18 已执行的约定（到 UNLOADING 之后 04 被拒或失败，本轮还有尝试次数）：
// 订单仍为 UNLOADING，代次仍为 4，当前操作号仍是 04，货物位置仍为 AMR；订单只改了最近错误，
// 照样进入 changes.orders，那里的状态、当前操作号、代次同样没变（最近错误由调用处核对）；
// 04 为 FAILED、终结结果为 expected_terminal，changes.operations 中只有它，没有生成 05；
// 唯一的命令是 StartTimer{backoff-ORD-000001, expected_backoff_sec, 4}（带当前代次）；
// 一条 UNLOADING -> UNLOADING 的记录，触发源 StationFinished，原因含 T18，不带 trigger_op_id；
// B 和 robot1 仍归 ORD-000001，holdings、vehicles 都不写；没有应答；不是程序错误。
void expect_t18_applied(
  const Orchestrator & orchestrator, const HandleResult & result,
  TerminalResult expected_terminal, int expected_backoff_sec)
{
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::UNLOADING);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.active_op_id, std::string(UNLOAD_OP_04));
  EXPECT_EQ(order.next_op_seq, 5);
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  const Order & changed = result.changes.orders.at("ORD-000001");
  EXPECT_EQ(changed.state, OrderState::UNLOADING);
  EXPECT_EQ(changed.active_op_id, std::string(UNLOAD_OP_04));
  EXPECT_EQ(changed.timer_generation, 4);

  const Operation unload = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  EXPECT_EQ(unload.status, OperationStatus::FAILED);
  EXPECT_EQ(unload.terminal_result, expected_terminal);
  EXPECT_EQ(unload.attempt, 1);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  ASSERT_EQ(result.changes.operations.count(UNLOAD_OP_04), 1u);
  EXPECT_EQ(result.changes.operations.at(UNLOAD_OP_04).status, OperationStatus::FAILED);
  EXPECT_FALSE(orchestrator.find_operation("ORD-000001-05-UNLOAD").has_value());

  ASSERT_EQ(result.commands.size(), 1u);
  const StartTimer * timer = std::get_if<StartTimer>(&result.commands[0]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->timer_id, "backoff-ORD-000001");
  EXPECT_EQ(timer->duration_sec, expected_backoff_sec);
  EXPECT_EQ(timer->generation, 4);

  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::UNLOADING);
  EXPECT_EQ(record.to_state, OrderState::UNLOADING);
  EXPECT_EQ(record.trigger, "StationFinished");
  EXPECT_NE(record.reason.find("T18"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_FALSE(record.trigger_op_id.has_value());

  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

// T19 已执行的约定（到 UNLOADING 之后 04 返回 FAULT，或被拒、失败而本轮已用尽）：
// 订单 NEEDS_RECONCILIATION，代次 4 -> 5，货物位置为 expected_cargo，当前操作号仍是 04，
// changes.orders 相同，没有生成 05；04 为 expected_status、终结结果为 expected_terminal，
// changes.operations 中只有它；车和放货站仍归 ORD-000001，robot1 仍为 ASSIGNED，
// holdings、vehicles 都不写；命令只有一条关联 ORD-000001 的 RaiseAlarm
// （没有 StartTimer、SendStationOp、SendNav）；
// 一条 UNLOADING -> NEEDS_RECONCILIATION 的记录，触发源 StationFinished，原因含 T19，
// 不带 trigger_op_id；没有应答；不是程序错误。
void expect_t19_applied(
  const Orchestrator & orchestrator, const HandleResult & result,
  OperationStatus expected_status, TerminalResult expected_terminal, CargoLocation expected_cargo)
{
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.cargo_location, expected_cargo);
  EXPECT_EQ(order.active_op_id, std::string(UNLOAD_OP_04));
  EXPECT_EQ(order.next_op_seq, 5);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 5);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").cargo_location, expected_cargo);

  const Operation unload = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  EXPECT_EQ(unload.status, expected_status);
  EXPECT_EQ(unload.terminal_result, expected_terminal);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  ASSERT_EQ(result.changes.operations.count(UNLOAD_OP_04), 1u);
  EXPECT_EQ(result.changes.operations.at(UNLOAD_OP_04).status, expected_status);
  EXPECT_FALSE(orchestrator.find_operation("ORD-000001-05-UNLOAD").has_value());

  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, "ORD-000001");

  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::UNLOADING);
  EXPECT_EQ(record.to_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(record.trigger, "StationFinished");
  EXPECT_NE(record.reason.find("T19"), std::string::npos) << "实际原因：" << record.reason;
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

}  // namespace

TEST(StationResult, T18_UnloadRejectedAttemptsLeft_WaitingRetry)
{
  // 导航上限 1、退避 5；装卸上限 3、退避 7：定时器时长必须是装卸的 7，
  // 且第一次被拒不能因为用了导航上限而变成 T19
  Orchestrator orchestrator;
  ASSERT_TRUE(orchestrator.configure(make_different_nav_and_station_params()));
  setup_unloading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::REJECTED);

  expect_t18_applied(orchestrator, result, TerminalResult::REJECTED, 7);
  EXPECT_TRUE(
    last_error_written(orchestrator, result, "ORD-000001", "T18：卸货被拒或失败，等待重试"));
}

TEST(StationResult, T18_UnloadFailedAttemptsLeft_WaitingRetry)
{
  // 与 T18_UnloadRejectedAttemptsLeft 的区别是设备给的是 FAILED：终结结果记为 FAILED，
  // 操作状态 FAILED，订单仍是 UNLOADING、代次不变，等待退避（装卸退避 7）
  Orchestrator orchestrator;
  ASSERT_TRUE(orchestrator.configure(make_different_nav_and_station_params()));
  setup_unloading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::FAILED);

  expect_t18_applied(orchestrator, result, TerminalResult::FAILED, 7);
  EXPECT_TRUE(
    last_error_written(orchestrator, result, "ORD-000001", "T18：卸货被拒或失败，等待重试"));
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::UNLOADING);
  EXPECT_EQ(order.timer_generation, 4);
  const Operation unload = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  EXPECT_EQ(unload.status, OperationStatus::FAILED);
  EXPECT_EQ(unload.terminal_result, TerminalResult::FAILED);
}

TEST(StationResult, T19_UnloadFailedExhausted_NeedsReconciliationCargoOnAmr)
{
  // 装卸上限 1、导航上限 3：第一次失败就用尽，说明按装卸上限判断；
  // 用错参数组（导航上限 3）时，这里会变成 T18
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 3;
  params.nav_backoff_sec = 5;
  params.station_max_attempts = 1;
  params.station_backoff_sec = 7;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_unloading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::FAILED);

  // 设备明确报告失败：04 为 FAILED（不是 UNDETERMINED），货物位置保持 AMR
  expect_t19_applied(
    orchestrator, result, OperationStatus::FAILED, TerminalResult::FAILED, CargoLocation::AMR);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001", "T19：卸货本轮尝试用尽，货仍在车上，转人工核验"));
}

TEST(StationResult, T19_UnloadRejectedExhausted_NeedsReconciliationCargoOnAmr)
{
  // 装卸上限 1：第一次被拒就用尽。与 T19_UnloadFailedExhausted 的区别是设备给的是 REJECTED：
  // 终结结果记为 REJECTED，操作状态仍是 FAILED（不是 UNDETERMINED），货物位置保持 AMR
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 3;
  params.nav_backoff_sec = 5;
  params.station_max_attempts = 1;
  params.station_backoff_sec = 7;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_unloading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::REJECTED);

  expect_t19_applied(
    orchestrator, result, OperationStatus::FAILED, TerminalResult::REJECTED, CargoLocation::AMR);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(order.timer_generation, 5);
  const Operation unload = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  EXPECT_EQ(unload.status, OperationStatus::FAILED);
  EXPECT_EQ(unload.terminal_result, TerminalResult::REJECTED);
}

TEST(StationResult, T19_UnloadFault_NeedsReconciliationUndetermined)
{
  // 默认参数下 FAULT 不看尝试次数，第一次就转人工
  Orchestrator orchestrator;
  setup_unloading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::FAULT);

  // 结果无法判定：04 为 UNDETERMINED，终结结果 FAULT，货物位置 UNKNOWN
  expect_t19_applied(
    orchestrator, result, OperationStatus::UNDETERMINED, TerminalResult::FAULT,
    CargoLocation::UNKNOWN);
  EXPECT_EQ(result.changes.events[0].reason.find("结果码不是合法取值"), std::string::npos);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001", "T19：卸货返回 FAULT，结果无法判定，转人工核验"));
}

TEST(StationResult, T19_UnknownResultCode_TreatedAsFault)
{
  // 09 第 2.5 节：无法识别的结果码按 FAULT 处理，得到与上一条相同的 T19；
  // 记录和报警的原因都以“结果码不是合法取值（取值：99）”的说明结尾；
  // 仍只有 T19 自己的一条报警，没有另外的“非法输入”报警
  Orchestrator orchestrator;
  setup_unloading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, static_cast<StationResultCode>(99));

  expect_t19_applied(
    orchestrator, result, OperationStatus::UNDETERMINED, TerminalResult::FAULT,
    CargoLocation::UNKNOWN);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_TRUE(ends_with(result.changes.events[0].reason, INVALID_CODE_99_NOTE))
    << "实际原因：" << result.changes.events[0].reason;
  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_TRUE(ends_with(alarm->reason, INVALID_CODE_99_NOTE)) << "实际原因：" << alarm->reason;

  // 实际触发了 T19：最近错误是含注明的完整原因；注明在记录和报警中各只出现一次
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T19：卸货返回 FAULT，结果无法判定，转人工核验；结果码不是合法取值（取值：99），"
      "按 FAULT 参与判断"));
  EXPECT_EQ(
    alarm->reason,
    "StationFinished：T19：卸货返回 FAULT，结果无法判定，转人工核验；"
    "结果码不是合法取值（取值：99），按 FAULT 参与判断");
  EXPECT_EQ(count_occurrences(alarm->reason, INVALID_CODE_99_NOTE), 1);
  EXPECT_EQ(count_occurrences(result.changes.events[0].reason, INVALID_CODE_99_NOTE), 1);
}

TEST(EventValidity, E2_DuplicateUnloadRejected_NoSecondTimer)
{
  Orchestrator orchestrator;
  setup_unloading(orchestrator);
  send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::REJECTED);  // T18
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::REJECTED);

  // 第二次：记为“重复”，没有 StartTimer，尝试次数和代次都不变
  expect_recorded_only(orchestrator, result, before, "重复", false, "StationFinished");
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::UNLOADING);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(find_operation_or_fail(orchestrator, UNLOAD_OP_04).attempt, 1);
}

// ---------- 装卸结果码的取值范围（05 StationOperation 的 code 为 uint8） ----------

TEST(StationResult, T13_ResultCode255_ValueRecordedInFull)
{
  // uint8 的最大值：枚举的底层类型要能表示它，注明的取值才不会变成别的数
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, static_cast<StationResultCode>(255));

  expect_t13_applied(orchestrator, result);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T13：装货返回 FAULT，结果无法判定，转人工核验；"
      "结果码不是合法取值（取值：255），按 FAULT 参与判断"));
  EXPECT_EQ(
    only_alarm_reason_or_fail(result),
    "StationFinished：T13：装货返回 FAULT，结果无法判定，转人工核验；"
    "结果码不是合法取值（取值：255），按 FAULT 参与判断");
}

TEST(StationResult, T13_ResultCode4_ValueRecordedInFull)
{
  // 4 是紧挨合法范围（0–3）的第一个非法值：不能被当作 FAULT 而漏掉注明
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, static_cast<StationResultCode>(4));

  expect_t13_applied(orchestrator, result);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T13：装货返回 FAULT，结果无法判定，转人工核验；"
      "结果码不是合法取值（取值：4），按 FAULT 参与判断"));
  EXPECT_EQ(
    only_alarm_reason_or_fail(result),
    "StationFinished：T13：装货返回 FAULT，结果无法判定，转人工核验；"
    "结果码不是合法取值（取值：4），按 FAULT 参与判断");
}

// ---------- 装卸结果的设备说明写入原因（04 第 2 节“最近错误”） ----------
// 期望值都写成完整的字面量。说明为空时不加“；设备说明：”，由上面不带说明的 T11、T12、T13、T18、T19
// 测试核对（它们同样用 last_error_written 比较全文）。

TEST(StationResult, T11_WithDeviceNote_NoteAppendedToReasonAndLastError)
{
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  // 说明含空格和中英文标点：原文照搬，不截断、不过滤
  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, StationResultCode::REJECTED, "busy: cycle 12 (上一件尚未取走)");

  expect_t11_applied(orchestrator, result, TerminalResult::REJECTED, 2);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T11：装货被拒或失败，等待重试；设备说明：busy: cycle 12 (上一件尚未取走)"));
}

TEST(StationResult, T12_WithDeviceNote_NoteAppendedToReasonAndLastError)
{
  // 装卸上限 1：第一次失败就用尽
  Orchestrator orchestrator;
  CoreParams params;
  params.station_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_loading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, StationResultCode::FAILED, "未检测到货物");

  expect_t12_applied(orchestrator, result);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T12：装货本轮尝试用尽，订单失败；设备说明：未检测到货物"));
}

TEST(StationResult, T13_FaultWithDeviceNote_NoteInReasonLastErrorAndAlarm)
{
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, StationResultCode::FAULT, "夹爪卡住");

  expect_t13_applied(orchestrator, result);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T13：装货返回 FAULT，结果无法判定，转人工核验；设备说明：夹爪卡住"));
  EXPECT_EQ(
    only_alarm_reason_or_fail(result),
    "StationFinished：T13：装货返回 FAULT，结果无法判定，转人工核验；设备说明：夹爪卡住");
}

TEST(StationResult, T18_WithDeviceNote_NoteAppendedToReasonAndLastError)
{
  Orchestrator orchestrator;
  setup_unloading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, UNLOAD_OP_04, StationResultCode::FAILED, "放货位被占用");

  expect_t18_applied(orchestrator, result, TerminalResult::FAILED, 2);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T18：卸货被拒或失败，等待重试；设备说明：放货位被占用"));
}

TEST(StationResult, T19_ExhaustedWithDeviceNote_NoteInReasonLastErrorAndAlarm)
{
  // T19 的“尝试用尽”分支：装卸上限 1，第一次失败就用尽
  Orchestrator orchestrator;
  CoreParams params;
  params.station_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_unloading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, UNLOAD_OP_04, StationResultCode::FAILED, "放货位被占用");

  expect_t19_applied(
    orchestrator, result, OperationStatus::FAILED, TerminalResult::FAILED, CargoLocation::AMR);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T19：卸货本轮尝试用尽，货仍在车上，转人工核验；设备说明：放货位被占用"));
  EXPECT_EQ(
    only_alarm_reason_or_fail(result),
    "StationFinished：T19：卸货本轮尝试用尽，货仍在车上，转人工核验；设备说明：放货位被占用");
}

TEST(StationResult, T19_FaultWithDeviceNote_NoteInReasonLastErrorAndAlarm)
{
  // T19 的 FAULT 分支
  Orchestrator orchestrator;
  setup_unloading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, UNLOAD_OP_04, StationResultCode::FAULT, "光电传感器无信号");

  expect_t19_applied(
    orchestrator, result, OperationStatus::UNDETERMINED, TerminalResult::FAULT,
    CargoLocation::UNKNOWN);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T19：卸货返回 FAULT，结果无法判定，转人工核验；设备说明：光电传感器无信号"));
  EXPECT_EQ(
    only_alarm_reason_or_fail(result),
    "StationFinished：T19：卸货返回 FAULT，结果无法判定，转人工核验；设备说明：光电传感器无信号");
}

TEST(StationResult, T13_InvalidCodeWithDeviceNote_CodeNoteBeforeDeviceNote)
{
  // 结果码非法又带设备说明：先注明结果码，再加设备说明
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, static_cast<StationResultCode>(7), "夹爪卡住");

  expect_t13_applied(orchestrator, result);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T13：装货返回 FAULT，结果无法判定，转人工核验；"
      "结果码不是合法取值（取值：7），按 FAULT 参与判断；设备说明：夹爪卡住"));
  EXPECT_EQ(
    only_alarm_reason_or_fail(result),
    "StationFinished：T13：装货返回 FAULT，结果无法判定，转人工核验；"
    "结果码不是合法取值（取值：7），按 FAULT 参与判断；设备说明：夹爪卡住");
}

TEST(StationResult, T19_InvalidCodeWithDeviceNote_CodeNoteBeforeDeviceNote)
{
  Orchestrator orchestrator;
  setup_unloading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, UNLOAD_OP_04, static_cast<StationResultCode>(7), "光电传感器无信号");

  expect_t19_applied(
    orchestrator, result, OperationStatus::UNDETERMINED, TerminalResult::FAULT,
    CargoLocation::UNKNOWN);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T19：卸货返回 FAULT，结果无法判定，转人工核验；"
      "结果码不是合法取值（取值：7），按 FAULT 参与判断；设备说明：光电传感器无信号"));
  EXPECT_EQ(
    only_alarm_reason_or_fail(result),
    "StationFinished：T19：卸货返回 FAULT，结果无法判定，转人工核验；"
    "结果码不是合法取值（取值：7），按 FAULT 参与判断；设备说明：光电传感器无信号");
}

TEST(StationResult, T13_DeviceNoteContainsCodeNoteLegalFault_AppendedVerbatim)
{
  // 设备说明自己就写着结果码的注明和“；设备说明：”：按原文拼接，不识别、不去重。
  // 结果码是合法的 FAULT，内核不加注明，原因中的注明文字只来自设备说明
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, StationResultCode::FAULT,
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断；设备说明：夹爪卡住");

  expect_t13_applied(orchestrator, result);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T13：装货返回 FAULT，结果无法判定，转人工核验；设备说明："
      "；结果码不是合法取值（取值：99），按 FAULT 参与判断；设备说明：夹爪卡住"));
  EXPECT_EQ(
    only_alarm_reason_or_fail(result),
    "StationFinished：T13：装货返回 FAULT，结果无法判定，转人工核验；设备说明："
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断；设备说明：夹爪卡住");
}

TEST(StationResult, T13_DeviceNoteContainsCodeNoteInvalidCode_AppendedVerbatim)
{
  // 与上一条相同的设备说明，结果码是非法的 99：内核仍先加自己的注明，再原样附上设备说明，
  // 所以同一段注明出现两次
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, static_cast<StationResultCode>(99),
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断；设备说明：夹爪卡住");

  expect_t13_applied(orchestrator, result);
  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T13：装货返回 FAULT，结果无法判定，转人工核验；"
      "结果码不是合法取值（取值：99），按 FAULT 参与判断；设备说明："
      "；结果码不是合法取值（取值：99），按 FAULT 参与判断；设备说明：夹爪卡住"));
  EXPECT_EQ(
    only_alarm_reason_or_fail(result),
    "StationFinished：T13：装货返回 FAULT，结果无法判定，转人工核验；"
    "结果码不是合法取值（取值：99），按 FAULT 参与判断；设备说明："
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断；设备说明：夹爪卡住");
}

// ---------- 不加设备说明的情形（04 第 2 节“最近错误”） ----------
// 成功推进（T10、T17）、被 E1、E2、E5 拦截、转移表没有这一行（ILLEGAL）和程序错误时，
// 设备说明都不进入记录；结果码非法时，这些记录和报警只补结果码的注明。
// 期望值都写成完整的字面量，比较整段文字。

TEST(StationResult, T10_WithDeviceNote_ReasonUnchangedLastErrorKept)
{
  // T10 不是异常转移：装货成功时带着的设备说明不拼进原因
  Orchestrator orchestrator;
  setup_loading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED, "装货完成，重量 12.5kg");

  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].reason, "T10：装货成功，释放取货站，下发去放货站的导航");
  EXPECT_TRUE(last_error_kept(orchestrator, result, "ORD-000001", std::nullopt));
  EXPECT_NE(only_send_nav(result), nullptr);
  EXPECT_FALSE(result.program_error);
}

TEST(StationResult, T17_WithDeviceNote_ReasonUnchangedLastErrorKept)
{
  Orchestrator orchestrator;
  setup_unloading(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, UNLOAD_OP_04, StationResultCode::SUCCEEDED, "卸货完成");

  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].reason, "T17：卸货成功，订单完成，释放车辆和放货站");
  EXPECT_TRUE(last_error_kept(orchestrator, result, "ORD-000001", std::nullopt));
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
}

TEST(EventValidity, E2_FaultWithDeviceNoteAfterT13_DuplicateNoteNotRecorded)
{
  // 合法的 FAULT 触发 T13 后，同一操作又报 FAULT 并带设备说明：按 E2 记为重复，
  // 设备说明不进入记录，最近错误保持 T13 的原因
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, StationResultCode::FAULT, "夹爪卡住");

  expect_recorded_only(orchestrator, result, before, "E2：重复", false, "StationFinished");
  EXPECT_EQ(
    result.changes.events[0].reason,
    "E2：重复，该操作已有终结结果（操作号：ORD-000001-02-LOAD）");
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, "ORD-000001", "T13：装货返回 FAULT，结果无法判定，转人工核验"));
}

TEST(EventValidity, E2_InvalidCodeWithDeviceNoteAfterT13_OnlyCodeNoteRecorded)
{
  // 同上，但结果码是非法的 99：记录只补结果码的注明，不带设备说明，最近错误保持原值
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, static_cast<StationResultCode>(99), "夹爪卡住");

  expect_recorded_only(orchestrator, result, before, "E2：重复", false, "StationFinished");
  EXPECT_EQ(
    result.changes.events[0].reason,
    "E2：重复，该操作已有终结结果（操作号：ORD-000001-02-LOAD）"
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断");
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, "ORD-000001", "T13：装货返回 FAULT，结果无法判定，转人工核验"));
}

TEST(EventValidity, E1_InvalidCodeWithDeviceNoteForUnknownOp_OnlyCodeNoteRecorded)
{
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, "ORD-000001-99-LOAD", static_cast<StationResultCode>(99), "夹爪卡住");

  expect_recorded_only(orchestrator, result, before, "E1：过期", false, "StationFinished");
  EXPECT_EQ(
    result.changes.events[0].reason,
    "E1：过期，找不到对应的操作（操作号：ORD-000001-99-LOAD）"
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断");
  EXPECT_FALSE(result.changes.events[0].order_id.has_value());
}

TEST(EventValidity, E5_ResultWithDeviceNoteForEndedOrder_ReasonUnchangedLastErrorKept)
{
  // T12 之后订单已是终态，同一操作又报失败并带设备说明：按 E5 只记录，说明不进入记录
  Orchestrator orchestrator;
  setup_failed_after_load_exhausted(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, StationResultCode::FAILED, "迟到的说明");

  expect_recorded_only(orchestrator, result, before, "E5：", false, "StationFinished");
  EXPECT_EQ(
    result.changes.events[0].reason, "E5：订单已是终态，只记录（操作号：ORD-000001-02-LOAD）");
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T12：装货本轮尝试用尽，订单失败"));
}

TEST(DeviceResult, Illegal_InvalidCodeWithDeviceNoteForNavOp_RecordAndAlarmOnlyCodeNote)
{
  // 装卸结果的操作号是订单当前的导航操作：转移表没有这一行，记录并报警。
  // 记录和报警都只补结果码的注明，不带设备说明
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_station_result_with_note(
    orchestrator, NAV_OP_01, static_cast<StationResultCode>(99), "夹爪卡住");

  expect_recorded_only(orchestrator, result, before, "转移表中没有这一行", true, "StationFinished");
  const std::string expected_reason =
    "转移表中没有这一行，不处理，需要人工核查（操作号：ORD-000001-01-NAV_SOURCE）"
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断";
  EXPECT_EQ(result.changes.events[0].reason, expected_reason);
  EXPECT_EQ(only_alarm_reason_or_fail(result), "StationFinished：" + expected_reason);
  EXPECT_TRUE(last_error_kept(orchestrator, result, "ORD-000001", std::nullopt));
}

TEST(DeviceResult, ProgramError_OperationWithoutOrderInvalidCodeWithDeviceNote_OnlyCodeNote)
{
  // 操作关联的订单不存在（故障注入）：程序错误，记录和报警只补结果码的注明
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  OrchestratorTestAccess::operation(orchestrator, LOAD_OP_02).order_id = "ORD-999999";
  const std::string before = describe_state(orchestrator);

  StationFinished event = make_station_result(LOAD_OP_02, static_cast<StationResultCode>(99));
  event.detail = "夹爪卡住";
  const HandleResult result = handle_exempt_after_fault_injection(orchestrator, event);

  EXPECT_TRUE(result.program_error);
  EXPECT_EQ(describe_state(orchestrator), before);
  ASSERT_EQ(result.changes.events.size(), 1u);
  const std::string expected_reason =
    "内部错误：操作 ORD-000001-02-LOAD 关联的订单不存在：ORD-999999"
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断";
  EXPECT_EQ(result.changes.events[0].trigger, "StationFinished");
  EXPECT_EQ(result.changes.events[0].reason, expected_reason);
  EXPECT_EQ(only_alarm_reason_or_fail(result), "StationFinished：" + expected_reason);
}

TEST(DeviceResult, ProgramError_InvalidStateInvalidCodeWithDeviceNote_OnlyCodeNote)
{
  // 订单状态不是合法取值（故障注入）：程序错误，记录和报警只补结果码的注明，
  // 也没有发生收尾调度（由辅助函数核对订单 2 仍排队）
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_loading(orchestrator));
  ASSERT_NO_FATAL_FAILURE(setup_spare_vehicle_and_queued_order(orchestrator));
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").state = static_cast<OrderState>(99);
  ASSERT_NO_FATAL_FAILURE(arm_spare_vehicle(orchestrator));
  const std::string before = describe_state(orchestrator);

  StationFinished event = make_station_result(LOAD_OP_02, static_cast<StationResultCode>(99));
  event.detail = "夹爪卡住";
  const HandleResult result = handle_exempt_after_fault_injection(orchestrator, event);

  expect_invalid_state_program_error(orchestrator, result, before, "StationFinished");
  const std::string expected_reason =
    "内部错误：订单状态不是合法取值（取值：99，操作号：ORD-000001-02-LOAD）"
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断";
  EXPECT_EQ(result.changes.events[0].reason, expected_reason);
  EXPECT_EQ(only_alarm_reason_or_fail(result), "StationFinished：" + expected_reason);
}

TEST(Schedule, T12T03_DeviceNoteOnlyInT12Record_T03RecordHasNone)
{
  // 装卸上限 1：订单 1 的装货失败即 T12，释放 robot1，同一次处理中订单 2 按 T03 被分配。
  // 设备说明只属于订单 1 的 T12，订单 2 的 T03 记录和最近错误都不含它
  Orchestrator orchestrator;
  CoreParams params;
  params.station_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  ASSERT_NO_FATAL_FAILURE(setup_loading(orchestrator));
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);

  const HandleResult result = send_station_result_with_note(
    orchestrator, LOAD_OP_02, StationResultCode::FAILED, "未检测到货物");

  EXPECT_TRUE(
    last_error_written(
      orchestrator, result, "ORD-000001",
      "T12：装货本轮尝试用尽，订单失败；设备说明：未检测到货物"));
  EXPECT_TRUE(last_error_kept(orchestrator, result, "ORD-000002", std::nullopt));
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::TO_SOURCE);
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
  EXPECT_EQ(result.changes.events[1].reason, "T03：调度，锁定资源并下发导航");
  // 命令只有订单 2 的 SendNav，没有报警
  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, "ORD-000002-01-NAV_SOURCE");
}

// ---------- 最近错误保持原值（04 第 2 节“最近错误”） ----------
// 每个测试先用正常的事件序列让最近错误有一个非空的旧值，再验证后续处理不改变它。

namespace
{

// 退避定时器到期，带订单当前的代次：用新操作号重发失败的操作。
HandleResult fire_backoff(Orchestrator & orchestrator, int generation)
{
  TimerFired event;
  event.timer_id = "backoff-ORD-000001";
  event.generation = generation;
  return handle_and_check(orchestrator, event);
}

}  // namespace

TEST(NavResult, T05_AfterT06Retry_LastErrorKept)
{
  // T06 -> 重发 02 -> 02 成功（T05）：订单越过了这次失败，最近错误仍是 T06 的原因
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const HandleResult t06 = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);
  ASSERT_TRUE(
    last_error_written(orchestrator, t06, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
  fire_backoff(orchestrator, 1);  // 重发 02：代次 2

  const HandleResult result =
    send_nav_result(orchestrator, "ORD-000001-02-NAV_SOURCE", NavResult::SUCCEEDED);

  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::LOADING);
  // 订单因状态变化在变更集中，那里的最近错误同样是旧值
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
}

TEST(StationResult, T10_AfterT11Retry_LastErrorKept)
{
  // T11 -> 重发装货 03 -> 03 成功（T10）：最近错误仍是 T11 的原因
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  const HandleResult t11 =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAILED);
  ASSERT_TRUE(
    last_error_written(orchestrator, t11, "ORD-000001", "T11：装货被拒或失败，等待重试"));
  fire_backoff(orchestrator, 2);  // 重发 03：代次 3

  const HandleResult result =
    send_station_result(orchestrator, "ORD-000001-03-LOAD", StationResultCode::SUCCEEDED);

  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_DEST);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T11：装货被拒或失败，等待重试"));
}

TEST(StationResult, T17_AfterT18Retry_LastErrorKept)
{
  // T18 -> 重发卸货 05 -> 05 成功（T17）：订单完成，最近错误仍是 T18 的原因，不清空
  Orchestrator orchestrator;
  setup_unloading(orchestrator);
  const HandleResult t18 =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::REJECTED);
  ASSERT_TRUE(
    last_error_written(orchestrator, t18, "ORD-000001", "T18：卸货被拒或失败，等待重试"));
  fire_backoff(orchestrator, 4);  // 重发 05：代次 5

  const HandleResult result =
    send_station_result(orchestrator, "ORD-000001-05-UNLOAD", StationResultCode::SUCCEEDED);

  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::COMPLETED);
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T18：卸货被拒或失败，等待重试"));
}

TEST(EventValidity, E2_DuplicateNavFailureWithDeviceNote_LastErrorKeptNoteNotRecorded)
{
  // T06 之后，01 又报失败并带设备说明：按 E2 记为重复。被拦截的结果不改最近错误，
  // 设备说明也不进入记录（只有异常转移才拼说明）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const HandleResult t06 = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);
  ASSERT_TRUE(
    last_error_written(orchestrator, t06, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_nav_result_with_note(orchestrator, NAV_OP_01, NavResult::FAILED, "重复上报的说明");

  expect_recorded_only(orchestrator, result, before, "E2：重复", false);
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].reason.find("设备说明"), std::string::npos);
}

TEST(EventValidity, E2_InvalidResultCodeAfterT13_NoteRecordedLastErrorKept)
{
  // 合法的 FAULT 触发 T13 后，同一操作又报非法结果码 99：按 E2 记为重复。
  // 记录中照常注明结果码不合法，但最近错误保持原来的 T13 原因，不带注明（04 第 2 节“最近错误”）
  Orchestrator orchestrator;
  setup_loading(orchestrator);
  const HandleResult t13 =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAULT);
  ASSERT_TRUE(
    last_error_written(
      orchestrator, t13, "ORD-000001", "T13：装货返回 FAULT，结果无法判定，转人工核验"));
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, static_cast<StationResultCode>(99));

  expect_recorded_only(orchestrator, result, before, "E2：重复", false, "StationFinished");
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_TRUE(ends_with(result.changes.events[0].reason, INVALID_CODE_99_NOTE))
    << "实际原因：" << result.changes.events[0].reason;
  EXPECT_EQ(count_occurrences(result.changes.events[0].reason, INVALID_CODE_99_NOTE), 1);
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, "ORD-000001", "T13：装货返回 FAULT，结果无法判定，转人工核验"));
}

TEST(EventValidity, E5_NavResultWithDeviceNoteAfterT07_LastErrorKept)
{
  // 导航上限 1：01 失败即 T07，订单 FAILED。01 再报失败并带设备说明：订单已是终态，按 E5 只记录；
  // 最近错误保持 T07 的原因，说明不进入记录
  Orchestrator orchestrator;
  CoreParams params;
  params.nav_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_one_dispatched_order(orchestrator);
  const HandleResult t07 = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);
  ASSERT_TRUE(
    last_error_written(
      orchestrator, t07, "ORD-000001", "T07：去取货站的导航本轮尝试用尽，订单失败"));
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_nav_result_with_note(orchestrator, NAV_OP_01, NavResult::FAILED, "迟到的说明");

  expect_recorded_only(orchestrator, result, before, "E5：订单已是终态", false);
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, "ORD-000001", "T07：去取货站的导航本轮尝试用尽，订单失败"));
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].reason.find("设备说明"), std::string::npos);
}

TEST(NavResult, T30_RetriedNavCanceled_LastErrorOverwritten)
{
  // T06 -> 重发 02 -> 02 被取消：执行 T30，最近错误由 T06 的原因改写为 T30 的原因
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const HandleResult t06 = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);
  ASSERT_TRUE(
    last_error_written(orchestrator, t06, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
  fire_backoff(orchestrator, 1);  // 重发 02：代次 2
  const HeldResources held_before = orchestrator.resources().held_by("ORD-000001");
  const std::size_t operation_count = orchestrator.operations().size();

  const HandleResult result =
    send_nav_result(orchestrator, "ORD-000001-02-NAV_SOURCE", NavResult::CANCELED);

  NavCanceledExpectation expected;
  expected.from_state = OrderState::TO_SOURCE;
  expected.nav_op_id = "ORD-000001-02-NAV_SOURCE";
  expected.cargo_location = CargoLocation::SOURCE;
  expected.generation = 3;
  expected.next_op_seq = 3;
  expected.station_ids = {"STATION_A", "STATION_B"};
  expected.reason = "T30：去取货站的导航被取消（非内核发起），转人工核验";
  expect_nav_canceled_escalated(orchestrator, result, held_before, operation_count, expected);
  // 第 1 次尝试的操作不受影响
  const Operation first = find_operation_or_fail(orchestrator, NAV_OP_01);
  EXPECT_EQ(first.status, OperationStatus::FAILED);
  EXPECT_EQ(first.terminal_result, TerminalResult::FAILED);
}

TEST(DeviceResult, Illegal_StationResultAfterT06Retry_LastErrorKept)
{
  // T06 -> 重发 02 -> 02 是导航，却收到装卸失败：转移表没有这一行，只记录并报警；
  // 只记录并报警的异常输入不改最近错误（04 第 2 节“最近错误”）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const HandleResult t06 = send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);
  ASSERT_TRUE(
    last_error_written(orchestrator, t06, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
  fire_backoff(orchestrator, 1);  // 重发 02：代次 2
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, "ORD-000001-02-NAV_SOURCE", StationResultCode::FAILED);

  expect_recorded_only(orchestrator, result, before, "转移表中没有这一行", true, "StationFinished");
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
}
