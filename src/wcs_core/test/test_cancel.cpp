// 取消请求的测试：T04、T08、T29、T25、T23（四个状态，以及 T30 转人工核验之后），
// 订单已结束、订单不存在，
// 取消后的收尾调度（Q26），以及取消让旧订单结束之后才能构造的 A4、T02 测试。
// 每个转移测试都断言代次（E3、Q29）；涉及收尾调度时分别断言每个订单的代次。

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

// ORD-000001 被调度后的第一个操作
constexpr char NAV_OP_01[] = "ORD-000001-01-NAV_SOURCE";

// 布置“S，但 A 未就绪”：robot1、STATION_B、C、D 上线并就绪，STATION_A 只上线不就绪。
// 以 A 为取货站的订单拿不到 A，停在 QUEUED；严格先进先出下，它后面的订单也不分配。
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
    "ORD-000001");
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  ASSERT_EQ(order->state, OrderState::TO_SOURCE);
  ASSERT_EQ(order->active_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(order->timer_generation, 1);
}

CancelRequested make_cancel(const std::string & order_id)
{
  CancelRequested event;
  event.order_id = order_id;
  return event;
}

HandleResult send_cancel(Orchestrator & orchestrator, const std::string & order_id)
{
  return handle_and_check(orchestrator, make_cancel(order_id));
}

HandleResult send_nav_result(
  Orchestrator & orchestrator, const std::string & op_id, NavResult nav_result)
{
  NavFinished event;
  event.op_id = op_id;
  event.result = nav_result;
  return handle_and_check(orchestrator, event);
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

// 三项资源仍归 ORD-000001，车辆仍是 ASSIGNED（T08、T29 都不动资源）。
void expect_three_resources_held_by_first_order(const Orchestrator & orchestrator)
{
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
}

// 订单号为空或不存在的约定：只回应答 ORDER_NOT_FOUND；状态不变；
// 没有订单可关联，所以不写记录；不发命令，也不报警；不是程序错误。
void expect_cancel_order_not_found(Orchestrator & orchestrator, const std::string & order_id)
{
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, order_id);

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

// 取消请求发现内核自身不一致（资源与订单状态不一致、转移判断得到预期以外的结果）的约定：
// 置 program_error，应答 INTERNAL_ERROR；不写订单、操作、资源、车辆；一条事件记录；
// 唯一的命令是报警（没有 CancelNav、StartTimer）。
void expect_cancel_program_error(const HandleResult & result)
{
  EXPECT_TRUE(result.program_error);
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::INTERNAL_ERROR);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].trigger, "CancelRequested");
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);
}

}  // namespace

// ---------- T04：取消排队中的订单 ----------

TEST(Cancel, T04_QueuedOrder_Canceled)
{
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 0);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 应答：接受，没有原因，不带订单号
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);
  EXPECT_FALSE(result.reply->order_id.has_value());

  // 订单：CANCELED，代次 0 -> 1
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELED);
  EXPECT_EQ(order.timer_generation, 1);
  EXPECT_FALSE(order.amr_id.has_value());
  EXPECT_FALSE(order.active_op_id.has_value());
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::CANCELED);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 1);

  // 一条 QUEUED -> CANCELED 的记录
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::QUEUED);
  EXPECT_EQ(record.to_state, OrderState::CANCELED);
  EXPECT_EQ(record.trigger, "CancelRequested");
  EXPECT_FALSE(record.trigger_op_id.has_value());

  // 没有命令；资源不变（排队订单本来就不持有资源）
  EXPECT_TRUE(result.commands.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_B").has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(Schedule, T04_QueuedHeadCanceled_NextOrderDispatched)
{
  // Q26：排队订单退出后，由 handle 收尾的调度轮询在同一次 handle 中分配新的队头
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  // 队头 ORD-000001 拿不到 A；严格先进先出，ORD-000002 也在排队
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);

  // 订单 1：T04，代次 0 -> 1
  const Order order1 = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order1.state, OrderState::CANCELED);
  EXPECT_EQ(order1.timer_generation, 1);

  // 订单 2：T03，代次 0 -> 1
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(order2.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order2.timer_generation, 1);
  EXPECT_EQ(order2.amr_id, std::string("robot1"));
  EXPECT_EQ(order2.active_op_id, std::string("ORD-000002-01-NAV_SOURCE"));

  // 记录：T04 在前，T03 在后
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::QUEUED);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::CANCELED);
  EXPECT_EQ(result.changes.events[0].trigger, "CancelRequested");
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
  EXPECT_FALSE(result.program_error);
}

