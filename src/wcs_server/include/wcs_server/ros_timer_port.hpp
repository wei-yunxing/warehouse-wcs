// 业务定时器（退避、取消超时）的 ROS 实现（03 第 4.3、7 节）。
// 只计时和报告到期，到期是否还有效由内核按 E3 判断。

#ifndef WCS_SERVER__ROS_TIMER_PORT_HPP_
#define WCS_SERVER__ROS_TIMER_PORT_HPP_

#include <functional>
#include <map>
#include <string>
#include <utility>

#include "rclcpp/rclcpp.hpp"

#include "wcs_core/commands.hpp"
#include "wcs_core/events.hpp"
#include "wcs_server/business_timers.hpp"

namespace wcs
{
namespace server
{

/// 用单调时钟计时，不受仿真时间影响。
///
/// 不加锁：成员函数和定时器回调须在同一个执行器线程中运行。
/// 销毁之前执行器必须已经停止，与 RosStationDriver 的要求相同：定时器回调捕获了 this，
/// 释放定时器不会让已经开始执行的回调退出（09 第 2.6 节）。
class RosTimerPort : public TimerPort
{
public:
  /// node 由调用方持有，必须比本对象活得更久。
  ///
  /// @param on_expired 到期时调用；不得让异常逃出，这里不捕获
  RosTimerPort(
    rclcpp::Node & node, const std::function<void(const core::TimerFired &)> & on_expired);

  // 复制之后，定时器回调仍指向原来的对象。
  RosTimerPort(const RosTimerPort &) = delete;
  RosTimerPort & operator=(const RosTimerPort &) = delete;

  /// 同编号同代次不会重复启动，由 BusinessTimers 保证，这里不检查。
  ///
  /// 创建定时器抛出的异常原样传出：按执行命令中的内部异常停止受理（04 第 4.6 节第 3 项）。
  void start(const core::StartTimer & timer) override;

  void cancel(const std::string & timer_id) override;

private:
  void handle_expired(const std::string & timer_id, int generation);

  rclcpp::Node & node_;
  std::function<void(const core::TimerFired &)> on_expired_;
  // 声明在最后，先释放：定时器回调会用到上面的成员。键是编号和代次。
  std::map<std::pair<std::string, int>, rclcpp::TimerBase::SharedPtr> timers_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__ROS_TIMER_PORT_HPP_
