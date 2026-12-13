// 人工核验请求的测试：货物位置的入口校验（09 第 2.5 节）、订单号为空或不存在、
// 订单已结束、订单不在人工核验状态（04 第 3.3 节表后一句、第 3.5 节）、
// T26 的五种拒绝及其先后顺序（04 第 3.5 节），以及订单状态不是合法枚举值时的程序错误出口。
// 业务拒绝的测试都用 expect_resolve_rejected 检查：订单、操作、资源、代次全部不变，
// 不发任何命令，留一条前后状态相同的记录（Q23、Q29）。
// 核验被接受（T20–T22，04 第 3.5 节）：当前操作记为 ABANDONED 且终结结果保留，
// T20 不带 abort、T21 开始新一轮并下发导航，T20 带 abort、T22 释放全部资源结束订单，
// 货物位置按陈述写入，代次只加一；三种布置（NR-L、NR-D、NR-U）下的资源释放；
// 被拒之后再被接受；取货站释放后的收尾调度（Q26）；发现内部不一致时的程序错误出口；
// E4：已放弃的操作再收到结果时记录并报警，订单和新一轮的操作不受影响（Q18）；
// 导航被取消（T30、T31）转人工核验之后的 T20–T22、T26、E4，以及放弃订单后的收尾调度（Q40）；
// 请求的操作号核对（04 第 3.5 节）：不一致时拒绝、检查顺序、当前操作的内核数据检查、
// 两次进入核验、重发。

#include <gtest/gtest.h>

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

constexpr char ORDER_ID[] = "ORD-000001";
// ORD-000001 被调度后的第一个操作，以及 T05 之后的装货操作
constexpr char NAV_OP_01[] = "ORD-000001-01-NAV_SOURCE";
constexpr char LOAD_OP_02[] = "ORD-000001-02-LOAD";
constexpr char NAV_DEST_OP_03[] = "ORD-000001-03-NAV_DEST";
constexpr char UNLOAD_OP_04[] = "ORD-000001-04-UNLOAD";
// 核验被接受后新一轮的导航操作：NR-L 之后是 03，NR-D 之后是 04
constexpr char NAV_SOURCE_OP_03[] = "ORD-000001-03-NAV_SOURCE";
constexpr char NAV_DEST_OP_04[] = "ORD-000001-04-NAV_DEST";
// NR-L 经 T20 开始第 2 轮、03 导航失败后，退避到期重发出的新操作（序号 04）
constexpr char NAV_SOURCE_OP_04[] = "ORD-000001-04-NAV_SOURCE";
// ORD-000001 的退避定时器编号（03 第 4.3 节）
constexpr char BACKOFF_TIMER_ID[] = "backoff-ORD-000001";
// 核验请求里的操作员备注，拒绝时也要写进事件记录
constexpr char RESOLVE_NOTE[] = "现场确认设备已停止";

ResolveRequested make_resolve(
  const std::string & order_id, const std::string & active_op_id, CargoLocation cargo_location,
  bool device_stopped, bool abort)
{
  ResolveRequested event;
  event.order_id = order_id;
  event.active_op_id = active_op_id;
  event.cargo_location = cargo_location;
  event.device_stopped = device_stopped;
  event.abort = abort;
  event.note = RESOLVE_NOTE;
  return event;
}

// 发一次核验，操作号自动填订单的当前操作号（订单不存在或没有当前操作时填空串）。
// 只用于不考察操作号的测试；考察操作号的测试用 make_resolve 显式写出操作号。
HandleResult send_resolve(
  Orchestrator & orchestrator, const std::string & order_id, CargoLocation cargo_location,
  bool device_stopped, bool abort)
{
  const std::optional<Order> order = orchestrator.find_order(order_id);
  const std::string active_op_id =
    order.has_value() ? order->active_op_id.value_or("") : std::string();
  return handle_and_check(
    orchestrator, make_resolve(order_id, active_op_id, cargo_location, device_stopped, abort));
}

HandleResult send_cancel(Orchestrator & orchestrator, const std::string & order_id)
{
  CancelRequested event;
  event.order_id = order_id;
  return handle_and_check(orchestrator, event);
}

HandleResult send_nav_result(
  Orchestrator & orchestrator, const std::string & op_id, NavResult nav_result)
{
  NavFinished event;
  event.op_id = op_id;
  event.result = nav_result;
  return handle_and_check(orchestrator, event);
}

HandleResult send_station_result(
  Orchestrator & orchestrator, const std::string & op_id, StationResultCode code)
{
  StationFinished event;
  event.op_id = op_id;
  event.code = code;
  return handle_and_check(orchestrator, event);
}

HandleResult send_timer(
  Orchestrator & orchestrator, const std::string & timer_id, int generation)
{
  TimerFired event;
  event.timer_id = timer_id;
  event.generation = generation;
  return handle_and_check(orchestrator, event);
}

// 失败结果带出的退避定时器：结果里恰好一条命令且是 StartTimer。不是时让测试失败，
// 并返回默认值，后面的断言不会解引用空指针。
StartTimer start_timer_or_fail(const HandleResult & result)
{
  const StartTimer * timer = nullptr;
  if (result.commands.size() == 1u) {
    timer = std::get_if<StartTimer>(&result.commands[0]);
  }
  if (timer == nullptr) {
    ADD_FAILURE() << "结果里没有恰好一条 StartTimer 命令";
    return StartTimer{};
  }
  return *timer;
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

// 布置 NR-D：导航上限设为 1（在布置之前 configure，因为设备上线本身就是事件），S+1，
// 01 导航成功（T05）、02 装货成功（T10，取货站 A 随之释放）、03 去放货站的导航失败（T16）。
// ORD-000001 为 NEEDS_RECONCILIATION，代次 4，货物位置 AMR，当前操作 03；
// 仍持有 robot1 和放货站 B，不再持有取货站 A。
void setup_needs_reconciliation_after_nav_dest_failed(Orchestrator & orchestrator)
{
  CoreParams params;
  params.nav_max_attempts = 1;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);           // T05：代次 2
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);  // T10：代次 3
  send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::FAILED);         // T16：代次 4
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(order.timer_generation, 4);
  ASSERT_EQ(order.cargo_location, CargoLocation::AMR);
  ASSERT_EQ(order.active_op_id, std::string(NAV_DEST_OP_03));
  // 取货站已在 T10 释放：核验陈述“货在取货站”且不带 abort 时与记录矛盾（T26）
  ASSERT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
}

// 布置 NR-U：S+1，01 导航成功（T05）、02 装货成功（T10，取货站 A 随之释放）、
// 03 去放货站的导航成功（T14）、04 卸货返回 FAULT（T19）。
// ORD-000001 为 NEEDS_RECONCILIATION，代次 5，货物位置 UNKNOWN，当前操作 04；
// 仍持有 robot1 和放货站 B，不再持有取货站 A。
void setup_needs_reconciliation_after_unload_fault(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);               // T05：代次 2
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);  // T10：代次 3
  send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::SUCCEEDED);          // T14：代次 4
  send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::FAULT);    // T19：代次 5
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(order.timer_generation, 5);
  ASSERT_EQ(order.cargo_location, CargoLocation::UNKNOWN);
  ASSERT_EQ(order.active_op_id, std::string(UNLOAD_OP_04));
  ASSERT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string(ORDER_ID));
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

// 核验前的状态。describe_state 覆盖订单、操作、车辆、工作站，整体相等说明什么都没变；
// 订单、它的当前操作和它名下的资源另存一份，用来逐项比较：整体比较失败时只看得出两段长字符串
// 不同，逐项比较能直接指出是哪一项变了；记录的订单号和前后状态也要拿处理前的订单来核对。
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
// active_op_id 是请求中的操作号：订单不存在时不看它。
void expect_resolve_order_not_found(
  Orchestrator & orchestrator, const std::string & order_id, const std::string & active_op_id)
{
  const std::string before = describe_state(orchestrator);

  // 陈述本身可以受理（货在取货站、设备已停止），被拒只因为订单号
  const HandleResult result = handle_and_check(
    orchestrator, make_resolve(order_id, active_op_id, CargoLocation::SOURCE, true, false));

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

// T26 业务拒绝时事件记录的原因：“T26：<原因文字>，拒绝核验；备注：<备注>”。
std::string t26_record_reason(ReplyReason reason)
{
  return std::string("T26：") + std::string(reply_reason_text(reason)) + "，拒绝核验；备注：" +
         RESOLVE_NOTE;
}

// 在 NR-L 上发一次核验，断言它被 T26 以 expected_reason 拒绝，并满足共同约定；
// 代次仍为 3，记录原因带“T26：”前缀。
void expect_t26_rejection_on_nr_l(
  CargoLocation cargo_location, bool device_stopped, bool abort, ReplyReason expected_reason)
{
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, cargo_location, device_stopped, abort);

  expect_resolve_rejected(orchestrator, before, result, expected_reason);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 3);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].reason, t26_record_reason(expected_reason));
}

// 核验被接受的共同约定（04 第 3.5 节）：应答为接受，没有原因、没有订单号；
// 第一条记录是 ORD-000001 从 NEEDS_RECONCILIATION 到 expected_state，触发源 ResolveRequested，
// 不带 trigger_op_id（I4：人工核验触发，不是设备操作的成功推进），原因逐字等于 expected_reason；
// 订单在 changes.orders 里，状态和代次与内存一致；没有 StartTimer、CancelTimer、RaiseAlarm；
// 不是程序错误。
void expect_resolve_accepted(
  const Orchestrator & orchestrator, const HandleResult & result, OrderState expected_state,
  const std::string & expected_reason)
{
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);
  EXPECT_FALSE(result.reply->order_id.has_value());

  ASSERT_FALSE(result.changes.events.empty());
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string(ORDER_ID));
  EXPECT_EQ(record.from_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(record.to_state, expected_state);
  EXPECT_EQ(record.trigger, "ResolveRequested");
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_EQ(record.reason, expected_reason);

  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.state, expected_state);
  ASSERT_EQ(result.changes.orders.count(ORDER_ID), 1u);
  EXPECT_EQ(result.changes.orders.at(ORDER_ID).state, expected_state);
  EXPECT_EQ(result.changes.orders.at(ORDER_ID).timer_generation, order.timer_generation);

  for (const Command & command : result.commands) {
    EXPECT_EQ(std::get_if<StartTimer>(&command), nullptr);
    EXPECT_EQ(std::get_if<CancelTimer>(&command), nullptr);
    EXPECT_EQ(std::get_if<RaiseAlarm>(&command), nullptr);
  }
  EXPECT_FALSE(result.program_error);
}

// 处理核验时发现内核自身不一致、什么都没写的约定：置 program_error，应答 INTERNAL_ERROR；
// 状态描述与构造后相同，不写任何变更；一条记录，原因逐字等于“内部错误：<expected_detail>”；
// 唯一的命令是报警；订单的代次、名下资源不变；
// 布置中的当前操作（kept_before，构造内部不一致之前取得）状态和终结结果不变，没有被记为 ABANDONED。
void expect_resolve_program_error(
  const Orchestrator & orchestrator, const ResolveSnapshot & before, const HandleResult & result,
  const Operation & kept_before, const std::string & expected_detail)
{
  EXPECT_TRUE(result.program_error);
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::INTERNAL_ERROR);

  EXPECT_EQ(describe_state(orchestrator), before.description);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "ResolveRequested");
  EXPECT_EQ(
    result.changes.events[0].reason,
    std::string(reply_reason_text(ReplyReason::INTERNAL_ERROR)) + "：" + expected_detail);
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);

  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, before.order.timer_generation);
  const HeldResources held = orchestrator.resources().held_by(ORDER_ID);
  EXPECT_EQ(held.amr_id, before.held.amr_id);
  EXPECT_EQ(held.station_ids, before.held.station_ids);

  const Operation kept = find_operation_or_fail(orchestrator, kept_before.op_id);
  EXPECT_EQ(kept.status, kept_before.status);
  EXPECT_EQ(kept.terminal_result, kept_before.terminal_result);
}

