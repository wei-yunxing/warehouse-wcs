// Orchestrator 的测试：登记、终态判断、结果类型；
// 提交订单的受理规则 A3 -> A5 -> A1 -> A2 -> A4 与 T01、T02；
// 设备上线、离线、就绪事件；调度轮询与 T03；
// 程序自身错误的出口（Q26，借助测试专用友元构造内部不一致）；
// 以及测试辅助函数 describe_state 的自检。

#include <gtest/gtest.h>

#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <variant>

#include "wcs_core/enums.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"
#include "orchestrator_test_support.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀
using namespace wcs_test;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace
{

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

// 取车辆。不存在时让测试失败，并返回一个默认的车辆。
Vehicle find_vehicle_or_fail(const ResourceManager & resources, const std::string & amr_id)
{
  const auto vehicle = resources.find_vehicle(amr_id);
  if (!vehicle.has_value()) {
    ADD_FAILURE() << "车辆不存在：" << amr_id;
    return Vehicle{};
  }
  return *vehicle;
}

// 取工作站。不存在时让测试失败，并返回一个默认的工作站。
Station find_station_or_fail(const ResourceManager & resources, const std::string & station_id)
{
  const auto station = resources.find_station(station_id);
  if (!station.has_value()) {
    ADD_FAILURE() << "工作站不存在：" << station_id;
    return Station{};
  }
  return *station;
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
  // 按 ReplyReason 的声明顺序列出除 NONE 以外的全部取值，便于逐个对照
  const ReplyReason reasons[] = {
    ReplyReason::A3_EMPTY_FIELD, ReplyReason::A5_REQUEST_ID_CONFLICT,
    ReplyReason::A1_SOURCE_NOT_CONFIGURED, ReplyReason::A1_SOURCE_CANNOT_LOAD,
    ReplyReason::A1_DEST_NOT_CONFIGURED, ReplyReason::A1_DEST_CANNOT_UNLOAD,
    ReplyReason::A2_SAME_STATION, ReplyReason::A4_CARGO_HAS_ACTIVE_ORDER,
    ReplyReason::ORDER_SEQ_EXHAUSTED, ReplyReason::ORDER_NOT_FOUND,
    ReplyReason::ORDER_ALREADY_ENDED, ReplyReason::T29_CANCEL_IN_PROGRESS,
    ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE, ReplyReason::AMR_NOT_FOUND,
    ReplyReason::AMR_NOT_QUARANTINED, ReplyReason::QUARANTINE_OP_MISMATCH,
    ReplyReason::INVALID_CARGO_LOCATION,
    ReplyReason::NOT_AWAITING_RECONCILIATION, ReplyReason::T26_DEVICE_NOT_STOPPED,
    ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED, ReplyReason::T26_ABORT_NOT_AT_SOURCE,
    ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD, ReplyReason::T26_ACTIVE_OP_MISMATCH,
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
  EXPECT_FALSE(result.program_error);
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

// ---------- 内核参数：CoreParams 与 configure（04 第 4.3 节） ----------

namespace
{

// 断言 params() 仍是默认值（逐项比较，CoreParams 没有比较运算符）。
void expect_default_params(const Orchestrator & orchestrator)
{
  const CoreParams & params = orchestrator.params();
  EXPECT_EQ(params.nav_max_attempts, 3);
  EXPECT_EQ(params.nav_backoff_sec, 2);
  EXPECT_EQ(params.station_max_attempts, 3);
  EXPECT_EQ(params.station_backoff_sec, 2);
  EXPECT_EQ(params.cancel_timeout_sec, 10);
}

}  // namespace

TEST(Params, Normal_DefaultParams_MatchSpecInitialValues)
{
  // 04 第 4.3 节表中的初值
  const Orchestrator orchestrator;
  expect_default_params(orchestrator);
}

TEST(Params, Normal_ConfigureAfterRegistrationBeforeEvents_Accepted)
{
  // 登记设备不是事件，不影响 configure
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);

  CoreParams params;
  params.nav_max_attempts = 5;
  params.nav_backoff_sec = 4;
  params.station_max_attempts = 2;
  params.station_backoff_sec = 0;  // 0 是合法值：立即重试
  params.cancel_timeout_sec = 30;
  EXPECT_TRUE(orchestrator.configure(params));

  EXPECT_EQ(orchestrator.params().nav_max_attempts, 5);
  EXPECT_EQ(orchestrator.params().nav_backoff_sec, 4);
  EXPECT_EQ(orchestrator.params().station_max_attempts, 2);
  EXPECT_EQ(orchestrator.params().station_backoff_sec, 0);
  EXPECT_EQ(orchestrator.params().cancel_timeout_sec, 30);
}

TEST(Params, Configure_ZeroAttempts_RejectedUnchanged)
{
  Orchestrator orchestrator;

  CoreParams nav_zero;
  nav_zero.nav_max_attempts = 0;
  EXPECT_FALSE(orchestrator.configure(nav_zero));
  expect_default_params(orchestrator);

  // 装卸的上限同样检查；同时给一项合法的新值，确认“有一项非法就整体不采用”
  CoreParams station_zero;
  station_zero.station_max_attempts = 0;
  station_zero.cancel_timeout_sec = 99;
  EXPECT_FALSE(orchestrator.configure(station_zero));
  expect_default_params(orchestrator);
}

TEST(Params, Configure_NegativeDuration_RejectedUnchanged)
{
  Orchestrator orchestrator;

  CoreParams nav_backoff;
  nav_backoff.nav_backoff_sec = -1;
  EXPECT_FALSE(orchestrator.configure(nav_backoff));
  expect_default_params(orchestrator);

  CoreParams station_backoff;
  station_backoff.station_backoff_sec = -1;
  EXPECT_FALSE(orchestrator.configure(station_backoff));
  expect_default_params(orchestrator);

  CoreParams cancel_timeout;
  cancel_timeout.cancel_timeout_sec = -1;
  EXPECT_FALSE(orchestrator.configure(cancel_timeout));
  expect_default_params(orchestrator);
}

TEST(Params, Configure_AfterFirstEvent_RejectedUnchanged)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  send_online(orchestrator, "robot1");

  CoreParams params;
  params.nav_max_attempts = 5;
  EXPECT_FALSE(orchestrator.configure(params));
  expect_default_params(orchestrator);
}

TEST(Params, Configure_AfterRejectedEvent_StillRejected)
{
  // 未知设备的上线事件被业务拒绝，但它也是一次 handle，参数照样不能再改
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  send_online(orchestrator, "NO_SUCH_DEVICE");

  CoreParams params;
  params.nav_max_attempts = 5;
  EXPECT_FALSE(orchestrator.configure(params));
  expect_default_params(orchestrator);
}

// ---------- 提交订单：受理规则与 T01、T02 ----------

namespace
{

// 登记一组设备，覆盖 A1 需要的各种角色：
//   STATION_A 只能装货，STATION_B 只能卸货，STATION_C 两者都能，STATION_D 只能装货。
// 设备保持默认的离线、未就绪：handle 收尾的调度轮询分配不出订单，订单停在 QUEUED。
void register_devices(Orchestrator & orchestrator)
{
  ASSERT_EQ(orchestrator.add_vehicle("robot1"), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_A", StationRole{true, false}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_B", StationRole{false, true}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_C", StationRole{true, true}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_D", StationRole{true, false}), ResourceResult::OK);
}

// 提交一个应被受理规则拒绝的请求，并检查拒绝的全部约定：
// 只回应答（原因正确，没有订单号）；不建订单、不登记请求号、不写事件记录、不发命令。
void submit_and_expect_rejected(
  Orchestrator & orchestrator, const OrderSubmitted & event, ReplyReason expected_reason)
{
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_and_check(orchestrator, event);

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
  EXPECT_FALSE(result.program_error);  // 业务拒绝不是程序错误（Q26）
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
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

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
  // 订单创建时最近错误为空，变更集中的订单也是（04 第 2 节“最近错误”）
  EXPECT_TRUE(last_error_kept(orchestrator, result, "ORD-000001", std::nullopt));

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

  // 设备都离线，调度不出去：不发任何命令，资源和车辆都没被占用
  EXPECT_TRUE(result.commands.empty());
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
}

TEST(Orchestrator, T01_SecondSubmit_OrderIdIncrements)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-2", "STATION_D", "STATION_C", "CARGO-02"));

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

  const HandleResult result = handle_and_check(orchestrator, event);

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
  EXPECT_FALSE(result.program_error);  // T02 不是程序错误（Q26）

  // 订单序号没有被消耗：下一个新请求仍是 ORD-000002
  EXPECT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_D", "STATION_C", "CARGO-02")),
    "ORD-000002");
}

