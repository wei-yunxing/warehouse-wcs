// Orchestrator 的测试（任务 1.5）：登记、终态判断、结果类型（批次一）；
// 提交订单的受理规则 A3 -> A5 -> A1 -> A2 -> A4 与 T01、T02（批次二）；
// 设备上线、离线、就绪事件（批次 3a）；
// 以及其余事件“尚未实现”的处理——既不静默丢弃，也不改任何状态。
// 批次三和任务 1.6 会把“尚未实现”的测试逐个换成真实处理的测试。

#include <gtest/gtest.h>

#include <optional>
#include <sstream>
#include <string>
#include <variant>

#include "wcs_core/enums.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/orchestrator.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace
{

// 把 Orchestrator 的全部可观察状态拼成一个字符串：订单、操作、车辆、工作站（含持有者和角色）。
// 处理事件前后各拼一次，相等就说明什么都没有变。
// 用字符串比较，是因为 Order、Vehicle 等结构没有（也不需要）比较运算符。
std::string describe_state(const Orchestrator & orchestrator)
{
  std::ostringstream text;
  for (const auto & [order_id, order] : orchestrator.orders()) {
    text << "order " << order_id << " state=" << static_cast<int>(order.state)
         << " cargo_location=" << static_cast<int>(order.cargo_location)
         << " amr=" << order.amr_id.value_or("-") << " op=" << order.active_op_id.value_or("-")
         << " round=" << order.current_round << " next_op_seq=" << order.next_op_seq
         << " generation=" << order.timer_generation << "\n";
  }
  for (const auto & [op_id, operation] : orchestrator.operations()) {
    text << "operation " << op_id << " status=" << static_cast<int>(operation.status)
         << " attempt=" << operation.attempt << "\n";
  }
  const ResourceManager & resources = orchestrator.resources();
  for (const auto & [amr_id, vehicle] : resources.vehicles()) {
    text << "vehicle " << amr_id << " state=" << static_cast<int>(vehicle.state)
         << " online=" << vehicle.online << " ready=" << vehicle.ready
         << " quarantine_op=" << vehicle.quarantine_op_id.value_or("-")
         << " owner=" << resources.owner_of_amr(amr_id).value_or("-") << "\n";
  }
  for (const auto & [station_id, station] : resources.stations()) {
    const auto role = orchestrator.find_station_role(station_id);
    text << "station " << station_id << " online=" << station.online << " ready=" << station.ready
         << " owner=" << resources.owner_of_station(station_id).value_or("-")
         << " can_load=" << (role.has_value() && role->can_load)
         << " can_unload=" << (role.has_value() && role->can_unload) << "\n";
  }
  return text.str();
}

}  // namespace

// ---------- 终态判断 ----------

TEST(OrderState, Normal_IsTerminal_ThreeEndedStatesOnly)
{
  EXPECT_TRUE(is_terminal(OrderState::COMPLETED));
  EXPECT_TRUE(is_terminal(OrderState::FAILED));
  EXPECT_TRUE(is_terminal(OrderState::CANCELED));
}

TEST(OrderState, Normal_IsTerminal_ActiveStatesAreNot)
{
  // 04 第 1 节：活动订单包括 NEEDS_RECONCILIATION 和 CANCELING
  EXPECT_FALSE(is_terminal(OrderState::QUEUED));
  EXPECT_FALSE(is_terminal(OrderState::TO_SOURCE));
  EXPECT_FALSE(is_terminal(OrderState::LOADING));
  EXPECT_FALSE(is_terminal(OrderState::TO_DEST));
  EXPECT_FALSE(is_terminal(OrderState::UNLOADING));
  EXPECT_FALSE(is_terminal(OrderState::CANCELING));
  EXPECT_FALSE(is_terminal(OrderState::NEEDS_RECONCILIATION));
}

TEST(OrderState, Invalid_IsTerminal_BadEnumValue_TreatedAsActive)
{
  EXPECT_FALSE(is_terminal(static_cast<OrderState>(999)));
}

// ---------- 拒绝原因文字 ----------

TEST(HandleResult, Normal_ReplyReasonText_NoneIsEmpty)
{
  EXPECT_TRUE(reply_reason_text(ReplyReason::NONE).empty());
}