// E4 的共同约定（04 第 3.1 节）：已放弃的操作再收到结果，只记录并报警，什么都不改。
// 状态描述前后相同；不写任何变更；恰好一条记录，关联订单，前后状态都是 expected_state，
// 触发源为 trigger，不带 trigger_op_id，原因逐字等于 E4 的文字（不是 E1、E2、E5 的文字）；
// 唯一的命令是关联该订单的报警；没有应答；不是程序错误。
void expect_e4_alarmed(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before,
  const std::string & trigger, OrderState expected_state, const std::string & op_id)
{
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string(ORDER_ID));
  EXPECT_EQ(record.from_state, expected_state);
  EXPECT_EQ(record.to_state, expected_state);
  EXPECT_EQ(record.trigger, trigger);
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_EQ(
    record.reason,
    "E4：操作已放弃，又收到结果，不处理，需要核查设备是否仍在执行旧操作（操作号：" + op_id +
    "）");

  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, ORDER_ID);
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

}  // namespace

// ---------- T26：操作号一致时的四种拒绝及其先后顺序（Q23，04 第 3.5 节） ----------

TEST(Resolve, T26_DeviceNotStopped_Rejected)
{
  // NR-L；货在取货站、不带 abort，陈述本身可以受理，被拒只因为未确认设备已停止
  expect_t26_rejection_on_nr_l(
    CargoLocation::SOURCE, false, false, ReplyReason::T26_DEVICE_NOT_STOPPED);
}

TEST(Resolve, T26_DeviceNotStoppedWithUnknownCargoAndAbort_ReturnsDeviceNotStopped)
{
  // 先后顺序：未确认设备已停止排在货物位置和 abort 之前，三项都不满足时返回第一项
  expect_t26_rejection_on_nr_l(
    CargoLocation::UNKNOWN, false, true, ReplyReason::T26_DEVICE_NOT_STOPPED);
}

TEST(Resolve, T26_CargoLocationUnknown_RejectedStateUnchanged)
{
  // Q23：UNKNOWN 是合法枚举值，不是入口校验的非法值：业务拒绝，不报警
  expect_t26_rejection_on_nr_l(
    CargoLocation::UNKNOWN, true, false, ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED);
}

TEST(Resolve, T26_CargoLocationUnknownWithAbort_ReturnsUnspecified)
{
  // 先后顺序：未说明货物位置排在 abort 之前
  expect_t26_rejection_on_nr_l(
    CargoLocation::UNKNOWN, true, true, ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED);
}

TEST(Resolve, T26_AbortWithCargoOnAmr_RejectedStateUnchanged)
{
  // Q23：abort 只对货在取货站有效，忽略它会让订单继续导航
  expect_t26_rejection_on_nr_l(
    CargoLocation::AMR, true, true, ReplyReason::T26_ABORT_NOT_AT_SOURCE);
}

TEST(Resolve, T26_AbortWithCargoAtDest_RejectedStateUnchanged)
{
  // Q23：同上，忽略 abort 会让订单被完成
  expect_t26_rejection_on_nr_l(
    CargoLocation::DEST, true, true, ReplyReason::T26_ABORT_NOT_AT_SOURCE);
}

TEST(Resolve, T26_CargoAtSourceAfterSourceReleased_RejectedConflict)
{
  // NR-D：取货站已在 T10 释放，操作员却说货在取货站且不放弃
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_failed(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);

  expect_resolve_rejected(
    orchestrator, before, result, ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 4);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(
    result.changes.events[0].reason,
    t26_record_reason(ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD));
}

TEST(Resolve, T26_WrongOpIdAndCargoConflict_OpIdReportedFirst)
{
  // NR-D（由 T16 进入，取货站已在 T10 释放）：陈述“货在取货站、已停止、不带 abort”与记录矛盾。
  // 操作号不一致与陈述矛盾同时满足时，先报操作号（04 第 3.5 节的检查顺序）；
  // 换成正确的操作号，同样的陈述才报陈述与记录矛盾
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_failed(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult wrong_op = handle_and_check(
    orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, true, false));

  expect_resolve_rejected(orchestrator, before, wrong_op, ReplyReason::T26_ACTIVE_OP_MISMATCH);
  ASSERT_EQ(wrong_op.changes.events.size(), 1u);
  EXPECT_EQ(
    wrong_op.changes.events[0].reason,
    std::string("T26：请求的操作号不是订单当前操作号，拒绝核验（请求的操作号：") + LOAD_OP_02 +
    "，当前操作号：" + NAV_DEST_OP_03 + "）；备注：现场确认设备已停止");

  const HandleResult right_op = handle_and_check(
    orchestrator, make_resolve(ORDER_ID, NAV_DEST_OP_03, CargoLocation::SOURCE, true, false));

  expect_resolve_rejected(
    orchestrator, before, right_op, ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD);
  ASSERT_EQ(right_op.changes.events.size(), 1u);
  EXPECT_EQ(
    right_op.changes.events[0].reason,
    t26_record_reason(ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD));
}

TEST(HandleResult, T26_ReplyReasonText_Q23Wording)
{
  // Q23 定下的两句文字，以及 05 ResolveOrder.srv 的两句原文，逐字比较
  EXPECT_EQ(reply_reason_text(ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED), "未说明货物位置");
  EXPECT_EQ(
    reply_reason_text(ReplyReason::T26_ABORT_NOT_AT_SOURCE), "货不在取货站，不能放弃订单");
  EXPECT_EQ(reply_reason_text(ReplyReason::T26_DEVICE_NOT_STOPPED), "未确认设备已停止");
  EXPECT_EQ(reply_reason_text(ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD), "陈述与记录矛盾");
  // 操作号不一致的文字，同样逐字比较
  EXPECT_EQ(
    reply_reason_text(ReplyReason::T26_ACTIVE_OP_MISMATCH), "请求的操作号不是订单当前操作号");
  // 措辞是推测的两个原因只检查非空
  EXPECT_FALSE(reply_reason_text(ReplyReason::INVALID_CARGO_LOCATION).empty());
  EXPECT_FALSE(reply_reason_text(ReplyReason::NOT_AWAITING_RECONCILIATION).empty());
}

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
    expect_resolve_order_not_found(orchestrator, order_id, "");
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
  // 内存中的订单状态不是合法枚举值：转移判断得到 ILLEGAL。订单还没有当前操作，操作号填空串
  OrchestratorTestAccess::order(orchestrator, ORDER_ID).state = static_cast<OrderState>(99);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_resolve(ORDER_ID, "", CargoLocation::SOURCE, true, false));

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

// ---------- 核验被接受：T20（货在取货站） ----------

TEST(Resolve, T20_CargoAtSourceHoldsSource_NewRoundNavSource)
{
  // NR-L：仍持有取货站，货在取货站、不带 abort：回到 TO_SOURCE，开始第 2 轮
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::TO_SOURCE,
    std::string("T20：核验被接受，货在取货站，放弃操作 ") + LOAD_OP_02 +
    "，开始第 2 轮，重新导航到取货站；备注：" + RESOLVE_NOTE);
  // 核验不是异常转移：最近错误保持 T13 的原因，不清空（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, ORDER_ID, "T13：装货返回 FAULT，结果无法判定，转人工核验"));

  // 订单：代次 3 -> 4（作废定时器与状态变化合计只加一），轮次 2，货物位置按陈述为 SOURCE
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.current_round, 2);
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
  EXPECT_EQ(order.active_op_id, std::string(NAV_SOURCE_OP_03));
  EXPECT_EQ(order.next_op_seq, 4);
  EXPECT_EQ(order.amr_id, std::string("robot1"));

  // 02 记为 ABANDONED，终结结果 FAULT 保留
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::ABANDONED);
  EXPECT_EQ(load.terminal_result, TerminalResult::FAULT);
  // 03：去取货站的导航，第 2 轮第 1 次，设备是车
  const Operation nav = find_operation_or_fail(orchestrator, NAV_SOURCE_OP_03);
  EXPECT_EQ(nav.op_type, OpType::NAV_SOURCE);
  EXPECT_EQ(nav.round, 2);
  EXPECT_EQ(nav.attempt, 1);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_EQ(nav.device_id, "robot1");
  EXPECT_FALSE(nav.terminal_result.has_value());
  ASSERT_EQ(result.changes.operations.size(), 2u);
  EXPECT_EQ(result.changes.operations.at(LOAD_OP_02).status, OperationStatus::ABANDONED);
  EXPECT_EQ(result.changes.operations.at(NAV_SOURCE_OP_03).round, 2);

  // 资源不变：三项仍归本订单，不写 holdings、vehicles
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string(ORDER_ID));
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string(ORDER_ID));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string(ORDER_ID));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 唯一的命令：03 由 robot1 去取货站 A
  const SendNav * nav_command = only_send_nav(result);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, NAV_SOURCE_OP_03);
  EXPECT_EQ(nav_command->amr_id, "robot1");
  EXPECT_EQ(nav_command->target, "STATION_A");
  EXPECT_EQ(result.changes.events.size(), 1u);
}

TEST(Resolve, T20_Abort_FailedAllReleased)
{
  // NR-L：货在取货站、带 abort：订单失败，释放车、取货站、放货站三项
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, true);

  expect_resolve_accepted(
    orchestrator, result, OrderState::FAILED,
    std::string("T20：核验被接受，货在取货站，放弃订单，放弃操作 ") + LOAD_OP_02 +
    "，释放全部资源；备注：" + RESOLVE_NOTE);
  // 带 abort 结束订单同样不改最近错误，仍是 T13 的原因（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, ORDER_ID, "T13：装货返回 FAULT，结果无法判定，转人工核验"));

  // 订单：代次 3 -> 4，货物位置 SOURCE；轮次、车辆编号、当前操作号保留
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
  EXPECT_EQ(order.current_round, 1);
  EXPECT_EQ(order.amr_id, std::string("robot1"));
  EXPECT_EQ(order.active_op_id, std::string(LOAD_OP_02));
  EXPECT_EQ(order.next_op_seq, 3);

  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::ABANDONED);
  EXPECT_EQ(load.terminal_result, TerminalResult::FAULT);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  EXPECT_EQ(result.changes.operations.at(LOAD_OP_02).status, OperationStatus::ABANDONED);

  // 全部释放：holdings 为空结构，车回到 AVAILABLE（V02）
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  ASSERT_EQ(result.changes.holdings.count(ORDER_ID), 1u);
  EXPECT_FALSE(result.changes.holdings.at(ORDER_ID).amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at(ORDER_ID).station_ids.empty());
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);

  EXPECT_TRUE(result.commands.empty());
}

TEST(Resolve, T20_AbortAfterSourceReleased_Failed)
{
  // NR-D：取货站已在 T10 释放，货在取货站带 abort 仍有效（04 第 3.5 节）：释放车和放货站两项
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_failed(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, true);

  expect_resolve_accepted(
    orchestrator, result, OrderState::FAILED,
    std::string("T20：核验被接受，货在取货站，放弃订单，放弃操作 ") + NAV_DEST_OP_03 +
    "，释放全部资源；备注：" + RESOLVE_NOTE);

  // 代次 4 -> 5；货物位置按陈述由 AMR 改为 SOURCE
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);

  // 03 记为 ABANDONED，终结结果 FAILED 保留
  const Operation nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(nav.status, OperationStatus::ABANDONED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::FAILED);

  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  ASSERT_EQ(result.changes.holdings.count(ORDER_ID), 1u);
  EXPECT_FALSE(result.changes.holdings.at(ORDER_ID).amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at(ORDER_ID).station_ids.empty());
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);
  EXPECT_TRUE(result.commands.empty());
}

