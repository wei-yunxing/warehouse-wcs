// ROS 消息与外壳类型的互相转换（05 第 1.1、1.3 节，03 第 7 节）。
// 只复制内容、转换类型，不判断业务，也不写日志：请求是否合法由内核判断。
//
// OrderEvent、SystemStatus 与消息类型同名，这里消息类型一律写完整的命名空间。

#ifndef WCS_SERVER__ROS_MESSAGES_HPP_
#define WCS_SERVER__ROS_MESSAGES_HPP_

#include "rclcpp/time.hpp"
#include "wcs_interfaces/msg/device_status.hpp"
#include "wcs_interfaces/msg/order_event.hpp"
#include "wcs_interfaces/msg/system_status.hpp"
#include "wcs_interfaces/srv/cancel_order.hpp"
#include "wcs_interfaces/srv/get_amr.hpp"
#include "wcs_interfaces/srv/get_order.hpp"
#include "wcs_interfaces/srv/release_amr.hpp"
#include "wcs_interfaces/srv/resolve_order.hpp"
#include "wcs_interfaces/srv/submit_order.hpp"

#include "wcs_core/events.hpp"
#include "wcs_server/device_status_view.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/service_reply.hpp"
#include "wcs_server/status_view.hpp"
#include "wcs_server/system_status.hpp"

namespace wcs
{
namespace server
{

// 请求 → 内核事件。字符串原样复制，不裁剪、不检查，空串照样传。

core::OrderSubmitted make_submit_event(
  const wcs_interfaces::srv::SubmitOrder::Request & request);
core::CancelRequested make_cancel_event(
  const wcs_interfaces::srv::CancelOrder::Request & request);
/// 货物位置经 to_cargo_location 转换，不合法的值得到 UNKNOWN（T26）。
core::ResolveRequested make_resolve_event(
  const wcs_interfaces::srv::ResolveOrder::Request & request);
core::ReleaseAmrRequested make_release_event(
  const wcs_interfaces::srv::ReleaseAmr::Request & request);

// 应答 → 消息。OrderView、AmrView 的 damages 不对外，转换时略去：
// 由调用方交给 EventProcessor::report_problems。

wcs_interfaces::srv::SubmitOrder::Response make_submit_response(const SubmitReply & reply);
wcs_interfaces::srv::CancelOrder::Response make_cancel_response(const ServiceReply & reply);
wcs_interfaces::srv::ResolveOrder::Response make_resolve_response(const ResolveReply & reply);
wcs_interfaces::srv::ReleaseAmr::Response make_release_response(const ServiceReply & reply);
wcs_interfaces::srv::GetOrder::Response make_order_response(const OrderView & view);
wcs_interfaces::srv::GetAmr::Response make_amr_response(const AmrView & view);

// 话题

/// @param stamp 发布时的系统时间（05 OrderEvent）。不能用节点时钟：use_sim_time 为 true 时
///   节点时钟给出的是仿真时间。
wcs_interfaces::msg::OrderEvent make_order_event_message(
  const OrderEvent & event, const rclcpp::Time & stamp);
/// view 的 damages 同样不对外，处理方式同上。
wcs_interfaces::msg::DeviceStatus make_device_status_message(const DeviceStatusView & view);
wcs_interfaces::msg::SystemStatus make_system_status_message(const SystemStatus & status);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__ROS_MESSAGES_HPP_