TEST(HandleResult, Normal_ReplyReasonText_EveryRealReasonHasText)
{
  const ReplyReason reasons[] = {
    ReplyReason::A3_EMPTY_FIELD, ReplyReason::A5_REQUEST_ID_CONFLICT,
    ReplyReason::A1_SOURCE_NOT_CONFIGURED, ReplyReason::A1_SOURCE_CANNOT_LOAD,
    ReplyReason::A1_DEST_NOT_CONFIGURED, ReplyReason::A1_DEST_CANNOT_UNLOAD,
    ReplyReason::A2_SAME_STATION, ReplyReason::A4_CARGO_HAS_ACTIVE_ORDER,
    ReplyReason::ORDER_SEQ_EXHAUSTED, ReplyReason::NOT_IMPLEMENTED_YET,
    ReplyReason::INTERNAL_ERROR};
  for (const ReplyReason reason : reasons) {
    EXPECT_FALSE(reply_reason_text(reason).empty()) << static_cast<int>(reason);
  }
}

TEST(HandleResult, A5_ReplyReasonText_MatchesSpecWording)
{
  // 04 第 3.2 节 A5 规定的拒绝原因原文
  EXPECT_EQ(reply_reason_text(ReplyReason::A5_REQUEST_ID_CONFLICT), "请求号已用于不同内容的订单");
}

TEST(HandleResult, Invalid_ReplyReasonText_BadEnumValue_Unknown)
{
  EXPECT_EQ(reply_reason_text(static_cast<ReplyReason>(999)), "未知原因");
}

TEST(HandleResult, Normal_DefaultHandleResult_Empty)
{
  const HandleResult result;
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_TRUE(result.changes.events.empty());
  EXPECT_FALSE(result.changes.next_order_seq.has_value());
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(result.reply.has_value());
}

// ---------- 登记 ----------

TEST(Registry, Normal_AddVehicle_RegisteredOfflineNotReady)
{
  Orchestrator orchestrator;
  EXPECT_EQ(orchestrator.add_vehicle("robot1"), ResourceResult::OK);

  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  EXPECT_FALSE(vehicle->online);
  EXPECT_FALSE(vehicle->ready);
}

TEST(Registry, Normal_AddStation_RoleStored)
{
  Orchestrator orchestrator;
  EXPECT_EQ(orchestrator.add_station("STATION_A", StationRole{true, false}), ResourceResult::OK);
  EXPECT_EQ(orchestrator.add_station("STATION_B", StationRole{false, true}), ResourceResult::OK);

  const auto role_a = orchestrator.find_station_role("STATION_A");
  ASSERT_TRUE(role_a.has_value());
  EXPECT_TRUE(role_a->can_load);
  EXPECT_FALSE(role_a->can_unload);

  const auto role_b = orchestrator.find_station_role("STATION_B");
  ASSERT_TRUE(role_b.has_value());
  EXPECT_FALSE(role_b->can_load);
  EXPECT_TRUE(role_b->can_unload);

  // 站点本身也登记进了资源管理器：离线、未就绪
  const auto station = orchestrator.resources().find_station("STATION_A");
  ASSERT_TRUE(station.has_value());
  EXPECT_FALSE(station->online);
  EXPECT_FALSE(station->ready);
}

TEST(Registry, Normal_AddStation_BothRoles)
{
  Orchestrator orchestrator;
  EXPECT_EQ(orchestrator.add_station("STATION_C", StationRole{true, true}), ResourceResult::OK);

  const auto role = orchestrator.find_station_role("STATION_C");
  ASSERT_TRUE(role.has_value());
  EXPECT_TRUE(role->can_load);
  EXPECT_TRUE(role->can_unload);
}

TEST(Registry, AddVehicle_EmptyId_Rejected)
{
  Orchestrator orchestrator;
  EXPECT_EQ(orchestrator.add_vehicle(""), ResourceResult::INVALID_ARGUMENT);
  EXPECT_TRUE(orchestrator.resources().vehicles().empty());
}

TEST(Registry, AddVehicle_DuplicateWithStation_Rejected)
{
  Orchestrator orchestrator;
  ASSERT_EQ(orchestrator.add_station("DEVICE_1", StationRole{true, false}), ResourceResult::OK);
  const std::string before = describe_state(orchestrator);

  EXPECT_EQ(orchestrator.add_vehicle("DEVICE_1"), ResourceResult::DUPLICATE_DEVICE);
  EXPECT_EQ(describe_state(orchestrator), before);
}

TEST(Registry, AddStation_EmptyId_Rejected)
{
  Orchestrator orchestrator;
  EXPECT_EQ(
    orchestrator.add_station("", StationRole{true, true}),
    ResourceResult::INVALID_ARGUMENT);
  EXPECT_TRUE(orchestrator.resources().stations().empty());
  EXPECT_FALSE(orchestrator.find_station_role("").has_value());
}

