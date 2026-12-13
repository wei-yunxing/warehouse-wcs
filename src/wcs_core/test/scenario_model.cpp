// 场景文件中的名字与内核枚举值的对照表，声明见 scenario_model.hpp。

#include "scenario_model.hpp"

#include <map>
#include <optional>
#include <string>

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace wcs_test
{

namespace
{

// 下面两个小函数让每张对照表既能“按名字查值”，又能“按值查名字”。
// 用函数模板只是为了不给每种枚举各抄一遍同样的循环。
template<typename Value>
std::optional<Value> value_of(
  const std::map<std::string, Value> & names, const std::string & name)
{
  const auto it = names.find(name);
  if (it == names.end()) {
    return std::nullopt;
  }
  return it->second;
}

template<typename Value>
std::string name_in(const std::map<std::string, Value> & names, Value value)
{
  for (const auto & [name, candidate] : names) {
    if (candidate == value) {
      return name;
    }
  }
  return "未知取值 " + std::to_string(static_cast<int>(value));
}

const std::map<std::string, NavResult> NAV_RESULTS = {
  {"SUCCEEDED", NavResult::SUCCEEDED},
  {"FAILED", NavResult::FAILED},
  {"CANCELED", NavResult::CANCELED}};

const std::map<std::string, StationResultCode> STATION_RESULTS = {
  {"SUCCEEDED", StationResultCode::SUCCEEDED},
  {"REJECTED", StationResultCode::REJECTED},
  {"FAILED", StationResultCode::FAILED},
  {"FAULT", StationResultCode::FAULT}};

const std::map<std::string, OpType> STATION_OP_TYPES = {
  {"LOAD", OpType::LOAD},
  {"UNLOAD", OpType::UNLOAD}};

const std::map<std::string, CargoLocation> CARGO_LOCATIONS = {
  {"SOURCE", CargoLocation::SOURCE},
  {"AMR", CargoLocation::AMR},
  {"DEST", CargoLocation::DEST},
  {"UNKNOWN", CargoLocation::UNKNOWN}};

const std::map<std::string, OrderState> ORDER_STATES = {
  {"QUEUED", OrderState::QUEUED},
  {"TO_SOURCE", OrderState::TO_SOURCE},
  {"LOADING", OrderState::LOADING},
  {"TO_DEST", OrderState::TO_DEST},
  {"UNLOADING", OrderState::UNLOADING},
  {"CANCELING", OrderState::CANCELING},
  {"NEEDS_RECONCILIATION", OrderState::NEEDS_RECONCILIATION},
  {"COMPLETED", OrderState::COMPLETED},
  {"FAILED", OrderState::FAILED},
  {"CANCELED", OrderState::CANCELED}};

const std::map<std::string, VehicleState> VEHICLE_STATES = {
  {"AVAILABLE", VehicleState::AVAILABLE},
  {"ASSIGNED", VehicleState::ASSIGNED},
  {"QUARANTINED", VehicleState::QUARANTINED}};

// 内核增加应答原因时这里要同步增加；漏掉时场景中写这个名字会被拒绝，不会静默通过。
const std::map<std::string, ReplyReason> REPLY_REASONS = {
  {"NONE", ReplyReason::NONE},
  {"A3_EMPTY_FIELD", ReplyReason::A3_EMPTY_FIELD},
  {"A5_REQUEST_ID_CONFLICT", ReplyReason::A5_REQUEST_ID_CONFLICT},
  {"A1_SOURCE_NOT_CONFIGURED", ReplyReason::A1_SOURCE_NOT_CONFIGURED},
  {"A1_SOURCE_CANNOT_LOAD", ReplyReason::A1_SOURCE_CANNOT_LOAD},
  {"A1_DEST_NOT_CONFIGURED", ReplyReason::A1_DEST_NOT_CONFIGURED},
  {"A1_DEST_CANNOT_UNLOAD", ReplyReason::A1_DEST_CANNOT_UNLOAD},
  {"A2_SAME_STATION", ReplyReason::A2_SAME_STATION},
  {"A4_CARGO_HAS_ACTIVE_ORDER", ReplyReason::A4_CARGO_HAS_ACTIVE_ORDER},
  {"ORDER_SEQ_EXHAUSTED", ReplyReason::ORDER_SEQ_EXHAUSTED},
  {"ORDER_NOT_FOUND", ReplyReason::ORDER_NOT_FOUND},
  {"ORDER_ALREADY_ENDED", ReplyReason::ORDER_ALREADY_ENDED},
  {"T29_CANCEL_IN_PROGRESS", ReplyReason::T29_CANCEL_IN_PROGRESS},
  {"T23_CANCEL_NOT_ALLOWED_IN_STATE", ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE},
  {"AMR_NOT_FOUND", ReplyReason::AMR_NOT_FOUND},
  {"AMR_NOT_QUARANTINED", ReplyReason::AMR_NOT_QUARANTINED},
  {"QUARANTINE_OP_MISMATCH", ReplyReason::QUARANTINE_OP_MISMATCH},
  {"INVALID_CARGO_LOCATION", ReplyReason::INVALID_CARGO_LOCATION},
  {"NOT_AWAITING_RECONCILIATION", ReplyReason::NOT_AWAITING_RECONCILIATION},
  {"T26_DEVICE_NOT_STOPPED", ReplyReason::T26_DEVICE_NOT_STOPPED},
  {"T26_CARGO_LOCATION_UNSPECIFIED", ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED},
  {"T26_ABORT_NOT_AT_SOURCE", ReplyReason::T26_ABORT_NOT_AT_SOURCE},
  {"T26_CARGO_CONFLICTS_WITH_RECORD", ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD},
  {"T26_ACTIVE_OP_MISMATCH", ReplyReason::T26_ACTIVE_OP_MISMATCH},
  {"INTERNAL_ERROR", ReplyReason::INTERNAL_ERROR}};

const std::map<std::string, LoggedKind> LOGGED_KINDS = {
  {"重复", LoggedKind::DUPLICATE},
  {"过期", LoggedKind::STALE},
  {"已放弃", LoggedKind::ABANDONED},
  {"已结束", LoggedKind::ENDED}};

}  // namespace

std::optional<StationRole> station_role_from_name(const std::string & name)
{
  // StationRole 是两个布尔值的结构，不是枚举，所以直接写出三种取值。
  if (name == "LOAD") {
    return StationRole{true, false};
  }
  if (name == "UNLOAD") {
    return StationRole{false, true};
  }
  if (name == "BOTH") {
    return StationRole{true, true};
  }
  return std::nullopt;
}

std::optional<NavResult> nav_result_from_name(const std::string & name)
{
  return value_of(NAV_RESULTS, name);
}

std::optional<StationResultCode> station_result_from_name(const std::string & name)
{
  return value_of(STATION_RESULTS, name);
}

std::optional<OpType> station_op_type_from_name(const std::string & name)
{
  return value_of(STATION_OP_TYPES, name);
}

std::optional<CargoLocation> cargo_location_from_name(const std::string & name)
{
  return value_of(CARGO_LOCATIONS, name);
}

std::string cargo_location_name(CargoLocation value)
{
  return name_in(CARGO_LOCATIONS, value);
}

std::optional<OrderState> order_state_from_name(const std::string & name)
{
  return value_of(ORDER_STATES, name);
}

std::string order_state_name(OrderState value)
{
  return name_in(ORDER_STATES, value);
}

std::optional<VehicleState> vehicle_state_from_name(const std::string & name)
{
  return value_of(VEHICLE_STATES, name);
}

std::string vehicle_state_name(VehicleState value)
{
  return name_in(VEHICLE_STATES, value);
}

std::optional<ReplyReason> reply_reason_from_name(const std::string & name)
{
  return value_of(REPLY_REASONS, name);
}

std::string reply_reason_name(ReplyReason value)
{
  return name_in(REPLY_REASONS, value);
}

std::optional<LoggedKind> logged_kind_from_name(const std::string & name)
{
  return value_of(LOGGED_KINDS, name);
}

std::string logged_kind_name(LoggedKind value)
{
  return name_in(LOGGED_KINDS, value);
}

}  // namespace wcs_test
