// DeviceStatus 内容的实现。

#include "wcs_server/device_status_view.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_server/status_view.hpp"

namespace wcs
{
namespace server
{
namespace
{

// M2 的两种驱动各对应一种协议（05 第 1.3 节）。
const char * const AMR_PROTOCOL = "nav2";
const char * const STATION_PROTOCOL = "ros2_action";

/// 在持有者表中查订单号，没有持有者时返回 std::nullopt。
std::optional<std::string> find_owner(
  const std::map<std::string, std::string> & owners, const std::string & device_id)
{
  const auto found = owners.find(device_id);
  if (found == owners.end()) {
    return std::nullopt;
  }
  return found->second;
}

/// 把一个字段列为不可用。两个字段因同一处损坏不可用时，说明只写一次。
void mark_unavailable(
  DeviceStatusView & view, const std::string & field, const std::string & damage)
{
  view.unavailable_fields.push_back(field);
  if (view.damages.empty() || view.damages.back() != damage) {
    view.damages.push_back(damage);
  }
}

/// 车辆状态与持有、隔离关系有什么矛盾；没有矛盾时返回 std::nullopt。
std::optional<std::string> find_state_conflict(
  const core::Vehicle & vehicle, const std::string & amr_id,
  const std::optional<std::string> & owner)
{
  const std::string prefix = "车辆 " + amr_id + " ";
  switch (vehicle.state) {
    case core::VehicleState::QUARANTINED:
      if (owner.has_value()) {
        return prefix + "在隔离中，却有持有者“" + owner.value() + "”";
      }
      return std::nullopt;
    case core::VehicleState::ASSIGNED:
      if (!owner.has_value()) {
        return prefix + "已分配，却没有持有者";
      }
      break;
    case core::VehicleState::AVAILABLE:
      if (owner.has_value()) {
        return prefix + "可用，却有持有者“" + owner.value() + "”";
      }
      break;
  }
  if (vehicle.quarantine_op_id.has_value()) {
    return prefix + "不在隔离中，却留有隔离操作号“" + vehicle.quarantine_op_id.value() + "”";
  }
  return std::nullopt;
}

/// 持有者订单有什么问题；没有问题时返回 std::nullopt。
/// “被活动订单持有”不成立，却又有持有者，属于设备状态与持有关系矛盾。
std::optional<std::string> find_owner_problem(
  const core::CoreStateCopy & state, const std::string & device_id, const std::string & order_id)
{
  const std::string prefix = "设备 " + device_id + " 的持有者订单“" + order_id + "”";
  const auto order = state.orders.find(order_id);
  if (order == state.orders.end()) {
    return prefix + "不存在";
  }
  if (core::is_terminal(order->second.state)) {
    return prefix + "已经结束";
  }
  return std::nullopt;
}

/// 填写 state：有矛盾时列为不可用，否则按顺序取第一条符合的（05 第 1.3 节）。
/// 离线优先，会遮住隔离。conflict 是车辆自身的状态矛盾，工作站没有这一项。
void fill_state(
  const core::CoreStateCopy & state, const std::optional<std::string> & owner,
  std::optional<std::string> conflict, bool is_quarantined, DeviceStatusView & view)
{
  if (!conflict.has_value() && owner.has_value()) {
    conflict = find_owner_problem(state, view.device_id, owner.value());
  }
  if (conflict.has_value()) {
    mark_unavailable(view, "state", conflict.value());
  } else if (!view.is_online) {
    view.state = DeviceState::OFFLINE;
  } else if (is_quarantined) {
    view.state = DeviceState::ERROR;
  } else if (owner.has_value() || !view.is_ready) {
    view.state = DeviceState::BUSY;
  } else {
    view.state = DeviceState::READY;
  }
}

/// 从持有者订单找到当前操作，这条关联有什么问题；没有问题时返回 std::nullopt。
std::optional<std::string> find_owned_op_problem(
  const core::CoreStateCopy & state, const std::string & device_id, const std::string & order_id)
{
  const std::optional<std::string> owner_problem =
    find_owner_problem(state, device_id, order_id);
  if (owner_problem.has_value()) {
    return owner_problem;
  }
  const std::string op_id = state.orders.at(order_id).active_op_id.value_or("");
  if (op_id.empty()) {
    return "设备 " + device_id + " 的持有者订单“" + order_id + "”没有当前操作号";
  }
  const std::string op_text = "订单 " + order_id + " 的当前操作“" + op_id + "”";
  const auto operation = state.operations.find(op_id);
  if (operation == state.operations.end()) {
    return op_text + "在操作表中不存在";
  }
  if (operation->second.order_id != order_id) {
    return op_text + "属于订单“" + operation->second.order_id + "”";
  }
  return std::nullopt;
}

/// 填写 current_op_id。op_id 的关联有问题时列为不可用；
/// 关联完好时，只有正由本设备执行的操作才给出，例如装货时车辆的当前操作在工作站上。
void fill_current_op(
  const core::CoreStateCopy & state, const std::string & op_id,
  const std::optional<std::string> & problem, DeviceStatusView & view)
{
  if (problem.has_value()) {
    mark_unavailable(view, "current_op_id", problem.value());
    return;
  }
  const core::Operation & operation = state.operations.at(op_id);
  if (operation.device_id == view.device_id &&
    operation.status == core::OperationStatus::ISSUED)
  {
    view.current_op_id = op_id;
  }
}

/// 有持有者的设备，沿持有者订单查当前操作。
void fill_owned_op(
  const core::CoreStateCopy & state, const std::string & order_id, DeviceStatusView & view)
{
  const std::optional<std::string> problem =
    find_owned_op_problem(state, view.device_id, order_id);
  const std::string op_id =
    problem.has_value() ? "" : state.orders.at(order_id).active_op_id.value();
  fill_current_op(state, op_id, problem, view);
}

DeviceStatusView make_vehicle_view(
  const core::CoreStateCopy & state, const std::string & amr_id, const core::Vehicle & vehicle)
{
  DeviceStatusView view;
  view.device_id = amr_id;
  view.protocol = AMR_PROTOCOL;
  view.is_online = vehicle.online;
  view.is_ready = vehicle.ready;
  const std::optional<std::string> owner = find_owner(state.amr_owners, amr_id);
  const bool is_quarantined = vehicle.state == core::VehicleState::QUARANTINED;

  fill_state(state, owner, find_state_conflict(vehicle, amr_id, owner), is_quarantined, view);
  if (owner.has_value()) {
    fill_owned_op(state, owner.value(), view);
  } else if (is_quarantined) {
    const std::string op_id = vehicle.quarantine_op_id.value_or("");
    fill_current_op(state, op_id, find_quarantine_op_problem(state, amr_id, op_id), view);
  }
  return view;
}

DeviceStatusView make_station_view(
  const core::CoreStateCopy & state, const std::string & station_id,
  const core::Station & station)
{
  DeviceStatusView view;
  view.device_id = station_id;
  view.protocol = STATION_PROTOCOL;
  view.is_online = station.online;
  view.is_ready = station.ready;
  const std::optional<std::string> owner = find_owner(state.station_owners, station_id);
  fill_state(state, owner, std::nullopt, false, view);
  if (owner.has_value()) {
    fill_owned_op(state, owner.value(), view);
  }
  return view;
}

}  // namespace

std::vector<DeviceStatusView> make_device_status_views(
  const core::CoreStateCopy & state, const std::map<std::string, core::Station> & stations)
{
  std::vector<DeviceStatusView> views;
  for (const auto & [amr_id, vehicle] : state.vehicles) {
    views.push_back(make_vehicle_view(state, amr_id, vehicle));
  }
  for (const auto & [station_id, station] : stations) {
    views.push_back(make_station_view(state, station_id, station));
  }
  return views;
}

}  // namespace server
}  // namespace wcs
