// 对外取值对照表的测试（05 第 1.3 节）。期望值照 05 逐个写出，不从枚举推导。

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_server/public_codes.hpp"

using wcs::core::CargoLocation;
using wcs::core::OperationStatus;
using wcs::core::OrderState;
using wcs::core::ReplyReason;
using wcs::core::VehicleState;
using wcs::server::cargo_location_name;
using wcs::server::CargoInput;
using wcs::server::operation_status_name;
using wcs::server::order_state_name;
using wcs::server::public_reason_code;
using wcs::server::to_cargo_location;
using wcs::server::vehicle_state_name;

TEST(ReasonCode, EachKernelReason_MatchesTable)
{
  // 按内核枚举的声明顺序排列，下面据此核对没有漏掉任何一个取值。
  const std::vector<std::pair<ReplyReason, std::string>> table = {
    {ReplyReason::NONE, "NONE"},
    {ReplyReason::A3_EMPTY_FIELD, "A3_EMPTY_FIELD"},
    {ReplyReason::A5_REQUEST_ID_CONFLICT, "A5_REQUEST_ID_CONFLICT"},
    {ReplyReason::A1_SOURCE_NOT_CONFIGURED, "A1_SOURCE_NOT_CONFIGURED"},
    {ReplyReason::A1_SOURCE_CANNOT_LOAD, "A1_SOURCE_CANNOT_LOAD"},
    {ReplyReason::A1_DEST_NOT_CONFIGURED, "A1_DEST_NOT_CONFIGURED"},
    {ReplyReason::A1_DEST_CANNOT_UNLOAD, "A1_DEST_CANNOT_UNLOAD"},
    {ReplyReason::A2_SAME_STATION, "A2_SAME_STATION"},
    {ReplyReason::A4_CARGO_HAS_ACTIVE_ORDER, "A4_CARGO_HAS_ACTIVE_ORDER"},
    {ReplyReason::ORDER_SEQ_EXHAUSTED, "ORDER_SEQ_EXHAUSTED"},
    {ReplyReason::ORDER_NOT_FOUND, "ORDER_NOT_FOUND"},
    {ReplyReason::ORDER_ALREADY_ENDED, "ORDER_ALREADY_ENDED"},
    {ReplyReason::T29_CANCEL_IN_PROGRESS, "T29_CANCEL_IN_PROGRESS"},
    {ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE, "T23_CANCEL_NOT_ALLOWED_IN_STATE"},
    {ReplyReason::AMR_NOT_FOUND, "AMR_NOT_FOUND"},
    {ReplyReason::AMR_NOT_QUARANTINED, "AMR_NOT_QUARANTINED"},
    {ReplyReason::QUARANTINE_OP_MISMATCH, "QUARANTINE_OP_MISMATCH"},
    {ReplyReason::INVALID_CARGO_LOCATION, "INVALID_CARGO_LOCATION"},
    {ReplyReason::NOT_AWAITING_RECONCILIATION, "NOT_AWAITING_RECONCILIATION"},
    {ReplyReason::T26_DEVICE_NOT_STOPPED, "T26_DEVICE_NOT_STOPPED"},
    {ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED, "T26_CARGO_LOCATION_UNSPECIFIED"},
    {ReplyReason::T26_ABORT_NOT_AT_SOURCE, "T26_ABORT_NOT_AT_SOURCE"},
    {ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD, "T26_CARGO_CONFLICTS_WITH_RECORD"},
    {ReplyReason::T26_ACTIVE_OP_MISMATCH, "T26_ACTIVE_OP_MISMATCH"}};
  // INTERNAL_ERROR 是最后一个取值，它前面的都要在表中。
  ASSERT_EQ(table.size(), static_cast<std::size_t>(ReplyReason::INTERNAL_ERROR));
  for (std::size_t index = 0; index < table.size(); ++index) {
    const auto & [reason, code] = table.at(index);
    SCOPED_TRACE(code);
    EXPECT_EQ(static_cast<std::size_t>(reason), index);
    EXPECT_EQ(public_reason_code(reason), code);
  }
}

TEST(ReasonCode, InternalError_HasNoPublicCode)
{
  EXPECT_EQ(public_reason_code(ReplyReason::INTERNAL_ERROR), std::nullopt);
}