// 订单序号上限（04 第 1.1 节：订单号只有 6 位）

TEST(Admission, OrderSeq_LastValue999999_Accepted)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  OrchestratorTestAccess::set_next_order_seq(orchestrator, 999999);

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  ASSERT_TRUE(result.reply->order_id.has_value());
  EXPECT_EQ(*result.reply->order_id, "ORD-999999");
  ASSERT_TRUE(result.changes.next_order_seq.has_value());
  EXPECT_EQ(*result.changes.next_order_seq, 1000000);
  EXPECT_FALSE(result.program_error);
}

TEST(Admission, OrderSeq_Exhausted_RejectedNoStateChange)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  OrchestratorTestAccess::set_next_order_seq(orchestrator, 1000000);

  // 检查拒绝的全部约定：只回应答；状态不变；没有记录、没有命令；不是程序错误
  submit_and_expect_rejected(
    orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"),
    ReplyReason::ORDER_SEQ_EXHAUSTED);
}

// ---------- 设备事件：上线、离线、就绪（V05、E6） ----------

namespace
{

// 本组测试没有可分配的排队订单，因此设备事件处理后的轮询不产生调度结果；
// 以下检查设备事件本身的记录和变更。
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

// 未登记的设备编号 NO_SUCH_DEVICE 被拒时，记录原因的全文（三个未登记用例共用）
constexpr char UNKNOWN_DEVICE_REASON[] =
  "设备未登记：NO_SUCH_DEVICE，配置与现场不一致，需要人工核查";

// 设备编号不合法（没登记过或为空）的约定：不改任何状态，记录并报警，不更新车辆。
// 记录原因逐字等于 expected_reason，报警原因是“触发源：记录原因”。逐字比对是因为
// 编号为空和未登记是两种不同的现场问题，原因里要能分清，未登记时还要写出是哪个编号。
void expect_device_event_rejected(
  Orchestrator & orchestrator, const Event & event, const std::string & trigger,
  const std::string & expected_reason)
{
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_and_check(orchestrator, event);

  EXPECT_EQ(describe_state(orchestrator), before);
  expect_device_event_shape(result, trigger);
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].reason, expected_reason);
  EXPECT_TRUE(result.changes.vehicles.empty());
  ASSERT_EQ(result.commands.size(), 1u);
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands[0]);
  ASSERT_NE(alarm, nullptr);
  EXPECT_TRUE(alarm->order_id.empty());
  EXPECT_EQ(alarm->reason, trigger + "：" + expected_reason);
  EXPECT_FALSE(result.program_error);  // 业务报警不是程序错误（Q26）
}

}  // namespace

TEST(DeviceStatus, E6_DeviceOnline_VehicleFlagSetAndInChangeSet)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceOnline event;
  event.device_id = "robot1";

  const HandleResult result = handle_and_check(orchestrator, event);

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

  const HandleResult result = handle_and_check(orchestrator, event);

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

  const HandleResult result = handle_and_check(orchestrator, event);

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

  const HandleResult result = handle_and_check(orchestrator, event);

  EXPECT_TRUE(find_station_or_fail(orchestrator.resources(), "STATION_B").ready);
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

  const HandleResult result = handle_and_check(orchestrator, event);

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

  const HandleResult result = handle_and_check(orchestrator, event);

  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_FALSE(vehicle->online);
  EXPECT_FALSE(vehicle->ready);  // 离线时就绪标志同时清零（04 第 2.1 节）
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);  // 车辆状态不变，只更新标志
  expect_device_event_shape(result, "DeviceOffline");
  EXPECT_FALSE(result.changes.vehicles.at("robot1").online);
  EXPECT_FALSE(result.changes.vehicles.at("robot1").ready);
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
  handle_and_check(orchestrator, offline);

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
  expect_device_event_rejected(orchestrator, event, "DeviceOnline", UNKNOWN_DEVICE_REASON);
}

TEST(DeviceStatus, E6_UnknownDeviceOffline_RecordedAlarmedNoStateChange)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceOffline event;
  event.device_id = "NO_SUCH_DEVICE";
  expect_device_event_rejected(orchestrator, event, "DeviceOffline", UNKNOWN_DEVICE_REASON);
}

TEST(DeviceStatus, E6_UnknownDeviceReadyChanged_RecordedAlarmedNoStateChange)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceReadyChanged event;
  event.device_id = "NO_SUCH_DEVICE";
  event.ready = true;
  expect_device_event_rejected(orchestrator, event, "DeviceReadyChanged", UNKNOWN_DEVICE_REASON);
}

TEST(DeviceStatus, E6_EmptyDeviceId_RecordedAlarmedNoStateChange)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  DeviceOnline event;  // device_id 默认为空串
  expect_device_event_rejected(orchestrator, event, "DeviceOnline", "设备编号为空，需要人工核查");
}