TEST(Registry, AddStation_NoRole_RejectedAndNotRegistered)
{
  Orchestrator orchestrator;
  EXPECT_EQ(
    orchestrator.add_station("STATION_A", StationRole{false, false}),
    ResourceResult::INVALID_ARGUMENT);
  // 角色检查在登记之前：被拒绝后，资源管理器和角色表里都不能有这个站点
  EXPECT_FALSE(orchestrator.resources().find_station("STATION_A").has_value());
  EXPECT_FALSE(orchestrator.find_station_role("STATION_A").has_value());
  // 之后用有效角色重新登记，可以成功
  EXPECT_EQ(orchestrator.add_station("STATION_A", StationRole{true, false}), ResourceResult::OK);
}

TEST(Registry, AddStation_DuplicateId_RejectedRoleUnchanged)
{
  Orchestrator orchestrator;
  ASSERT_EQ(orchestrator.add_station("STATION_A", StationRole{true, false}), ResourceResult::OK);

  EXPECT_EQ(
    orchestrator.add_station("STATION_A", StationRole{false, true}),
    ResourceResult::DUPLICATE_DEVICE);

  const auto role = orchestrator.find_station_role("STATION_A");
  ASSERT_TRUE(role.has_value());
  EXPECT_TRUE(role->can_load);     // 仍是第一次登记的角色
  EXPECT_FALSE(role->can_unload);
}

TEST(Registry, AddStation_DuplicateWithVehicle_RejectedNoRoleStored)
{
  Orchestrator orchestrator;
  ASSERT_EQ(orchestrator.add_vehicle("DEVICE_1"), ResourceResult::OK);

  EXPECT_EQ(
    orchestrator.add_station("DEVICE_1", StationRole{true, true}),
    ResourceResult::DUPLICATE_DEVICE);
  EXPECT_FALSE(orchestrator.find_station_role("DEVICE_1").has_value());
  EXPECT_FALSE(orchestrator.resources().find_station("DEVICE_1").has_value());
}

// ---------- 查询 ----------

TEST(Query, Normal_NewOrchestrator_NothingFound)
{
  const Orchestrator orchestrator;
  EXPECT_TRUE(orchestrator.orders().empty());
  EXPECT_TRUE(orchestrator.operations().empty());
  EXPECT_FALSE(orchestrator.find_order("ORD-000001").has_value());
  EXPECT_FALSE(orchestrator.find_operation("ORD-000001-01-NAV_SOURCE").has_value());
  EXPECT_FALSE(orchestrator.find_station_role("STATION_A").has_value());
}

TEST(Query, Invalid_EmptyIds_NothingFound)
{
  const Orchestrator orchestrator;
  EXPECT_FALSE(orchestrator.find_order("").has_value());
  EXPECT_FALSE(orchestrator.find_operation("").has_value());
  EXPECT_FALSE(orchestrator.find_station_role("").has_value());
}

// ---------- 提交订单：受理规则与 T01、T02 ----------

namespace
{

// 登记一组设备，覆盖 A1 需要的各种角色：
//   STATION_A 只能装货，STATION_B 只能卸货，STATION_C 两者都能，STATION_D 只能装货。
// 设备保持默认的离线、未就绪：本批没有调度，订单停在 QUEUED，与设备标志无关。
void register_devices(Orchestrator & orchestrator)
{
  ASSERT_EQ(orchestrator.add_vehicle("robot1"), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_A", StationRole{true, false}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_B", StationRole{false, true}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_C", StationRole{true, true}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_D", StationRole{true, false}), ResourceResult::OK);
}

OrderSubmitted make_submit(
  const std::string & client_request_id, const std::string & source_station,
  const std::string & dest_station, const std::string & cargo_id)
{
  OrderSubmitted event;
  event.client_request_id = client_request_id;
  event.source_station = source_station;
  event.dest_station = dest_station;
  event.cargo_id = cargo_id;
  return event;
}

// 提交一个应被受理的请求，返回分到的订单号；没被受理时返回空串，并让测试失败。
std::string submit_accepted(Orchestrator & orchestrator, const OrderSubmitted & event)
{
  const HandleResult result = orchestrator.handle(event);
  EXPECT_TRUE(result.reply.has_value() && result.reply->accepted);
  if (!result.reply.has_value() || !result.reply->order_id.has_value()) {
    ADD_FAILURE() << "请求没有得到订单号";
    return "";
  }
  return *result.reply->order_id;
}

// 提交一个应被受理规则拒绝的请求，并检查拒绝的全部约定：
// 只回应答（原因正确，没有订单号）；不建订单、不登记请求号、不写事件记录、不发命令。
void submit_and_expect_rejected(
  Orchestrator & orchestrator, const OrderSubmitted & event, ReplyReason expected_reason)
{
  const std::string before = describe_state(orchestrator);

  const HandleResult result = orchestrator.handle(event);

  EXPECT_EQ(describe_state(orchestrator), before);
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_FALSE(result.reply->order_id.has_value());
  EXPECT_EQ(result.reply->reason, expected_reason)
    << "实际原因：" << reply_reason_text(result.reply->reason);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_TRUE(result.changes.events.empty());
  EXPECT_FALSE(result.changes.next_order_seq.has_value());
  EXPECT_TRUE(result.commands.empty());
}

}  // namespace

