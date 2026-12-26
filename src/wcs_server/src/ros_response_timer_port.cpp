// 受理计时 ROS 实现。

#include "wcs_server/ros_response_timer_port.hpp"

#include <chrono>
#include <functional>
#include <string>

#include "rclcpp/rclcpp.hpp"

namespace wcs
{
namespace server
{

RosResponseTimerPort::RosResponseTimerPort(
  rclcpp::Node & node, std::chrono::seconds timeout,
  const std::function<void(const std::string &)> & on_expired)
: node_(node),
  timeout_(timeout),
  on_expired_(on_expired)
{
}

void RosResponseTimerPort::start(const std::string & op_id)
{
  const rclcpp::TimerBase::SharedPtr ros_timer = node_.create_wall_timer(
    timeout_, [this, op_id]() {handle_expired(op_id);});
  // 同一操作号只发送一次；万一再次调用，按接口“从现在起计时”重新开始。
  timers_[op_id] = ros_timer;
}

void RosResponseTimerPort::handle_expired(const std::string & op_id)
{
  // 次序和理由同 RosTimerPort::handle_expired。
  const std::string expired_op_id = op_id;
  timers_.erase(expired_op_id);
  on_expired_(expired_op_id);
}

}  // namespace server
}  // namespace wcs