// ---------- 调度：T03 与轮询 ----------

namespace
{

// 订单没有被调度的约定：订单仍是 QUEUED，没有命令、操作、持有资源，车辆没有被占用。
void expect_queued_not_dispatched(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & order_id)
{
  const auto order = orchestrator.find_order(order_id);
  ASSERT_TRUE(order.has_value());
  EXPECT_EQ(order->state, OrderState::QUEUED);
  EXPECT_FALSE(order->amr_id.has_value());
  EXPECT_FALSE(order->active_op_id.has_value());
  EXPECT_EQ(order->next_op_seq, 1);
  EXPECT_EQ(order->timer_generation, 0);
  EXPECT_TRUE(result.commands.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_TRUE(orchestrator.operations().empty());
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
}

}  // namespace

TEST(Schedule, T03_SubmitWithAllReady_DispatchedInSameHandle)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  // 应答仍是受理，带订单号
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->order_id, std::string("ORD-000001"));

  // 订单：TO_SOURCE，分到 robot1，当前操作是第一个 NAV_SOURCE，序号和代次各加一
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  EXPECT_EQ(order->state, OrderState::TO_SOURCE);
  EXPECT_EQ(order->amr_id, std::string("robot1"));
  EXPECT_EQ(order->active_op_id, std::string("ORD-000001-01-NAV_SOURCE"));
  EXPECT_EQ(order->next_op_seq, 2);
  EXPECT_EQ(order->timer_generation, 1);
  EXPECT_EQ(order->cargo_location, CargoLocation::SOURCE);
  EXPECT_EQ(order->current_round, 1);

  // 操作：NAV_SOURCE，设备是 AMR，第 1 轮第 1 次尝试，ISSUED
  const auto operation = orchestrator.find_operation("ORD-000001-01-NAV_SOURCE");
  ASSERT_TRUE(operation.has_value());
  EXPECT_EQ(operation->order_id, "ORD-000001");
  EXPECT_EQ(operation->device_id, "robot1");
  EXPECT_EQ(operation->op_type, OpType::NAV_SOURCE);
  EXPECT_EQ(operation->round, 1);
  EXPECT_EQ(operation->attempt, 1);
  EXPECT_EQ(operation->status, OperationStatus::ISSUED);
  EXPECT_FALSE(operation->terminal_result.has_value());

  // 命令：恰好一条 SendNav，目标是取货站
  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, "ORD-000001-01-NAV_SOURCE");
  EXPECT_EQ(nav->amr_id, "robot1");
  EXPECT_EQ(nav->target, "STATION_A");

  // 资源：车辆 ASSIGNED，三项资源都记在这个订单名下
  const ResourceManager & resources = orchestrator.resources();
  EXPECT_EQ(find_vehicle_or_fail(resources, "robot1").state, VehicleState::ASSIGNED);
  EXPECT_EQ(resources.owner_of_amr("robot1"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_A"), std::string("ORD-000001"));
  EXPECT_EQ(resources.owner_of_station("STATION_B"), std::string("ORD-000001"));

  // 变更集里的操作、持有资源、车辆
  ASSERT_EQ(result.changes.operations.size(), 1u);
  EXPECT_EQ(result.changes.operations.count("ORD-000001-01-NAV_SOURCE"), 1u);
  ASSERT_EQ(result.changes.holdings.size(), 1u);
  const HeldResources & held = result.changes.holdings.at("ORD-000001");
  EXPECT_EQ(held.amr_id, std::string("robot1"));
  ASSERT_EQ(held.station_ids.size(), 2u);
  EXPECT_EQ(held.station_ids[0], "STATION_A");
  EXPECT_EQ(held.station_ids[1], "STATION_B");
  ASSERT_EQ(result.changes.vehicles.size(), 1u);
  EXPECT_EQ(result.changes.vehicles.at("robot1").state, VehicleState::ASSIGNED);
}

TEST(Schedule, T03_SameHandle_OrderAppearsOnceWithFinalStateAndTwoEvents)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  // 订单在变更集里只有一份，是处理结束时的最终状态
  ASSERT_EQ(result.changes.orders.size(), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::TO_SOURCE);
  EXPECT_EQ(
    result.changes.orders.at("ORD-000001").active_op_id,
    std::string("ORD-000001-01-NAV_SOURCE"));
  EXPECT_EQ(result.changes.next_order_seq, 2);

  // 事件记录有两条，按发生顺序：T01 受理，T03 调度
  ASSERT_EQ(result.changes.events.size(), 2u);
  const EventRecord & accepted = result.changes.events[0];
  EXPECT_EQ(accepted.trigger, "OrderSubmitted");
  EXPECT_FALSE(accepted.from_state.has_value());
  EXPECT_EQ(accepted.to_state, OrderState::QUEUED);
  const EventRecord & dispatched = result.changes.events[1];
  EXPECT_EQ(dispatched.order_id, std::string("ORD-000001"));
  EXPECT_EQ(dispatched.trigger, "SchedulePoll");  // 04 I4 的触发源“调度”
  EXPECT_EQ(dispatched.from_state, OrderState::QUEUED);
  EXPECT_EQ(dispatched.to_state, OrderState::TO_SOURCE);
  EXPECT_FALSE(dispatched.trigger_op_id.has_value());
}

TEST(Schedule, T03_AfterT01InSameHandle_ReplyKeptAndT01RecordFirst)
{
  // Q26：轮询由 handle 在受理之后统一收尾。收尾不能改动原应答，
  // 原事件（T01）的记录在前，调度（T03）的记录在后
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  // 原应答保持受理
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);
  EXPECT_FALSE(result.program_error);

  // 记录顺序：T01 在前，T03 在后
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].trigger, "OrderSubmitted");
  EXPECT_FALSE(result.changes.events[0].from_state.has_value());
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::QUEUED);
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
  EXPECT_EQ(result.changes.events[1].from_state, OrderState::QUEUED);
  EXPECT_EQ(result.changes.events[1].to_state, OrderState::TO_SOURCE);
  ASSERT_NE(only_send_nav(result), nullptr);
}

TEST(Schedule, T03_AmrNotReady_StaysQueued)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * id : {"STATION_A", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "robot1");  // 在线但未就绪

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  expect_queued_not_dispatched(orchestrator, result, "ORD-000001");
}

TEST(Schedule, T03_AmrOffline_StaysQueued)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * id : {"STATION_A", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_ready(orchestrator, "robot1", true);  // 就绪但离线

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  expect_queued_not_dispatched(orchestrator, result, "ORD-000001");
}

TEST(Schedule, T03_SourceStationNotReady_StaysQueued)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * id : {"robot1", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "STATION_A");  // 取货站在线但未就绪

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  expect_queued_not_dispatched(orchestrator, result, "ORD-000001");
}

