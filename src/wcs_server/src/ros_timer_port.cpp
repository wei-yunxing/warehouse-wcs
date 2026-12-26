// 业务定时器 ROS 实现。

#include "wcs_server/ros_timer_port.hpp"

#include <chrono>
#include <functional>
#include <string>

#include "rclcpp/rclcpp.hpp"

namespace wcs
{
namespace server
{

RosTimerPort::RosTimerPort(
  rclcpp::Node & node, const std::function<void(const core::TimerFired &)> & on_expired)
: node_(node),
  on_expired_(on_expired)
{
}

void RosTimerPort::start(const core::StartTimer & timer)
{
  // create_wall_timer 用单调时钟。
  const rclcpp::TimerBase::SharedPtr ros_timer = node_.create_wall_timer(
    std::chrono::seconds(timer.duration_sec),
    [this, timer_id = timer.timer_id, generation = timer.generation]() {
      handle_expired(timer_id, generation);
    });
  timers_[{timer.timer_id, timer.generation}] = ros_timer;
}

void RosTimerPort::cancel(const std::string & timer_id)
{
  auto entry = timers_.begin();
  while (entry != timers_.end()) {
    if (entry->first.first == timer_id) {
      // 节点只持有弱引用，删掉这一份，定时器就销毁了，不会再触发。
      entry = timers_.erase(entry);
    } else {
      ++entry;
    }
  }
}

void RosTimerPort::handle_expired(const std::string & timer_id, int generation)
{
  // timer_id 指向定时器回调里保存的内容，删除定时器之前先复制一份。
  const core::TimerFired fired{timer_id, generation};
  // ROS 定时器是周期性的，这里只要一次。先删除再调用 on_expired：
  // 它可能启动或取消同编号的定时器。执行器在回调期间另持有一份，删除自己这份是安全的。
  timers_.erase({fired.timer_id, fired.generation});
  on_expired_(fired);
}

}  // namespace server
}  // namespace wcs
