// 三个话题的 ROS 实现：把外壳给出的内容转换成消息并发布（05 第 1.1、1.3 节）。
// 什么时候发布、按什么次序、出错怎么办，由 OutputPublisher 决定。

#ifndef WCS_SERVER__ROS_TOPIC_PORT_HPP_
#define WCS_SERVER__ROS_TOPIC_PORT_HPP_

#include "rclcpp/rclcpp.hpp"
#include "wcs_interfaces/msg/device_status.hpp"
#include "wcs_interfaces/msg/order_event.hpp"
#include "wcs_interfaces/msg/system_status.hpp"

#include "wcs_server/device_status_view.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/output_publisher.hpp"
#include "wcs_server/system_status.hpp"

namespace wcs
{
namespace server
{

/// 发布 /wcs/order_events、/wcs/device_status 和 /wcs/system_status。
///
/// 单独成类，不由节点类实现 TopicPort：节点已经继承 rclcpp::Node，再继承就是多重继承
/// （09 第 2.3 节）。
///
/// 三个 prepare 函数都先转换好消息，返回的调用里只有 publish：转换放进返回的调用，
/// 转换中的程序错误会被当成通信故障（04 第 4.6 节“对外输出出错”）。
class RosTopicPort : public TopicPort
{
public:
  /// 创建三个发布端。node 只在构造时使用。
  explicit RosTopicPort(rclcpp::Node & node);

  /// 在这里取发布时间 stamp。
  CommCall prepare_order_event(const OrderEvent & event) override;
  CommCall prepare_system_status(const SystemStatus & status) override;
  CommCall prepare_device_status(const DeviceStatusView & view) override;

private:
  // 发布端由本对象和准备好、还没有执行的调用共同持有。
  rclcpp::Publisher<wcs_interfaces::msg::OrderEvent>::SharedPtr order_events_;
  rclcpp::Publisher<wcs_interfaces::msg::DeviceStatus>::SharedPtr device_status_;
  rclcpp::Publisher<wcs_interfaces::msg::SystemStatus>::SharedPtr system_status_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__ROS_TOPIC_PORT_HPP_