TEST(Schedule, T03_DestStationOffline_StaysQueued)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * id : {"robot1", "STATION_A", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_ready(orchestrator, "STATION_B", true);  // 放货站就绪但离线

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  expect_queued_not_dispatched(orchestrator, result, "ORD-000001");
}

TEST(Schedule, T03_NoVehicleRegistered_StaysQueued)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator, false);
  for (const char * id : {"STATION_A", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  expect_queued_not_dispatched(orchestrator, result, "ORD-000001");
}

TEST(Schedule, T03_HeadBlocked_LaterOrderNotDispatched)
{
  // 严格先进先出（04 第 6 节）：队头订单 A->B 因取货站 A 未就绪而拿不到资源，
  // 后面的订单 C->D 资源全空闲、车也可用，也不能越过它被分配
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * id : {"robot1", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "STATION_A");
  const HandleResult head =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  expect_queued_not_dispatched(orchestrator, head, "ORD-000001");

  const HandleResult later =
    handle_and_check(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));

  ASSERT_TRUE(later.reply.has_value());
  EXPECT_TRUE(later.reply->accepted);
  expect_queued_not_dispatched(orchestrator, later, "ORD-000002");
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_C").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_D").has_value());
}

TEST(Schedule, T03_OneAmr_SecondOrderWaits)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  const HandleResult second =
    handle_and_check(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));

  // 唯一的车被订单 1 占着，订单 2 只能排队，已分配的订单 1 不受影响
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  EXPECT_TRUE(second.commands.empty());
  EXPECT_TRUE(second.changes.operations.empty());
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);
  EXPECT_EQ(orchestrator.operations().size(), 1u);
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
}

TEST(Schedule, T03_DeviceBecomesReady_HeadDispatched)
{
  // 设备变为就绪后重新轮询（04 第 6 节）
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * id : {"robot1", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "STATION_A");
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);

  const HandleResult result = send_ready(orchestrator, "STATION_A", true);

  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);
  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, "ORD-000001-01-NAV_SOURCE");
  EXPECT_EQ(nav->target, "STATION_A");
  // 事件记录：设备事件本身，再加调度
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].trigger, "DeviceReadyChanged");
  EXPECT_FALSE(result.changes.events[0].order_id.has_value());
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::TO_SOURCE);
}

TEST(Schedule, T03_DeviceComesOnline_HeadDispatched)
{
  // 设备上线后重新轮询（04 第 6 节）
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * id : {"robot1", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_ready(orchestrator, "STATION_A", true);  // 就绪但离线
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);

  const HandleResult result = send_online(orchestrator, "STATION_A");

  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);
  ASSERT_NE(only_send_nav(result), nullptr);
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].trigger, "DeviceOnline");
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
}

TEST(Schedule, T03_AmrReconnectWithoutReady_StaysQueued)
{
  // 离线清除了就绪标志（04 第 2.1 节），重新上线但还没报告就绪的车不算可用（04 第 6 节）
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  DeviceOffline offline;
  offline.device_id = "robot1";
  handle_and_check(orchestrator, offline);
  send_online(orchestrator, "robot1");

  const HandleResult submitted =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  expect_queued_not_dispatched(orchestrator, submitted, "ORD-000001");

  const HandleResult result = send_ready(orchestrator, "robot1", true);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);
  EXPECT_NE(only_send_nav(result), nullptr);
}

TEST(Schedule, T03_StationReconnectWithoutReady_StaysQueued)
{
  // 同上，对象换成取货站：重新上线但还没报告就绪的工作站不算空闲
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  DeviceOffline offline;
  offline.device_id = "STATION_A";
  handle_and_check(orchestrator, offline);
  send_online(orchestrator, "STATION_A");

  const HandleResult submitted =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  expect_queued_not_dispatched(orchestrator, submitted, "ORD-000001");

  const HandleResult result = send_ready(orchestrator, "STATION_A", true);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);
  EXPECT_NE(only_send_nav(result), nullptr);
}

TEST(Schedule, T03_AmrReadyWhileOffline_DispatchedOnReconnect)
{
  // 离线期间的就绪报告照常记录；上线不改就绪标志，所以上线这一次就能分配
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  DeviceOffline offline;
  offline.device_id = "robot1";
  handle_and_check(orchestrator, offline);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);

  const HandleResult ready_result = send_ready(orchestrator, "robot1", true);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
  for (const Command & command : ready_result.commands) {
    EXPECT_FALSE(std::holds_alternative<SendNav>(command));  // 车还离线，不发导航
  }

  const HandleResult result = send_online(orchestrator, "robot1");
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);
  EXPECT_NE(only_send_nav(result), nullptr);
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].trigger, "DeviceOnline");
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
}

TEST(Schedule, T03_StationReadyWhileOffline_DispatchedOnReconnect)
{
  // 同上，对象换成取货站：离线期间的就绪报告照常记录，上线这一次就能分配
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  DeviceOffline offline;
  offline.device_id = "STATION_A";
  handle_and_check(orchestrator, offline);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);

  const HandleResult ready_result = send_ready(orchestrator, "STATION_A", true);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
  for (const Command & command : ready_result.commands) {
    EXPECT_FALSE(std::holds_alternative<SendNav>(command));  // 取货站还离线，不发导航
  }

  const HandleResult result = send_online(orchestrator, "STATION_A");
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);
  EXPECT_NE(only_send_nav(result), nullptr);
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].trigger, "DeviceOnline");
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
}

TEST(Schedule, T03_HeadUnblocked_HeadDispatchedNotLaterOrder)
{
  // 队头解除阻塞后，被分配的是队头（订单 1），不是后来的订单 2；
  // 唯一的车给了订单 1，订单 2 继续排队
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * id : {"robot1", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "STATION_A");
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));

  const HandleResult result = send_ready(orchestrator, "STATION_A", true);

  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, "ORD-000001-01-NAV_SOURCE");
  EXPECT_EQ(orchestrator.operations().size(), 1u);
}

TEST(Schedule, T03_TwoAmrs_PicksSmallestAvailableId)
{
  // 先登记 robot2 再登记 robot1：选车按编号，不按登记顺序
  Orchestrator orchestrator;
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  bring_up(orchestrator, "robot2");

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->amr_id, "robot1");
  EXPECT_EQ(
    find_vehicle_or_fail(orchestrator.resources(), "robot2").state,
    VehicleState::AVAILABLE);
}

TEST(Schedule, T03_TwoAmrs_SecondOrderGetsNextAmr)
{
  Orchestrator orchestrator;
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  bring_up(orchestrator, "robot2");
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  const HandleResult result =
    handle_and_check(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));

  const SendNav * nav = only_send_nav(result);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, "ORD-000002-01-NAV_SOURCE");
  EXPECT_EQ(nav->amr_id, "robot2");
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::TO_SOURCE);
}