TEST(Resolve, T20_AfterLoadRetried_NewRoundRestartsAttempts)
{
  // 经过真实重试进入核验：装货第 1 次被拒（T11），退避到期重发第 2 次，第 2 次 FAULT（T13）。
  // 旧操作的尝试次数是 2，新一轮的导航必须从 1 重新开始（04 第 1.2 节）
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_one_dispatched_order(orchestrator));
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);  // T05：02 装货，代次 2
  const HandleResult rejected =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::REJECTED);  // T11
  const StartTimer backoff = start_timer_or_fail(rejected);
  ASSERT_EQ(backoff.generation, 2);
  const HandleResult reissued = send_timer(orchestrator, backoff.timer_id, backoff.generation);
  ASSERT_EQ(reissued.commands.size(), 1u);
  const std::string second_load = "ORD-000001-03-LOAD";
  send_station_result(orchestrator, second_load, StationResultCode::FAULT);  // T13

  // 构造后先确认前提：进入核验时旧操作的尝试次数是 2，代次 4，下一个操作序号 4
  const Order waiting = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(waiting.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(waiting.timer_generation, 4);
  ASSERT_EQ(waiting.current_round, 1);
  ASSERT_EQ(waiting.next_op_seq, 4);
  ASSERT_EQ(waiting.active_op_id, second_load);
  const Operation first_load_before = find_operation_or_fail(orchestrator, LOAD_OP_02);
  ASSERT_EQ(first_load_before.status, OperationStatus::FAILED);
  ASSERT_EQ(first_load_before.terminal_result, TerminalResult::REJECTED);
  ASSERT_EQ(first_load_before.attempt, 1);
  const Operation second_load_before = find_operation_or_fail(orchestrator, second_load);
  ASSERT_EQ(second_load_before.op_type, OpType::LOAD);
  ASSERT_EQ(second_load_before.attempt, 2);
  ASSERT_EQ(second_load_before.round, 1);
  ASSERT_EQ(second_load_before.terminal_result, TerminalResult::FAULT);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);  // T20

  expect_resolve_accepted(
    orchestrator, result, OrderState::TO_SOURCE,
    "T20：核验被接受，货在取货站，放弃操作 " + second_load +
    "，开始第 2 轮，重新导航到取货站；备注：" + RESOLVE_NOTE);

  // 代次在这一次 handle 中只加一（4 -> 5）；操作序号继续递增，新操作是 04
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.current_round, 2);
  EXPECT_EQ(order.next_op_seq, 5);
  EXPECT_EQ(order.active_op_id, std::string("ORD-000001-04-NAV_SOURCE"));

  // 第 1 次装货（被拒的那个）：原样保留，不在变更集里
  const Operation first_load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(first_load.status, OperationStatus::FAILED);
  EXPECT_EQ(first_load.terminal_result, TerminalResult::REJECTED);
  EXPECT_EQ(first_load.round, 1);
  EXPECT_EQ(first_load.attempt, 1);
  EXPECT_EQ(result.changes.operations.count(LOAD_OP_02), 0u);
  // 第 2 次装货（被放弃的那个）：保留原轮次、尝试次数和终结结果，只有状态变化
  const Operation abandoned = find_operation_or_fail(orchestrator, second_load);
  EXPECT_EQ(abandoned.status, OperationStatus::ABANDONED);
  EXPECT_EQ(abandoned.terminal_result, TerminalResult::FAULT);
  EXPECT_EQ(abandoned.round, 1);
  EXPECT_EQ(abandoned.attempt, 2);
  // 新一轮的导航：第 2 轮、第 1 次（不沿用旧操作的 2）
  const Operation nav = find_operation_or_fail(orchestrator, "ORD-000001-04-NAV_SOURCE");
  EXPECT_EQ(nav.op_type, OpType::NAV_SOURCE);
  EXPECT_EQ(nav.round, 2);
  EXPECT_EQ(nav.attempt, 1);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
  ASSERT_EQ(result.changes.operations.size(), 2u);
  EXPECT_EQ(result.changes.operations.at(second_load).status, OperationStatus::ABANDONED);
  EXPECT_EQ(result.changes.operations.at("ORD-000001-04-NAV_SOURCE").attempt, 1);

  const SendNav * nav_command = only_send_nav(result);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, "ORD-000001-04-NAV_SOURCE");
}

TEST(Resolve, T08_CancelInNewRoundAfterT20_Canceling)
{
  // T20 回到 TO_SOURCE 开始新一轮后，装货尚未下发，可以取消（02 FR-03），按 T08 处理
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);  // T20：代次 4
  const Order new_round = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(new_round.state, OrderState::TO_SOURCE);
  ASSERT_EQ(new_round.current_round, 2);
  ASSERT_EQ(new_round.timer_generation, 4);
  ASSERT_EQ(new_round.active_op_id, std::string(NAV_SOURCE_OP_03));

  const HandleResult result = send_cancel(orchestrator, ORDER_ID);

  // 应答：接受，没有原因，不带订单号
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);
  EXPECT_FALSE(result.reply->order_id.has_value());

  // 订单：CANCELING，代次 4 -> 5；当前操作仍是新一轮的导航
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.state, OrderState::CANCELING);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.current_round, 2);
  EXPECT_EQ(order.active_op_id, std::string(NAV_SOURCE_OP_03));
  // 货物位置仍是 T20 按陈述写入的 SOURCE：取消只发出撤销导航，不改货物位置
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);

  // 03 仍在执行：T08 只发出撤销，导航的终结结果要等设备回报（T09），这里不能提前写
  const Operation nav = find_operation_or_fail(orchestrator, NAV_SOURCE_OP_03);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());

  // 命令依次为 CancelNav{新一轮的导航}、StartTimer{cancel-ORD-000001, 10, 5}
  ASSERT_EQ(result.commands.size(), 2u);
  const CancelNav * cancel_nav = std::get_if<CancelNav>(&result.commands[0]);
  ASSERT_NE(cancel_nav, nullptr);
  EXPECT_EQ(cancel_nav->op_id, NAV_SOURCE_OP_03);
  const StartTimer * timer = std::get_if<StartTimer>(&result.commands[1]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->timer_id, "cancel-ORD-000001");
  EXPECT_EQ(timer->duration_sec, 10);
  EXPECT_EQ(timer->generation, 5);

  // 三项资源仍归本订单，不写 holdings、vehicles
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string(ORDER_ID));
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string(ORDER_ID));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string(ORDER_ID));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::CANCELING);
  EXPECT_EQ(result.changes.events[0].trigger, "CancelRequested");
  EXPECT_FALSE(result.program_error);
}

TEST(Resolve, T25_CancelWaitingRetryInNewRoundAfterT20_CanceledAllReleased)
{
  // T20 之后新一轮的导航失败、尝试次数未用尽（T06），订单在等待重试，取消按 T25 处理
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);  // T20：代次 4
  send_nav_result(orchestrator, NAV_SOURCE_OP_03, NavResult::FAILED);        // T06：代次仍为 4
  const Order waiting = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(waiting.state, OrderState::TO_SOURCE);
  ASSERT_EQ(waiting.current_round, 2);
  ASSERT_EQ(waiting.timer_generation, 4);

  const HandleResult result = send_cancel(orchestrator, ORDER_ID);

  // 应答：接受，没有原因，不带订单号
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);
  EXPECT_FALSE(result.reply->order_id.has_value());

  // 订单：CANCELED，代次 4 -> 5（等待中的退避定时器因此作废）；轮次保留为 2
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.state, OrderState::CANCELED);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.current_round, 2);
  ASSERT_EQ(result.changes.orders.count(ORDER_ID), 1u);
  EXPECT_EQ(result.changes.orders.at(ORDER_ID).state, OrderState::CANCELED);
  EXPECT_EQ(result.changes.orders.at(ORDER_ID).timer_generation, 5);

  // 三项资源全部释放，车辆回到 AVAILABLE
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  ASSERT_EQ(result.changes.holdings.count(ORDER_ID), 1u);
  EXPECT_FALSE(result.changes.holdings.at(ORDER_ID).amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at(ORDER_ID).station_ids.empty());
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);

  // 03 已有终结结果：仍为 FAILED，终结结果 FAILED 不变，取消不改已结束的操作
  const Operation failed_nav = find_operation_or_fail(orchestrator, NAV_SOURCE_OP_03);
  EXPECT_EQ(failed_nav.status, OperationStatus::FAILED);
  EXPECT_EQ(failed_nav.terminal_result, TerminalResult::FAILED);

  // 没有任何命令：导航已经失败，不发 CancelNav，也不发 CancelTimer
  EXPECT_TRUE(result.commands.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::CANCELED);
  EXPECT_EQ(result.changes.events[0].trigger, "CancelRequested");
  EXPECT_FALSE(result.program_error);

  // 作废的退避定时器（代次 4）之后到期：按 E3 只记为“过期”，什么都不改，不会重发导航
  const std::string before_timer = describe_state(orchestrator);
  const HandleResult stale = send_timer(orchestrator, BACKOFF_TIMER_ID, 4);
  EXPECT_EQ(describe_state(orchestrator), before_timer);
  EXPECT_TRUE(stale.changes.orders.empty());
  EXPECT_TRUE(stale.changes.operations.empty());
  EXPECT_TRUE(stale.changes.holdings.empty());
  EXPECT_TRUE(stale.changes.vehicles.empty());
  ASSERT_EQ(stale.changes.events.size(), 1u);
  const EventRecord & stale_record = stale.changes.events[0];
  EXPECT_EQ(stale_record.trigger, "TimerFired");
  EXPECT_EQ(stale_record.order_id, std::string(ORDER_ID));
  EXPECT_NE(stale_record.reason.find("过期"), std::string::npos)
    << "实际原因：" << stale_record.reason;
  EXPECT_FALSE(stale_record.trigger_op_id.has_value());
  EXPECT_TRUE(stale.commands.empty());
  EXPECT_FALSE(stale.reply.has_value());
  EXPECT_FALSE(stale.program_error);
  const Order after_timer = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(after_timer.state, OrderState::CANCELED);
  EXPECT_EQ(after_timer.timer_generation, 5);
}

TEST(Resolve, BackoffReissueInNewRoundAfterT20_OperationInRoundTwo)
{
  // T20 开始第 2 轮后，03 导航失败（T06，未用尽），退避到期重发。
  // 新操作要写订单当前的轮次 2，尝试次数接着 03 加一（04 第 1.2 节）；
  // 第 1 轮的退避重发测不出轮次写错，因为那时轮次恰好也是 1
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);  // T20：代次 4
  const HandleResult failed =
    send_nav_result(orchestrator, NAV_SOURCE_OP_03, NavResult::FAILED);  // T06：代次仍为 4
  const StartTimer backoff = start_timer_or_fail(failed);
  ASSERT_EQ(backoff.timer_id, BACKOFF_TIMER_ID);
  ASSERT_EQ(backoff.generation, 4);
  const Order waiting = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(waiting.state, OrderState::TO_SOURCE);
  ASSERT_EQ(waiting.current_round, 2);
  ASSERT_EQ(waiting.timer_generation, 4);
  ASSERT_EQ(waiting.next_op_seq, 4);
  ASSERT_EQ(waiting.active_op_id, std::string(NAV_SOURCE_OP_03));

  const HandleResult result = send_timer(orchestrator, BACKOFF_TIMER_ID, 4);

  // 订单：仍为 TO_SOURCE，仍在第 2 轮；当前操作号变了，代次 4 -> 5，当前操作 04
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.current_round, 2);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.active_op_id, std::string(NAV_SOURCE_OP_04));
  EXPECT_EQ(order.next_op_seq, 5);
  ASSERT_EQ(result.changes.orders.count(ORDER_ID), 1u);
  EXPECT_EQ(result.changes.orders.at(ORDER_ID).timer_generation, 5);
  EXPECT_EQ(result.changes.orders.at(ORDER_ID).active_op_id, std::string(NAV_SOURCE_OP_04));

  // 新操作 04：NAV_SOURCE，由 robot1 执行，第 2 轮第 2 次，ISSUED，还没有终结结果
  const Operation reissued = find_operation_or_fail(orchestrator, NAV_SOURCE_OP_04);
  EXPECT_EQ(reissued.order_id, ORDER_ID);
  EXPECT_EQ(reissued.op_type, OpType::NAV_SOURCE);
  EXPECT_EQ(reissued.device_id, "robot1");
  EXPECT_EQ(reissued.round, 2);
  EXPECT_EQ(reissued.attempt, 2);
  EXPECT_EQ(reissued.status, OperationStatus::ISSUED);
  EXPECT_FALSE(reissued.terminal_result.has_value());
  // 变更集里只有新操作，轮次和尝试次数与内存一致
  ASSERT_EQ(result.changes.operations.size(), 1u);
  ASSERT_EQ(result.changes.operations.count(NAV_SOURCE_OP_04), 1u);
  EXPECT_EQ(result.changes.operations.at(NAV_SOURCE_OP_04).round, 2);
  EXPECT_EQ(result.changes.operations.at(NAV_SOURCE_OP_04).attempt, 2);

  // 失败的 03 不改：仍为 FAILED，第 2 轮第 1 次
  const Operation failed_nav = find_operation_or_fail(orchestrator, NAV_SOURCE_OP_03);
  EXPECT_EQ(failed_nav.status, OperationStatus::FAILED);
  EXPECT_EQ(failed_nav.terminal_result, TerminalResult::FAILED);
  EXPECT_EQ(failed_nav.round, 2);
  EXPECT_EQ(failed_nav.attempt, 1);

  // 唯一的命令：04 由 robot1 去取货站 A
  const SendNav * nav_command = only_send_nav(result);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, NAV_SOURCE_OP_04);
  EXPECT_EQ(nav_command->amr_id, "robot1");
  EXPECT_EQ(nav_command->target, "STATION_A");

  // 一条前后状态相同的记录，被接受（不是过期），不带 trigger_op_id
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string(ORDER_ID));
  EXPECT_EQ(record.from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(record.to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(record.trigger, "TimerFired");
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_EQ(
    record.reason, std::string("退避到期，用新操作号重发（新操作号：") + NAV_SOURCE_OP_04 + "）");

  // 资源不变：三项仍归本订单，不写 holdings、vehicles
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string(ORDER_ID));
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string(ORDER_ID));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string(ORDER_ID));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.reply.has_value());
  EXPECT_FALSE(result.program_error);
}

