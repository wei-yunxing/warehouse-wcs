// Orchestrator 的测试（任务 1.5 批次一）：登记、终态判断、结果类型、
// 以及“尚未实现”事件的处理——既不静默丢弃，也不改任何状态。
// 批次二、三和任务 1.6 会把“尚未实现”的测试逐个换成真实处理的测试。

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
    ReplyReason::ORDER_SEQ_EXHAUSTED, ReplyReason::NOT_IMPLEMENTED_YET};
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

// ---------- “尚未实现”的事件 ----------
//
// 批次一里十种事件全部走“尚未实现”处理。每个测试检查两件事：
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

TEST_F(Skeleton, NotYetHandled_OrderSubmitted_RejectedAlarmedNoStateChange)
{
  OrderSubmitted event;
  event.client_request_id = "req-1";
  event.source_station = "STATION_A";
  event.dest_station = "STATION_B";
  event.cargo_id = "CARGO-01";
  run_and_expect_unhandled(event, "OrderSubmitted", std::nullopt, true);
  EXPECT_TRUE(orchestrator_.orders().empty());  // 没有悄悄建订单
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

TEST_F(Skeleton, NotYetHandled_DeviceOnline_AlarmedFlagsUnchanged)
{
  DeviceOnline event;
  event.device_id = "robot1";
  run_and_expect_unhandled(event, "DeviceOnline", std::nullopt, false);
  // 批次三才处理设备事件：现在车辆必须仍是离线（不能悄悄改标志）
  EXPECT_FALSE(orchestrator_.resources().find_vehicle("robot1")->online);
}

TEST_F(Skeleton, NotYetHandled_DeviceOffline_AlarmedFlagsUnchanged)
{
  DeviceOffline event;
  event.device_id = "STATION_A";
  run_and_expect_unhandled(event, "DeviceOffline", std::nullopt, false);
}

TEST_F(Skeleton, NotYetHandled_DeviceReadyChanged_AlarmedFlagsUnchanged)
{
  DeviceReadyChanged event;
  event.device_id = "robot1";
  event.ready = true;
  run_and_expect_unhandled(event, "DeviceReadyChanged", std::nullopt, false);
  EXPECT_FALSE(orchestrator_.resources().find_vehicle("robot1")->ready);
}
