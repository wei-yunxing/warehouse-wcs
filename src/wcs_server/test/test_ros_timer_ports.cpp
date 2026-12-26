// 两个定时器实现的测试（04 第 3.1 节 E3、第 4.5 节）。用真实的执行器，按真实时间等待。
// 时间只断言下限：执行器繁忙时可能晚到（04 第 4.5 节）。

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <string>

#include "rclcpp/rclcpp.hpp"

#include "driver_test_bench.hpp"
#include "wcs_core/commands.hpp"
#include "wcs_core/events.hpp"
#include "wcs_server/ros_response_timer_port.hpp"
#include "wcs_server/ros_timer_port.hpp"

using std::chrono::milliseconds;
using std::chrono::nanoseconds;
using std::chrono::seconds;
using std::chrono::steady_clock;
using wcs::core::StartTimer;
using wcs::core::TimerFired;
using wcs::server::RosResponseTimerPort;
using wcs::server::RosTimerPort;

namespace
{

/// 确认“不再触发”“不会触发”的时长，比测试用的 1 秒定时周期长。
constexpr milliseconds MORE_THAN_ONE_PERIOD(1200);

/// ROS 定时器所用时钟的当前读数，只用来算间隔。
/// 不用 steady_clock 量定时器的间隔：系统校时会微调它的快慢，而 ROS 定时器的时钟不受影响，
/// 量出来可能比定时周期短零点几毫秒。
nanoseconds ros_steady_now()
{
  rclcpp::Clock clock(RCL_STEADY_TIME);
  return nanoseconds(clock.now().nanoseconds());
}

/// 节点、执行器和 spin_until 用驱动测试的夹具。
class RosTimerPortsTest : public DriverTestBench
{
protected:
  /// 记下一次业务定时器到期的编号和代次。
  void record(const TimerFired & fired)
  {
    fired_.push_back(fired.timer_id + " " + std::to_string(fired.generation));
  }

  /// 收发固定的时间。
  void spin_for(milliseconds duration)
  {
    const auto deadline = steady_clock::now() + duration;
    while (steady_clock::now() < deadline) {
      executor_.spin_once(milliseconds(10));
    }
  }

  Lines fired_;    // 业务定时器的到期，“编号 代次”
  Lines expired_;  // 受理计时的到期，操作号
};

}  // namespace

TEST_F(RosTimerPortsTest, E3_BusinessTimer_ExpiresOnceWithIdAndGeneration)
{
  nanoseconds expired_at{0};
  RosTimerPort port(*driver_node_, [&](const TimerFired & fired) {
      expired_at = ros_steady_now();
      record(fired);
    });

  const auto started_at = ros_steady_now();
  port.start(StartTimer{"backoff", 1, 7});

  ASSERT_TRUE(spin_until([this]() {return !fired_.empty();}));
  EXPECT_GE(expired_at - started_at, seconds(1));
  spin_for(MORE_THAN_ONE_PERIOD);
  EXPECT_EQ(fired_, (Lines{"backoff 7"}));
}

// 同一编号的两个代次和另一个编号同时计时；被取消的编号两个代次都不触发。
TEST_F(RosTimerPortsTest, BusinessTimer_CancelStopsAllGenerationsOfOneIdOnly)
{
  RosTimerPort port(*driver_node_, [this](const TimerFired & fired) {record(fired);});

  port.start(StartTimer{"backoff", 1, 1});
  port.start(StartTimer{"backoff", 1, 2});
  port.start(StartTimer{"cancel-timeout", 1, 3});
  port.start(StartTimer{"canceled", 1, 4});
  port.start(StartTimer{"canceled", 1, 5});
  port.cancel("canceled");
  port.cancel("never-started");

  ASSERT_TRUE(spin_until([this]() {return fired_.size() >= 3u;}));
  // 被取消的两个最后启动，没有停住的话会紧接着到期。
  spin_quiet_period();
  std::sort(fired_.begin(), fired_.end());
  EXPECT_EQ(fired_, (Lines{"backoff 1", "backoff 2", "cancel-timeout 3"}));
}