// ---------- 核验被接受：T21（货在车上） ----------

TEST(Resolve, T21_CargoOnAmrHoldsSource_SourceReleasedNavDest)
{
  // NR-L：货在车上：释放仍持有的取货站，开始第 2 轮，去放货站
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::AMR, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::TO_DEST,
    std::string("T21：核验被接受，货在车上，放弃操作 ") + LOAD_OP_02 +
    "，释放取货站，开始第 2 轮，导航到放货站；备注：" + RESOLVE_NOTE);

  // 代次 3 -> 4，轮次 2，货物位置 AMR，当前操作是新的 03-NAV_DEST
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.current_round, 2);
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);
  EXPECT_EQ(order.active_op_id, std::string(NAV_DEST_OP_03));
  EXPECT_EQ(order.next_op_seq, 4);

  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::ABANDONED);
  EXPECT_EQ(load.terminal_result, TerminalResult::FAULT);
  const Operation nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(nav.op_type, OpType::NAV_DEST);
  EXPECT_EQ(nav.round, 2);
  EXPECT_EQ(nav.attempt, 1);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_EQ(nav.device_id, "robot1");
  ASSERT_EQ(result.changes.operations.size(), 2u);

  // 只释放取货站 A：holdings 写释放后实际持有的 {robot1, [B]}；车辆没变，不写 vehicles
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string(ORDER_ID));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string(ORDER_ID));
  ASSERT_EQ(result.changes.holdings.count(ORDER_ID), 1u);
  EXPECT_EQ(result.changes.holdings.at(ORDER_ID).amr_id, std::string("robot1"));
  EXPECT_EQ(
    result.changes.holdings.at(ORDER_ID).station_ids, std::vector<std::string>{"STATION_B"});
  EXPECT_TRUE(result.changes.vehicles.empty());

  const SendNav * nav_command = only_send_nav(result);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, NAV_DEST_OP_03);
  EXPECT_EQ(nav_command->amr_id, "robot1");
  EXPECT_EQ(nav_command->target, "STATION_B");
}

TEST(Resolve, T21_CargoOnAmrSourceAlreadyReleased_NavDest)
{
  // NR-D：取货站已在 T10 释放，不再释放任何资源；开始第 2 轮，新的去放货站导航是 04
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_failed(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::AMR, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::TO_DEST,
    std::string("T21：核验被接受，货在车上，放弃操作 ") + NAV_DEST_OP_03 +
    "，开始第 2 轮，导航到放货站；备注：" + RESOLVE_NOTE);
  // 最近错误保持 T16 的原因（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, ORDER_ID, "T16：去放货站的导航本轮尝试用尽，货在车上，转人工核验"));

  // 代次 4 -> 5
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.current_round, 2);
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);
  EXPECT_EQ(order.active_op_id, std::string(NAV_DEST_OP_04));

  const Operation old_nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(old_nav.status, OperationStatus::ABANDONED);
  EXPECT_EQ(old_nav.terminal_result, TerminalResult::FAILED);
  const Operation new_nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_04);
  EXPECT_EQ(new_nav.round, 2);
  EXPECT_EQ(new_nav.attempt, 1);

  // 资源不变：车和放货站仍归本订单，不写 holdings、vehicles
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string(ORDER_ID));
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string(ORDER_ID));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  const SendNav * nav_command = only_send_nav(result);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, NAV_DEST_OP_04);
  EXPECT_EQ(nav_command->target, "STATION_B");
}

TEST(Resolve, T21_AfterNavDestExhausted_NewRoundRestartsAttempts)
{
  // 经过真实重试进入核验：默认参数，去放货站的导航连续失败至第 3 次（T15、T15、T16）。
  // 旧操作的尝试次数是 3，新一轮的导航必须从 1 重新开始，否则人工修复后会立即再次用尽
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_one_dispatched_order(orchestrator));
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);                // T05
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);  // T10：03 导航
  const HandleResult first_failed =
    send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::FAILED);  // T15
  const StartTimer first_backoff = start_timer_or_fail(first_failed);
  // 重发 04（第 2 次）
  send_timer(orchestrator, first_backoff.timer_id, first_backoff.generation);
  const HandleResult second_failed =
    send_nav_result(orchestrator, NAV_DEST_OP_04, NavResult::FAILED);  // T15
  const StartTimer second_backoff = start_timer_or_fail(second_failed);
  // 重发 05（第 3 次）
  send_timer(orchestrator, second_backoff.timer_id, second_backoff.generation);
  const std::string third_nav = "ORD-000001-05-NAV_DEST";
  send_nav_result(orchestrator, third_nav, NavResult::FAILED);  // 第 3 次用尽：T16

  // 构造后先确认前提：进入核验时旧操作的尝试次数是 3，代次 6，下一个操作序号 6
  const Order waiting = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(waiting.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(waiting.timer_generation, 6);
  ASSERT_EQ(waiting.current_round, 1);
  ASSERT_EQ(waiting.next_op_seq, 6);
  ASSERT_EQ(waiting.cargo_location, CargoLocation::AMR);
  ASSERT_EQ(waiting.active_op_id, third_nav);
  const Operation first_nav_before = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  const Operation second_nav_before = find_operation_or_fail(orchestrator, NAV_DEST_OP_04);
  const Operation third_nav_before = find_operation_or_fail(orchestrator, third_nav);
  ASSERT_EQ(first_nav_before.attempt, 1);
  ASSERT_EQ(second_nav_before.attempt, 2);
  ASSERT_EQ(third_nav_before.attempt, 3);
  ASSERT_EQ(third_nav_before.round, 1);
  ASSERT_EQ(third_nav_before.terminal_result, TerminalResult::FAILED);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::AMR, true, false);  // T21

  expect_resolve_accepted(
    orchestrator, result, OrderState::TO_DEST,
    "T21：核验被接受，货在车上，放弃操作 " + third_nav +
    "，开始第 2 轮，导航到放货站；备注：" + RESOLVE_NOTE);

  // 代次在这一次 handle 中只加一（6 -> 7）；操作序号继续递增，新操作是 06
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 7);
  EXPECT_EQ(order.current_round, 2);
  EXPECT_EQ(order.next_op_seq, 7);
  EXPECT_EQ(order.active_op_id, std::string("ORD-000001-06-NAV_DEST"));

  // 第 1、2 次导航：原样保留，不在变更集里
  const Operation first_nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(first_nav.status, first_nav_before.status);
  EXPECT_EQ(first_nav.terminal_result, first_nav_before.terminal_result);
  EXPECT_EQ(first_nav.attempt, 1);
  const Operation second_nav = find_operation_or_fail(orchestrator, NAV_DEST_OP_04);
  EXPECT_EQ(second_nav.status, second_nav_before.status);
  EXPECT_EQ(second_nav.terminal_result, second_nav_before.terminal_result);
  EXPECT_EQ(second_nav.attempt, 2);
  EXPECT_EQ(result.changes.operations.count(NAV_DEST_OP_03), 0u);
  EXPECT_EQ(result.changes.operations.count(NAV_DEST_OP_04), 0u);
  // 第 3 次导航（被放弃的那个）：保留原轮次、尝试次数和终结结果，只有状态变化
  const Operation abandoned = find_operation_or_fail(orchestrator, third_nav);
  EXPECT_EQ(abandoned.status, OperationStatus::ABANDONED);
  EXPECT_EQ(abandoned.terminal_result, TerminalResult::FAILED);
  EXPECT_EQ(abandoned.round, 1);
  EXPECT_EQ(abandoned.attempt, 3);
  // 新一轮的导航：第 2 轮、第 1 次（不沿用旧操作的 3）
  const Operation nav = find_operation_or_fail(orchestrator, "ORD-000001-06-NAV_DEST");
  EXPECT_EQ(nav.op_type, OpType::NAV_DEST);
  EXPECT_EQ(nav.round, 2);
  EXPECT_EQ(nav.attempt, 1);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
  ASSERT_EQ(result.changes.operations.size(), 2u);

  const SendNav * nav_command = only_send_nav(result);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, "ORD-000001-06-NAV_DEST");
  EXPECT_EQ(nav_command->target, "STATION_B");
}

// ---------- 核验被接受：T22（货在放货站） ----------

TEST(Resolve, T22_CargoAtDest_CompletedAllReleased)
{
  // NR-U：货在放货站：订单完成，释放车和放货站
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_unload_fault(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::DEST, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::COMPLETED,
    std::string("T22：核验被接受，货在放货站，放弃操作 ") + UNLOAD_OP_04 +
    "，订单完成，释放全部资源；备注：" + RESOLVE_NOTE);
  // 订单完成后最近错误仍是 T19 的原因：它是历史记录，不表示当前仍有故障（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, ORDER_ID, "T19：卸货返回 FAULT，结果无法判定，转人工核验"));

  // 代次 5 -> 6，货物位置按陈述由 UNKNOWN 改为 DEST
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 6);
  EXPECT_EQ(order.cargo_location, CargoLocation::DEST);
  EXPECT_EQ(order.current_round, 1);

  const Operation unload = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  EXPECT_EQ(unload.status, OperationStatus::ABANDONED);
  EXPECT_EQ(unload.terminal_result, TerminalResult::FAULT);

  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_B").has_value());
  ASSERT_EQ(result.changes.holdings.count(ORDER_ID), 1u);
  EXPECT_FALSE(result.changes.holdings.at(ORDER_ID).amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at(ORDER_ID).station_ids.empty());
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);
  EXPECT_TRUE(result.commands.empty());
}

TEST(Resolve, T22_CargoAtDestAfterLoadFault_CompletedAllThreeReleased)
{
  // 04 第 3.5 节：装货 FAULT 后订单从未去过放货站，操作员确认设备已停止、称货在放货站，
  // 系统不再用其他记录否定这个陈述，按 T22 完成订单，释放车、取货站和放货站三项
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::DEST, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::COMPLETED,
    std::string("T22：核验被接受，货在放货站，放弃操作 ") + LOAD_OP_02 +
    "，订单完成，释放全部资源；备注：" + RESOLVE_NOTE);

  // 代次 3 -> 4，货物位置按陈述为 DEST
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.cargo_location, CargoLocation::DEST);
  EXPECT_EQ(order.current_round, 1);

  // 装货操作记为 ABANDONED，终结结果 FAULT 保留
  const Operation load = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load.status, OperationStatus::ABANDONED);
  EXPECT_EQ(load.terminal_result, TerminalResult::FAULT);

  // 三项资源全部释放，车辆回到 AVAILABLE
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  ASSERT_EQ(result.changes.holdings.count(ORDER_ID), 1u);
  EXPECT_FALSE(result.changes.holdings.at(ORDER_ID).amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at(ORDER_ID).station_ids.empty());
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);
  EXPECT_TRUE(result.commands.empty());
}

// ---------- 先被拒、再被接受（Q23） ----------

TEST(Resolve, T26ThenAccepted_OldOpAbandonedOnlyAfterAccept)
{
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);

  // 未说明货物位置，被 T26 拒绝：02 仍为 UNDETERMINED，代次仍为 3
  const HandleResult rejected =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::UNKNOWN, true, false);
  ASSERT_TRUE(rejected.reply.has_value());
  EXPECT_FALSE(rejected.reply->accepted);
  EXPECT_EQ(rejected.reply->reason, ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED);
  EXPECT_EQ(find_operation_or_fail(orchestrator, LOAD_OP_02).status, OperationStatus::UNDETERMINED);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 3);

  // 说明货在取货站后被接受：02 这时才记为 ABANDONED，代次 3 -> 4
  const HandleResult accepted =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);
  ASSERT_TRUE(accepted.reply.has_value());
  EXPECT_TRUE(accepted.reply->accepted);
  EXPECT_EQ(find_operation_or_fail(orchestrator, LOAD_OP_02).status, OperationStatus::ABANDONED);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 4);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).state, OrderState::TO_SOURCE);
}

// ---------- 取货站释放后的收尾调度（Q26） ----------

