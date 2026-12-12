// 领域类型的测试：枚举辅助函数、结果码的数值、结构体默认值、事件与命令的 variant。

#include <gtest/gtest.h>

#include <string>
#include <variant>

#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/models.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace
{

// 对 Event 的每一种类型都写一个重载。少写一个，std::visit 在编译期就会报错，
// 这正是用 variant 的目的（09 第 2.3 节）。
struct EventName
{
  std::string operator()(const OrderSubmitted &) const {return "OrderSubmitted";}
  std::string operator()(const CancelRequested &) const {return "CancelRequested";}
  std::string operator()(const ResolveRequested &) const {return "ResolveRequested";}
  std::string operator()(const ReleaseAmrRequested &) const {return "ReleaseAmrRequested";}
  std::string operator()(const NavFinished &) const {return "NavFinished";}
  std::string operator()(const StationFinished &) const {return "StationFinished";}
  std::string operator()(const TimerFired &) const {return "TimerFired";}
  std::string operator()(const DeviceOnline &) const {return "DeviceOnline";}
  std::string operator()(const DeviceOffline &) const {return "DeviceOffline";}
  std::string operator()(const DeviceReadyChanged &) const {return "DeviceReadyChanged";}
};

struct CommandName
{
  std::string operator()(const SendNav &) const {return "SendNav";}
  std::string operator()(const CancelNav &) const {return "CancelNav";}
  std::string operator()(const SendStationOp &) const {return "SendStationOp";}
  std::string operator()(const StartTimer &) const {return "StartTimer";}
  std::string operator()(const CancelTimer &) const {return "CancelTimer";}
  std::string operator()(const RaiseAlarm &) const {return "RaiseAlarm";}
};

}  // namespace

// ---------- 枚举辅助函数 ----------

TEST(OpTypeName, Normal_FourTypes_ReturnSpecNames)
{
  EXPECT_EQ(op_type_name(OpType::NAV_SOURCE), "NAV_SOURCE");
  EXPECT_EQ(op_type_name(OpType::LOAD), "LOAD");
  EXPECT_EQ(op_type_name(OpType::NAV_DEST), "NAV_DEST");
  EXPECT_EQ(op_type_name(OpType::UNLOAD), "UNLOAD");
}

TEST(OpTypeName, Invalid_OutOfRangeValue_ReturnsEmpty)
{
  EXPECT_FALSE(op_type_name(static_cast<OpType>(99)).has_value());
}

// ---------- 结果码的数值 ----------

TEST(StationResultCode, Normal_NamedCodes_MatchStationOperationValues)
{
  // 期望值按 05 StationOperation 的常量独立写出：驱动把动作结果中的 code 原样转换为枚举，
  // 数值一旦不同，设备报的“失败”就会被认成别的结果
  EXPECT_EQ(static_cast<int>(StationResultCode::SUCCEEDED), 0);
  EXPECT_EQ(static_cast<int>(StationResultCode::REJECTED), 1);
  EXPECT_EQ(static_cast<int>(StationResultCode::FAILED), 2);
  EXPECT_EQ(static_cast<int>(StationResultCode::FAULT), 3);
}

// ---------- 结构体默认值 ----------

TEST(Operation, Normal_NewOperation_HasNoTerminalResult)
{
  // E2：还没有接受过终结结果时必须为空，不能用某个枚举值代替“没有”
  const Operation operation;
  EXPECT_FALSE(operation.terminal_result.has_value());
  EXPECT_EQ(operation.status, OperationStatus::ISSUED);
}

TEST(Operation, Normal_TerminalResultCanBeSet_KeepsValue)
{
  Operation operation;
  operation.terminal_result = TerminalResult::FAULT;
  ASSERT_TRUE(operation.terminal_result.has_value());
  EXPECT_EQ(operation.terminal_result.value(), TerminalResult::FAULT);
}

