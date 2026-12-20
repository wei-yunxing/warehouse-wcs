// GetOrder、GetAmr 应答内容的实现。
// 各字段按消息定义中的顺序处理，unavailable_fields 因此自然有序。

#include "wcs_server/status_view.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/public_codes.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 填写 amr_id。核对完整的持有表：held_by 只给出一台车，看不出同时持有多台。
void fill_held_amr(
  const core::CoreStateCopy & state, const std::string & order_id, OrderView & view)
{
  std::vector<std::string> held;
  bool is_all_registered = true;
  for (const auto & [amr_id, owner_id] : state.amr_owners) {
    if (owner_id == order_id) {
      held.push_back(amr_id);
      is_all_registered = is_all_registered && state.vehicles.count(amr_id) > 0;
    }
  }

  if (held.empty()) {
    return;  // 合法的空值：排队、已结束，或车辆已因这张订单隔离
  }
  if (held.size() == 1 && is_all_registered) {
    view.amr_id = held.front();
    return;
  }
  std::string text = "订单 " + order_id + " 持有多台车或未登记的车：";
  for (const std::string & amr_id : held) {
    text += "“" + amr_id + "”";
  }
  view.unavailable_fields.push_back("amr_id");
  view.damages.push_back(text);
}

/// 订单的当前操作号有什么问题；没有问题时返回 std::nullopt。
std::optional<std::string> find_active_op_problem(
  const core::CoreStateCopy & state, const core::Order & order, const std::string & order_id)
{
  const std::string op_id = order.active_op_id.value_or("");
  if (op_id.empty()) {
    if (order.state == core::OrderState::NEEDS_RECONCILIATION) {
      return "订单 " + order_id + " 处于人工核验，却没有当前操作号";
    }
    return std::nullopt;  // 其他状态可以没有
  }
  const auto operation = state.operations.find(op_id);
  if (operation == state.operations.end()) {
    return "订单 " + order_id + " 的当前操作“" + op_id + "”在操作表中不存在";
  }
  if (operation->second.order_id != order_id) {
    return "订单 " + order_id + " 的当前操作“" + op_id + "”属于订单“" +
           operation->second.order_id + "”";
  }
  return std::nullopt;
}

/// 隔离操作在内核中的关联有什么问题；没有问题时返回 std::nullopt。
std::optional<std::string> find_quarantine_op_problem(
  const core::CoreStateCopy & state, const std::string & amr_id, const std::string & op_id)
{
  if (op_id.empty()) {
    return "隔离的车辆 " + amr_id + " 没有隔离操作号";
  }
  const std::string prefix = "车辆 " + amr_id + " 的隔离操作“" + op_id + "”";
  const auto found = state.operations.find(op_id);
  if (found == state.operations.end()) {
    return prefix + "在操作表中不存在";
  }
  const core::Operation & operation = found->second;
  if (operation.op_type != core::OpType::NAV_SOURCE &&
    operation.op_type != core::OpType::NAV_DEST)
  {
    return prefix + "不是导航，操作类型的取值为 " +
           std::to_string(static_cast<int>(operation.op_type));
  }
  if (state.orders.count(operation.order_id) == 0) {
    return prefix + "所属的订单“" + operation.order_id + "”不存在";
  }
  if (operation.device_id != amr_id) {
    return prefix + "的执行设备是“" + operation.device_id + "”";
  }
  return std::nullopt;
}

/// 外壳对隔离操作的记录有什么问题；没有问题时返回 std::nullopt。
std::optional<std::string> find_record_problem(
  const std::optional<OperationRecord> & record, const core::Operation & operation)
{
  const std::string prefix = "外壳对隔离操作“" + operation.op_id + "”的记录";
  if (!record.has_value()) {
    return prefix + "缺失";
  }
  if (record.value().order_id != operation.order_id) {
    return prefix + "与内核不一致，订单是“" + record.value().order_id + "”";
  }
  if (record.value().device_id != operation.device_id) {
    return prefix + "与内核不一致，设备是“" + record.value().device_id + "”";
  }
  return std::nullopt;
}