TEST(Schedule, T21_SourceReleasedOnResolve_OrderWaitingForSourceDispatched)
{
  // 两台车：ORD-1（A->B）由 robot1 执行并进入 NR-L，ORD-2（A->D）因 A 被占用而排队；
  // T21 释放取货站 A，同一次 handle 的收尾轮询把 A 和 robot2 分给 ORD-2
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  bring_up_all(orchestrator);
  bring_up(orchestrator, "robot2");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    ORDER_ID);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_A", "STATION_D", "CARGO-02")),
    "ORD-000002");
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);           // T05：ORD-1 代次 2
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAULT);  // T13：ORD-1 代次 3
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 3);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").timer_generation, 0);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::AMR, true, false);

  // 记录：T21 在前，T03（SchedulePoll）在后
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string(ORDER_ID));
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::TO_DEST);
  EXPECT_EQ(result.changes.events[0].trigger, "ResolveRequested");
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

  // 资源与代次：A 归 ORD-2；ORD-1 代次 3 -> 4，ORD-2 代次 0 -> 1
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000002"));
  EXPECT_EQ(resources.owner_of_amr("robot2"), std::string("ORD-000002"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string(ORDER_ID));
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 4);
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order2.timer_generation, 1);
  EXPECT_FALSE(result.program_error);
}

// ---------- 处理核验时的程序自身错误（借助测试专用友元构造内部不一致） ----------
// 请求中的操作号都是构造不一致之前的当前操作号，即操作员查询时看到的那一个

TEST(Resolve, T21_ActiveOpMissing_ProgramErrorNotAccepted)
{
  // NR-L，清空当前操作号；车、三项资源、操作序号仍满足，只有这一项检查失败
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const Operation load_before = find_operation_or_fail(orchestrator, LOAD_OP_02);
  OrchestratorTestAccess::order(orchestrator, ORDER_ID).active_op_id = std::nullopt;
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.amr_id, std::string("robot1"));
  ASSERT_EQ(order.next_op_seq, 3);
  ASSERT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string(ORDER_ID));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string(ORDER_ID));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string(ORDER_ID));
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::AMR, true, false));

  expect_resolve_program_error(
    orchestrator, before, result, load_before,
    std::string("人工核验中的订单没有当前操作号：") + ORDER_ID);
  // 先检查、后写入：取货站没有被释放
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string(ORDER_ID));
}

TEST(Resolve, T22_ActiveOpNotFound_ProgramErrorNotAccepted)
{
  // NR-U，当前操作号指向不存在的操作；车、两项资源仍满足，只有这一项检查失败
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_unload_fault(orchestrator);
  const Operation unload_before = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  const std::string missing_op_id = "ORD-000001-99-UNLOAD";
  OrchestratorTestAccess::order(orchestrator, ORDER_ID).active_op_id = missing_op_id;
  ASSERT_FALSE(orchestrator.find_operation(missing_op_id).has_value());
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).amr_id, std::string("robot1"));
  ASSERT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string(ORDER_ID));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string(ORDER_ID));
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_resolve(ORDER_ID, UNLOAD_OP_04, CargoLocation::DEST, true, false));

  expect_resolve_program_error(
    orchestrator, before, result, unload_before,
    "当前操作号找不到对应的操作：" + missing_op_id);
  // 先检查、后写入：车和放货站没有被释放
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string(ORDER_ID));
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string(ORDER_ID));
}

TEST(Resolve, T21_AmrIdMissing_ProgramErrorNotAccepted)
{
  // NR-D，订单没有 amr_id（T03 一定会写入它）；当前操作、车和放货站的持有关系仍在。
  // 没有 amr_id 时名下资源的检查同样不通过，两项拆不开；断言记录原因是 amr_id 那一项的文字，
  // 证明先命中的是它
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_failed(orchestrator);
  const Operation nav_before = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  OrchestratorTestAccess::order(orchestrator, ORDER_ID).amr_id = std::nullopt;
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).active_op_id, std::string(NAV_DEST_OP_03));
  ASSERT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string(ORDER_ID));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string(ORDER_ID));
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_resolve(ORDER_ID, NAV_DEST_OP_03, CargoLocation::AMR, true, false));

  expect_resolve_program_error(
    orchestrator, before, result, nav_before, std::string("订单没有分配车辆：") + ORDER_ID);
}

TEST(Resolve, T22_HoldingsNotAsExpected_ProgramErrorNotAccepted)
{
  // NR-U，不经 handle 直接释放放货站，名下只剩车：既不是三项也不是两项；
  // 当前操作、amr_id 仍满足，只有这一项检查失败
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_unload_fault(orchestrator);
  const Operation unload_before = find_operation_or_fail(orchestrator, UNLOAD_OP_04);
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_station(ORDER_ID, "STATION_B"),
    ResourceResult::OK);
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).active_op_id, std::string(UNLOAD_OP_04));
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).amr_id, std::string("robot1"));
  ASSERT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string(ORDER_ID));
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_resolve(ORDER_ID, UNLOAD_OP_04, CargoLocation::DEST, true, false));

  expect_resolve_program_error(
    orchestrator, before, result, unload_before,
    std::string("订单名下既不是车、取货站、放货站三项，也不是车、放货站两项：") + ORDER_ID);
  // 先检查、后写入：车没有被释放
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string(ORDER_ID));
}

TEST(Resolve, T20_OpIdCannotBeMade_ProgramErrorNotAccepted)
{
  // NR-L，订单内操作序号不合法，新一轮的导航操作号生成失败；
  // 当前操作、amr_id、三项资源仍满足，只有这一项检查失败
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const Operation load_before = find_operation_or_fail(orchestrator, LOAD_OP_02);
  OrchestratorTestAccess::order(orchestrator, ORDER_ID).next_op_seq = 0;
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.active_op_id, std::string(LOAD_OP_02));
  ASSERT_EQ(order.amr_id, std::string("robot1"));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string(ORDER_ID));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string(ORDER_ID));
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, true, false));

  expect_resolve_program_error(
    orchestrator, before, result, load_before,
    std::string("无法生成新一轮的导航操作号：") + ORDER_ID);
  // 轮次没有加一
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).current_round, 1);
}

TEST(Resolve, T22_ActiveOpOfAnotherOrder_ProgramErrorNotAccepted)
{
  // 两张订单：ORD-000001 在 NR-L（robot1、A、B），ORD-000002 正在去取货站（robot2、C、D）。
  // 把 ORD-000001 的当前操作号改成 ORD-000002 的当前操作；当前操作存在、amr_id、三项资源仍满足，
  // 只有归属检查能发现。缺了这项检查，T22 会把 ORD-000002 的操作记为 ABANDONED。
  const std::string other_order_id = "ORD-000002";
  const std::string other_op_id = "ORD-000002-01-NAV_SOURCE";
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  bring_up(orchestrator, "robot2");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    other_order_id);
  const Order other_before = find_order_or_fail(orchestrator, other_order_id);
  ASSERT_EQ(other_before.state, OrderState::TO_SOURCE);
  ASSERT_EQ(other_before.active_op_id, other_op_id);
  const Operation other_op_before = find_operation_or_fail(orchestrator, other_op_id);
  ASSERT_EQ(other_op_before.status, OperationStatus::ISSUED);
  const Operation load_before = find_operation_or_fail(orchestrator, LOAD_OP_02);

  OrchestratorTestAccess::order(orchestrator, ORDER_ID).active_op_id = other_op_id;
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(order.amr_id, std::string("robot1"));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string(ORDER_ID));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_B"), std::string(ORDER_ID));
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    handle_exempt_after_fault_injection(
    orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::DEST, true, false));

  // kept_before 传 ORD-000002 的操作：它的状态和终结结果不变，没有被记为 ABANDONED
  expect_resolve_program_error(
    orchestrator, before, result, other_op_before,
    "当前操作不属于本订单（操作号：" + other_op_id + "，所属订单：" + other_order_id +
    "，订单号：" + ORDER_ID + "）");
  EXPECT_EQ(find_operation_or_fail(orchestrator, other_op_id).status, OperationStatus::ISSUED);
  // ORD-000001 不变：仍在人工核验，自己的装货操作 02 不变，三项资源仍归它
  const Order order_after = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order_after.state, OrderState::NEEDS_RECONCILIATION);
  const Operation load_after = find_operation_or_fail(orchestrator, LOAD_OP_02);
  EXPECT_EQ(load_after.status, load_before.status);
  EXPECT_EQ(load_after.terminal_result, load_before.terminal_result);
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string(ORDER_ID));
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string(ORDER_ID));
  // ORD-000002 不变：状态、代次、当前操作、名下资源
  const Order other_after = find_order_or_fail(orchestrator, other_order_id);
  EXPECT_EQ(other_after.state, other_before.state);
  EXPECT_EQ(other_after.timer_generation, other_before.timer_generation);
  EXPECT_EQ(other_after.active_op_id, other_before.active_op_id);
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot2"), other_order_id);
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_C"), other_order_id);
  EXPECT_EQ(orchestrator.resources().owner_of_station("STATION_D"), other_order_id);
}

// ---------- E4：已放弃的操作再收到结果（04 第 3.1 节，Q18） ----------

TEST(EventValidity, E4_ResultAfterT22_AlarmedOrderStaysCompleted)
{
  // NR-U，T22 之后订单已是终态（代次 6），04 被记为 ABANDONED；它又收到卸货成功：
  // 报警，不是终态订单的普通 E5 记录；订单仍为 COMPLETED，代次不变
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_unload_fault(orchestrator);
  send_resolve(orchestrator, ORDER_ID, CargoLocation::DEST, true, false);
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).state, OrderState::COMPLETED);
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 6);
  ASSERT_EQ(
    find_operation_or_fail(orchestrator, UNLOAD_OP_04).status, OperationStatus::ABANDONED);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, UNLOAD_OP_04, StationResultCode::SUCCEEDED);

  expect_e4_alarmed(
    orchestrator, result, before, "StationFinished", OrderState::COMPLETED, UNLOAD_OP_04);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).state, OrderState::COMPLETED);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 6);
  EXPECT_EQ(
    find_operation_or_fail(orchestrator, UNLOAD_OP_04).status, OperationStatus::ABANDONED);
}

TEST(EventValidity, E4_OldLoadResultAfterT20_AlarmedNewRoundUnaffected)
{
  // NR-L，T20 继续：02 记为 ABANDONED，订单回到 TO_SOURCE（代次 4），新一轮的导航 03 在执行；
  // 02 又收到装货成功：报警；订单和 03 都不受影响
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).state, OrderState::TO_SOURCE);
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 4);
  ASSERT_EQ(find_operation_or_fail(orchestrator, LOAD_OP_02).status, OperationStatus::ABANDONED);
  ASSERT_EQ(
    find_operation_or_fail(orchestrator, NAV_SOURCE_OP_03).status, OperationStatus::ISSUED);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);

  expect_e4_alarmed(
    orchestrator, result, before, "StationFinished", OrderState::TO_SOURCE, LOAD_OP_02);
  // 订单：状态、代次、当前操作不变；没有因为这个迟到的“装货成功”走 T05
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_EQ(order.active_op_id, std::string(NAV_SOURCE_OP_03));
  // 新一轮的 03 仍在执行，没有终结结果；02 仍是 ABANDONED
  const Operation nav = find_operation_or_fail(orchestrator, NAV_SOURCE_OP_03);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
  EXPECT_EQ(find_operation_or_fail(orchestrator, LOAD_OP_02).status, OperationStatus::ABANDONED);
  // 被 E4 拦下的结果不改最近错误，仍是 T13 的原因（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, ORDER_ID, "T13：装货返回 FAULT，结果无法判定，转人工核验"));
}

TEST(Resolve, T26_RejectedAfterT13_LastErrorKept)
{
  // NR-L（T13）后提交未确认设备已停止的核验：T26 拒绝，最近错误保持 T13 的原因
  // （04 第 2 节“最近错误”）
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, false, false);

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::T26_DEVICE_NOT_STOPPED);
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, ORDER_ID, "T13：装货返回 FAULT，结果无法判定，转人工核验"));
}