TEST_F(RosTimerPortsTest, BusinessTimer_StartNextGenerationInExpiry_ExpiresAgain)
{
  RosTimerPort port(*driver_node_, [&](const TimerFired & fired) {
      record(fired);
      if (fired.generation == 1) {
        port.start(StartTimer{fired.timer_id, 1, 2});
      }
    });

  port.start(StartTimer{"backoff", 1, 1});

  ASSERT_TRUE(spin_until([this]() {return fired_.size() >= 2u;}));
  EXPECT_EQ(fired_, (Lines{"backoff 1", "backoff 2"}));
}

// 两个代次几乎同时到期，先启动的先执行，它在回调里取消另一个。
TEST_F(RosTimerPortsTest, BusinessTimer_CancelOtherGenerationInExpiry_OtherDoesNotExpire)
{
  RosTimerPort port(*driver_node_, [&](const TimerFired & fired) {
      record(fired);
      port.cancel(fired.timer_id);
    });

  port.start(StartTimer{"backoff", 1, 1});
  port.start(StartTimer{"backoff", 1, 2});

  ASSERT_TRUE(spin_until([this]() {return !fired_.empty();}));
  spin_quiet_period();
  EXPECT_EQ(fired_, (Lines{"backoff 1"}));
}

TEST_F(RosTimerPortsTest, BothTimers_SimTimeWithoutClock_ExpireByRealTime)
{
  const auto node = std::make_shared<rclcpp::Node>(
    "sim_time_node",
    rclcpp::NodeOptions().parameter_overrides({rclcpp::Parameter("use_sim_time", true)}));
  // 节点时钟确实在用仿真时间：没有 /clock，它不会走。
  ASSERT_TRUE(node->get_clock()->ros_time_is_active());
  executor_.add_node(node);
  RosTimerPort timers(*node, [this](const TimerFired & fired) {record(fired);});
  RosResponseTimerPort responses(
    *node, seconds(1), [this](const std::string & op_id) {expired_.push_back(op_id);});

  const auto started_at = ros_steady_now();
  timers.start(StartTimer{"backoff", 1, 1});
  responses.start("O-1/1");

  ASSERT_TRUE(spin_until([this]() {return !fired_.empty() && !expired_.empty();}));
  EXPECT_GE(ros_steady_now() - started_at, seconds(1));
  EXPECT_EQ(fired_, (Lines{"backoff 1"}));
  EXPECT_EQ(expired_, (Lines{"O-1/1"}));
}

TEST_F(RosTimerPortsTest, ResponseTimer_EachOperationExpiresOnce_AndCanStartInExpiry)
{
  std::map<std::string, nanoseconds> started_at;
  std::map<std::string, nanoseconds> expired_at;
  RosResponseTimerPort port(*driver_node_, seconds(1), [&](const std::string & op_id) {
      expired_.push_back(op_id);
      expired_at[op_id] = ros_steady_now();
      if (op_id == "O-1/1") {
        started_at["O-3/1"] = ros_steady_now();
        port.start("O-3/1");
      }
    });

  started_at["O-1/1"] = ros_steady_now();
  port.start("O-1/1");
  spin_for(milliseconds(300));
  started_at["O-2/1"] = ros_steady_now();
  port.start("O-2/1");

  ASSERT_TRUE(spin_until([this]() {return expired_.size() >= 3u;}));
  spin_for(MORE_THAN_ONE_PERIOD);
  ASSERT_EQ(expired_, (Lines{"O-1/1", "O-2/1", "O-3/1"}));
  for (const std::string & op_id : expired_) {
    EXPECT_GE(expired_at.at(op_id) - started_at.at(op_id), seconds(1)) << op_id;
  }
}

TEST_F(RosTimerPortsTest, BothTimers_DestroyedWhileTiming_NeverCallBack)
{
  {
    RosTimerPort timers(*driver_node_, [this](const TimerFired & fired) {record(fired);});
    RosResponseTimerPort responses(
      *driver_node_, seconds(1), [this](const std::string & op_id) {expired_.push_back(op_id);});
    timers.start(StartTimer{"backoff", 1, 1});
    responses.start("O-1/1");
    // 先收发一会儿，让执行器已经在等这两个定时器。
    spin_for(milliseconds(100));
  }

  spin_for(MORE_THAN_ONE_PERIOD);

  EXPECT_TRUE(fired_.empty());
  EXPECT_TRUE(expired_.empty());
}