TEST(Schedule, T04_QueuedNonHeadCanceled_HeadStillBlocksLaterOrders)
{
  // Q26：收尾轮询照常执行，但队头仍拿不到 A；严格先进先出，后面的订单 3 即使资源空闲也不分配
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-3", "STATION_C", "STATION_D", "CARGO-03")),
    "ORD-000003");

  const HandleResult result = send_cancel(orchestrator, "ORD-000002");

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);

  // 订单 2：T04，代次 0 -> 1；订单 1、3 仍排队，代次仍为 0
  const Order order1 = find_order_or_fail(orchestrator, "ORD-000001");
  const Order order2 = find_order_or_fail(orchestrator, "ORD-000002");
  const Order order3 = find_order_or_fail(orchestrator, "ORD-000003");
  EXPECT_EQ(order2.state, OrderState::CANCELED);
  EXPECT_EQ(order2.timer_generation, 1);
  EXPECT_EQ(order1.state, OrderState::QUEUED);
  EXPECT_EQ(order1.timer_generation, 0);
  EXPECT_EQ(order3.state, OrderState::QUEUED);
  EXPECT_EQ(order3.timer_generation, 0);

  // 没有 SendNav，也没有其他命令；只有 T04 一条记录；车辆没有被占用
  EXPECT_TRUE(result.commands.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000002"));
  EXPECT_TRUE(orchestrator.operations().empty());
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
  EXPECT_FALSE(result.program_error);
}

// ---------- T08：取消进行中的导航 ----------

TEST(Cancel, T08_ToSourceNavIssued_CancelingCancelNavAndTimer)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 应答：接受，没有原因，不带订单号
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);
  EXPECT_FALSE(result.reply->order_id.has_value());

  // 订单：CANCELING，代次 1 -> 2；当前操作仍是 01
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::CANCELING);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 2);

  // 导航 01 仍为 ISSUED：要等它的终结结果（T09）或取消超时（T24）
  const auto operation = orchestrator.find_operation(NAV_OP_01);
  ASSERT_TRUE(operation.has_value());
  EXPECT_EQ(operation->status, OperationStatus::ISSUED);
  EXPECT_FALSE(operation->terminal_result.has_value());
  EXPECT_TRUE(result.changes.operations.empty());

  // 命令依次为 CancelNav{01}、StartTimer{cancel-ORD-000001, 10, 2}：
  // 取消超时带加一之后的代次（E3、Q29）
  ASSERT_EQ(result.commands.size(), 2u);
  const CancelNav * cancel_nav = std::get_if<CancelNav>(&result.commands[0]);
  ASSERT_NE(cancel_nav, nullptr);
  EXPECT_EQ(cancel_nav->op_id, NAV_OP_01);
  const StartTimer * timer = std::get_if<StartTimer>(&result.commands[1]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->timer_id, "cancel-ORD-000001");
  EXPECT_EQ(timer->duration_sec, 10);
  EXPECT_EQ(timer->generation, 2);

  // 三项资源不变
  expect_three_resources_held_by_first_order(orchestrator);
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 一条 TO_SOURCE -> CANCELING 的记录
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(record.to_state, OrderState::CANCELING);
  EXPECT_EQ(record.trigger, "CancelRequested");
  EXPECT_FALSE(record.trigger_op_id.has_value());
  EXPECT_FALSE(result.program_error);
}

TEST(Cancel, T08_ConfiguredCancelTimeout_UsedInStartTimer)
{
  // configure 只能在处理第一个事件之前调用，所以先配置再布置
  Orchestrator orchestrator;
  CoreParams params;
  params.cancel_timeout_sec = 7;
  ASSERT_TRUE(orchestrator.configure(params));
  setup_one_dispatched_order(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  ASSERT_EQ(result.commands.size(), 2u);
  const StartTimer * timer = std::get_if<StartTimer>(&result.commands[1]);
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->duration_sec, 7);
  EXPECT_EQ(timer->generation, 2);
}