// A3：请求号、货物号不能为空

TEST(Admission, A3_EmptyClientRequestId_Rejected)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("", "STATION_A", "STATION_B", "CARGO-01"),
    ReplyReason::A3_EMPTY_FIELD);
}

TEST(Admission, A3_EmptyCargoId_Rejected)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_A", "STATION_B", ""),
    ReplyReason::A3_EMPTY_FIELD);
}

TEST(Admission, A3_EmptyRequestIdAndUnknownStation_ReturnsA3Reason)
{
  // 检查顺序：A3 在 A1 之前
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("", "NO_SUCH_STATION", "STATION_B", "CARGO-01"),
    ReplyReason::A3_EMPTY_FIELD);
}

TEST(Admission, A3_EmptyCargoWithUsedRequestId_ReturnsA3Reason)
{
  // 检查顺序：A3 在 A5 之前。请求号已用过，但货物号为空，先被 A3 拒绝
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_A", "STATION_B", ""),
    ReplyReason::A3_EMPTY_FIELD);
}

// A5：请求号已存在、参数不同时拒绝

TEST(Admission, A5_SameRequestIdDifferentSource_Rejected)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_D", "STATION_B", "CARGO-01"),
    ReplyReason::A5_REQUEST_ID_CONFLICT);
  // 原订单不受影响
  const auto original = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(original.has_value());
  EXPECT_EQ(original->source_station, "STATION_A");
}

TEST(Admission, A5_SameRequestIdDifferentDest_Rejected)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_A", "STATION_C", "CARGO-01"),
    ReplyReason::A5_REQUEST_ID_CONFLICT);
}

TEST(Admission, A5_SameRequestIdDifferentCargo_Rejected)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-02"),
    ReplyReason::A5_REQUEST_ID_CONFLICT);
}

TEST(Admission, A5_DifferentParamsAndUnknownStation_ReturnsA5Reason)
{
  // 检查顺序：A5 在 A1 之前。请求号已用过，新参数里的站点不存在，仍按 A5 拒绝
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_A", "NO_SUCH_STATION", "CARGO-01"),
    ReplyReason::A5_REQUEST_ID_CONFLICT);
}

TEST(Admission, A5_RejectedRequestId_ReusableWithValidParams)
{
  // 被拒绝的请求没有建订单，请求号不算“已存在”，改正参数后可以再用
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "NO_SUCH_STATION", "STATION_B", "CARGO-01"),
    ReplyReason::A1_SOURCE_NOT_CONFIGURED);
  EXPECT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
}

TEST(Admission, A5_RejectedSubmit_NoOrderNoEventNoCommand)
{
  // 连续几次被拒绝后，没有留下任何订单，也没有消耗订单序号
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("", "STATION_A", "STATION_B", "CARGO-01"),
    ReplyReason::A3_EMPTY_FIELD);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_B", "STATION_A", "CARGO-01"),
    ReplyReason::A1_SOURCE_CANNOT_LOAD);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-2", "STATION_C", "STATION_C", "CARGO-01"),
    ReplyReason::A2_SAME_STATION);
  EXPECT_TRUE(orchestrator.orders().empty());
  EXPECT_EQ(
    submit_accepted(orchestrator, make_submit("req-3", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
}

// A1：站点已配置且角色正确

TEST(Admission, A1_UnknownSourceStation_Rejected)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "NO_SUCH_STATION", "STATION_B", "CARGO-01"),
    ReplyReason::A1_SOURCE_NOT_CONFIGURED);
}

TEST(Admission, A1_UnknownDestStation_Rejected)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_A", "NO_SUCH_STATION", "CARGO-01"),
    ReplyReason::A1_DEST_NOT_CONFIGURED);
}

TEST(Admission, A1_SourceCannotLoad_Rejected)
{
  // STATION_B 只能卸货，不能作取货站
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_B", "STATION_C", "CARGO-01"),
    ReplyReason::A1_SOURCE_CANNOT_LOAD);
}

TEST(Admission, A1_DestCannotUnload_Rejected)
{
  // STATION_D 只能装货，不能作放货站
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_A", "STATION_D", "CARGO-01"),
    ReplyReason::A1_DEST_CANNOT_UNLOAD);
}

