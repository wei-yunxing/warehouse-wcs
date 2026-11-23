// 人工核验请求的测试（任务 1.6）：货物位置的入口校验（09 第 2.5 节）、订单号为空或不存在、
// 订单已结束、订单不在人工核验状态（04 第 3.3 节表后一句、第 3.5 节），
// 以及订单状态不是合法枚举值时的程序错误出口。
// 业务拒绝的测试都用 expect_resolve_rejected 检查：订单、操作、资源、代次全部不变，
// 不发任何命令，留一条前后状态相同的记录（Q23、Q29）。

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

constexpr char ORDER_ID[] = "ORD-000001";
// ORD-000001 被调度后的第一个操作，以及 T05 之后的装货操作
constexpr char NAV_OP_01[] = "ORD-000001-01-NAV_SOURCE";
constexpr char LOAD_OP_02[] = "ORD-000001-02-LOAD";
// 核验请求里的操作员备注，拒绝时也要写进事件记录
constexpr char RESOLVE_NOTE[] = "现场确认设备已停止";

HandleResult send_resolve(
  Orchestrator & orchestrator, const std::string & order_id, CargoLocation cargo_location,
  bool device_stopped, bool abort)
{
  ResolveRequested event;
  event.order_id = order_id;
  event.cargo_location = cargo_location;
  event.device_stopped = device_stopped;
  event.abort = abort;
  event.note = RESOLVE_NOTE;
  return orchestrator.handle(event);
}

HandleResult send_cancel(Orchestrator & orchestrator, const std::string & order_id)
{
  CancelRequested event;
  event.order_id = order_id;
  return orchestrator.handle(event);
}

HandleResult send_nav_result(
  Orchestrator & orchestrator, const std::string & op_id, NavResult nav_result)
{
  NavFinished event;
  event.op_id = op_id;
  event.result = nav_result;
  return orchestrator.handle(event);
}

HandleResult send_station_result(
  Orchestrator & orchestrator, const std::string & op_id, StationResultCode code)
{
  StationFinished event;
  event.op_id = op_id;
  event.code = code;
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

// 布置“S，但 A 未就绪”：robot1、STATION_B、C、D 上线并就绪，STATION_A 只上线不就绪。
// 以 A 为取货站的订单拿不到 A，停在 QUEUED。
// 站点角色见 register_scheduling_devices：A、C 只能装货，B、D 只能卸货。
void setup_source_a_not_ready(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  for (const char * id : {"robot1", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "STATION_A");
}

// 布置 S+1：全部设备上线并就绪，提交 req-1（A->B，CARGO-01），同一次 handle 中被调度：
// ORD-000001 为 TO_SOURCE，当前操作 01（NAV_SOURCE），代次 1。
void setup_one_dispatched_order(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    ORDER_ID);
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.state, OrderState::TO_SOURCE);
  ASSERT_EQ(order.active_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(order.timer_generation, 1);
}

// 布置 NR-L：S+1，01 导航成功（T05），02 装货返回 FAULT（T13）。
// ORD-000001 为 NEEDS_RECONCILIATION，代次 3，当前操作 02；仍持有 robot1、取货站 A、放货站 B。
void setup_needs_reconciliation_after_load_fault(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);           // T05：代次 2
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAULT);  // T13：代次 3
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(order.timer_generation, 3);
  ASSERT_EQ(order.active_op_id, std::string(LOAD_OP_02));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string(ORDER_ID));
}

// 布置“订单已结束”：A 未就绪，提交 req-1 后订单停在 QUEUED（代次 0），再取消（T04）。
// ORD-000001 为 CANCELED，代次 1，没有当前操作，名下没有资源。
void setup_ended_order(Orchestrator & orchestrator)
{
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    ORDER_ID);
  send_cancel(orchestrator, ORDER_ID);  // T04
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.state, OrderState::CANCELED);
  ASSERT_EQ(order.timer_generation, 1);
}

// 核验前的状态。describe_state 覆盖订单、操作、车辆、工作站；订单、它的当前操作和它名下的资源
// 另存一份，用来逐项比较（describe_state 不含操作的终结结果）。
struct ResolveSnapshot
{
  std::string description;
  Order order;
  std::optional<Operation> active_op;  // 订单没有当前操作时为空
  HeldResources held;
};

ResolveSnapshot take_snapshot(const Orchestrator & orchestrator, const std::string & order_id)
{
  ResolveSnapshot snapshot;
  snapshot.description = describe_state(orchestrator);
  snapshot.order = find_order_or_fail(orchestrator, order_id);
  if (snapshot.order.active_op_id.has_value()) {
    snapshot.active_op = orchestrator.find_operation(*snapshot.order.active_op_id);
  }
  snapshot.held = orchestrator.resources().held_by(order_id);
  return snapshot;
}