TEST(EventValidity, E4_InvalidCodeWithDeviceNoteAfterT22_RecordAndAlarmOnlyCodeNote)
{
  // 04 被放弃后又收到非法结果码 99 并带设备说明：记录和报警只补结果码的注明，不带设备说明；
  // 最近错误仍是 T19 的原因
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_unload_fault(orchestrator);
  send_resolve(orchestrator, ORDER_ID, CargoLocation::DEST, true, false);
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).state, OrderState::COMPLETED);
  const std::string before = describe_state(orchestrator);

  StationFinished event;
  event.op_id = UNLOAD_OP_04;
  event.code = static_cast<StationResultCode>(99);
  event.detail = "夹爪卡住";
  const HandleResult result = handle_and_check(orchestrator, event);

  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  const std::string expected_reason =
    "E4：操作已放弃，又收到结果，不处理，需要核查设备是否仍在执行旧操作"
    "（操作号：ORD-000001-04-UNLOAD）"
    "；结果码不是合法取值（取值：99），按 FAULT 参与判断";
  EXPECT_EQ(result.changes.events[0].reason, expected_reason);
  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_EQ(alarm->order_id, ORDER_ID);
  EXPECT_EQ(alarm->reason, "StationFinished：" + expected_reason);
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, ORDER_ID, "T19：卸货返回 FAULT，结果无法判定，转人工核验"));
  EXPECT_FALSE(result.program_error);
}

TEST(EventValidity, E4_AbandonedOpWithTerminalResult_AlarmedNotDuplicate)
{
  // NR-D，T21：03（去放货站的导航）已有终结结果 FAILED，被记为 ABANDONED，终结结果保留；
  // 订单进入第 2 轮（代次 5）。03 再收到结果：按 E4 报警，不是 E2 的“重复”（E4 排在 E2 之前）
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_failed(orchestrator);
  send_resolve(orchestrator, ORDER_ID, CargoLocation::AMR, true, false);
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 5);
  const Operation abandoned_before = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  ASSERT_EQ(abandoned_before.status, OperationStatus::ABANDONED);
  ASSERT_EQ(abandoned_before.terminal_result, TerminalResult::FAILED);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::FAILED);

  expect_e4_alarmed(
    orchestrator, result, before, "NavFinished", OrderState::TO_DEST, NAV_DEST_OP_03);
  EXPECT_EQ(result.changes.events[0].reason.find("E2"), std::string::npos);
  // 订单代次不变；03 的终结结果仍在；新一轮的 04 不受影响
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 5);
  const Operation abandoned_after = find_operation_or_fail(orchestrator, NAV_DEST_OP_03);
  EXPECT_EQ(abandoned_after.status, OperationStatus::ABANDONED);
  EXPECT_EQ(abandoned_after.terminal_result, TerminalResult::FAILED);
  EXPECT_EQ(
    find_operation_or_fail(orchestrator, NAV_DEST_OP_04).status, OperationStatus::ISSUED);
  EXPECT_EQ(
    find_order_or_fail(orchestrator, ORDER_ID).active_op_id, std::string(NAV_DEST_OP_04));
}

// ---------- 导航被取消（T30、T31）之后的人工核验（Q40） ----------

namespace
{

// 01 之后新一轮的导航：T30 之后核验时，还只有 01 一个操作
constexpr char NAV_SOURCE_OP_02[] = "ORD-000001-02-NAV_SOURCE";
constexpr char NAV_DEST_OP_02[] = "ORD-000001-02-NAV_DEST";
// 两条转移写下的最近错误；核验被接受、被拒绝，以及 E4 都不改它（04 第 2 节“最近错误”）
constexpr char T30_REASON[] = "T30：去取货站的导航被取消（非内核发起），转人工核验";
constexpr char T31_REASON[] = "T31：去放货站的导航被取消（非内核发起），货在车上，转人工核验";

// 布置 NR-S：S+1，01 去取货站的导航被取消（T30）。ORD-000001 为 NEEDS_RECONCILIATION，代次 2，
// 货物位置 SOURCE，当前操作 01；仍持有 robot1、取货站 A、放货站 B。
void setup_needs_reconciliation_after_nav_source_canceled(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);  // T30：代次 2
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(order.timer_generation, 2);
  ASSERT_EQ(order.cargo_location, CargoLocation::SOURCE);
  ASSERT_EQ(order.active_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(orchestrator.resources().owner_of_station("STATION_A"), std::string(ORDER_ID));
}

// 布置 NR-C：S+1，01 导航成功（T05）、02 装货成功（T10，取货站 A 随之释放）、
// 03 去放货站的导航被取消（T31）。ORD-000001 为 NEEDS_RECONCILIATION，代次 4，货物位置 AMR，
// 当前操作 03；仍持有 robot1 和放货站 B，不再持有取货站 A。
void setup_needs_reconciliation_after_nav_dest_canceled(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);               // T05：代次 2
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);  // T10：代次 3
  send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::CANCELED);           // T31：代次 4
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(order.timer_generation, 4);
  ASSERT_EQ(order.cargo_location, CargoLocation::AMR);
  ASSERT_EQ(order.active_op_id, std::string(NAV_DEST_OP_03));
  ASSERT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
}

// 核验被接受后，被取消的那次导航记为 ABANDONED，终结结果仍为 CANCELED（04 第 3.5 节）。
void expect_canceled_nav_abandoned(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & op_id)
{
  const Operation nav = find_operation_or_fail(orchestrator, op_id);
  EXPECT_EQ(nav.status, OperationStatus::ABANDONED);
  EXPECT_EQ(nav.terminal_result, TerminalResult::CANCELED);
  ASSERT_EQ(result.changes.operations.count(op_id), 1u);
  EXPECT_EQ(result.changes.operations.at(op_id).status, OperationStatus::ABANDONED);
  EXPECT_EQ(result.changes.operations.at(op_id).terminal_result, TerminalResult::CANCELED);
}

// 新一轮（第 2 轮）的导航：第 1 次尝试、已下发、没有终结结果，是订单的当前操作；
// 唯一的命令是把它发给 robot1，目标为 target。
void expect_new_round_nav(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & op_id,
  OpType op_type, const std::string & target)
{
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.current_round, 2);
  EXPECT_EQ(order.active_op_id, op_id);
  const Operation nav = find_operation_or_fail(orchestrator, op_id);
  EXPECT_EQ(nav.op_type, op_type);
  EXPECT_EQ(nav.round, 2);
  EXPECT_EQ(nav.attempt, 1);
  EXPECT_EQ(nav.status, OperationStatus::ISSUED);
  EXPECT_FALSE(nav.terminal_result.has_value());
  EXPECT_EQ(result.changes.operations.size(), 2u);  // 放弃的旧导航和新导航

  const SendNav * nav_command = only_send_nav(result);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, op_id);
  EXPECT_EQ(nav_command->amr_id, "robot1");
  EXPECT_EQ(nav_command->target, target);
}

// 订单结束后不再持有任何资源，robot1 回到 AVAILABLE（V02），没有命令；
// 没有开始新一轮，也没有生成新操作。
void expect_ended_all_released(const Orchestrator & orchestrator, const HandleResult & result)
{
  const HeldResources held = orchestrator.resources().held_by(ORDER_ID);
  EXPECT_FALSE(held.amr_id.has_value());
  EXPECT_TRUE(held.station_ids.empty());
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  ASSERT_EQ(result.changes.holdings.count(ORDER_ID), 1u);
  EXPECT_FALSE(result.changes.holdings.at(ORDER_ID).amr_id.has_value());
  EXPECT_TRUE(result.changes.holdings.at(ORDER_ID).station_ids.empty());
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::AVAILABLE);
  EXPECT_TRUE(result.commands.empty());
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).current_round, 1);
  EXPECT_EQ(result.changes.operations.size(), 1u);
}

}  // namespace

TEST(Resolve, T20_AfterT30_NewRoundNavSource)
{
  // NR-S：货在取货站、不带 abort：重新去取货站，三项资源保持
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_source_canceled(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::TO_SOURCE,
    "T20：核验被接受，货在取货站，放弃操作 ORD-000001-01-NAV_SOURCE，开始第 2 轮，"
    "重新导航到取货站；备注：现场确认设备已停止");
  expect_canceled_nav_abandoned(orchestrator, result, NAV_OP_01);
  expect_new_round_nav(
    orchestrator, result, NAV_SOURCE_OP_02, OpType::NAV_SOURCE, "STATION_A");
  EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T30_REASON));

  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 3);  // 代次 2 -> 3
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
  const HeldResources held = orchestrator.resources().held_by(ORDER_ID);
  EXPECT_EQ(held.amr_id, std::string("robot1"));
  EXPECT_EQ(held.station_ids, (std::vector<std::string>{"STATION_A", "STATION_B"}));
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
}

TEST(Resolve, T20_AbortAfterT30_FailedAllReleased)
{
  // NR-S：货在取货站、带 abort：订单失败，释放车、取货站、放货站三项
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_source_canceled(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, true);

  expect_resolve_accepted(
    orchestrator, result, OrderState::FAILED,
    "T20：核验被接受，货在取货站，放弃订单，放弃操作 ORD-000001-01-NAV_SOURCE，"
    "释放全部资源；备注：现场确认设备已停止");
  expect_canceled_nav_abandoned(orchestrator, result, NAV_OP_01);
  expect_ended_all_released(orchestrator, result);
  EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T30_REASON));
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
}

TEST(Resolve, T21_AfterT30_SourceReleasedNavDest)
{
  // NR-S：操作员确认货已在车上（例如人工装上）：释放取货站，直接去放货站
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_source_canceled(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::AMR, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::TO_DEST,
    "T21：核验被接受，货在车上，放弃操作 ORD-000001-01-NAV_SOURCE，释放取货站，开始第 2 轮，"
    "导航到放货站；备注：现场确认设备已停止");
  expect_canceled_nav_abandoned(orchestrator, result, NAV_OP_01);
  expect_new_round_nav(orchestrator, result, NAV_DEST_OP_02, OpType::NAV_DEST, "STATION_B");
  EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T30_REASON));

  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);  // 按陈述由 SOURCE 改为 AMR
  const HeldResources held = orchestrator.resources().held_by(ORDER_ID);
  EXPECT_EQ(held.amr_id, std::string("robot1"));
  EXPECT_EQ(held.station_ids, std::vector<std::string>{"STATION_B"});
  ASSERT_EQ(result.changes.holdings.count(ORDER_ID), 1u);
  EXPECT_EQ(
    result.changes.holdings.at(ORDER_ID).station_ids, std::vector<std::string>{"STATION_B"});
  EXPECT_TRUE(result.changes.vehicles.empty());
}

TEST(Resolve, T22_AfterT30_CompletedAllReleased)
{
  // NR-S：操作员称货已在放货站：系统不用其他记录否定这个陈述（04 第 3.5 节），订单完成
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_source_canceled(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::DEST, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::COMPLETED,
    "T22：核验被接受，货在放货站，放弃操作 ORD-000001-01-NAV_SOURCE，订单完成，"
    "释放全部资源；备注：现场确认设备已停止");
  expect_canceled_nav_abandoned(orchestrator, result, NAV_OP_01);
  expect_ended_all_released(orchestrator, result);
  EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T30_REASON));
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.cargo_location, CargoLocation::DEST);
}

TEST(Resolve, T26_AfterT30_RejectedStateUnchanged)
{
  // NR-S 仍持有取货站，所以不会出现“陈述与记录矛盾”，只有下面三种拒绝原因；
  // 那一种在 T31 之后核对（T26_CargoAtSourceAfterT31_RejectedConflict）
  struct Case
  {
    const char * name;
    CargoLocation cargo_location;
    bool device_stopped;
    bool abort;
    ReplyReason expected_reply;
    std::string expected_record;
  };
  const Case cases[] = {
    {"未确认设备已停止", CargoLocation::SOURCE, false, false, ReplyReason::T26_DEVICE_NOT_STOPPED,
      "T26：未确认设备已停止，拒绝核验；备注：现场确认设备已停止"},
    {"未说明货物位置", CargoLocation::UNKNOWN, true, false,
      ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED,
      "T26：未说明货物位置，拒绝核验；备注：现场确认设备已停止"},
    {"货在车上却带 abort", CargoLocation::AMR, true, true, ReplyReason::T26_ABORT_NOT_AT_SOURCE,
      "T26：货不在取货站，不能放弃订单，拒绝核验；备注：现场确认设备已停止"},
  };

  for (const Case & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    setup_needs_reconciliation_after_nav_source_canceled(orchestrator);
    const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

    const HandleResult result = send_resolve(
      orchestrator, ORDER_ID, test_case.cargo_location, test_case.device_stopped,
      test_case.abort);

    expect_resolve_rejected(orchestrator, before, result, test_case.expected_reply);
    ASSERT_EQ(result.changes.events.size(), 1u);
    EXPECT_EQ(result.changes.events[0].reason, test_case.expected_record);
    // 被拒时旧导航仍是 CANCELED，没有提前记为 ABANDONED；代次仍为 2
    EXPECT_EQ(find_operation_or_fail(orchestrator, NAV_OP_01).status, OperationStatus::CANCELED);
    EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 2);
    EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T30_REASON));
  }
}