TEST(Admission, A1_EmptyStationId_RejectedAsNotConfigured)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "", "STATION_B", "CARGO-01"),
    ReplyReason::A1_SOURCE_NOT_CONFIGURED);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-2", "STATION_A", "", "CARGO-01"),
    ReplyReason::A1_DEST_NOT_CONFIGURED);
}

TEST(Admission, A1_StationWithBothRoles_AcceptedAsSourceOrDest)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  EXPECT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_C", "STATION_B", "CARGO-01")),
    "ORD-000001");
  EXPECT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_A", "STATION_C", "CARGO-02")),
    "ORD-000002");
}

TEST(Admission, A1_UnknownStationAndCargoActive_ReturnsA1Reason)
{
  // 检查顺序：A1 在 A4 之前
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_and_expect_rejected(
    orchestrator, make_submit("req-2", "STATION_A", "NO_SUCH_STATION", "CARGO-01"),
    ReplyReason::A1_DEST_NOT_CONFIGURED);
}

// A2：取货站和放货站不能相同

TEST(Admission, A2_SameStationWithBothRoles_Rejected)
{
  // STATION_C 能装能卸，A1 通过，由 A2 拦下
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_C", "STATION_C", "CARGO-01"),
    ReplyReason::A2_SAME_STATION);
}

TEST(Admission, A2_SameUnknownStation_ReturnsA1Reason)
{
  // 检查顺序：A1 在 A2 之前，同名的不存在站点报“未配置”
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "NO_SUCH_STATION", "NO_SUCH_STATION", "CARGO-01"),
    ReplyReason::A1_SOURCE_NOT_CONFIGURED);
}

TEST(Admission, A2_SameStationAndCargoActive_ReturnsA2Reason)
{
  // 检查顺序：A2 在 A4 之前
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_and_expect_rejected(
    orchestrator, make_submit("req-2", "STATION_C", "STATION_C", "CARGO-01"),
    ReplyReason::A2_SAME_STATION);
}

// A4：同一件货物最多一个活动订单

TEST(Admission, A4_NewRequestIdSameCargo_Rejected)
{
  // 新请求号、同一件货物：原订单仍在 QUEUED（活动订单），被 A4 拒绝
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_and_expect_rejected(
    orchestrator, make_submit("req-2", "STATION_C", "STATION_B", "CARGO-01"),
    ReplyReason::A4_CARGO_HAS_ACTIVE_ORDER);
  EXPECT_EQ(orchestrator.orders().size(), 1u);
}

// T01、T02

TEST(Orchestrator, T01_ValidSubmit_QueuedWithOrderId)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);

  const HandleResult result =
    orchestrator.handle(make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  // 应答
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);

  // 内核中的订单：停在 QUEUED，其他字段是初值
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  EXPECT_EQ(order->client_request_id, "req-1");
  EXPECT_EQ(order->source_station, "STATION_A");
  EXPECT_EQ(order->dest_station, "STATION_B");
  EXPECT_EQ(order->cargo_id, "CARGO-01");
  EXPECT_EQ(order->state, OrderState::QUEUED);
  EXPECT_EQ(order->cargo_location, CargoLocation::SOURCE);
  EXPECT_FALSE(order->amr_id.has_value());
  EXPECT_FALSE(order->active_op_id.has_value());
  EXPECT_EQ(order->current_round, 1);
  EXPECT_EQ(order->next_op_seq, 1);
  EXPECT_EQ(order->timer_generation, 0);

  // 变更集：一个订单、一条事件记录、下一个订单序号；没有操作、资源、车辆的变化
  ASSERT_EQ(result.changes.orders.size(), 1u);
  EXPECT_EQ(result.changes.orders.count("ORD-000001"), 1u);
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_EQ(result.changes.next_order_seq, 2);

  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_FALSE(record.from_state.has_value());
  EXPECT_EQ(record.to_state, OrderState::QUEUED);
  EXPECT_EQ(record.trigger, "OrderSubmitted");
  EXPECT_FALSE(record.trigger_op_id.has_value());

  // 本批没有调度：不发任何命令，资源和车辆都没被占用
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
}

TEST(Orchestrator, T01_SecondSubmit_OrderIdIncrements)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  const HandleResult result =
    orchestrator.handle(make_submit("req-2", "STATION_D", "STATION_C", "CARGO-02"));

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.changes.next_order_seq, 3);
  EXPECT_EQ(orchestrator.orders().size(), 2u);
}