TEST(ReasonCode, UndefinedValues_HaveNoPublicCode)
{
  for (const int value : {-1, static_cast<int>(ReplyReason::INTERNAL_ERROR) + 1, 99}) {
    EXPECT_EQ(public_reason_code(static_cast<ReplyReason>(value)), std::nullopt) << value;
  }
}

TEST(OrderStateName, EachState_MatchesSpec)
{
  const std::vector<std::pair<OrderState, std::string>> table = {
    {OrderState::QUEUED, "QUEUED"},
    {OrderState::TO_SOURCE, "TO_SOURCE"},
    {OrderState::LOADING, "LOADING"},
    {OrderState::TO_DEST, "TO_DEST"},
    {OrderState::UNLOADING, "UNLOADING"},
    {OrderState::CANCELING, "CANCELING"},
    {OrderState::NEEDS_RECONCILIATION, "NEEDS_RECONCILIATION"},
    {OrderState::COMPLETED, "COMPLETED"},
    {OrderState::FAILED, "FAILED"},
    {OrderState::CANCELED, "CANCELED"}};
  for (const auto & [state, name] : table) {
    EXPECT_EQ(order_state_name(state), name);
  }
  EXPECT_EQ(order_state_name(static_cast<OrderState>(99)), std::nullopt);
}

TEST(VehicleStateName, EachState_MatchesSpec)
{
  EXPECT_EQ(vehicle_state_name(VehicleState::AVAILABLE), "AVAILABLE");
  EXPECT_EQ(vehicle_state_name(VehicleState::ASSIGNED), "ASSIGNED");
  EXPECT_EQ(vehicle_state_name(VehicleState::QUARANTINED), "QUARANTINED");
  EXPECT_EQ(vehicle_state_name(static_cast<VehicleState>(99)), std::nullopt);
}

TEST(CargoLocationName, EachLocation_MatchesSpec)
{
  EXPECT_EQ(cargo_location_name(CargoLocation::SOURCE), "SOURCE");
  EXPECT_EQ(cargo_location_name(CargoLocation::AMR), "AMR");
  EXPECT_EQ(cargo_location_name(CargoLocation::DEST), "DEST");
  EXPECT_EQ(cargo_location_name(CargoLocation::UNKNOWN), "UNKNOWN");
  EXPECT_EQ(cargo_location_name(static_cast<CargoLocation>(99)), std::nullopt);
}

TEST(OperationStatusName, EachStatus_MatchesSpec)
{
  EXPECT_EQ(operation_status_name(OperationStatus::ISSUED), "ISSUED");
  EXPECT_EQ(operation_status_name(OperationStatus::SUCCEEDED), "SUCCEEDED");
  EXPECT_EQ(operation_status_name(OperationStatus::FAILED), "FAILED");
  EXPECT_EQ(operation_status_name(OperationStatus::CANCELED), "CANCELED");
  EXPECT_EQ(operation_status_name(OperationStatus::UNDETERMINED), "UNDETERMINED");
  EXPECT_EQ(operation_status_name(OperationStatus::ABANDONED), "ABANDONED");
  EXPECT_EQ(operation_status_name(static_cast<OperationStatus>(99)), std::nullopt);
}

TEST(CargoInput, DefinedValues_MapToKernelLocation)
{
  EXPECT_EQ(static_cast<int>(CargoInput::AT_SOURCE), 1);
  EXPECT_EQ(static_cast<int>(CargoInput::ON_AMR), 2);
  EXPECT_EQ(static_cast<int>(CargoInput::AT_DEST), 3);
  EXPECT_EQ(to_cargo_location(1), CargoLocation::SOURCE);
  EXPECT_EQ(to_cargo_location(2), CargoLocation::AMR);
  EXPECT_EQ(to_cargo_location(3), CargoLocation::DEST);
}

TEST(CargoInput, UndefinedValues_MapToUnknown)
{
  EXPECT_EQ(to_cargo_location(0), CargoLocation::UNKNOWN);
  for (int value = 4; value <= 255; ++value) {
    EXPECT_EQ(to_cargo_location(static_cast<std::uint8_t>(value)), CargoLocation::UNKNOWN) <<
      value;
  }
}