/// 填写隔离车辆的隔离操作号和受理状态（05 GetAmr 的判据）。
void fill_quarantine(
  const core::CoreStateCopy & state, const OperationRecords & records,
  const core::Vehicle & vehicle, const std::string & amr_id, AmrView & view)
{
  const std::string op_id = vehicle.quarantine_op_id.value_or("");
  const std::optional<std::string> op_problem =
    find_quarantine_op_problem(state, amr_id, op_id);
  if (op_problem.has_value()) {
    view.unavailable_fields.push_back("quarantine_op_id");
    view.unavailable_fields.push_back("quarantine_op_send_state");
    view.damages.push_back(op_problem.value());
    return;
  }
  // 内核的关联完好：外壳的记录有问题时，操作号仍照常给出。
  view.quarantine_op_id = op_id;
  const std::optional<OperationRecord> record = records.find(op_id);
  const std::optional<std::string> record_problem =
    find_record_problem(record, state.operations.at(op_id));
  if (record_problem.has_value()) {
    view.unavailable_fields.push_back("quarantine_op_send_state");
    view.damages.push_back(record_problem.value());
    return;
  }
  view.quarantine_op_send_state = static_cast<std::uint8_t>(record.value().stage);
}

}  // namespace

OrderView make_order_view(const core::CoreStateCopy & state, const std::string & order_id)
{
  OrderView view;
  const auto found = state.orders.find(order_id);
  if (order_id.empty() || found == state.orders.end()) {
    return view;
  }
  const core::Order & order = found->second;
  view.is_found = true;

  const std::optional<std::string_view> state_name = order_state_name(order.state);
  if (state_name.has_value()) {
    view.state = std::string(state_name.value());
  } else {
    view.unavailable_fields.push_back("state");
    view.damages.push_back(
      "订单 " + order_id + " 的状态不是合法取值，原值 " +
      std::to_string(static_cast<int>(order.state)));
  }

  // 不取 order.amr_id：T17、T24 之后那里保留的是历史值。
  fill_held_amr(state, order_id, view);

  const std::optional<std::string> op_problem = find_active_op_problem(state, order, order_id);
  if (op_problem.has_value()) {
    view.unavailable_fields.push_back("active_op_id");
    view.damages.push_back(op_problem.value());
  } else {
    view.active_op_id = order.active_op_id.value_or("");
  }

  const std::optional<std::string_view> location = cargo_location_name(order.cargo_location);
  if (location.has_value()) {
    view.cargo_location = std::string(location.value());
  } else {
    view.unavailable_fields.push_back("cargo_location");
    view.damages.push_back(
      "订单 " + order_id + " 的货物位置不是合法取值，原值 " +
      std::to_string(static_cast<int>(order.cargo_location)));
  }

  view.last_error = order.last_error.value_or("");
  return view;
}

AmrView make_amr_view(
  const core::CoreStateCopy & state, const OperationRecords & records,
  const std::string & amr_id)
{
  AmrView view;
  const auto found = state.vehicles.find(amr_id);
  if (amr_id.empty() || found == state.vehicles.end()) {
    return view;
  }
  const core::Vehicle & vehicle = found->second;
  view.is_found = true;
  // 05 的判据没有列出非法的车辆状态：留空，调用方按“该字段不可用”处理。
  view.state = std::string(vehicle_state_name(vehicle.state).value_or(""));
  view.is_online = vehicle.online;
  view.is_ready = vehicle.ready;
  const auto owner = state.amr_owners.find(amr_id);
  if (owner != state.amr_owners.end()) {
    view.order_id = owner->second;
  }
  if (vehicle.state == core::VehicleState::QUARANTINED) {
    fill_quarantine(state, records, vehicle, amr_id, view);
  }
  return view;
}

OrderView make_unreadable_order_view()
{
  OrderView view;
  view.unavailable_fields = {
    "found", "state", "amr_id", "active_op_id", "cargo_location", "last_error"};
  return view;
}

AmrView make_unreadable_amr_view()
{
  AmrView view;
  view.unavailable_fields = {
    "found", "state", "online", "ready", "order_id", "quarantine_op_id",
    "quarantine_op_send_state"};
  return view;
}

}  // namespace server
}  // namespace wcs