TEST(Orchestrator, T02_ResubmitWhileQueued_ReturnsOriginalOrderId)
{
  // 订单处于 QUEUED（活动订单）时原样重发：A5 在 A4 之前，所以按 T02 返回原订单号，
  // 不会被 A4 当作“货物已有活动订单”拒绝（Q17）
  Orchestrator orchestrator;
  register_devices(orchestrator);
  const OrderSubmitted event = make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01");
  submit_accepted(orchestrator, event);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = orchestrator.handle(event);

  // 应答：受理，原订单号
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);

  // 不建订单、不改原订单、不消耗订单序号、不发命令
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_EQ(orchestrator.orders().size(), 1u);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_FALSE(result.changes.next_order_seq.has_value());
  EXPECT_TRUE(result.commands.empty());

  // 一条前后状态相同的事件记录
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.order_id, std::string("ORD-000001"));
  EXPECT_EQ(record.from_state, OrderState::QUEUED);
  EXPECT_EQ(record.to_state, OrderState::QUEUED);
  EXPECT_EQ(record.trigger, "OrderSubmitted");

  // 订单序号没有被消耗：下一个新请求仍是 ORD-000002
  EXPECT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_D", "STATION_C", "CARGO-02")),
    "ORD-000002");
}

// ---------- 设备事件：上线、离线、就绪（V05、E6） ----------

namespace
{

// 让设备上线并就绪（走真实的事件处理，不绕过 handle）。调度测试（批次 3b）也用它。
void bring_up(Orchestrator & orchestrator, const std::string & device_id)
{
  DeviceOnline online;
  online.device_id = device_id;
  orchestrator.handle(online);
  DeviceReadyChanged ready;
  ready.device_id = device_id;
  ready.ready = true;
  orchestrator.handle(ready);
}

// 设备事件的共同约定：与订单无关，只留一条事件记录；不发命令、没有应答、
// 订单和操作的变更集为空。
void expect_device_event_shape(const HandleResult & result, const std::string & trigger)
{
  ASSERT_EQ(result.changes.events.size(), 1u);
  const EventRecord & record = result.changes.events[0];
  EXPECT_EQ(record.trigger, trigger);
  EXPECT_FALSE(record.order_id.has_value());
  EXPECT_FALSE(record.from_state.has_value());
  EXPECT_FALSE(record.to_state.has_value());
  EXPECT_FALSE(record.reason.empty());
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_FALSE(result.changes.next_order_seq.has_value());
  EXPECT_FALSE(result.reply.has_value());
}

// 设备编号不合法（没登记过或为空）的约定：不改任何状态，记录并报警，不更新车辆。
void expect_device_event_rejected(
  Orchestrator & orchestrator, const Event & event, const std::string & trigger)
{
  const std::string before = describe_state(orchestrator);

  const HandleResult result = orchestrator.handle(event);

  EXPECT_EQ(describe_state(orchestrator), before);
  expect_device_event_shape(result, trigger);
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_TRUE(alarm->order_id.empty());
  EXPECT_NE(alarm->reason.find(trigger), std::string::npos);
  EXPECT_NE(alarm->reason.find("人工核查"), std::string::npos);
}

}  // namespace

TEST(DeviceStatus, E6_DeviceOnline_VehicleFlagSetAndInChangeSet)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceOnline event;
  event.device_id = "robot1";

  const HandleResult result = orchestrator.handle(event);

  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_TRUE(vehicle->online);
  EXPECT_FALSE(vehicle->ready);  // 上线不等于就绪
  expect_device_event_shape(result, "DeviceOnline");
  ASSERT_EQ(result.changes.vehicles.size(), 1u);
  EXPECT_TRUE(result.changes.vehicles.at("robot1").online);
  EXPECT_FALSE(result.changes.vehicles.at("robot1").ready);
  EXPECT_TRUE(result.commands.empty());
}

TEST(DeviceStatus, E6_DeviceOnline_StationFlagSetNotInVehicles)
{
  // 工作站没有对应的数据库表（Q25），标志只在内存里，不进 changes.vehicles
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceOnline event;
  event.device_id = "STATION_A";

  const HandleResult result = orchestrator.handle(event);

  const auto station = orchestrator.resources().find_station("STATION_A");
  ASSERT_TRUE(station.has_value());
  EXPECT_TRUE(station->online);
  EXPECT_FALSE(station->ready);
  expect_device_event_shape(result, "DeviceOnline");
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_TRUE(result.commands.empty());
}

TEST(DeviceStatus, E6_VehicleReadyChanged_VehicleInChangeSet)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceReadyChanged event;
  event.device_id = "robot1";
  event.ready = true;

  const HandleResult result = orchestrator.handle(event);

  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_TRUE(vehicle->ready);
  EXPECT_FALSE(vehicle->online);  // 就绪不等于在线
  expect_device_event_shape(result, "DeviceReadyChanged");
  ASSERT_EQ(result.changes.vehicles.size(), 1u);
  EXPECT_TRUE(result.changes.vehicles.at("robot1").ready);
  EXPECT_TRUE(result.commands.empty());
}