// 核验被拒（业务拒绝）的共同约定（04 第 3.5 节；Q23；Q29：拒绝时代次不变）：
// 应答为拒绝，原因正确；订单的状态、货物位置、轮次、操作、代次、资源全部不变；
// 不写任何变更；没有任何命令（SendNav、SendStationOp、CancelNav、StartTimer、CancelTimer、
// RaiseAlarm 都没有）；一条前后状态相同、带操作员备注的记录；不是程序错误。
void expect_resolve_rejected(
  const Orchestrator & orchestrator, const ResolveSnapshot & before, const HandleResult & result,
  ReplyReason expected_reason)
{
  // 应答
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_FALSE(result.reply->order_id.has_value());
  EXPECT_EQ(result.reply->reason, expected_reason);

  // 整体状态不变，再逐项比较订单
  EXPECT_EQ(describe_state(orchestrator), before.description);
  const Order order = find_order_or_fail(orchestrator, before.order.order_id);
  EXPECT_EQ(order.state, before.order.state);
  EXPECT_EQ(order.cargo_location, before.order.cargo_location);
  EXPECT_EQ(order.current_round, before.order.current_round);
  EXPECT_EQ(order.active_op_id, before.order.active_op_id);
  EXPECT_EQ(order.next_op_seq, before.order.next_op_seq);
  EXPECT_EQ(order.timer_generation, before.order.timer_generation);
  EXPECT_EQ(order.amr_id, before.order.amr_id);

  // 当前操作的状态和终结结果不变
  if (before.active_op.has_value()) {
    const auto operation = orchestrator.find_operation(before.active_op->op_id);
    ASSERT_TRUE(operation.has_value());
    EXPECT_EQ(operation->status, before.active_op->status);
    EXPECT_EQ(operation->terminal_result, before.active_op->terminal_result);
  }

  // 订单名下的资源不变
  const HeldResources held = orchestrator.resources().held_by(before.order.order_id);
  EXPECT_EQ(held.amr_id, before.held.amr_id);
  EXPECT_EQ(held.station_ids, before.held.station_ids);

  // 不写任何变更，没有任何命令
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.changes.next_order_seq.has_value());
  EXPECT_TRUE(result.commands.empty());

  // 一条前后状态相同的记录，原因里带操作员备注
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, before.order.order_id);
  EXPECT_EQ(record.from_state, before.order.state);
  EXPECT_EQ(record.to_state, before.order.state);
  EXPECT_EQ(record.trigger, "ResolveRequested");
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_NE(record.reason.find(std::string(reply_reason_text(expected_reason))), std::string::npos);
  EXPECT_NE(record.reason.find(std::string("；备注：") + RESOLVE_NOTE), std::string::npos);

  EXPECT_FALSE(result.program_error);
}

// 货物位置不是合法枚举值的约定：应答 INVALID_CARGO_LOCATION；状态不变，不写变更；
// 一条记录（expected_order_id 有值时关联该订单，前后状态都是 expected_state）；
// 唯一的命令是报警；外部输入异常，不是程序错误。
void expect_invalid_cargo_location(
  const Orchestrator & orchestrator, const std::string & before_description,
  const HandleResult & result, const std::optional<std::string> & expected_order_id,
  const std::optional<OrderState> & expected_state)
{
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_FALSE(result.reply->order_id.has_value());
  EXPECT_EQ(result.reply->reason, ReplyReason::INVALID_CARGO_LOCATION);

  EXPECT_EQ(describe_state(orchestrator), before_description);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.changes.next_order_seq.has_value());

  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, expected_order_id);
  EXPECT_EQ(record.from_state, expected_state);
  EXPECT_EQ(record.to_state, expected_state);
  EXPECT_EQ(record.trigger, "ResolveRequested");
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_NE(record.reason.find(std::string("；备注：") + RESOLVE_NOTE), std::string::npos);

  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, expected_order_id.value_or(""));

  EXPECT_FALSE(result.program_error);
}

// 订单号为空或不存在的约定：只回应答 ORDER_NOT_FOUND；状态不变；
// 没有订单可关联，所以不写记录；不发命令，也不报警；不是程序错误。
void expect_resolve_order_not_found(Orchestrator & orchestrator, const std::string & order_id)
{
  const std::string before = describe_state(orchestrator);

  // 陈述本身可以受理（货在取货站、设备已停止），被拒只因为订单号
  const HandleResult result =
    send_resolve(orchestrator, order_id, CargoLocation::SOURCE, true, false);

  EXPECT_EQ(describe_state(orchestrator), before);
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_FALSE(result.reply->order_id.has_value());
  EXPECT_EQ(result.reply->reason, ReplyReason::ORDER_NOT_FOUND);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_TRUE(result.changes.events.empty());
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
}

}  // namespace