TEST(Schedule, T02_ResubmitWhileToSource_ReturnsOriginalOrderIdNoCommand)
{
  // Q17 用例的执行中版本：订单已被调度（TO_SOURCE）时原样重发，
  // 按 T02 返回原订单号，不新建订单、不重新入队、不重新下发导航
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  const OrderSubmitted event = make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01");
  submit_accepted(orchestrator, event);
  const std::string before = describe_state(orchestrator);

  const HandleResult result = handle_and_check(orchestrator, event);

  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);
  EXPECT_TRUE(result.commands.empty());
  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.changes.vehicles.empty());
  EXPECT_FALSE(result.changes.next_order_seq.has_value());
  ASSERT_EQ(result.changes.events.size(), 1u);
  EXPECT_EQ(result.changes.events[0].from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(orchestrator.orders().size(), 1u);
  EXPECT_EQ(orchestrator.operations().size(), 1u);
  EXPECT_FALSE(result.program_error);  // T02 不是程序错误（Q26）
}

TEST(Schedule, T03_HeadStillBlocked_ExtraEventsDoNotDispatch)
{
  // 04 第 6 节（Q26）：每个事件处理完都会执行一次调度轮询。
  // 队头需要的车一直未就绪，设备离线、变为未就绪、未知设备这几个事件之后的轮询
  // 都分配不出订单：调用轮询不保证一定分配订单。
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  for (const char * id : {"STATION_A", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "robot1");  // 车辆未就绪，订单排队
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));

  DeviceOffline offline;
  offline.device_id = "STATION_C";
  DeviceOnline unknown;
  unknown.device_id = "NO_SUCH_DEVICE";
  const HandleResult results[] = {
    handle_and_check(orchestrator, offline), send_ready(orchestrator, "STATION_D", false),
    handle_and_check(orchestrator, unknown)};

  for (const HandleResult & result : results) {
    for (const Command & command : result.commands) {
      EXPECT_FALSE(std::holds_alternative<SendNav>(command));
    }
    EXPECT_TRUE(result.changes.orders.empty());
    EXPECT_TRUE(result.changes.operations.empty());
    EXPECT_TRUE(result.changes.holdings.empty());
  }
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
  EXPECT_TRUE(orchestrator.operations().empty());
}

TEST(DeviceStatus, E6_AssignedAmrOffline_OrderUnchanged)
{
  // E6：已分配给订单的车辆离线，订单状态和持有的资源都不变，只清除车辆的在线和就绪标志
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  const std::string orders_before = describe_state(orchestrator);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);

  DeviceOffline event;
  event.device_id = "robot1";
  const HandleResult result = handle_and_check(orchestrator, event);

  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  EXPECT_EQ(order->state, OrderState::TO_SOURCE);
  EXPECT_EQ(order->amr_id, std::string("robot1"));
  EXPECT_EQ(order->active_op_id, std::string("ORD-000001-01-NAV_SOURCE"));
  EXPECT_EQ(order->timer_generation, 1);
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));
  const auto vehicle = orchestrator.resources().find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->state, VehicleState::ASSIGNED);
  EXPECT_FALSE(vehicle->online);
  EXPECT_FALSE(vehicle->ready);
  EXPECT_FALSE(result.changes.vehicles.at("robot1").online);
  EXPECT_FALSE(result.changes.vehicles.at("robot1").ready);
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.commands.empty());
  EXPECT_NE(describe_state(orchestrator), orders_before);  // 只有车辆标志变了
}

// ---------- 程序自身错误的出口（Q26） ----------
//
// 正常输入走不到这些出口，所以用测试专用的友元 OrchestratorTestAccess，
// 在调用 handle 之前直接改内部状态，构造“内部不一致”（例如排队订单的操作序号为 0）。
// 这只是为了构造输入；生产代码里修改状态的仍然只有 handle（ADR-02）。
// 出错之后再处理事件，M1 没有规定行为（Q15），所以每个测试都让出错发生在改坏状态后的第一次 handle。

namespace
{

// 共同准备：STATION_A 到 STATION_D 上线并就绪，robot1 上线但未就绪，提交 A->B 得到排队中的
// ORD-000001。车辆未就绪，所以订单停在 QUEUED；之后让车辆就绪，队头就具备分配条件。
void setup_one_queued_order(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  for (const char * id : {"STATION_A", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "robot1");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
}

// 轮询自身出错的共同检查：置 program_error；最后一条事件记录是触发源为 SchedulePoll 的
// 错误记录（不关联订单、没有状态字段，原因里有 INTERNAL_ERROR 的文字）；
// 最后一条命令是含 SchedulePoll 的报警。
void expect_poll_error_recorded(const HandleResult & result)
{
  EXPECT_TRUE(result.program_error);
  ASSERT_FALSE(result.changes.events.empty());
  const EventRecord & record = result.changes.events.back();
  EXPECT_EQ(record.trigger, "SchedulePoll");
  EXPECT_FALSE(record.order_id.has_value());
  EXPECT_FALSE(record.from_state.has_value());
  EXPECT_FALSE(record.to_state.has_value());
  EXPECT_NE(
    record.reason.find(std::string(reply_reason_text(ReplyReason::INTERNAL_ERROR))),
    std::string::npos);
  ASSERT_FALSE(result.commands.empty());
  const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&result.commands.back());
  ASSERT_NE(alarm, nullptr);
  EXPECT_NE(alarm->reason.find("SchedulePoll"), std::string::npos);
}

}  // namespace

TEST(Schedule, T03_InternalErrorResult_ProgramErrorSetAndPollSkipped)
{
  Orchestrator orchestrator;
  setup_one_queued_order(orchestrator);
  // 不经 handle 直接让车辆就绪：否则就绪事件自己的收尾轮询会先把订单分配掉。
  // 此时队头完全具备分配条件，轮询如果被执行，订单一定会被分配出去。
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).set_device_ready("robot1", true),
    ResourceResult::OK);
  ASSERT_TRUE(orchestrator.resources().is_amr_available("robot1"));
  ASSERT_TRUE(orchestrator.resources().is_station_idle("STATION_A"));
  ASSERT_TRUE(orchestrator.resources().is_station_idle("STATION_B"));

  HandleResult result =
    OrchestratorTestAccess::make_internal_error_result("OrderSubmitted", "测试构造的程序错误");

  // make_internal_error_result 本身：置 program_error，拒绝应答，一条记录、一条报警
  EXPECT_TRUE(result.program_error);
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_FALSE(result.reply->accepted);
  EXPECT_FALSE(result.reply->order_id.has_value());
  EXPECT_EQ(result.reply->reason, ReplyReason::INTERNAL_ERROR);
  ASSERT_EQ(result.changes.events.size(), 1u);
  ASSERT_EQ(result.commands.size(), 1u);
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);

  // 收尾：program_error 为 true 时不轮询，结果和状态都不变
  const std::string before = describe_state(orchestrator);
  OrchestratorTestAccess::finish_handle(orchestrator, result);

  EXPECT_EQ(describe_state(orchestrator), before);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
  EXPECT_TRUE(orchestrator.operations().empty());
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
  EXPECT_EQ(result.changes.events.size(), 1u);  // 没有追加 T03 记录
  EXPECT_EQ(result.commands.size(), 1u);        // 没有 SendNav
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
  EXPECT_TRUE(result.program_error);
}