TEST(DeviceStatus, E6_StationReadyChanged_FlagSetNotInVehicles)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceReadyChanged event;
  event.device_id = "STATION_B";
  event.ready = true;

  const HandleResult result = orchestrator.handle(event);

  EXPECT_TRUE(orchestrator.resources().find_station("STATION_B")->ready);
  expect_device_event_shape(result, "DeviceReadyChanged");
  EXPECT_TRUE(result.changes.vehicles.empty());
}

TEST(DeviceStatus, E6_ReadyChangedToFalse_FlagCleared)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  bring_up(orchestrator, "robot1");
  DeviceReadyChanged event;
  event.device_id = "robot1";
  event.ready = false;

  const HandleResult result = orchestrator.handle(event);

  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_FALSE(vehicle->ready);
  EXPECT_TRUE(vehicle->online);  // 在线标志不受影响
  expect_device_event_shape(result, "DeviceReadyChanged");
  EXPECT_FALSE(result.changes.vehicles.at("robot1").ready);
  EXPECT_TRUE(result.commands.empty());
}

TEST(DeviceStatus, E6_DeviceOffline_VehicleFlagCleared)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  bring_up(orchestrator, "robot1");
  DeviceOffline event;
  event.device_id = "robot1";

  const HandleResult result = orchestrator.handle(event);

  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_FALSE(vehicle->online);
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);  // 车辆状态不变，只更新标志
  expect_device_event_shape(result, "DeviceOffline");
  EXPECT_FALSE(result.changes.vehicles.at("robot1").online);
  EXPECT_TRUE(result.commands.empty());
}

TEST(DeviceStatus, E6_DeviceEvents_QueuedOrderUnchanged)
{
  // E6：设备状态事件不直接改变订单状态
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  const auto before = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(before.has_value());

  bring_up(orchestrator, "robot1");
  DeviceOffline offline;
  offline.device_id = "robot1";
  orchestrator.handle(offline);

  const auto after = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->state, before->state);
  EXPECT_EQ(after->timer_generation, before->timer_generation);
  EXPECT_EQ(after->next_op_seq, before->next_op_seq);
  EXPECT_FALSE(after->amr_id.has_value());
  EXPECT_TRUE(orchestrator.operations().empty());
}

TEST(DeviceStatus, E6_UnknownDeviceOnline_RecordedAlarmedNoStateChange)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceOnline event;
  event.device_id = "NO_SUCH_DEVICE";
  expect_device_event_rejected(orchestrator, event, "DeviceOnline");
}

TEST(DeviceStatus, E6_UnknownDeviceOffline_RecordedAlarmedNoStateChange)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceOffline event;
  event.device_id = "NO_SUCH_DEVICE";
  expect_device_event_rejected(orchestrator, event, "DeviceOffline");
}

TEST(DeviceStatus, E6_UnknownDeviceReadyChanged_RecordedAlarmedNoStateChange)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceReadyChanged event;
  event.device_id = "NO_SUCH_DEVICE";
  event.ready = true;
  expect_device_event_rejected(orchestrator, event, "DeviceReadyChanged");
}

TEST(DeviceStatus, E6_EmptyDeviceId_RecordedAlarmedNoStateChange)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceOnline event;  // device_id 默认为空串
  expect_device_event_rejected(orchestrator, event, "DeviceOnline");
}

// ---------- “尚未实现”的事件 ----------
//
// 批次一里十种事件全部走“尚未实现”处理；OrderSubmitted（批次二）和三种设备事件（批次 3a）
// 已换成真实处理，下面是其余六种。每个测试检查两件事：
// （1）处理前后订单、操作、资源持有、车辆状态、工作站标志全都没有变；
// （2）没有被静默丢弃：留下一条事件记录和一条报警，服务请求还得到一个被拒绝的应答。

class Skeleton : public ::testing::Test
{
protected:
  void SetUp() override
  {
    ASSERT_EQ(orchestrator_.add_vehicle("robot1"), ResourceResult::OK);
    ASSERT_EQ(orchestrator_.add_station("STATION_A", StationRole{true, false}), ResourceResult::OK);
    ASSERT_EQ(orchestrator_.add_station("STATION_B", StationRole{false, true}), ResourceResult::OK);
  }