TEST(Cancel, T08_TimerIdFormat_MatchesArchitectureDoc)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 取消超时定时器的编号：前缀 cancel- 加订单号
  const StartTimer * timer = nullptr;
  for (const Command & command : result.commands) {
    if (std::get_if<StartTimer>(&command) != nullptr) {
      timer = std::get_if<StartTimer>(&command);
    }
  }
  ASSERT_NE(timer, nullptr);
  EXPECT_EQ(timer->timer_id, "cancel-ORD-000001");
}

// ---------- T29：取消中的订单再次取消（Q29） ----------

TEST(Cancel, T29_CancelWhileCanceling_AcceptedNoNewCommand)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_cancel(orchestrator, "ORD-000001");  // T08
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::CANCELING);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 2);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 应答：接受，原因“正在取消”
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::T29_CANCEL_IN_PROGRESS);
  EXPECT_FALSE(result.reply->order_id.has_value());

  // 状态、当前操作号、代次都不变；01 仍为 ISSUED
  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  const auto operation = orchestrator.find_operation(NAV_OP_01);
  ASSERT_TRUE(operation.has_value());
  EXPECT_EQ(operation->status, OperationStatus::ISSUED);

  // 资源不变
  expect_three_resources_held_by_first_order(orchestrator);

  // 没有命令：不重发 CancelNav，不重新启动取消超时
  EXPECT_TRUE(result.commands.empty());
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 一条前后状态相同的记录
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::CANCELING);
  EXPECT_EQ(record.to_state, OrderState::CANCELING);
  EXPECT_EQ(record.trigger, "CancelRequested");
  EXPECT_FALSE(result.program_error);
}

// ---------- 订单已结束、订单不存在 ----------

TEST(Cancel, EndedOrder_RejectedOrderAlreadyEnded)
{
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  send_cancel(orchestrator, "ORD-000001");  // T04
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::CANCELED);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 应答：拒绝，原因“订单已结束”（04 第 3.3 节表后一句）
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::ORDER_ALREADY_ENDED);
  EXPECT_FALSE(result.reply->order_id.has_value());

  // 状态不变，代次仍为 1；没有命令，也没有报警
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").timer_generation, 1);
  EXPECT_TRUE(result.commands.empty());
  EXPECT_TRUE(result.changes.orders.empty());

  // 一条前后状态相同的记录
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::CANCELED);
  EXPECT_EQ(record.to_state, OrderState::CANCELED);
  EXPECT_EQ(record.trigger, "CancelRequested");
  // 记录原因与应答用同一句原文，事后查记录时才知道这次取消为什么没生效
  EXPECT_EQ(record.reason, "订单已结束");
  EXPECT_FALSE(result.program_error);
}

TEST(Cancel, UnknownOrderId_RejectedOrderNotFound)
{
  // 已有 ORD-000001：确认它不受影响
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  expect_cancel_order_not_found(orchestrator, "ORD-000099");
}

TEST(Cancel, EmptyOrderId_RejectedOrderNotFound)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  expect_cancel_order_not_found(orchestrator, "");
}

// ---------- 程序自身错误（借助测试专用友元构造内部不一致） ----------

TEST(Cancel, T04_QueuedOrderHoldsResources_ProgramError)
{
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  // 不经 handle，直接让 A 就绪并替排队中的订单锁定三项资源：订单仍是 QUEUED，却持有资源
  ResourceManager & resources = OrchestratorTestAccess::resources(orchestrator);
  ASSERT_EQ(resources.set_device_ready("STATION_A", true), ResourceResult::OK);
  ASSERT_EQ(
    resources.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::OK);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_cancel("ORD-000001"));

  // 先检查、后写入：什么都没写，订单仍为 QUEUED，代次仍为 0
  expect_cancel_program_error(result);
  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::QUEUED);
  EXPECT_EQ(order.timer_generation, 0);
}

TEST(Cancel, T08_ActiveOpNotFound_ProgramError)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  // 当前操作号指向一个不存在的操作
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id =
    std::string("ORD-000001-09-NAV_SOURCE");
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_cancel("ORD-000001"));

  // 不进入 CANCELING，不发 CancelNav、StartTimer；状态不变
  expect_cancel_program_error(result);
  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
}

TEST(Cancel, InvalidStoredState_ProgramError)
{
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  // 内存中的订单状态不是合法枚举值：转移判断得到 ILLEGAL
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").state = static_cast<OrderState>(99);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_cancel("ORD-000001"));

  expect_cancel_program_error(result);
  EXPECT_EQ(describe_state(orchestrator), before);
}

