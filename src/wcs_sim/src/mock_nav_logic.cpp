// mock_nav_server 判断规则的实现。

#include "wcs_sim/mock_nav_logic.hpp"

#include <chrono>

namespace wcs
{
namespace sim
{

GoalAction decide_goal_action(
  bool is_cancel_accepted, std::chrono::steady_clock::duration elapsed,
  std::chrono::milliseconds travel_time)
{
  // 先看取消，再看到达：两者同时成立时结论是已取消。
  if (is_cancel_accepted) {
    return GoalAction::CANCEL;
  }
  // 两种时长单位不同，chrono 换算到更细的单位后比较，不会因为取整而提前到达。
  if (elapsed >= travel_time) {
    return GoalAction::SUCCEED;
  }
  return GoalAction::CONTINUE;
}

PreemptedEnd decide_preempted_end(bool is_cancel_accepted)
{
  if (is_cancel_accepted) {
    return PreemptedEnd::CANCELED;
  }
  return PreemptedEnd::ABORTED;
}

}  // namespace sim
}  // namespace wcs
