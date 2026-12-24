// 订单快照记录的实现：字段和顺序照 06 第 7.4 节。

#include "wcs_server/check_log_snapshot.hpp"

#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/status_view.hpp"

namespace wcs
{
namespace server
{
namespace
{

// 每种事件一个重载：内核新增事件类型时，std::visit 会因为缺少重载而编译不过。
FieldValue find_event_op_id(const core::OrderSubmitted &)
{
  return nullptr;
}

FieldValue find_event_op_id(const core::CancelRequested &)
{
  return nullptr;
}

FieldValue find_event_op_id(const core::ResolveRequested & event)
{
  return event.active_op_id;
}

FieldValue find_event_op_id(const core::ReleaseAmrRequested & event)
{
  return event.quarantine_op_id;
}

FieldValue find_event_op_id(const core::NavFinished & event)
{
  return event.op_id;
}

FieldValue find_event_op_id(const core::StationFinished & event)
{
  return event.op_id;
}

FieldValue find_event_op_id(const core::TimerFired &)
{
  return nullptr;
}

FieldValue find_event_op_id(const core::DeviceOnline &)
{
  return nullptr;
}

FieldValue find_event_op_id(const core::DeviceOffline &)
{
  return nullptr;
}

FieldValue find_event_op_id(const core::DeviceReadyChanged &)
{
  return nullptr;
}

/// 操作状态的名字；不是合法取值时返回空。
std::optional<std::string_view> find_status_name(core::OperationStatus status)
{
  // 不写 default：新增枚举值后，编译器会提示这里漏了处理（09 第 2.5 节）。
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
  return std::nullopt;
}

std::logic_error make_snapshot_error(const std::string & reason)
{
  return std::logic_error("不能生成订单快照: " + reason);
}

/// 本次处理中刚经 T17 完成的订单。只看最终状态分不出它和经 T22、或早已完成的订单。
std::set<std::string> find_completed_by_unload(const core::ChangeSet & changes)
{
  std::set<std::string> order_ids;
  for (const core::EventRecord & record : changes.events) {
    if (record.order_id.has_value() && record.from_state == core::OrderState::UNLOADING &&
      record.to_state == core::OrderState::COMPLETED)
    {
      order_ids.insert(record.order_id.value());
    }
  }
  return order_ids;
}

RecordObject make_order_object(
  const core::CoreStateCopy & after, const std::string & order_id, const core::Order & order)
{
  // 取法与 GetOrder 相同（06）：车辆以持有表为准，订单里的 amr_id 在释放后是历史值。
  const OrderView view = make_order_view(after, order_id);
  if (!view.is_found) {
    throw make_snapshot_error("订单“" + order_id + "”查询不到");
  }
  if (!view.damages.empty()) {
    throw make_snapshot_error(view.damages.front());
  }

  ScalarValue op_id = nullptr;
  ScalarValue op_type = nullptr;
  ScalarValue op_status = nullptr;
  if (!view.active_op_id.empty()) {
    // make_order_view 没有报损坏，这个操作一定在操作表中。
    const core::Operation & operation = after.operations.at(view.active_op_id);
    const std::string prefix = "当前操作“" + view.active_op_id + "”的";
    const std::optional<std::string_view> type_name = core::op_type_name(operation.op_type);
    if (!type_name.has_value()) {
      throw make_snapshot_error(
              prefix + "类型不是合法取值，原值 " +
              std::to_string(static_cast<int>(operation.op_type)));
    }
    const std::optional<std::string_view> status_name = find_status_name(operation.status);
    if (!status_name.has_value()) {
      throw make_snapshot_error(
              prefix + "状态不是合法取值，原值 " +
              std::to_string(static_cast<int>(operation.status)));
    }
    op_id = view.active_op_id;
    op_type = std::string(type_name.value());
    op_status = std::string(status_name.value());
  }

  return {
    {"order_id", order.order_id},
    {"state", view.state},
    {"cargo_id", order.cargo_id},
    {"cargo_location", view.cargo_location},
    {"source_station", order.source_station},
    {"dest_station", order.dest_station},
    {"amr_id", view.amr_id},
    {"active_op_id", op_id},
    {"active_op_type", op_type},
    {"active_op_status", op_status}};
}

std::vector<RecordObject> make_order_objects(
  const core::CoreStateCopy & after, const core::ChangeSet & changes)
{
  const std::set<std::string> completed = find_completed_by_unload(changes);
  std::vector<RecordObject> objects;
  // after.orders 是 map，遍历顺序就是 06 要求的按订单号排序。
  for (const auto & [order_id, order] : after.orders) {
    // 状态是非法值时 is_terminal 返回 false，这张订单会进入下面的损坏检查。
    if (!core::is_terminal(order.state) || completed.count(order_id) > 0) {
      objects.push_back(make_order_object(after, order_id, order));
    }
  }
  return objects;
}

std::vector<RecordObject> make_quarantine_objects(const core::CoreStateCopy & after)
{
  std::vector<RecordObject> objects;
  for (const auto & [amr_id, vehicle] : after.vehicles) {
    if (vehicle.state != core::VehicleState::QUARANTINED) {
      continue;
    }
    const std::string op_id = vehicle.quarantine_op_id.value_or("");
    const std::optional<std::string> problem = find_quarantine_op_problem(after, amr_id, op_id);
    if (problem.has_value()) {
      throw make_snapshot_error(problem.value());
    }
    objects.push_back({{"amr_id", amr_id}, {"quarantine_op_id", op_id}});
  }
  return objects;
}

}  // namespace

CheckLogRecord make_snapshot_record(
  const core::Event & event, const core::ChangeSet & changes, const core::CoreStateCopy & after)
{
  const FieldValue event_op_id =
    std::visit([](const auto & concrete) {return find_event_op_id(concrete);}, event);
  // 记录损坏时这两个函数抛出异常，不能直接写在花括号里，否则已经建好的字段会泄漏
  // （09 第 2.3 节）。
  const std::vector<RecordObject> orders = make_order_objects(after, changes);
  const std::vector<RecordObject> quarantined = make_quarantine_objects(after);
  return {"SNAPSHOT", {
      {"event", core::event_type_name(event)},
      {"event_op_id", event_op_id},
      {"orders", orders},
      {"quarantined", quarantined}}};
}

}  // namespace server
}  // namespace wcs