  // 处理一个“尚未实现”的事件并检查全部约定。
  // expected_order_id：事件里带订单号时，事件记录和报警应关联它；否则传空。
  // wants_reply：是服务请求时为 true，应得到“被拒绝，尚未实现”的应答；否则不应有应答。
  void run_and_expect_unhandled(
    const Event & event, const std::string & trigger,
    const std::optional<std::string> & expected_order_id, bool wants_reply)
  {
    const std::string before = describe_state(orchestrator_);

    const HandleResult result = orchestrator_.handle(event);

    // （1）状态全部没有变化
    EXPECT_EQ(describe_state(orchestrator_), before);
    EXPECT_TRUE(result.changes.orders.empty());
    EXPECT_TRUE(result.changes.operations.empty());
    EXPECT_TRUE(result.changes.holdings.empty());
    EXPECT_TRUE(result.changes.vehicles.empty());
    EXPECT_FALSE(result.changes.next_order_seq.has_value());

    // （2）不是静默丢弃：一条事件记录
    ASSERT_EQ(result.changes.events.size(), 1u);
    const EventRecord & record = result.changes.events[0];
    EXPECT_EQ(record.trigger, trigger);
    EXPECT_EQ(record.order_id, expected_order_id);
    EXPECT_FALSE(record.from_state.has_value());
    EXPECT_FALSE(record.to_state.has_value());
    EXPECT_FALSE(record.trigger_op_id.has_value());
    EXPECT_FALSE(record.reason.empty());

    // 一条报警，且只有这一条命令（不能顺手发出别的命令）
    ASSERT_EQ(result.commands.size(), 1u);
    const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
    ASSERT_NE(alarm, nullptr);
    EXPECT_EQ(alarm->order_id, expected_order_id.value_or(""));
    EXPECT_NE(alarm->reason.find(trigger), std::string::npos);

    // 应答
    if (wants_reply) {
      ASSERT_TRUE(result.reply.has_value());
      EXPECT_FALSE(result.reply->accepted);
      EXPECT_FALSE(result.reply->order_id.has_value());
      EXPECT_EQ(result.reply->reason, ReplyReason::NOT_IMPLEMENTED_YET);
    } else {
      EXPECT_FALSE(result.reply.has_value());
    }
  }

  Orchestrator orchestrator_;
};

TEST_F(Skeleton, StateDescription_ChangesWhenDeviceAdded)
{
  // 确认上面“前后相等”的检查不是空话：状态真的变了，描述就会不同
  const std::string before = describe_state(orchestrator_);
  ASSERT_EQ(orchestrator_.add_vehicle("robot2"), ResourceResult::OK);
  EXPECT_NE(describe_state(orchestrator_), before);
}

TEST_F(Skeleton, NotYetHandled_CancelRequested_RejectedAlarmedNoStateChange)
{
  CancelRequested event;
  event.order_id = "ORD-000001";
  run_and_expect_unhandled(event, "CancelRequested", std::string("ORD-000001"), true);
}

TEST_F(Skeleton, NotYetHandled_CancelRequestedEmptyOrderId_NotLinkedToAnyOrder)
{
  // 订单号为空串时不关联订单：事件记录和报警里的订单号都为空
  CancelRequested event;
  run_and_expect_unhandled(event, "CancelRequested", std::nullopt, true);
}

TEST_F(Skeleton, NotYetHandled_ResolveRequested_RejectedAlarmedNoStateChange)
{
  ResolveRequested event;
  event.order_id = "ORD-000001";
  event.cargo_location = CargoLocation::SOURCE;
  event.device_stopped = true;
  run_and_expect_unhandled(event, "ResolveRequested", std::string("ORD-000001"), true);
}

TEST_F(Skeleton, NotYetHandled_ReleaseAmrRequested_RejectedAlarmedNoStateChange)
{
  ReleaseAmrRequested event;
  event.amr_id = "robot1";
  run_and_expect_unhandled(event, "ReleaseAmrRequested", std::nullopt, true);
}

TEST_F(Skeleton, NotYetHandled_NavFinished_AlarmedNoStateChange)
{
  NavFinished event;
  event.op_id = "ORD-000001-01-NAV_SOURCE";
  event.result = NavResult::SUCCEEDED;
  run_and_expect_unhandled(event, "NavFinished", std::nullopt, false);
}

TEST_F(Skeleton, NotYetHandled_StationFinished_AlarmedNoStateChange)
{
  StationFinished event;
  event.op_id = "ORD-000001-02-LOAD";
  event.code = StationResultCode::SUCCEEDED;
  run_and_expect_unhandled(event, "StationFinished", std::nullopt, false);
}

TEST_F(Skeleton, NotYetHandled_TimerFired_AlarmedNoStateChange)
{
  TimerFired event;
  event.timer_id = "backoff-ORD-000001";
  event.generation = 4;
  run_and_expect_unhandled(event, "TimerFired", std::nullopt, false);
}
