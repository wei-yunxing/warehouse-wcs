// 三个话题的 ROS 实现。

#include "wcs_server/ros_topic_port.hpp"

#include <cstddef>

#include "rclcpp/rclcpp.hpp"

#include "wcs_server/ros_messages.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 事件和设备状态的发布队列深度。05 第 1.3 节只规定可靠、不保留历史，没有规定深度；
/// 这个值是实现选择：一次处理会连续发布多条，深度太小时，订阅端来不及确认就会丢。
constexpr std::size_t STREAM_DEPTH = 100;

/// 事件和设备状态的 QoS：可靠、不保留历史。
rclcpp::QoS make_stream_qos()
{
  return rclcpp::QoS(rclcpp::KeepLast(STREAM_DEPTH)).reliable().durability_volatile();
}

}  // namespace

RosTopicPort::RosTopicPort(rclcpp::Node & node)
: order_events_(
    node.create_publisher<wcs_interfaces::msg::OrderEvent>(
      "/wcs/order_events", make_stream_qos())),
  device_status_(
    node.create_publisher<wcs_interfaces::msg::DeviceStatus>(
      "/wcs/device_status", make_stream_qos())),
  // 保留最后一条：后连上的订阅端也要能知道系统是否已经停止受理。
  system_status_(
    node.create_publisher<wcs_interfaces::msg::SystemStatus>(
      "/wcs/system_status", rclcpp::QoS(rclcpp::KeepLast(1)).reliable().transient_local()))
{
}

CommCall RosTopicPort::prepare_order_event(const OrderEvent & event)
{
  // 不用节点时钟：use_sim_time 为 true 时它给出仿真时间，而 stamp 规定为系统时间（05）。
  const rclcpp::Time stamp = rclcpp::Clock(RCL_SYSTEM_TIME).now();
  return [publisher = order_events_, message = make_order_event_message(event, stamp)]() {
           publisher->publish(message);
         };
}

CommCall RosTopicPort::prepare_system_status(const SystemStatus & status)
{
  return [publisher = system_status_, message = make_system_status_message(status)]() {
           publisher->publish(message);
         };
}

CommCall RosTopicPort::prepare_device_status(const DeviceStatusView & view)
{
  return [publisher = device_status_, message = make_device_status_message(view)]() {
           publisher->publish(message);
         };
}

}  // namespace server
}  // namespace wcs
