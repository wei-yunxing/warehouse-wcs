// 业务定时器（退避、取消超时）的登记（03 第 4.3 节，E3）。

#ifndef WCS_SERVER__BUSINESS_TIMERS_HPP_
#define WCS_SERVER__BUSINESS_TIMERS_HPP_

#include <map>
#include <string>
#include <utility>

#include "wcs_core/commands.hpp"
#include "wcs_core/events.hpp"
#include "wcs_server/fact_queue.hpp"

namespace wcs
{
namespace server
{

/// 真正计时的一方。节点用 ROS 定时器实现，测试用假的实现。
class TimerPort
{
public:
  virtual ~TimerPort() = default;

  /// 开始计时，到期时报告 timer 中的编号和代次。同一编号可能有几个代次同时在计时。
  virtual void start(const core::StartTimer & timer) = 0;

  /// 停止这个编号的全部计时。
  virtual void cancel(const std::string & timer_id) = 0;
};

/// 按“编号 + 代次”登记业务定时器，判断到期时要不要交给内核。
///
/// 本类不读时钟，也不判断代次是否过期：到期是否还有效由内核按 E3 判断。
class BusinessTimers
{
public:
  /// queue 和 port 由调用方持有，必须比本对象活得更久。
  BusinessTimers(FactQueue & queue, TimerPort & port);

  /// 同编号同代次是否还在登记中，整批预检用。
  bool is_registered(const std::string & timer_id, int generation) const;

  /// 执行 StartTimer：登记并开始计时。
  ///
  /// 时长为 0 时不经过 port，直接把到期放到队尾，与其他事实按同一个顺序处理。
  ///
  /// @throws std::logic_error 编号为空，时长或代次为负，或同编号同代次还在登记中。
  ///   这些都是程序自身错误，抛出时没有登记，也没有开始计时
  void start(const core::StartTimer & timer);

  /// 执行 CancelTimer：删除这个编号全部代次的登记。没有登记时什么也不做。
  void cancel(const std::string & timer_id);

  /// 定时器到期时调用，不论到期来自 port 还是来自队列。
  ///
  /// 登记存在时删除登记，所以同一次到期只会交给内核一次。
  ///
  /// @return true 表示调用方要把 fired 交给内核；false 表示没有登记（例如已经被
  ///   CancelTimer 作废），调用方只写日志
  bool take_expired(const core::TimerFired & fired);

private:
  FactQueue & queue_;
  TimerPort & port_;
  std::map<std::pair<std::string, int>, int> durations_sec_;  // 编号和代次 → 时长
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__BUSINESS_TIMERS_HPP_
