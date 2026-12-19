// 业务定时器登记的实现。

#include "wcs_server/business_timers.hpp"

#include <stdexcept>
#include <string>
#include <utility>

namespace wcs
{
namespace server
{

BusinessTimers::BusinessTimers(FactQueue & queue, TimerPort & port)
: queue_(queue),
  port_(port)
{
}

bool BusinessTimers::is_registered(const std::string & timer_id, int generation) const
{
  return durations_sec_.count({timer_id, generation}) > 0;
}

void BusinessTimers::start(const core::StartTimer & timer)
{
  if (timer.timer_id.empty() || timer.duration_sec < 0 || timer.generation < 0) {
    throw std::logic_error(
            "StartTimer 的内容不合法：编号“" + timer.timer_id + "”，时长 " +
            std::to_string(timer.duration_sec) + "，代次 " + std::to_string(timer.generation));
  }
  if (is_registered(timer.timer_id, timer.generation)) {
    throw std::logic_error(
            "定时器已经登记过：编号“" + timer.timer_id + "”，代次 " +
            std::to_string(timer.generation));
  }

  if (timer.duration_sec == 0) {
    queue_.push(core::TimerFired{timer.timer_id, timer.generation});
  } else {
    port_.start(timer);
  }
  // 最后才登记：port 报错时不留下一个永远不会到期的登记。
  durations_sec_.emplace(
    std::make_pair(timer.timer_id, timer.generation), timer.duration_sec);
}

void BusinessTimers::cancel(const std::string & timer_id)
{
  bool has_port_timer = false;
  auto entry = durations_sec_.begin();
  while (entry != durations_sec_.end()) {
    if (entry->first.first != timer_id) {
      ++entry;
      continue;
    }
    if (entry->second > 0) {
      has_port_timer = true;
    }
    entry = durations_sec_.erase(entry);
  }

  // 先删登记再通知 port：即使 port 没能停住计时，迟到的到期也不会交给内核。
  if (has_port_timer) {
    port_.cancel(timer_id);
  }
}

bool BusinessTimers::take_expired(const core::TimerFired & fired)
{
  return durations_sec_.erase({fired.timer_id, fired.generation}) > 0;
}

}  // namespace server
}  // namespace wcs