TEST(Schedule, T03_PollErrorOpIdFails_ProgramErrorRecordedAlarmedOrderUntouched)
{
  Orchestrator orchestrator;
  setup_one_queued_order(orchestrator);
  // 操作序号小于 1 时 make_op_id 返回空，轮询无法为这一单生成操作号
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").next_op_seq = 0;

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_ready("robot1", true));

  // 原事件（设备就绪）的记录在前，轮询的错误记录在后
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].trigger, "DeviceReadyChanged");
  expect_poll_error_recorded(result);
  EXPECT_EQ(result.commands.size(), 1u);  // 只有报警
  EXPECT_FALSE(result.reply.has_value());

  // 出错的那一单什么都没写
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  EXPECT_EQ(order->state, OrderState::QUEUED);
  EXPECT_FALSE(order->amr_id.has_value());
  EXPECT_FALSE(order->active_op_id.has_value());
  EXPECT_EQ(order->next_op_seq, 0);
  EXPECT_EQ(order->timer_generation, 0);
  EXPECT_TRUE(orchestrator.operations().empty());
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());

  // 原事件的变更保留：车辆的就绪标志已经改了
  ASSERT_EQ(result.changes.vehicles.count("robot1"), 1u);
  EXPECT_TRUE(result.changes.vehicles.at("robot1").ready);
}

TEST(Schedule, T03_PollErrorAcquireFails_NothingHeld)
{
  Orchestrator orchestrator;
  setup_one_queued_order(orchestrator);
  // 取货站等于放货站：“站点空闲”的检查能通过，但 try_acquire_all 会以参数非法拒绝，
  // 即检查通过后申请仍失败
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").dest_station = "STATION_A";

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_ready("robot1", true));

  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].trigger, "DeviceReadyChanged");
  expect_poll_error_recorded(result);
  EXPECT_EQ(result.commands.size(), 1u);  // 只有报警

  // 申请失败不留下半锁：订单、操作、三项资源都没有变化
  const auto order = orchestrator.find_order("ORD-000001");
  ASSERT_TRUE(order.has_value());
  EXPECT_EQ(order->state, OrderState::QUEUED);
  EXPECT_FALSE(order->amr_id.has_value());
  EXPECT_FALSE(order->active_op_id.has_value());
  EXPECT_EQ(order->next_op_seq, 1);
  EXPECT_EQ(order->timer_generation, 0);
  EXPECT_TRUE(orchestrator.operations().empty());
  const HeldResources held = orchestrator.resources().held_by("ORD-000001");
  EXPECT_FALSE(held.amr_id.has_value());
  EXPECT_TRUE(held.station_ids.empty());
  EXPECT_EQ(
    find_vehicle_or_fail(orchestrator.resources(), "robot1").state,
    VehicleState::AVAILABLE);
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_A").has_value());
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.operations.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
}

TEST(Schedule, T03_PollErrorAfterT01_ReplyAndT01ChangesKept)
{
  Orchestrator orchestrator;
  setup_one_queued_order(orchestrator);
  // 让队头 ORD-000001 出错：操作序号为 0。车辆直接设为就绪，不经 handle，
  // 这样下面的提交就是改坏状态之后的第一次 handle
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").next_op_seq = 0;
  ASSERT_EQ(
    OrchestratorTestAccess::resources(orchestrator).set_device_ready("robot1", true),
    ResourceResult::OK);

  const HandleResult result = handle_exempt_after_fault_injection(
    orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));

  // 原应答保持受理
  ASSERT_TRUE(result.reply.has_value());
  EXPECT_TRUE(result.reply->accepted);
  EXPECT_EQ(result.reply->order_id, std::string("ORD-000002"));
  EXPECT_EQ(result.reply->reason, ReplyReason::NONE);

  // T01 的记录在前，轮询的错误记录在后
  ASSERT_EQ(result.changes.events.size(), 2u);
  EXPECT_EQ(result.changes.events[0].trigger, "OrderSubmitted");
  EXPECT_EQ(result.changes.events[0].order_id, std::string("ORD-000002"));
  EXPECT_FALSE(result.changes.events[0].from_state.has_value());
  EXPECT_EQ(result.changes.events[0].to_state, OrderState::QUEUED);
  expect_poll_error_recorded(result);
  EXPECT_EQ(result.commands.size(), 1u);  // 只有报警

  // T01 的变更保留：只有新订单，序号已推进
  ASSERT_EQ(result.changes.orders.size(), 1u);
  EXPECT_EQ(result.changes.orders.count("ORD-000002"), 1u);
  EXPECT_EQ(result.changes.next_order_seq, 3);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);

  // 出错的队头没有被改动
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").next_op_seq, 0);
}