TEST(Resolve, T20_AbortAfterT31_FailedAllReleased)
{
  // NR-C：货被搬回取货站、带 abort：取货站已在 T10 释放，释放剩下的车和放货站
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_canceled(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, true);

  expect_resolve_accepted(
    orchestrator, result, OrderState::FAILED,
    "T20：核验被接受，货在取货站，放弃订单，放弃操作 ORD-000001-03-NAV_DEST，"
    "释放全部资源；备注：现场确认设备已停止");
  expect_canceled_nav_abandoned(orchestrator, result, NAV_DEST_OP_03);
  expect_ended_all_released(orchestrator, result);
  EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T31_REASON));
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 5);  // 代次 4 -> 5
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
}

TEST(Resolve, T21_AfterT31_NewRoundNavDest)
{
  // NR-C：货在车上：重新去放货站，车和放货站保持
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_canceled(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::AMR, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::TO_DEST,
    "T21：核验被接受，货在车上，放弃操作 ORD-000001-03-NAV_DEST，开始第 2 轮，"
    "导航到放货站；备注：现场确认设备已停止");
  expect_canceled_nav_abandoned(orchestrator, result, NAV_DEST_OP_03);
  expect_new_round_nav(orchestrator, result, NAV_DEST_OP_04, OpType::NAV_DEST, "STATION_B");
  EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T31_REASON));

  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);
  const HeldResources held = orchestrator.resources().held_by(ORDER_ID);
  EXPECT_EQ(held.amr_id, std::string("robot1"));
  EXPECT_EQ(held.station_ids, std::vector<std::string>{"STATION_B"});
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
}

TEST(Resolve, T22_AfterT31_CompletedAllReleased)
{
  // NR-C：操作员确认货已在放货站：订单完成，释放车和放货站
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_canceled(orchestrator);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::DEST, true, false);

  expect_resolve_accepted(
    orchestrator, result, OrderState::COMPLETED,
    "T22：核验被接受，货在放货站，放弃操作 ORD-000001-03-NAV_DEST，订单完成，"
    "释放全部资源；备注：现场确认设备已停止");
  expect_canceled_nav_abandoned(orchestrator, result, NAV_DEST_OP_03);
  expect_ended_all_released(orchestrator, result);
  EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T31_REASON));
  const Order order = find_order_or_fail(orchestrator, ORDER_ID);
  EXPECT_EQ(order.timer_generation, 5);
  EXPECT_EQ(order.cargo_location, CargoLocation::DEST);
}

TEST(Resolve, T26_CargoAtSourceAfterT31_RejectedConflict)
{
  // NR-C：取货站已在 T10 释放，操作员却说货在取货站且不带 abort：陈述与记录矛盾
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_dest_canceled(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);

  expect_resolve_rejected(
    orchestrator, before, result, ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(
    result.changes.events[0].reason,
    "T26：陈述与记录矛盾，拒绝核验；备注：现场确认设备已停止");
  EXPECT_EQ(
    find_operation_or_fail(orchestrator, NAV_DEST_OP_03).status, OperationStatus::CANCELED);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 4);
  EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T31_REASON));
}

TEST(EventValidity, E4_CanceledNavResultAfterT30AndT20_AlarmedNewRoundUnaffected)
{
  // NR-S，T20 继续：01 记为 ABANDONED，新一轮的 02 在执行（代次 3）。01 再报成功、失败、
  // 已取消，三种都按 E4 报警；订单和 02 不受影响（没有走 T05，也没有再走 T30）
  for (const NavResult nav_result :
    {NavResult::SUCCEEDED, NavResult::FAILED, NavResult::CANCELED})
  {
    SCOPED_TRACE("再次收到的导航结果取值：" + std::to_string(static_cast<int>(nav_result)));
    Orchestrator orchestrator;
    setup_needs_reconciliation_after_nav_source_canceled(orchestrator);
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, false);  // T20
    ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).state, OrderState::TO_SOURCE);
    const std::string before = describe_state(orchestrator);

    const HandleResult result = send_nav_result(orchestrator, NAV_OP_01, nav_result);

    expect_e4_alarmed(
      orchestrator, result, before, "NavFinished", OrderState::TO_SOURCE, NAV_OP_01);
    const Order order = find_order_or_fail(orchestrator, ORDER_ID);
    EXPECT_EQ(order.timer_generation, 3);
    EXPECT_EQ(order.active_op_id, std::string(NAV_SOURCE_OP_02));
    const Operation abandoned = find_operation_or_fail(orchestrator, NAV_OP_01);
    EXPECT_EQ(abandoned.status, OperationStatus::ABANDONED);
    EXPECT_EQ(abandoned.terminal_result, TerminalResult::CANCELED);
    const Operation nav = find_operation_or_fail(orchestrator, NAV_SOURCE_OP_02);
    EXPECT_EQ(nav.status, OperationStatus::ISSUED);
    EXPECT_FALSE(nav.terminal_result.has_value());
    EXPECT_TRUE(last_error_kept(orchestrator, result, ORDER_ID, T30_REASON));
  }
}

TEST(Schedule, T20_AbortAfterT30_VehicleDispatchedToQueuedOrder)
{
  // 只有 robot1：订单 1 停在人工核验时占着车，订单 2（C->D）排队。放弃订单 1 释放了车，
  // 同一次处理的收尾轮询立即把它分给订单 2。所以放弃前必须确认车已停止（04 第 3.5 节）
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_nav_source_canceled(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);

  const HandleResult result =
    send_resolve(orchestrator, ORDER_ID, CargoLocation::SOURCE, true, true);

  // 记录：T20 在前，T03（SchedulePoll）在后
  expect_resolve_accepted(
    orchestrator, result, OrderState::FAILED,
    "T20：核验被接受，货在取货站，放弃订单，放弃操作 ORD-000001-01-NAV_SOURCE，"
    "释放全部资源；备注：现场确认设备已停止");
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.events[1].from_state, OrderState::QUEUED);
  EXPECT_EQ(result.changes.events[1].to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");

  // 唯一的命令属于订单 2；订单 1 没有命令
  const SendNav * nav_command = only_send_nav(result);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, "ORD-000002-01-NAV_SOURCE");
  EXPECT_EQ(nav_command->amr_id, "robot1");
  EXPECT_EQ(nav_command->target, "STATION_C");

  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000002"));
  EXPECT_TRUE(resources.held_by(ORDER_ID).station_ids.empty());
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 3);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000002").timer_generation, 1);
}

// ---------- 请求的操作号核对（04 第 3.5 节） ----------
// 这一节的核验请求都用 make_resolve 显式写出操作号，不用会自动填号的 send_resolve

namespace
{

// 布置 NR-L，再加上一张“只等下一次收尾轮询就能分配”的订单：
// ORD-000002（C->D）由 robot2 执行，取消后结束，留下属于它的操作 ORD-000002-01-NAV_SOURCE；
// 然后 robot2 未就绪，ORD-000003（C->D）提交后排队；最后用测试友元把 robot2 置为就绪
// （不经过 handle，不触发调度）。下一次 handle 只要执行收尾轮询，ORD-000003 就会被分配。
void setup_reconciliation_with_dispatchable_order(Orchestrator & orchestrator)
{
  setup_needs_reconciliation_after_load_fault(orchestrator);
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  bring_up(orchestrator, "robot2");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  send_cancel(orchestrator, "ORD-000002");                                           // T08
  send_nav_result(orchestrator, "ORD-000002-01-NAV_SOURCE", NavResult::CANCELED);    // T09
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::CANCELED);
  send_ready(orchestrator, "robot2", false);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-3", "STATION_C", "STATION_D", "CARGO-03")),
    "ORD-000003");
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).set_device_ready("robot2", true),
    ResourceResult::OK);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000003").state, OrderState::QUEUED);
  ASSERT_EQ(find_order_or_fail(orchestrator, ORDER_ID).active_op_id, std::string(LOAD_OP_02));
}

// 把同一个核验请求发两次，断言第二次被拒、原因为 expected_reason，什么都没改。
void expect_resent_request_rejected(const ResolveRequested & event, ReplyReason expected_reason)
{
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const HandleResult first = handle_and_check(orchestrator, event);
  ASSERT_TRUE(first.reply.has_value());
  ASSERT_TRUE(first.reply->accepted);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult second = handle_and_check(orchestrator, event);

  expect_resolve_rejected(orchestrator, before, second, expected_reason);
}

}  // namespace

TEST(Resolve, T26_ActiveOpMismatch_RejectedRecordedNothingChanged)
{
  // NR-L，当前操作是 ORD-000001-02-LOAD。陈述本身可以受理（货在取货站、设备已停止、不带 abort），
  // 被拒只因为操作号；后三个只差一点，验证比对的是完整字符串
  const std::vector<std::string> wrong_op_ids = {
    "ORD-000001-01-NAV_SOURCE",  // 本订单更早的操作
    "ORD-000002-02-LOAD",        // 另一张订单的操作号
    "ORD-000001-02-LOA",         // 少一个字符
    "ORD-000001-02-LOAD ",       // 末尾多一个空格
  };
  for (const std::string & wrong_op_id : wrong_op_ids) {
    SCOPED_TRACE("请求的操作号为“" + wrong_op_id + "”");
    Orchestrator orchestrator;
    setup_needs_reconciliation_after_load_fault(orchestrator);
    const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

    const HandleResult result = handle_and_check(
      orchestrator, make_resolve(ORDER_ID, wrong_op_id, CargoLocation::SOURCE, true, false));

    expect_resolve_rejected(orchestrator, before, result, ReplyReason::T26_ACTIVE_OP_MISMATCH);
    ASSERT_EQ(result.changes.events.size(), 1u);
    EXPECT_EQ(result.changes.events[0].from_state, OrderState::NEEDS_RECONCILIATION);
    EXPECT_EQ(result.changes.events[0].to_state, OrderState::NEEDS_RECONCILIATION);
    EXPECT_EQ(
      result.changes.events[0].reason,
      "T26：请求的操作号不是订单当前操作号，拒绝核验（请求的操作号：" + wrong_op_id +
      "，当前操作号：ORD-000001-02-LOAD）；备注：现场确认设备已停止");
    EXPECT_TRUE(
      last_error_kept(
        orchestrator, result, ORDER_ID, "T13：装货返回 FAULT，结果无法判定，转人工核验"));
  }
}

TEST(Resolve, T26_EmptyActiveOpId_RejectedRecordedAsEmpty)
{
  // 空串按操作号不一致处理，不另设原因；记录中写“（空）”
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result = handle_and_check(
    orchestrator, make_resolve(ORDER_ID, "", CargoLocation::SOURCE, true, false));

  expect_resolve_rejected(orchestrator, before, result, ReplyReason::T26_ACTIVE_OP_MISMATCH);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(
    result.changes.events[0].reason,
    "T26：请求的操作号不是订单当前操作号，拒绝核验（请求的操作号：（空），"
    "当前操作号：ORD-000001-02-LOAD）；备注：现场确认设备已停止");
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, result, ORDER_ID, "T13：装货返回 FAULT，结果无法判定，转人工核验"));
}

TEST(Resolve, T26_WrongOpIdOrderNotFound_ReturnsOrderNotFound)
{
  // 先确认订单存在，再看操作号
  for (const char * order_id : {"ORD-000099", ""}) {
    SCOPED_TRACE(std::string("订单号为“") + order_id + "”");
    Orchestrator orchestrator;
    setup_needs_reconciliation_after_load_fault(orchestrator);
    expect_resolve_order_not_found(orchestrator, order_id, "ORD-000001-01-NAV_SOURCE");
  }
}

