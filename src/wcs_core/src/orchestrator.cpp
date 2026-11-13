// Orchestrator 的实现，见 orchestrator.hpp。
//
// 批次一：登记、查询、事件分派。十种事件全部走“尚未实现”处理，不修改任何状态。

#include "wcs_core/orchestrator.hpp"

#include <optional>
#include <string>
#include <variant>

namespace wcs
{
namespace core
{

namespace
{

/// “尚未实现”的统一处理：不改订单、操作、资源、车辆中的任何一项，
/// 只留下一条事件记录和一条报警，既不静默丢弃，也不伪造状态变化。
/// 后续批次和任务 1.6 逐个事件替换成真实处理。
/// @param trigger     事件的类型名，写进事件记录的触发源
/// @param order_id    事件里带的订单号；没有或为空串则不关联订单
/// @param wants_reply 是服务请求时为 true：回一个“被拒绝，尚未实现”的应答，免得调用方一直等
HandleResult make_unhandled_result(
  const std::string & trigger, const std::optional<std::string> & order_id, bool wants_reply)
{
  const std::string reason(reply_reason_text(ReplyReason::NOT_IMPLEMENTED_YET));

  std::optional<std::string> related_order_id;
  if (order_id.has_value() && !order_id->empty()) {
    related_order_id = order_id;
  }

  EventRecord record;
  record.order_id = related_order_id;
  record.trigger = trigger;
  record.reason = reason;

  HandleResult result;
  result.changes.events.push_back(record);
  result.commands.push_back(RaiseAlarm{related_order_id.value_or(""), trigger + "：" + reason});

  if (wants_reply) {
    Reply reply;
    reply.accepted = false;
    reply.reason = ReplyReason::NOT_IMPLEMENTED_YET;
    result.reply = reply;
  }
  return result;
}

}  // namespace

ResourceResult Orchestrator::add_vehicle(const std::string & amr_id)
{
  return resources_.add_vehicle(amr_id);
}

ResourceResult Orchestrator::add_station(const std::string & station_id, StationRole role)
{
  // 先检查参数：一个既不能装货也不能卸货的站点，永远通不过 A1，登记它没有意义。
  if (station_id.empty() || (!role.can_load && !role.can_unload)) {
    return ResourceResult::INVALID_ARGUMENT;
  }

  // 编号重复由资源管理器判断（车辆和工作站的编号全局唯一）。
  const ResourceResult result = resources_.add_station(station_id);
  if (result != ResourceResult::OK) {
    return result;  // 失败时角色表没动，已有站点的角色保持不变
  }

  // 最后一步才写角色：前面任何一步失败，都不会留下“有站点没角色”的状态。
  station_roles_[station_id] = role;
  return ResourceResult::OK;
}

HandleResult Orchestrator::handle(const Event & event)
{
  // 通用 lambda 只负责把具体事件交给上面声明的同名处理函数。
  // 没有对应重载的事件类型在编译期报错，这就是不写 default 的效果。
  return std::visit(
    [this](const auto & concrete_event) {return this->handle_event(concrete_event);}, event);
}

std::optional<Order> Orchestrator::find_order(const std::string & order_id) const
{
  const auto it = orders_.find(order_id);
  if (it == orders_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<Operation> Orchestrator::find_operation(const std::string & op_id) const
{
  const auto it = operations_.find(op_id);
  if (it == operations_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<StationRole> Orchestrator::find_station_role(const std::string & station_id) const
{
  const auto it = station_roles_.find(station_id);
  if (it == station_roles_.end()) {
    return std::nullopt;
  }
  return it->second;
}

// ---------- 事件处理（批次一：全部为“尚未实现”） ----------

HandleResult Orchestrator::handle_event(const OrderSubmitted &)
{
  // 批次二实现：A3 -> A5 -> A1 -> A2 -> A4，T01、T02
  return make_unhandled_result("OrderSubmitted", std::nullopt, true);
}

HandleResult Orchestrator::handle_event(const CancelRequested & event)
{
  // 任务 1.6 实现：T04、T08、T23、T25、T29
  return make_unhandled_result("CancelRequested", event.order_id, true);
}

HandleResult Orchestrator::handle_event(const ResolveRequested & event)
{
  // 任务 1.6 实现：T20–T22、T26
  return make_unhandled_result("ResolveRequested", event.order_id, true);
}

HandleResult Orchestrator::handle_event(const ReleaseAmrRequested &)
{
  // 任务 1.6 实现：V04（操作员解除隔离）
  return make_unhandled_result("ReleaseAmrRequested", std::nullopt, true);
}

HandleResult Orchestrator::handle_event(const NavFinished &)
{
  // 任务 1.6 实现：T05–T09、T14–T16、E1–E5
  return make_unhandled_result("NavFinished", std::nullopt, false);
}

HandleResult Orchestrator::handle_event(const StationFinished &)
{
  // 任务 1.6 实现：T10–T13、T17–T19、E1–E5
  return make_unhandled_result("StationFinished", std::nullopt, false);
}

HandleResult Orchestrator::handle_event(const TimerFired &)
{
  // 任务 1.6 实现：退避定时器、取消超时（T24）、E3
  return make_unhandled_result("TimerFired", std::nullopt, false);
}

HandleResult Orchestrator::handle_event(const DeviceOnline &)
{
  // 批次三实现：V05、E6，并触发调度轮询
  return make_unhandled_result("DeviceOnline", std::nullopt, false);
}

HandleResult Orchestrator::handle_event(const DeviceOffline &)
{
  // 批次三实现：V05、E6
  return make_unhandled_result("DeviceOffline", std::nullopt, false);
}

HandleResult Orchestrator::handle_event(const DeviceReadyChanged &)
{
  // 批次三实现：V05、E6，变为就绪时触发调度轮询
  return make_unhandled_result("DeviceReadyChanged", std::nullopt, false);
}

}  // namespace core
}  // namespace wcs