TEST(Order, Normal_NewOrder_StartsQueuedAtRoundOne)
{
  const Order order;
  EXPECT_EQ(order.state, OrderState::QUEUED);
  EXPECT_EQ(order.cargo_location, CargoLocation::SOURCE);
  EXPECT_EQ(order.current_round, 1);   // 04 第 1.2 节：从第 1 轮开始
  EXPECT_EQ(order.next_op_seq, 1);     // 04 第 1.1 节：操作序号从 1 开始
  EXPECT_FALSE(order.amr_id.has_value());
  EXPECT_FALSE(order.active_op_id.has_value());
}

TEST(Vehicle, Normal_NewVehicle_AvailableButNotOnlineNorReady)
{
  const Vehicle vehicle;
  EXPECT_EQ(vehicle.state, VehicleState::AVAILABLE);
  EXPECT_FALSE(vehicle.online);
  EXPECT_FALSE(vehicle.ready);
  EXPECT_FALSE(vehicle.quarantine_op_id.has_value());
}

// ---------- 事件与命令 ----------

TEST(Event, Normal_EveryEventType_VisitedByItsOwnOverload)
{
  EXPECT_EQ(std::visit(EventName{}, Event{OrderSubmitted{}}), "OrderSubmitted");
  EXPECT_EQ(std::visit(EventName{}, Event{CancelRequested{}}), "CancelRequested");
  EXPECT_EQ(std::visit(EventName{}, Event{ResolveRequested{}}), "ResolveRequested");
  EXPECT_EQ(std::visit(EventName{}, Event{ReleaseAmrRequested{}}), "ReleaseAmrRequested");
  EXPECT_EQ(std::visit(EventName{}, Event{NavFinished{}}), "NavFinished");
  EXPECT_EQ(std::visit(EventName{}, Event{StationFinished{}}), "StationFinished");
  EXPECT_EQ(std::visit(EventName{}, Event{TimerFired{}}), "TimerFired");
  EXPECT_EQ(std::visit(EventName{}, Event{DeviceOnline{}}), "DeviceOnline");
  EXPECT_EQ(std::visit(EventName{}, Event{DeviceOffline{}}), "DeviceOffline");
  EXPECT_EQ(std::visit(EventName{}, Event{DeviceReadyChanged{}}), "DeviceReadyChanged");
}

TEST(Event, Normal_EventHoldsItsFields_ReadableAfterGet)
{
  OrderSubmitted submitted;
  submitted.client_request_id = "req-1";
  submitted.source_station = "STATION_A";
  submitted.dest_station = "STATION_B";
  submitted.cargo_id = "CARGO-01";
  const Event event = submitted;

  ASSERT_TRUE(std::holds_alternative<OrderSubmitted>(event));
  EXPECT_EQ(std::get<OrderSubmitted>(event).source_station, "STATION_A");
}

TEST(Event, Boundary_ResolveRequestedDefaults_DoNotConfirmDeviceStopped)
{
  // T26：未明确确认设备已停止时按“未确认”处理，所以默认值必须是 false
  const ResolveRequested request;
  EXPECT_FALSE(request.device_stopped);
  EXPECT_FALSE(request.abort);
}

TEST(Command, Normal_EveryCommandType_VisitedByItsOwnOverload)
{
  EXPECT_EQ(std::visit(CommandName{}, Command{SendNav{}}), "SendNav");
  EXPECT_EQ(std::visit(CommandName{}, Command{CancelNav{}}), "CancelNav");
  EXPECT_EQ(std::visit(CommandName{}, Command{SendStationOp{}}), "SendStationOp");
  EXPECT_EQ(std::visit(CommandName{}, Command{StartTimer{}}), "StartTimer");
  EXPECT_EQ(std::visit(CommandName{}, Command{CancelTimer{}}), "CancelTimer");
  EXPECT_EQ(std::visit(CommandName{}, Command{RaiseAlarm{}}), "RaiseAlarm");
}
