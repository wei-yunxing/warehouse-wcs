// 等待受理应答计时的 ROS 实现（04 第 4.5 节 goal_response_timeout_sec）。

#ifndef WCS_SERVER__ROS_RESPONSE_TIMER_PORT_HPP_
#define WCS_SERVER__ROS_RESPONSE_TIMER_PORT_HPP_

#include <chrono>
#include <functional>
#include <map>
#include <string>

#include "rclcpp/rclcpp.hpp"

#include "wcs_server/command_executor.hpp"

namespace wcs
{
namespace server
{

/// 用单调时钟计时，不受仿真时间影响。
///
/// 没有取消：收到受理或拒绝之后照常到期，由到期的一方复查状态（03 第 7 节）。
/// 线程和销毁次序的要求与 RosTimerPort 相同。
class RosResponseTimerPort : public ResponseTimerPort
{
public:
  /// node 由调用方持有，必须比本对象活得更久。
  ///
  /// @param timeout    正整数秒，启动参数校验时已经保证
  /// @param on_expired 到期时用操作号调用；不得让异常逃出，这里不捕获
  RosResponseTimerPort(
    rclcpp::Node & node, std::chrono::seconds timeout,
    const std::function<void(const std::string &)> & on_expired);

  // 复制之后，定时器回调仍指向原来的对象。
  RosResponseTimerPort(const RosResponseTimerPort &) = delete;
  RosResponseTimerPort & operator=(const RosResponseTimerPort &) = delete;

  /// 创建定时器抛出的异常原样传出，处理方式同 RosTimerPort::start。
  void start(const std::string & op_id) override;

private:
  void handle_expired(const std::string & op_id);

  rclcpp::Node & node_;
  std::chrono::seconds timeout_;
  std::function<void(const std::string &)> on_expired_;
  // 声明在最后，先释放：定时器回调会用到上面的成员。键是操作号。
  std::map<std::string, rclcpp::TimerBase::SharedPtr> timers_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__ROS_RESPONSE_TIMER_PORT_HPP_