TEST(Schedule, T03_PollErrorOnSecondOrder_FirstDispatchKept)
{
  // 两台车：队头 ORD-000001 能分配，第二单 ORD-000002 在同一次轮询里出错
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  for (const char * id : {"robot1", "robot2", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "STATION_A");  // 取货站 A 未就绪，两单都排队
  submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::QUEUED);
  ASSERT_EQ(find_order_or_fail(orchestrator, "ORD-000002").state, OrderState::QUEUED);
  OrchestratorTestAccess::order(orchestrator, "ORD-000002").next_op_seq = 0;

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_ready("STATION_A", true));

  // 事件记录依次是：原事件、ORD-000001 的 T03、轮询的错误记录
  ASSERT_EQ(result.changes.events.size(), 3u);
  EXPECT_EQ(result.changes.events[0].trigger, "DeviceReadyChanged");
  EXPECT_EQ(result.changes.events[1].trigger, "SchedulePoll");
  EXPECT_EQ(result.changes.events[1].order_id, std::string("ORD-000001"));
  EXPECT_EQ(result.changes.events[1].to_state, OrderState::TO_SOURCE);
  expect_poll_error_recorded(result);

  // 命令：先是 ORD-000001 的导航，最后是报警
  ASSERT_EQ(result.commands.size(), 2u);
  const SendNav * nav = std::get_if<SendNav>(&result.commands[0]);
  ASSERT_NE(nav, nullptr);
  EXPECT_EQ(nav->op_id, "ORD-000001-01-NAV_SOURCE");
  EXPECT_EQ(nav->amr_id, "robot1");
  EXPECT_EQ(nav->target, "STATION_A");

  // 已完成的分配保留：变更集里只有 ORD-000001 的订单、操作、持有资源
  ASSERT_EQ(result.changes.orders.size(), 1u);
  EXPECT_EQ(result.changes.orders.at("ORD-000001").state, OrderState::TO_SOURCE);
  ASSERT_EQ(result.changes.operations.size(), 1u);
  EXPECT_EQ(result.changes.operations.count("ORD-000001-01-NAV_SOURCE"), 1u);
  ASSERT_EQ(result.changes.holdings.size(), 1u);
  EXPECT_EQ(result.changes.holdings.count("ORD-000001"), 1u);
  EXPECT_EQ(find_order_or_fail(orchestrator, "ORD-000001").state, OrderState::TO_SOURCE);
  EXPECT_EQ(orchestrator.resources().owner_of_amr("robot1"), std::string("ORD-000001"));

  // 出错的那一单什么都没写
  const auto second = orchestrator.find_order("ORD-000002");
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->state, OrderState::QUEUED);
  EXPECT_FALSE(second->amr_id.has_value());
  EXPECT_FALSE(second->active_op_id.has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot2").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_C").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_D").has_value());
}

TEST(Schedule, T03_PollErrorOnHead_LaterOrderNotDispatched)
{
  // 队头出错后停止本次轮询：后面的订单需要的车和站都空着，也不能被越过队头分配出去
  Orchestrator orchestrator;
  setup_one_queued_order(orchestrator);
  submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));
  OrchestratorTestAccess::order(orchestrator, "ORD-000001").next_op_seq = 0;

  const HandleResult result =
    handle_exempt_after_fault_injection(orchestrator, make_ready("robot1", true));

  expect_poll_error_recorded(result);
  ASSERT_EQ(result.changes.events.size(), 2u);  // 原事件 + 一条错误记录，没有 T03 记录
  ASSERT_EQ(result.commands.size(), 1u);        // 只有报警，没有 SendNav
  EXPECT_NE(std::get_if<RaiseAlarm>(&result.commands[0]), nullptr);

  const auto later = orchestrator.find_order("ORD-000002");
  ASSERT_TRUE(later.has_value());
  EXPECT_EQ(later->state, OrderState::QUEUED);
  EXPECT_FALSE(later->amr_id.has_value());
  EXPECT_FALSE(later->active_op_id.has_value());
  EXPECT_TRUE(orchestrator.operations().empty());
  EXPECT_FALSE(orchestrator.resources().owner_of_amr("robot1").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_C").has_value());
  EXPECT_FALSE(orchestrator.resources().owner_of_station("STATION_D").has_value());
  EXPECT_TRUE(result.changes.orders.empty());
  EXPECT_TRUE(result.changes.holdings.empty());
}

// ---------- 测试辅助函数 describe_state 的自检 ----------

TEST(TestSupport, StateDescription_ChangesWhenDeviceAdded)
{
  // 确认各测试中“状态描述前后相等”的检查不是空话：状态真的变了，描述就会不同
  Orchestrator orchestrator;
  ASSERT_EQ(orchestrator.add_vehicle("robot1"), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_A", StationRole{true, false}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_B", StationRole{false, true}), ResourceResult::OK);
  const std::string before = describe_state(orchestrator);
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  EXPECT_NE(describe_state(orchestrator), before);
}

namespace
{

// 布置：ORD-000001 已被调度，01 导航失败（T06，等待重试），所以 01 带终结结果 FAILED；
// ORD-000002 排队中，还没有车辆和操作。
void setup_state_with_terminal_result(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    "ORD-000001");
  NavFinished failed;
  failed.op_id = "ORD-000001-01-NAV_SOURCE";
  failed.result = NavResult::FAILED;
  handle_and_check(orchestrator, failed);
  const auto operation = orchestrator.find_operation("ORD-000001-01-NAV_SOURCE");
  ASSERT_TRUE(operation.has_value());
  ASSERT_EQ(operation->terminal_result, TerminalResult::FAILED);
  // 订单 2 要等车，仍在排队：amr_id、active_op_id、last_error 都没有值
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  const auto queued = orchestrator.find_order("ORD-000002");
  ASSERT_TRUE(queued.has_value());
  ASSERT_EQ(queued->state, OrderState::QUEUED);
  ASSERT_FALSE(queued->amr_id.has_value());
}

// 每个子情形用新的 Orchestrator，只改一个字段，描述必须变化。
void expect_description_changes(
  const std::string & field, const std::function<void(Orchestrator &)> & change)
{
  SCOPED_TRACE(field);
  Orchestrator orchestrator;
  setup_state_with_terminal_result(orchestrator);
  if (::testing::Test::HasFatalFailure()) {
    return;
  }
  const std::string before = describe_state(orchestrator);
  change(orchestrator);
  EXPECT_NE(describe_state(orchestrator), before);
}

using OptionalText = std::optional<std::string>;

// 同一个 optional 字段分别是“无值”、字符串 "-"、字符串 "null"，三份描述必须两两不同。
void expect_no_value_distinct_from_strings(
  const std::string & field,
  const std::function<void(Orchestrator &, const OptionalText &)> & set_field)
{
  SCOPED_TRACE(field);
  Orchestrator orchestrator;
  setup_state_with_terminal_result(orchestrator);
  if (::testing::Test::HasFatalFailure()) {
    return;
  }
  set_field(orchestrator, std::nullopt);
  const std::string no_value = describe_state(orchestrator);
  set_field(orchestrator, std::string("-"));
  const std::string dash = describe_state(orchestrator);
  set_field(orchestrator, std::string("null"));
  const std::string null_text = describe_state(orchestrator);
  EXPECT_NE(no_value, dash);
  EXPECT_NE(no_value, null_text);
  EXPECT_NE(dash, null_text);
}

}  // namespace