// ---------- 旧订单结束之后：A4、T02（要先让旧订单结束才能构造） ----------

TEST(Admission, A4_SameCargoAfterPreviousEnded_Accepted)
{
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  send_cancel(orchestrator, "ORD-000001");  // T04
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::CANCELED);

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-2", "STATION_A", "STATION_B", "CARGO-01"));

  // A4 只看活动订单：原订单已结束，同一件货可以再下单
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  EXPECT_FALSE(result.program_error);
}

TEST(Orchestrator, T02_ResubmitOldRequestAfterOrderEnded_ReturnsOldOrderId)
{
  Orchestrator orchestrator;
  setup_source_a_not_ready(orchestrator);
  const OrderSubmitted old_request = make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01");
  ASSERT_EQ(submit_accepted(orchestrator, old_request), "ORD-000001");
  send_cancel(orchestrator, "ORD-000001");  // T04
  // 同一件货的新请求得到新的活动订单
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000002");
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_and_check(orchestrator, old_request);

  // A5 在 A4 之前：旧请求号已存在且参数相同，按 T02 只返回旧订单号；
  // 不会因为同一件货已有活动订单而被 A4 拒绝，也不会重新执行旧订单
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);

  // 订单总数仍为 2；ORD-000001、ORD-000002 都不变；不消耗订单序号；不发命令
  EXPECT_EQ(orchestrator.orders().size(), 2u);
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_FALSE(result.changes.next_order_seq.has_value());
  EXPECT_TRUE(result.commands.empty());

  // 一条关于旧订单、前后状态相同的记录
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::CANCELED);
  EXPECT_EQ(record.to_state, OrderState::CANCELED);
  EXPECT_EQ(record.trigger, "OrderSubmitted");
  EXPECT_FALSE(result.program_error);
}

// ---------- 应答原因的文字 ----------

TEST(HandleResult, T29_ReplyReasonText_MatchesSpec)
{
  // “正在取消”是 04 T29 的原文，“订单已结束”是 04 第 3.3 节表后一句的原文
  EXPECT_EQ(reply_reason_text(ReplyReason::T29_CANCEL_IN_PROGRESS), "正在取消");
  EXPECT_EQ(reply_reason_text(ReplyReason::ORDER_ALREADY_ENDED), "订单已结束");
  EXPECT_EQ(reply_reason_text(ReplyReason::ORDER_NOT_FOUND), "订单不存在");
}

// ---------- T25：取消等待重试中的订单 ----------

TEST(Cancel, T25_ToSourceWaitingRetry_CanceledAllReleased)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);  // T06：等待重试，代次仍为 1
  const Order waiting = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(waiting.state, OrderState::TO_SOURCE);
  ASSERT_EQ(waiting.timer_generation, 1);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 应答：接受，没有说明文字
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);

  // 订单：CANCELED，代次 1 -> 2（等待中的退避定时器因此作废）；货物位置不变；
  // amr_id 和 active_op_id 保留（与 T07 相同）
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::CANCELED);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.cargo_location, waiting.cargo_location);
  EXPECT_EQ(order.amr_id, std::string("robot1"));
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::CANCELED);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").timer_generation, 2);

  // 失败的操作 01 本身不改：仍为 FAILED，终结结果仍为 FAILED，也不进 changes
  const auto nav = orchestrator.find_operation(NAV_OP_01);
  ASSERT_TRUE(nav.has_value());
  EXPECT_EQ(nav->status, OperationStatus::FAILED);
  EXPECT_EQ(nav->terminal_result, TerminalResult::FAILED);
  EXPECT_TRUE(result.changes.operations.empty());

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

  // 一条记录；没有任何命令（不发 CancelTimer，也不发 CancelNav）
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::CANCELED);
  EXPECT_EQ(result.changes.events[0].trigger, "CancelRequested");
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
  // 取消不是异常转移：最近错误保持 T06 的原因（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
}

