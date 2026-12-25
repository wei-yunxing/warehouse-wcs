// 对外取值对照表的实现。
// 各个 switch 都不写 default：内核新增取值后，编译器会提示这里漏了（09 第 2.5 节）。

#include "wcs_server/public_codes.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace wcs
{
namespace server
{

std::optional<std::string_view> public_reason_code(core::ReplyReason reason)
{
  switch (reason) {
    case core::ReplyReason::NONE:
      return "NONE";
    case core::ReplyReason::A3_EMPTY_FIELD:
      return "A3_EMPTY_FIELD";
    case core::ReplyReason::A5_REQUEST_ID_CONFLICT:
      return "A5_REQUEST_ID_CONFLICT";
    case core::ReplyReason::A1_SOURCE_NOT_CONFIGURED:
      return "A1_SOURCE_NOT_CONFIGURED";
    case core::ReplyReason::A1_SOURCE_CANNOT_LOAD:
      return "A1_SOURCE_CANNOT_LOAD";
    case core::ReplyReason::A1_DEST_NOT_CONFIGURED:
      return "A1_DEST_NOT_CONFIGURED";
    case core::ReplyReason::A1_DEST_CANNOT_UNLOAD:
      return "A1_DEST_CANNOT_UNLOAD";
    case core::ReplyReason::A2_SAME_STATION:
      return "A2_SAME_STATION";
    case core::ReplyReason::A4_CARGO_HAS_ACTIVE_ORDER:
      return "A4_CARGO_HAS_ACTIVE_ORDER";
    case core::ReplyReason::ORDER_SEQ_EXHAUSTED:
      return "ORDER_SEQ_EXHAUSTED";
    case core::ReplyReason::ORDER_NOT_FOUND:
      return "ORDER_NOT_FOUND";
    case core::ReplyReason::ORDER_ALREADY_ENDED:
      return "ORDER_ALREADY_ENDED";
    case core::ReplyReason::T29_CANCEL_IN_PROGRESS:
      return "T29_CANCEL_IN_PROGRESS";
    case core::ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE:
      return "T23_CANCEL_NOT_ALLOWED_IN_STATE";
    case core::ReplyReason::AMR_NOT_FOUND:
      return "AMR_NOT_FOUND";
    case core::ReplyReason::AMR_NOT_QUARANTINED:
      return "AMR_NOT_QUARANTINED";
    case core::ReplyReason::QUARANTINE_OP_MISMATCH:
      return "QUARANTINE_OP_MISMATCH";
    case core::ReplyReason::INVALID_CARGO_LOCATION:
      return "INVALID_CARGO_LOCATION";
    case core::ReplyReason::NOT_AWAITING_RECONCILIATION:
      return "NOT_AWAITING_RECONCILIATION";
    case core::ReplyReason::T26_DEVICE_NOT_STOPPED:
      return "T26_DEVICE_NOT_STOPPED";
    case core::ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED:
      return "T26_CARGO_LOCATION_UNSPECIFIED";
    case core::ReplyReason::T26_ABORT_NOT_AT_SOURCE:
      return "T26_ABORT_NOT_AT_SOURCE";
    case core::ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD:
      return "T26_CARGO_CONFLICTS_WITH_RECORD";
    case core::ReplyReason::T26_ACTIVE_OP_MISMATCH:
      return "T26_ACTIVE_OP_MISMATCH";
    case core::ReplyReason::INTERNAL_ERROR:
      return std::nullopt;  // 只与程序错误同时出现，对外按“处理期间停止受理”应答
  }
  return std::nullopt;  // 强转出来的非法值
}

std::optional<std::string_view> order_state_name(core::OrderState state)
{
  switch (state) {
    case core::OrderState::QUEUED:
      return "QUEUED";
    case core::OrderState::TO_SOURCE:
      return "TO_SOURCE";
    case core::OrderState::LOADING:
      return "LOADING";
    case core::OrderState::TO_DEST:
      return "TO_DEST";
    case core::OrderState::UNLOADING:
      return "UNLOADING";
    case core::OrderState::CANCELING:
      return "CANCELING";
    case core::OrderState::NEEDS_RECONCILIATION:
      return "NEEDS_RECONCILIATION";
    case core::OrderState::COMPLETED:
      return "COMPLETED";
    case core::OrderState::FAILED:
      return "FAILED";
    case core::OrderState::CANCELED:
      return "CANCELED";
  }
  return std::nullopt;  // 强转出来的非法值
}

std::optional<std::string_view> vehicle_state_name(core::VehicleState state)
{
  switch (state) {
    case core::VehicleState::AVAILABLE:
      return "AVAILABLE";
    case core::VehicleState::ASSIGNED:
      return "ASSIGNED";
    case core::VehicleState::QUARANTINED:
      return "QUARANTINED";
  }
  return std::nullopt;  // 强转出来的非法值
}

std::optional<std::string_view> cargo_location_name(core::CargoLocation location)
{
  switch (location) {
    case core::CargoLocation::SOURCE:
      return "SOURCE";
    case core::CargoLocation::AMR:
      return "AMR";
    case core::CargoLocation::DEST:
      return "DEST";
    case core::CargoLocation::UNKNOWN:
      return "UNKNOWN";
  }
  return std::nullopt;  // 强转出来的非法值
}

std::optional<std::string_view> operation_status_name(core::OperationStatus status)
{
  switch (status) {
    case core::OperationStatus::ISSUED:
      return "ISSUED";
    case core::OperationStatus::SUCCEEDED:
      return "SUCCEEDED";
    case core::OperationStatus::FAILED:
      return "FAILED";
    case core::OperationStatus::CANCELED:
      return "CANCELED";
    case core::OperationStatus::UNDETERMINED:
      return "UNDETERMINED";
    case core::OperationStatus::ABANDONED:
      return "ABANDONED";
  }
  return std::nullopt;  // 强转出来的非法值
}

core::CargoLocation to_cargo_location(std::uint8_t input)
{
  switch (static_cast<CargoInput>(input)) {
    case CargoInput::AT_SOURCE:
      return core::CargoLocation::SOURCE;
    case CargoInput::ON_AMR:
      return core::CargoLocation::AMR;
    case CargoInput::AT_DEST:
      return core::CargoLocation::DEST;
  }
  return core::CargoLocation::UNKNOWN;
}

}  // namespace server
}  // namespace wcs
