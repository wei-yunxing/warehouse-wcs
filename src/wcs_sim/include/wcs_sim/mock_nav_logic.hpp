// mock_nav_server 的判断规则：一个导航目标该继续还是结束、怎样结束。
// 不依赖 ROS，可以直接用构造的时长测试。

#ifndef WCS_SIM__MOCK_NAV_LOGIC_HPP_
#define WCS_SIM__MOCK_NAV_LOGIC_HPP_

#include <chrono>

namespace wcs
{
namespace sim
{

/// 检查当前目标时应当采取的动作。
enum class GoalAction
{
  CONTINUE,  // 还没到，继续行驶
  SUCCEED,   // 已到达，以成功结束
  CANCEL     // 以已取消结束
};

/// 目标被新目标抢占时的结束方式。
enum class PreemptedEnd
{
  CANCELED,  // 以已取消结束
  ABORTED    // 以中止结束
};

/// 判断本次检查对当前目标采取什么动作。
///
/// 取消优先：调用方已经被告知取消受理了，即使行驶时间同时用完，也不能再报告成功。
///
/// @param is_cancel_accepted 这个目标的取消请求是否已经受理
/// @param elapsed 从受理起经过的时间，取自单调时钟；负值（单调时钟下不会出现）按还没到处理
/// @param travel_time 行驶时长；经过的时间等于它就算到达。取值范围由调用方保证
/// @return 应当采取的动作
GoalAction decide_goal_action(
  bool is_cancel_accepted, std::chrono::steady_clock::duration elapsed,
  std::chrono::milliseconds travel_time);

/// 判断被新目标抢占的旧目标怎样结束。
///
/// @param is_cancel_accepted 旧目标的取消请求是否已经受理
/// @return 已受理取消时为已取消（调用方在等这个结论），否则为中止
PreemptedEnd decide_preempted_end(bool is_cancel_accepted);

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__MOCK_NAV_LOGIC_HPP_
