// mock_nav_server 判断规则的测试。

#include <gtest/gtest.h>

#include <chrono>

#include "wcs_sim/mock_nav_logic.hpp"

using std::chrono::milliseconds;
using std::chrono::nanoseconds;
using wcs::sim::decide_goal_action;
using wcs::sim::decide_preempted_end;
using wcs::sim::GoalAction;
using wcs::sim::PreemptedEnd;

TEST(MockNavLogic, BeforeTravelTime_Continues)
{
  EXPECT_EQ(decide_goal_action(false, milliseconds(0), milliseconds(2000)), GoalAction::CONTINUE);
  EXPECT_EQ(decide_goal_action(false, milliseconds(500), milliseconds(2000)), GoalAction::CONTINUE);
  // 单调时钟下不会出现负值；真传进来时也不能当成到达。
  EXPECT_EQ(decide_goal_action(false, milliseconds(-1), milliseconds(2000)), GoalAction::CONTINUE);
}

// 下面三个测试都取行驶时长参数的最小值、默认值和最大值。
TEST(MockNavLogic, JustShortOfTravelTime_Continues)
{
  for (const milliseconds travel : {milliseconds(1), milliseconds(2000), milliseconds(3600000)}) {
    EXPECT_EQ(
      decide_goal_action(false, travel - milliseconds(1), travel), GoalAction::CONTINUE) <<
      travel.count();
    // 差 1 纳秒也不算到达：比较之前不能先取整到毫秒。
    EXPECT_EQ(
      decide_goal_action(false, travel - nanoseconds(1), travel), GoalAction::CONTINUE) <<
      travel.count();
  }
}

TEST(MockNavLogic, ExactlyTravelTime_Succeeds)
{
  for (const milliseconds travel : {milliseconds(1), milliseconds(2000), milliseconds(3600000)}) {
    EXPECT_EQ(decide_goal_action(false, travel, travel), GoalAction::SUCCEED) << travel.count();
  }
}

TEST(MockNavLogic, BeyondTravelTime_Succeeds)
{
  for (const milliseconds travel : {milliseconds(1), milliseconds(2000), milliseconds(3600000)}) {
    EXPECT_EQ(
      decide_goal_action(false, travel + milliseconds(1), travel), GoalAction::SUCCEED) <<
      travel.count();
  }
}

TEST(MockNavLogic, CancelAcceptedBeforeTravelTime_Canceled)
{
  EXPECT_EQ(decide_goal_action(true, milliseconds(0), milliseconds(2000)), GoalAction::CANCEL);
  EXPECT_EQ(decide_goal_action(true, milliseconds(1999), milliseconds(2000)), GoalAction::CANCEL);
}

TEST(MockNavLogic, CancelAcceptedAfterTravelTime_Canceled)
{
  EXPECT_EQ(decide_goal_action(true, milliseconds(2000), milliseconds(2000)), GoalAction::CANCEL);
  EXPECT_EQ(decide_goal_action(true, milliseconds(2001), milliseconds(2000)), GoalAction::CANCEL);
}

TEST(MockNavLogic, PreemptedWithoutCancel_Aborted)
{
  EXPECT_EQ(decide_preempted_end(false), PreemptedEnd::ABORTED);
}

TEST(MockNavLogic, PreemptedAfterCancelAccepted_Canceled)
{
  EXPECT_EQ(decide_preempted_end(true), PreemptedEnd::CANCELED);
}