TEST(Cancel, T09_NavFailedWithDeviceNote_LastErrorKeptNoteNotRecorded)
{
  // T06 -> 退避重发 02 -> 取消（T08）-> 02 导航失败且带设备说明 -> T09。
  // T09 是取消，不是异常转移：导航结果为失败也不写最近错误，设备说明也不拼进原因
  // （04 第 2 节“最近错误”）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);  // T06：代次仍为 1
  TimerFired backoff;
  backoff.timer_id = "backoff-ORD-000001";
  backoff.generation = 1;
  handle_and_check(orchestrator, backoff);  // 重发 02：代次 2
  const HandleResult canceling = send_cancel(orchestrator, "ORD-000001");  // T08：代次 3
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::CANCELING);
  // T08 同样不改最近错误；订单因状态变化在变更集中，那里也是 T06 的原因
  EXPECT_TRUE(
    last_error_kept(orchestrator, canceling, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
  ASSERT_EQ(canceling.changes.orders.count("ORD-000001"), 1u);

  NavFinished failed;
  failed.op_id = "ORD-000001-02-NAV_SOURCE";
  failed.result = NavResult::FAILED;
  failed.reason = "路径被堵";
  const HandleResult result = handle_and_check(orchestrator, failed);

  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::CANCELED);
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T06：去取货站的导航失败，等待重试"));
  ASSERT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].reason, "T09：取消中的导航已结束，订单取消，释放全部资源");
  EXPECT_EQ(result.changes.events[0].reason.find("设备说明"), std::string::npos);
}

TEST(Cancel, T25_HoldingsNotAsExpected_ProgramError)
{
  // 等待重试的订单名下不是恰好三项资源（不经 handle 直接释放取货站）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);  // T06
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).release_station("ORD-000001", "STATION_A"),
    ResourceResult::OK);
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_cancel("ORD-000001"));

  // 程序错误：应答 INTERNAL_ERROR，只有一条记录和一条报警，什么都没写
  expect_cancel_program_error(result);
  EXPECT_EQ(describe_state(orchestrator), before);
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->order_id.has_value());

  // 订单、操作、资源、车辆都不变
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
  EXPECT_EQ(order.amr_id, std::string("robot1"));
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  const auto nav = orchestrator.find_operation(NAV_OP_01);
  ASSERT_TRUE(nav.has_value());
  EXPECT_EQ(nav->status, OperationStatus::FAILED);
  EXPECT_EQ(nav->terminal_result, TerminalResult::FAILED);
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_FALSE(resources.owner_of_station("STATION_A").has_value());
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
}

// ---------- T25：进入前核对当前操作确实是失败的、类型对应的导航 ----------

namespace
{

// 布置：S+1，01 导航失败（T06，等待重试，代次仍为 1），再提交订单 2（C->D）。
// 唯一的车 robot1 仍归订单 1，所以订单 2 排队。取消订单 1 若被错误地按 T25 受理，
// robot1 会被释放，收尾调度就会把它分给订单 2：下面的测试靠这个后果确认没有发生。
void setup_waiting_retry_with_queued_order(Orchestrator & orchestrator)
{
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::FAILED);  // T06
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  const Order waiting = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(waiting.state, OrderState::TO_SOURCE);
  ASSERT_EQ(waiting.timer_generation, 1);
  ASSERT_EQ(waiting.active_op_id, std::string(NAV_OP_01));
  const Order queued = find_order_or_fail(orchestrator, "ORD-000002");
  ASSERT_EQ(queued.state, OrderState::QUEUED);
  ASSERT_FALSE(queued.amr_id.has_value());
  const auto nav = orchestrator.find_operation(NAV_OP_01);
  ASSERT_TRUE(nav.has_value());
  ASSERT_EQ(nav->status, OperationStatus::FAILED);
  ASSERT_EQ(nav->op_type, OpType::NAV_SOURCE);
  // 三项资源都归订单 1：之后只有被构造破坏的那一项检查会不通过
  const ResourceManager & resources = orchestrator.resources();
  ASSERT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  ASSERT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000001"));
  ASSERT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
}

// T25 的前置检查不通过、什么都没写的约定：取消请求的程序错误约定（expect_cancel_program_error）；
// 原因含 reason_part，说明是预期的那一项检查不通过；状态描述前后相同；
// 订单 1 仍为 TO_SOURCE、代次 1，三项资源仍归它，robot1 仍为 ASSIGNED；
// 没有发生收尾调度：订单 2 仍排队，没有车辆、没有操作，没有任何 SendNav。
void expect_t25_check_failed(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before,
  const std::string & reason_part)
{
  expect_cancel_program_error(result);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_NE(result.changes.events[0].reason.find(reason_part), std::string::npos)
    << "实际原因：" << result.changes.events[0].reason;
  for (const Command & command : result.commands) {
    EXPECT_EQ(std::get_if<SendNav>(&command), nullptr);
  }

  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.timer_generation, 1);
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));
  const auto vehicle = resources.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);

  const Order queued = find_order_or_fail(orchestrator, "ORD-000002");
  EXPECT_EQ(queued.state, OrderState::QUEUED);
  EXPECT_FALSE(queued.amr_id.has_value());
  EXPECT_FALSE(queued.active_op_id.has_value());
  EXPECT_EQ(queued.timer_generation, 0);
  EXPECT_FALSE(resources.owner_of_station("STATION_C").has_value());
  EXPECT_FALSE(resources.owner_of_station("STATION_D").has_value());
  EXPECT_FALSE(orchestrator.find_operation("ORD-000002-01-NAV_SOURCE").has_value());
}

}  // namespace