TEST(TestSupport, StateDescription_ChangesWhenOrderFieldChanges)
{
  expect_description_changes(
    "order_id", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").order_id = "ORD-000009";
    });
  expect_description_changes(
    "client_request_id", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").client_request_id = "req-9";
    });
  expect_description_changes(
    "source_station", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").source_station = "STATION_C";
    });
  expect_description_changes(
    "dest_station", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").dest_station = "STATION_D";
    });
  expect_description_changes(
    "cargo_id", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").cargo_id = "CARGO-09";
    });
  expect_description_changes(
    "state", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").state = OrderState::LOADING;
    });
  expect_description_changes(
    "cargo_location", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").cargo_location = CargoLocation::AMR;
    });
  expect_description_changes(
    "amr_id", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").amr_id = std::string("robot9");
    });
  expect_description_changes(
    "active_op_id", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").active_op_id = std::string("ORD-000001-09");
    });
  expect_description_changes(
    "current_round", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").current_round = 2;
    });
  expect_description_changes(
    "next_op_seq", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").next_op_seq = 9;
    });
  expect_description_changes(
    "timer_generation", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").timer_generation = 9;
    });
  expect_description_changes(
    "last_error", [](Orchestrator & o) {
      OrchestratorTestAccess::order(o, "ORD-000001").last_error = std::string("x");
    });
  expect_description_changes(
    "订单表以外：下一个订单序号", [](Orchestrator & o) {
      OrchestratorTestAccess::set_next_order_seq(o, 9);
    });
}

TEST(TestSupport, StateDescription_ChangesWhenOperationFieldChanges)
{
  const std::string op_id = "ORD-000001-01-NAV_SOURCE";
  expect_description_changes(
    "op_id", [&](Orchestrator & o) {
      OrchestratorTestAccess::operation(o, op_id).op_id = "ORD-000001-09-NAV_SOURCE";
    });
  expect_description_changes(
    "order_id", [&](Orchestrator & o) {
      OrchestratorTestAccess::operation(o, op_id).order_id = "ORD-000002";
    });
  expect_description_changes(
    "device_id", [&](Orchestrator & o) {
      OrchestratorTestAccess::operation(o, op_id).device_id = "robot9";
    });
  expect_description_changes(
    "op_type", [&](Orchestrator & o) {
      OrchestratorTestAccess::operation(o, op_id).op_type = OpType::LOAD;
    });
  expect_description_changes(
    "round", [&](Orchestrator & o) {
      OrchestratorTestAccess::operation(o, op_id).round = 2;
    });
  expect_description_changes(
    "attempt", [&](Orchestrator & o) {
      OrchestratorTestAccess::operation(o, op_id).attempt = 2;
    });
  expect_description_changes(
    "status", [&](Orchestrator & o) {
      OrchestratorTestAccess::operation(o, op_id).status = OperationStatus::ABANDONED;
    });
  expect_description_changes(
    "terminal_result 改为另一个值", [&](Orchestrator & o) {
      OrchestratorTestAccess::operation(o, op_id).terminal_result = TerminalResult::REJECTED;
    });
  expect_description_changes(
    "terminal_result 改为无值", [&](Orchestrator & o) {
      OrchestratorTestAccess::operation(o, op_id).terminal_result = std::nullopt;
    });
}

TEST(TestSupport, StateDescription_ChangesWhenVehicleOrStationChanges)
{
  expect_description_changes(
    "车辆 online", [](Orchestrator & o) {
      // 离线会清除就绪标志，事后恢复为变更前的值，保证只改 online 一个字段
      const auto before = o.resources().find_vehicle("robot1");
      ASSERT_TRUE(before.has_value());
      ASSERT_EQ(
        OrchestratorTestAccess::resources(o).set_device_online("robot1", false),
        ResourceResult::OK);
      ASSERT_EQ(
        OrchestratorTestAccess::resources(o).set_device_ready("robot1", before->ready),
        ResourceResult::OK);
    });
  expect_description_changes(
    "车辆 ready", [](Orchestrator & o) {
      ASSERT_EQ(
        OrchestratorTestAccess::resources(o).set_device_ready("robot1", false),
        ResourceResult::OK);
    });
  expect_description_changes(
    "车辆的持有者和状态", [](Orchestrator & o) {
      ASSERT_FALSE(
        OrchestratorTestAccess::resources(o).release_all("ORD-000001").station_ids
        .empty());
    });
  expect_description_changes(
    "车辆隔离及记下的操作号", [](Orchestrator & o) {
      ASSERT_EQ(
        OrchestratorTestAccess::resources(o).quarantine_amr(
          "ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE"),
        ResourceResult::OK);
    });
  expect_description_changes(
    "工作站 online", [](Orchestrator & o) {
      // 同上：恢复就绪标志，只改 online
      const auto before = o.resources().find_station("STATION_C");
      ASSERT_TRUE(before.has_value());
      ASSERT_EQ(
        OrchestratorTestAccess::resources(o).set_device_online("STATION_C", false),
        ResourceResult::OK);
      ASSERT_EQ(
        OrchestratorTestAccess::resources(o).set_device_ready("STATION_C", before->ready),
        ResourceResult::OK);
    });
  expect_description_changes(
    "工作站 ready", [](Orchestrator & o) {
      ASSERT_EQ(
        OrchestratorTestAccess::resources(o).set_device_ready("STATION_C", false),
        ResourceResult::OK);
    });
  expect_description_changes(
    "工作站的持有者", [](Orchestrator & o) {
      ASSERT_EQ(
        OrchestratorTestAccess::resources(o).release_station("ORD-000001", "STATION_A"),
        ResourceResult::OK);
    });
  expect_description_changes(
    "新增工作站（角色）", [](Orchestrator & o) {
      ASSERT_EQ(o.add_station("STATION_E", StationRole{true, true}), ResourceResult::OK);
    });
}

TEST(TestSupport, StateDescription_ChangesWhenParamsChange)
{
  // 参数只能在处理第一个事件之前设置，所以不用上面的布置
  Orchestrator orchestrator;
  const std::string before = describe_state(orchestrator);
  CoreParams params;
  params.cancel_timeout_sec = 99;
  ASSERT_TRUE(orchestrator.configure(params));
  EXPECT_NE(describe_state(orchestrator), before);
}

TEST(TestSupport, StateDescription_DistinguishesNoValueFromDashString)
{
  expect_no_value_distinct_from_strings(
    "last_error", [](Orchestrator & o, const OptionalText & value) {
      OrchestratorTestAccess::order(o, "ORD-000001").last_error = value;
    });
  expect_no_value_distinct_from_strings(
    "排队订单的 active_op_id", [](Orchestrator & o, const OptionalText & value) {
      OrchestratorTestAccess::order(o, "ORD-000002").active_op_id = value;
    });
  expect_no_value_distinct_from_strings(
    "amr_id", [](Orchestrator & o, const OptionalText & value) {
      OrchestratorTestAccess::order(o, "ORD-000001").amr_id = value;
    });
  expect_no_value_distinct_from_strings(
    "active_op_id", [](Orchestrator & o, const OptionalText & value) {
      OrchestratorTestAccess::order(o, "ORD-000001").active_op_id = value;
    });
  expect_no_value_distinct_from_strings(
    "排队订单的 amr_id（原本无值）", [](Orchestrator & o, const OptionalText & value) {
      OrchestratorTestAccess::order(o, "ORD-000002").amr_id = value;
    });
}