TEST(Resolve, T26_WrongOpIdEndedOrder_ReturnsOrderAlreadyEnded)
{
  // 订单已取消，没有当前操作：不做内核数据检查，也不报操作号不一致
  Orchestrator orchestrator;
  setup_ended_order(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result = handle_and_check(
    orchestrator,
    make_resolve(ORDER_ID, "ORD-000001-02-LOAD", CargoLocation::SOURCE, true, false));

  expect_resolve_rejected(orchestrator, before, result, ReplyReason::ORDER_ALREADY_ENDED);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(
    result.changes.events[0].reason, "订单已结束，拒绝核验；备注：现场确认设备已停止");
}

TEST(Resolve, T26_WrongOpIdNotAwaiting_ReturnsNotAwaiting)
{
  // 订单在 TO_SOURCE，当前操作是 01
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  const HandleResult result = handle_and_check(
    orchestrator,
    make_resolve(ORDER_ID, "ORD-000001-02-LOAD", CargoLocation::SOURCE, true, false));

  expect_resolve_rejected(orchestrator, before, result, ReplyReason::NOT_AWAITING_RECONCILIATION);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(
    result.changes.events[0].reason,
    "订单不在人工核验状态，拒绝核验；备注：现场确认设备已停止");
}

TEST(Resolve, T26_WrongOpIdInvalidCargoLocationEnum_ReturnsInvalidCargoLocation)
{
  // 入口校验排在操作号之前：外壳传来未定义的枚举值，要报警让人核查，不能被当成普通的拒绝
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_and_check(
    orchestrator,
    make_resolve(
      ORDER_ID, "ORD-000001-01-NAV_SOURCE", static_cast<CargoLocation>(99), true, false));

  expect_invalid_cargo_location(
    orchestrator, before, result, std::string(ORDER_ID), OrderState::NEEDS_RECONCILIATION);
}

TEST(Resolve, T26_KernelActiveOpInvalid_ProgramErrorNotMismatchNoPoll)
{
  // 内核自己的当前操作数据有错：按程序错误处理，不当成请求的操作号不一致；
  // 也不执行收尾轮询，否则 ORD-000003 会被分配
  // （对照 T26_ActiveOpMismatch_QueuedOrderStillDispatched）
  struct Case
  {
    const char * name;
    std::optional<std::string> kernel_op_id;  // 注入的当前操作号
    std::string requested_op_id;
    std::string expected_detail;
  };
  const std::string original_op_id = "ORD-000001-02-LOAD";
  const Case cases[] = {
    {"缺失", std::nullopt, original_op_id, "人工核验中的订单没有当前操作号：ORD-000001"},
    {"空串", std::string(), original_op_id, "人工核验中的订单没有当前操作号：ORD-000001"},
    {"请求和内核都是空串", std::string(), "", "人工核验中的订单没有当前操作号：ORD-000001"},
    {"查不到操作", std::string("ORD-000001-99-LOAD"), original_op_id,
      "当前操作号找不到对应的操作：ORD-000001-99-LOAD"},
    {"属于另一张订单", std::string("ORD-000002-01-NAV_SOURCE"), original_op_id,
      "当前操作不属于本订单（操作号：ORD-000002-01-NAV_SOURCE，所属订单：ORD-000002，"
      "订单号：ORD-000001）"},
  };
  for (const Case & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_reconciliation_with_dispatchable_order(orchestrator));
    const Operation load_before = find_operation_or_fail(orchestrator, LOAD_OP_02);
    OrchestratorTestAccess::order(orchestrator, ORDER_ID).active_op_id = test_case.kernel_op_id;
    const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

    const HandleResult result = handle_exempt_after_fault_injection(
      orchestrator,
      make_resolve(ORDER_ID, test_case.requested_op_id, CargoLocation::SOURCE, true, false));

    // 恰好一条记录、唯一的命令是报警、状态描述不变：没有业务写入，也没有轮询产生的记录和命令
    expect_resolve_program_error(
      orchestrator, before, result, load_before, test_case.expected_detail);
    ASSERT_EQ(result.commands.size(), 1u);
    const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
    ASSERT_NE(alarm, nullptr);
    EXPECT_EQ(alarm->reason, "ResolveRequested：内部错误：" + test_case.expected_detail);
    EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000003").state, OrderState::QUEUED);
  }
}

TEST(Resolve, T26_ActiveOpMismatch_QueuedOrderStillDispatched)
{
  // 操作号不一致是业务拒绝，收尾轮询照常执行（04 第 6 节）：ORD-000003 在同一次处理中被分配
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_reconciliation_with_dispatchable_order(orchestrator));

  const HandleResult result = handle_and_check(
    orchestrator,
    make_resolve(
      ORDER_ID, "ORD-000001-01-NAV_SOURCE", CargoLocation::SOURCE, true, false));

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::T26_ACTIVE_OP_MISMATCH);
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string(ORDER_ID));
  EXPECT_EQ(result.changes.events[0].trigger, "ResolveRequested");
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000003"));
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
  // 唯一的命令属于 ORD-000003；被拒的 ORD-000001 没有变化
  const SendNav * nav_command = only_send_nav(result);
  ASSERT_NE(nav_command, nullptr);
  EXPECT_EQ(nav_command->op_id, "ORD-000003-01-NAV_SOURCE");
  EXPECT_EQ(nav_command->amr_id, "robot2");
  EXPECT_EQ(result.changes.orders.count(ORDER_ID), 0u);
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_FALSE(result.program_error);
}

TEST(Resolve, T26_SecondReconciliation_OldOpIdRejectedNewAccepted)
{
  // 同一订单两次进入核验：第一次针对 02，第二次针对 04。迟到的第一次请求不能用来确认第二次
  Orchestrator orchestrator;
  setup_needs_reconciliation_after_load_fault(orchestrator);  // T13：当前操作 02
  const HandleResult first = handle_and_check(
    orchestrator,
    make_resolve(ORDER_ID, "ORD-000001-02-LOAD", CargoLocation::SOURCE, true, false));  // T20
  ASSERT_TRUE(first.reply.has_value());
  ASSERT_TRUE(first.reply->accepted);
  send_nav_result(orchestrator, NAV_SOURCE_OP_03, NavResult::SUCCEEDED);              // T05
  send_station_result(orchestrator, "ORD-000001-04-LOAD", StationResultCode::FAULT);  // T13
  const Order waiting = find_order_or_fail(orchestrator, ORDER_ID);
  ASSERT_EQ(waiting.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(waiting.active_op_id, std::string("ORD-000001-04-LOAD"));
  ASSERT_EQ(waiting.timer_generation, 6);  // T20：4，T05：5，T13：6
  const ResolveSnapshot before = take_snapshot(orchestrator, ORDER_ID);

  // 旧号、带 abort：若被接受，订单会失败并释放车
  const HandleResult rejected = handle_and_check(
    orchestrator,
    make_resolve(ORDER_ID, "ORD-000001-02-LOAD", CargoLocation::SOURCE, true, true));

  expect_resolve_rejected(orchestrator, before, rejected, ReplyReason::T26_ACTIVE_OP_MISMATCH);
  ASSERT_EQ(rejected.changes.events.size(), 1u);
  EXPECT_EQ(
    rejected.changes.events[0].reason,
    "T26：请求的操作号不是订单当前操作号，拒绝核验（请求的操作号：ORD-000001-02-LOAD，"
    "当前操作号：ORD-000001-04-LOAD）；备注：现场确认设备已停止");
  EXPECT_TRUE(
    last_error_kept(
      orchestrator, rejected, ORDER_ID, "T13：装货返回 FAULT，结果无法判定，转人工核验"));

  // 旧号、货在车上或放货站（不带 abort）：若被接受，订单会按 T21 重新导航，或按 T22 完成。
  // 订单、操作、资源、代次都不变，记录写明两个完整的操作号，没有报警和命令
  // （expect_resolve_rejected 逐项核对）
  for (const CargoLocation cargo_location : {CargoLocation::AMR, CargoLocation::DEST}) {
    SCOPED_TRACE("旧号，货物位置取值：" + std::to_string(static_cast<int>(cargo_location)));
    const HandleResult old_rejected = handle_and_check(
      orchestrator, make_resolve(ORDER_ID, "ORD-000001-02-LOAD", cargo_location, true, false));

    expect_resolve_rejected(
      orchestrator, before, old_rejected, ReplyReason::T26_ACTIVE_OP_MISMATCH);
    ASSERT_EQ(old_rejected.changes.events.size(), 1u);
    EXPECT_EQ(
      old_rejected.changes.events[0].reason,
      "T26：请求的操作号不是订单当前操作号，拒绝核验（请求的操作号：ORD-000001-02-LOAD，"
      "当前操作号：ORD-000001-04-LOAD）；备注：现场确认设备已停止");
    EXPECT_TRUE(
      last_error_kept(
        orchestrator, old_rejected, ORDER_ID,
        "T13：装货返回 FAULT，结果无法判定，转人工核验"));
  }

  // 陈述完全相同，只换成这一次核验的操作号：被接受
  const HandleResult accepted = handle_and_check(
    orchestrator,
    make_resolve(ORDER_ID, "ORD-000001-04-LOAD", CargoLocation::SOURCE, true, true));

  expect_resolve_accepted(
    orchestrator, accepted, OrderState::FAILED,
    "T20：核验被接受，货在取货站，放弃订单，放弃操作 ORD-000001-04-LOAD，"
    "释放全部资源；备注：现场确认设备已停止");
  EXPECT_EQ(find_order_or_fail(orchestrator, ORDER_ID).timer_generation, 7);
}

TEST(Resolve, T20T21_SameRequestResentAfterNewRound_RejectedNotAwaiting)
{
  // 核验被接受后订单开始新一轮，同一个请求再来一次：订单已不在人工核验状态
  for (const CargoLocation cargo_location : {CargoLocation::SOURCE, CargoLocation::AMR}) {
    SCOPED_TRACE("货物位置取值：" + std::to_string(static_cast<int>(cargo_location)));
    expect_resent_request_rejected(
      make_resolve(ORDER_ID, "ORD-000001-02-LOAD", cargo_location, true, false),
      ReplyReason::NOT_AWAITING_RECONCILIATION);
  }
}

TEST(Resolve, T20T22_SameRequestResentAfterOrderEnded_RejectedAlreadyEnded)
{
  {
    SCOPED_TRACE("T20 带 abort，订单失败");
    expect_resent_request_rejected(
      make_resolve(ORDER_ID, "ORD-000001-02-LOAD", CargoLocation::SOURCE, true, true),
      ReplyReason::ORDER_ALREADY_ENDED);
  }
  {
    SCOPED_TRACE("T22，订单完成");
    expect_resent_request_rejected(
      make_resolve(ORDER_ID, "ORD-000001-02-LOAD", CargoLocation::DEST, true, false),
      ReplyReason::ORDER_ALREADY_ENDED);
  }
}

TEST(Resolve, T21_OpIdAtEachReconciliationEntry_Accepted)
{
  // 进入核验的转移都不改当前操作号：T16、T19、T30、T31 之后，操作号仍是触发它的那个操作
  // （T13 见 T26_SecondReconciliation_OldOpIdRejectedNewAccepted）
  struct Case
  {
    const char * name;
    void (* setup)(Orchestrator &);
    std::string op_id;
    std::string expected_reason;
  };
  const Case cases[] = {
    {"T16", setup_needs_reconciliation_after_nav_dest_failed, "ORD-000001-03-NAV_DEST",
      "T21：核验被接受，货在车上，放弃操作 ORD-000001-03-NAV_DEST，开始第 2 轮，"
      "导航到放货站；备注：现场确认设备已停止"},
    {"T19", setup_needs_reconciliation_after_unload_fault, "ORD-000001-04-UNLOAD",
      "T21：核验被接受，货在车上，放弃操作 ORD-000001-04-UNLOAD，开始第 2 轮，"
      "导航到放货站；备注：现场确认设备已停止"},
    {"T30", setup_needs_reconciliation_after_nav_source_canceled, "ORD-000001-01-NAV_SOURCE",
      "T21：核验被接受，货在车上，放弃操作 ORD-000001-01-NAV_SOURCE，释放取货站，开始第 2 轮，"
      "导航到放货站；备注：现场确认设备已停止"},
    {"T31", setup_needs_reconciliation_after_nav_dest_canceled, "ORD-000001-03-NAV_DEST",
      "T21：核验被接受，货在车上，放弃操作 ORD-000001-03-NAV_DEST，开始第 2 轮，"
      "导航到放货站；备注：现场确认设备已停止"},
  };
  for (const Case & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    test_case.setup(orchestrator);

    const HandleResult result = handle_and_check(
      orchestrator,
      make_resolve(ORDER_ID, test_case.op_id, CargoLocation::AMR, true, false));

    expect_resolve_accepted(
      orchestrator, result, OrderState::TO_DEST, test_case.expected_reason);
    EXPECT_EQ(
      find_operation_or_fail(orchestrator, test_case.op_id).status, OperationStatus::ABANDONED);
  }
}