TEST(Cancel, T25_ActiveOpMissing_ProgramError)
{
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_waiting_retry_with_queued_order(orchestrator));
  // 只改当前操作号：置空。操作 01 本身不动，仍是失败的 NAV_SOURCE
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id = std::nullopt;
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_cancel("ORD-000001"));

  expect_t25_check_failed(orchestrator, result, before, "没有当前操作号");
}

TEST(Cancel, T25_ActiveOpNotFound_ProgramError)
{
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(setup_waiting_retry_with_queued_order(orchestrator));
  // 只改当前操作号：指向不存在的操作
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").active_op_id =
    std::string("ORD-000001-09-NAV_SOURCE");
  const std::string before = describe_state(orchestrator);

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_cancel("ORD-000001"));

  expect_t25_check_failed(orchestrator, result, before, "找不到对应的操作");
}

TEST(Cancel, T25_ActiveOpNotFailed_ProgramError)
{
  // 只改当前操作的状态。不含 ISSUED：进行中的导航本来就走 T08
  const struct
  {
    OperationStatus status;
    const char * name;
  } cases[] = {
    {OperationStatus::SUCCEEDED, "SUCCEEDED"},
    {OperationStatus::CANCELED, "CANCELED"},
    {OperationStatus::UNDETERMINED, "UNDETERMINED"},
    {OperationStatus::ABANDONED, "ABANDONED"},
  };
  for (const auto & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_waiting_retry_with_queued_order(orchestrator));
    OrchestratorTestAccess::operation(orchestrator, NAV_OP_01).status = test_case.status;
    const std::string before = describe_state(orchestrator);

    const HandleResult result =
      handle_exempt_after_fault_injection(orchestrator, make_cancel("ORD-000001"));

    expect_t25_check_failed(orchestrator, result, before, "不是失败状态");
  }
}

TEST(Cancel, T25_ActiveOpTypeNotMatchingState_ProgramError)
{
  // 只改当前操作的类型：状态仍是 FAILED。TO_SOURCE 对应的类型是 NAV_SOURCE
  const struct
  {
    OpType op_type;
    const char * name;
  } cases[] = {
    {OpType::LOAD, "LOAD"},
    {OpType::NAV_DEST, "NAV_DEST"},
    {OpType::UNLOAD, "UNLOAD"},
  };
  for (const auto & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(setup_waiting_retry_with_queued_order(orchestrator));
    OrchestratorTestAccess::operation(orchestrator, NAV_OP_01).op_type = test_case.op_type;
    const std::string before = describe_state(orchestrator);

    const HandleResult result =
      handle_exempt_after_fault_injection(orchestrator, make_cancel("ORD-000001"));

    expect_t25_check_failed(orchestrator, result, before, "类型与订单状态不对应");
  }
}

// ---------- T23：装货中拒绝取消 ----------

TEST(Cancel, T23_LoadingOrder_Rejected)
{
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);  // T05：LOADING，代次 2
  const Order loading = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(loading.state, OrderState::LOADING);
  ASSERT_EQ(loading.timer_generation, 2);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 应答：拒绝，原因“当前订单状态不允许取消”
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE);

  // 状态、代次、操作、资源、车辆都不变
  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 一条前后状态相同的记录；没有命令，也没有报警
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].reason, "T23：当前订单状态不允许取消");
  EXPECT_EQ(result.changes.events[0].trigger, "CancelRequested");
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
}

TEST(HandleResult, T23_ReplyReasonText_MatchesSpec)
{
  // “当前订单状态不允许取消”是 04 T23 的原文
  EXPECT_EQ(
    reply_reason_text(ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE), "当前订单状态不允许取消");
}