// ---------- 订单不在人工核验状态（04 第 3.5 节） ----------

TEST(Resolve, NotAwaitingReconciliation_Rejected)
{
  // S+1：订单在 TO_SOURCE，代次 1。陈述本身可以受理（货在取货站、设备已停止、不带 abort）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);

  expect_resolve_rejected(orchestrator, before, result, ReplyReason::NOT_AWAITING_RECONCILIATION);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 1);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(
    result.changes.events[0].reason,
    std::string("订单不在人工核验状态，拒绝核验；备注：") + RESOLVE_NOTE);
}

TEST(Resolve, NotAwaitingWithUnknownCargo_ReturnsNotAwaiting)
{
  // Q23：新增的货物位置检查不得覆盖“不在人工核验状态”（04 第 3.5 节的检查顺序）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::UNKNOWN, true, false);

  expect_resolve_rejected(orchestrator, before, result, ReplyReason::NOT_AWAITING_RECONCILIATION);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 1);
}

// ---------- 订单已结束（04 第 3.3 节表后一句） ----------

TEST(Resolve, EndedOrder_RejectedOrderAlreadyEnded)
{
  // T04 之后订单为 CANCELED，代次 1，没有当前操作
  Orchestrator orchestrator;
  setup_ended_order(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);

  expect_resolve_rejected(orchestrator, before, result, ReplyReason::ORDER_ALREADY_ENDED);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 1);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(
    result.changes.events[0].reason, std::string("订单已结束，拒绝核验；备注：") + RESOLVE_NOTE);
}

TEST(Resolve, EndedOrderWithUnknownCargo_ReturnsOrderAlreadyEnded)
{
  // Q23：新增的货物位置检查不得覆盖“订单已结束”
  Orchestrator orchestrator;
  setup_ended_order(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::UNKNOWN, true, false);

  expect_resolve_rejected(orchestrator, before, result, ReplyReason::ORDER_ALREADY_ENDED);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 1);
}

// ---------- 订单号为空或不存在（09 第 2.5 节） ----------

TEST(Resolve, UnknownOrEmptyOrderId_RejectedOrderNotFound)
{
  // 已有一个等待人工核验的 ORD-000001：确认它不受影响
  for (const char * order_id : {"ORD-000099", ""}) {
    SCOPED_TRACE(std::string("订单号为“") + order_id + "”");
    Orchestrator orchestrator;
    setup_needs_reconciliation_after_load_fault(orchestrator);
    expect_resolve_order_not_found(orchestrator, order_id);
  }
}

// ---------- 货物位置不是合法枚举值（09 第 2.5 节） ----------

TEST(Resolve, InvalidCargoLocationEnum_RejectedAlarmedNotProgramError)
{
  // NR-L；设备已停止，货物位置是未定义的枚举值（不同于合法的 UNKNOWN）
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, static_cast<CargoLocation>(99), true, false);

  // 记录关联订单，前后状态都是 NEEDS_RECONCILIATION；代次仍为 3
  expect_invalid_cargo_location(
    orchestrator, before, result, std::string(ORDER_ID), OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 3);
}

TEST(Resolve, InvalidCargoLocationEnumWithUnknownOrder_ReturnsInvalidCargoLocation)
{
  // 入口校验在“订单是否存在”之前：订单号为空或不存在时，返回的仍是 INVALID_CARGO_LOCATION；
  // 记录不关联订单，订单号写在原因里
  for (const char * order_id : {"ORD-000099", ""}) {
    SCOPED_TRACE(std::string("订单号为“") + order_id + "”");
    Orchestrator orchestrator;
    setup_needs_reconciliation_after_load_fault(orchestrator);
    const std::string before = describe_state(orchestrator);

    const HandleResult result =
      send_resolve(orchestrator, order_id, static_cast<CargoLocation>(99), true, false);

    expect_invalid_cargo_location(orchestrator, before, result, std::nullopt, std::nullopt);
    ASSERT_EQ(result.changes.events.size(), 1u);
    EXPECT_NE(
      result.changes.events[0].reason.find(std::string("订单号：") + order_id + "）"),
      std::string::npos);
  }
}

// ---------- 程序自身错误（借助测试专用友元构造内部不一致） ----------

TEST(Resolve, InvalidStoredState_ProgramError)
{
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    ORDER_ID);
  // 内存中的订单状态不是合法枚举值：转移判断得到 ILLEGAL
  OrchestratorTestAccess::order(orchestrator, ORDER_ID).state = static_cast<OrderState>(99);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);

  // 置 program_error，应答 INTERNAL_ERROR；不写任何表；一条记录，唯一的命令是报警
  EXPECT_TRUE(result.program_error);
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::INTERNAL_ERROR);
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "ResolveRequested");
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
}