// ---------- T23：人工核验中拒绝取消 ----------

namespace
{

constexpr char LOAD_OP_02[] = "ORD-000001-02-LOAD";

HandleResult send_station_result(
  Orchestrator & orchestrator, const std::string & op_id, StationResultCode code)
{
  StationFinished event;
  event.op_id = op_id;
  event.code = code;
  return handle_and_check(orchestrator, event);
}

}  // namespace

TEST(Cancel, T23_NeedsReconciliation_Rejected)
{
  // 订单调度后 01 导航成功进入 LOADING（T05），02 装货返回 FAULT（T13），订单转人工核验，代次 3
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);           // T05：代次 2
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::FAULT);  // T13：代次 3
  const Order reconciling = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(reconciling.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(reconciling.timer_generation, 3);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 应答：拒绝，原因“当前订单状态不允许取消”（T23 也覆盖 NEEDS_RECONCILIATION）
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE);

  // 状态、代次、操作、资源、车辆都不变
  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 一条前后状态相同的记录；没有命令，也没有报警
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(result.changes.events[0].reason, "T23：当前订单状态不允许取消");
  EXPECT_EQ(result.changes.events[0].trigger, "CancelRequested");
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
}

TEST(Cancel, T23_LoadingWaitingRetry_Rejected)
{
  // 装货被拒（T11）后订单仍是 LOADING，只是没有进行中的操作：取消同样按 T23 拒绝，
  // 不能当作 T25（T25 只适用于去取货站的等待重试）
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);           // T05：代次 2
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::REJECTED);  // T11：代次仍为 2
  const Order waiting = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(waiting.state, OrderState::LOADING);
  ASSERT_EQ(waiting.timer_generation, 2);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE);
  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::LOADING);
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::LOADING);
  EXPECT_EQ(result.changes.events[0].reason, "T23：当前订单状态不允许取消");
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
  // 拒绝取消不改最近错误，仍是 T11 的原因（04 第 2 节“最近错误”）
  EXPECT_TRUE(
    last_error_kept(orchestrator, result, "ORD-000001", "T11：装货被拒或失败，等待重试"));
}

// ---------- T23：去放货站途中拒绝取消 ----------

namespace
{

constexpr char NAV_DEST_OP_03[] = "ORD-000001-03-NAV_DEST";

}  // namespace

TEST(Cancel, T23_ToDestOrder_Rejected)
{
  // 到 TO_DEST：01 导航成功（T05，代次 2），02 装货成功（T10，代次 3），当前操作 03
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);              // T05
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);  // T10
  const Order to_dest = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(to_dest.state, OrderState::TO_DEST);
  ASSERT_EQ(to_dest.timer_generation, 3);
  ASSERT_EQ(to_dest.active_op_id, std::string(NAV_DEST_OP_03));
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 应答：拒绝，原因“当前订单状态不允许取消”（货已在车上，只能走向完成或人工核验）
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE);

  // 状态、代次、操作、资源、车辆都不变
  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::TO_DEST);
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 一条前后状态相同的记录；没有命令（没有 CancelNav），也没有报警
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::TO_DEST);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::TO_DEST);
  EXPECT_EQ(result.changes.events[0].reason, "T23：当前订单状态不允许取消");
  EXPECT_EQ(result.changes.events[0].trigger, "CancelRequested");
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
}

// ---------- T23：卸货中拒绝取消 ----------

TEST(Cancel, T23_UnloadingOrder_Rejected)
{
  // 到 UNLOADING：T05（代次 2）、T10（代次 3）、T14（代次 4），当前操作 04
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::SUCCEEDED);               // T05
  send_station_result(orchestrator, LOAD_OP_02, StationResultCode::SUCCEEDED);  // T10
  send_nav_result(orchestrator, NAV_DEST_OP_03, NavResult::SUCCEEDED);          // T14
  const Order unloading = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(unloading.state, OrderState::UNLOADING);
  ASSERT_EQ(unloading.timer_generation, 4);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  // 应答：拒绝，原因“当前订单状态不允许取消”（货已在车上，卸货已下发）
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE);

  // 状态、代次、操作、资源、车辆都不变
  EXPECT_EQ(describe_state(orchestrator), before);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.state, OrderState::UNLOADING);
  EXPECT_EQ(order.timer_generation, 4);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());

  // 一条前后状态相同的记录；没有命令，也没有报警
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::UNLOADING);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::UNLOADING);
  EXPECT_EQ(result.changes.events[0].reason, "T23：当前订单状态不允许取消");
  EXPECT_EQ(result.changes.events[0].trigger, "CancelRequested");
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
}

// ---------- T23：导航被取消（T30）转人工核验之后拒绝取消 ----------

namespace
{

// 下面两个测试中订单从未下发过装货，取消仍按 T23 拒绝。T30 写下的最近错误，
// 之后的 T21 和被拒绝的取消都不改它（04 第 2 节“最近错误”）。
constexpr char T30_REASON[] = "T30：去取货站的导航被取消（非内核发起），转人工核验";

// T23 的共同约定：应答拒绝，原因为新的枚举值；订单、操作、资源、车辆都不变；只有一条前后状态相同的
// 记录，原因是完整文字；没有命令（没有 CancelNav），也没有报警；最近错误仍是 T30 的原因。
void expect_cancel_rejected_after_t30(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & before,
  OrderState state)
{
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_EQ(result.reply->reason, ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE);

  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_TRUE(last_error_kept(orchestrator, result, "ORD-000001", T30_REASON));

  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, state);
  EXPECT_EQ(record.to_state, state);
  EXPECT_EQ(record.trigger, "CancelRequested");
  EXPECT_EQ(record.reason, "T23：当前订单状态不允许取消");
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.program_error);
}

}  // namespace

TEST(Cancel, T23_ReconciliationAfterT30_RejectedLoadNeverIssued)
{
  // 01 去取货站的导航被取消（T30，代次 2）：货还在取货站，三项资源都还在订单名下
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);  // T30
  const Order reconciling = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(reconciling.state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_EQ(reconciling.timer_generation, 2);
  ASSERT_EQ(orchestrator.operations().size(), 1u);  // 只有 01 导航，从未下发装货
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  expect_cancel_rejected_after_t30(
    orchestrator, result, before, OrderState::NEEDS_RECONCILIATION);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.timer_generation, 2);
  EXPECT_EQ(order.active_op_id, std::string(NAV_OP_01));
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
  expect_three_resources_held_by_first_order(orchestrator);
}

TEST(Cancel, T23_ToDestAfterT30AndT21_RejectedLoadNeverIssued)
{
  // T30（代次 2）之后，操作员核验货在车上（T21，代次 3）：订单去放货站，当前操作 02，取货站已释放
  Orchestrator orchestrator;
  setup_one_dispatched_order(orchestrator);
  send_nav_result(orchestrator, NAV_OP_01, NavResult::CANCELED);  // T30
  ResolveRequested resolve;
  resolve.order_id = "ORD-000001";
  resolve.active_op_id = NAV_OP_01;  // T30 不改当前操作号，这次核验针对的仍是 01
  resolve.cargo_location = CargoLocation::AMR;
  resolve.device_stopped = true;
  resolve.abort = false;
  const HandleResult resolved = handle_and_check(orchestrator, resolve);  // T21
  ASSERT_TRUE(resolved.reply.has_value());
  ASSERT_TRUE(resolved.reply->accepted);
  const Order to_dest = find_order_or_fail(orchestrator, "ORD-000001");
  ASSERT_EQ(to_dest.state, OrderState::TO_DEST);
  ASSERT_EQ(to_dest.timer_generation, 3);
  ASSERT_EQ(to_dest.active_op_id, std::string("ORD-000001-02-NAV_DEST"));
  ASSERT_EQ(orchestrator.operations().size(), 2u);  // 两次导航，从未下发装货
  const std::string before = describe_state(orchestrator);

  const HandleResult result = send_cancel(orchestrator, "ORD-000001");

  expect_cancel_rejected_after_t30(orchestrator, result, before, OrderState::TO_DEST);
  const Order order = find_order_or_fail(orchestrator, "ORD-000001");
  EXPECT_EQ(order.timer_generation, 3);
  EXPECT_EQ(order.active_op_id, std::string("ORD-000001-02-NAV_DEST"));
  EXPECT_EQ(order.cargo_location, CargoLocation::AMR);
  const HeldResources held = orchestrator.resources().held_by("ORD-000001");
  EXPECT_EQ(held.amr_id, std::string("robot1"));
  EXPECT_EQ(held.station_ids, std::vector<std::string>{"STATION_B"});
}
