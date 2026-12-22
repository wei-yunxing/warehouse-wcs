// 虚拟导航服务器的测试：同一进程内用真实的动作客户端收发，验证客户端实际看到的结果。

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"

#include "wcs_sim/mock_nav_server.hpp"

using nav2_msgs::action::NavigateToPose;
using rclcpp_action::GoalStatus;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using wcs::sim::MockNavServer;

namespace
{

using ClientGoalHandle = rclcpp_action::ClientGoalHandle<NavigateToPose>;
using CancelResponse = rclcpp_action::Client<NavigateToPose>::CancelResponse;
using ResultFuture = std::shared_future<ClientGoalHandle::WrappedResult>;

/// 等待条件成立的上限。只在出错时才会等这么久。
constexpr std::chrono::seconds WAIT_LIMIT(10);

/// 带测试命名空间的节点选项；overrides 是启动时给出的参数。
rclcpp::NodeOptions make_options(const std::vector<rclcpp::Parameter> & overrides)
{
  rclcpp::NodeOptions options;
  options.arguments({"--ros-args", "-r", "__ns:=/test_robot"});
  options.parameter_overrides(overrides);
  return options;
}

rclcpp::NodeOptions make_options_with_travel_time(std::int64_t travel_time_ms)
{
  return make_options({rclcpp::Parameter("travel_time_ms", travel_time_ms)});
}

bool is_ready(const ResultFuture & result)
{
  return result.wait_for(milliseconds(0)) == std::future_status::ready;
}

class MockNavServerTest : public ::testing::Test
{
protected:
  static void SetUpTestSuite() {rclcpp::init(0, nullptr);}
  static void TearDownTestSuite() {rclcpp::shutdown();}

  void start(std::int64_t travel_time_ms)
  {
    server_ = std::make_shared<MockNavServer>(make_options_with_travel_time(travel_time_ms));
    client_node_ = std::make_shared<rclcpp::Node>("test_client");
    client_ = rclcpp_action::create_client<NavigateToPose>(
      client_node_, "/test_robot/navigate_to_pose");
    executor_.add_node(server_);
    executor_.add_node(client_node_);
    ASSERT_TRUE(spin_until([this]() {return client_->action_server_is_ready();}));
  }

  /// 收发消息直到条件成立；超过上限返回 false。
  bool spin_until(const std::function<bool()> & condition)
  {
    const auto deadline = steady_clock::now() + WAIT_LIMIT;
    while (!condition()) {
      if (steady_clock::now() >= deadline) {
        return false;
      }
      executor_.spin_once(milliseconds(10));
    }
    return true;
  }

  /// 收发消息一段固定的时间。
  void spin_for(milliseconds duration)
  {
    const auto deadline = steady_clock::now() + duration;
    while (steady_clock::now() < deadline) {
      executor_.spin_once(milliseconds(10));
    }
  }

  /// 发送一个目标，位姿全为默认值；返回受理后的句柄，被拒绝或超时返回空指针。
  ClientGoalHandle::SharedPtr send_goal()
  {
    const auto response = client_->async_send_goal(NavigateToPose::Goal());
    if (!spin_until(
        [&response]() {
          return response.wait_for(milliseconds(0)) == std::future_status::ready;
        }))
    {
      return nullptr;
    }
    return response.get();
  }

  /// 取消一个目标，返回取消请求的返回码；超时记为失败。
  std::int8_t cancel_goal(const ClientGoalHandle::SharedPtr & goal)
  {
    const auto response = client_->async_cancel_goal(goal);
    if (!spin_until(
        [&response]() {
          return response.wait_for(milliseconds(0)) == std::future_status::ready;
        }))
    {
      ADD_FAILURE() << "没有收到取消应答";
      return CancelResponse::ERROR_REJECTED;
    }
    return response.get()->return_code;
  }

  bool wait_result(const ResultFuture & result)
  {
    return spin_until([&result]() {return is_ready(result);});
  }

  rclcpp::executors::SingleThreadedExecutor executor_;
  std::shared_ptr<MockNavServer> server_;
  rclcpp::Node::SharedPtr client_node_;
  rclcpp_action::Client<NavigateToPose>::SharedPtr client_;
};

}  // namespace

// 位姿全为默认值，坐标系名为空，真实的导航无法执行；能成功说明服务器不检查位姿。
// 行驶时长取得比默认值 2000 长：参数若没有生效、仍按默认值计时，结果会提前到达。
TEST_F(MockNavServerTest, DefaultPose_SucceedsAfterTravelTime)
{
  start(2500);
  const auto sent_at = steady_clock::now();
  const auto goal = send_goal();
  ASSERT_NE(goal, nullptr);
  const ResultFuture result = client_->async_get_result(goal);
  ASSERT_TRUE(wait_result(result));
  EXPECT_EQ(result.get().code, rclcpp_action::ResultCode::SUCCEEDED);
  EXPECT_GE(steady_clock::now() - sent_at, milliseconds(2500));
  EXPECT_FALSE(server_->has_failed());
}

TEST_F(MockNavServerTest, CancelRequested_Canceled)
{
  start(60000);
  const auto goal = send_goal();
  ASSERT_NE(goal, nullptr);
  const ResultFuture result = client_->async_get_result(goal);
  EXPECT_EQ(cancel_goal(goal), CancelResponse::ERROR_NONE);
  ASSERT_TRUE(wait_result(result));
  EXPECT_EQ(result.get().code, rclcpp_action::ResultCode::CANCELED);
  EXPECT_FALSE(server_->has_failed());
}

TEST_F(MockNavServerTest, NewGoalWhileExecuting_OldAborted)
{
  start(60000);
  const auto old_goal = send_goal();
  ASSERT_NE(old_goal, nullptr);
  const ResultFuture old_result = client_->async_get_result(old_goal);

  const auto new_goal = send_goal();
  ASSERT_NE(new_goal, nullptr);
  const ResultFuture new_result = client_->async_get_result(new_goal);
  ASSERT_TRUE(wait_result(old_result));
  EXPECT_EQ(old_result.get().code, rclcpp_action::ResultCode::ABORTED);

  // 新目标仍在执行：没有结果，并且取消返回 ERROR_NONE（已结束的目标返回 ERROR_GOAL_TERMINATED）。
  // 不看客户端句柄上的状态：“执行中”只发布一次，可能早于客户端登记这个句柄，之后不会再收到。
  EXPECT_FALSE(is_ready(new_result));
  EXPECT_EQ(cancel_goal(new_goal), CancelResponse::ERROR_NONE);
  ASSERT_TRUE(wait_result(new_result));
  EXPECT_EQ(new_result.get().code, rclcpp_action::ResultCode::CANCELED);
  EXPECT_FALSE(server_->has_failed());
}

TEST_F(MockNavServerTest, NewGoalWhileExecuting_TimedFromItsOwnAcceptance)
{
  start(600);
  const auto old_goal = send_goal();
  ASSERT_NE(old_goal, nullptr);
  // 让旧目标先走一段。沿用旧的受理时刻时，新目标约 200 ms 就会“到达”。
  spin_for(milliseconds(400));

  const auto sent_at = steady_clock::now();
  const auto new_goal = send_goal();
  ASSERT_NE(new_goal, nullptr);
  const ResultFuture new_result = client_->async_get_result(new_goal);
  ASSERT_TRUE(wait_result(new_result));
  EXPECT_EQ(new_result.get().code, rclcpp_action::ResultCode::SUCCEEDED);
  EXPECT_GE(steady_clock::now() - sent_at, milliseconds(600));
  EXPECT_FALSE(server_->has_failed());
}

TEST_F(MockNavServerTest, NewGoalAfterFinished_BothSucceed)
{
  start(200);
  const auto first_goal = send_goal();
  ASSERT_NE(first_goal, nullptr);
  const ResultFuture first_result = client_->async_get_result(first_goal);
  ASSERT_TRUE(wait_result(first_result));
  EXPECT_EQ(first_result.get().code, rclcpp_action::ResultCode::SUCCEEDED);

  const auto second_goal = send_goal();
  ASSERT_NE(second_goal, nullptr);
  const ResultFuture second_result = client_->async_get_result(second_goal);
  ASSERT_TRUE(wait_result(second_result));
  EXPECT_EQ(second_result.get().code, rclcpp_action::ResultCode::SUCCEEDED);
  // 服务器每次发布状态都带上还记得的全部目标，所以能看出第一个目标有没有被改动。
  EXPECT_EQ(first_result.get().code, rclcpp_action::ResultCode::SUCCEEDED);
  EXPECT_EQ(first_goal->get_status(), GoalStatus::STATUS_SUCCEEDED);
  EXPECT_FALSE(server_->has_failed());
}

// 进程退出时，调用方应当看到“已受理没有结果”（04 第 4.7 节）。
TEST_F(MockNavServerTest, DestroyedWhileExecuting_NoResultSent)
{
  start(60000);
  const auto goal = send_goal();
  ASSERT_NE(goal, nullptr);
  const ResultFuture result = client_->async_get_result(goal);
  // 服务器收到取结果请求之后，补发的结果才会送到客户端，而客户端看不到请求何时送达，
  // 所以固定收发一段时间。等待不足时这个测试会误通过，不会误报失败。
  spin_for(milliseconds(200));
  ASSERT_FALSE(is_ready(result));

  const std::weak_ptr<MockNavServer> destroyed_server = server_;
  executor_.remove_node(server_);
  server_.reset();
  ASSERT_TRUE(destroyed_server.expired());
  spin_for(milliseconds(500));
  EXPECT_FALSE(is_ready(result));
}

TEST_F(MockNavServerTest, TravelTimeOutOfRange_ConstructionThrows)
{
  for (const std::int64_t travel_time_ms : {0, -1, 3600001}) {
    EXPECT_THROW(
      std::make_shared<MockNavServer>(make_options_with_travel_time(travel_time_ms)),
      rclcpp::exceptions::InvalidParameterValueException) << travel_time_ms;
  }
}

TEST_F(MockNavServerTest, TravelTimeNotInteger_ConstructionThrows)
{
  EXPECT_THROW(
    std::make_shared<MockNavServer>(
      make_options({rclcpp::Parameter("travel_time_ms", std::string("2000"))})),
    rclcpp::exceptions::InvalidParameterTypeException);
}

TEST_F(MockNavServerTest, TravelTimeAtBounds_Accepted)
{
  for (const std::int64_t travel_time_ms : {1, 3600000}) {
    const auto server =
      std::make_shared<MockNavServer>(make_options_with_travel_time(travel_time_ms));
    EXPECT_EQ(server->get_parameter("travel_time_ms").as_int(), travel_time_ms);
  }
}

TEST_F(MockNavServerTest, TravelTimeNotSet_DefaultUsed)
{
  const auto server = std::make_shared<MockNavServer>(make_options({}));
  EXPECT_EQ(server->get_parameter("travel_time_ms").as_int(), 2000);
}

TEST_F(MockNavServerTest, TravelTimeChangedAtRuntime_Rejected)
{
  const auto server = std::make_shared<MockNavServer>(make_options_with_travel_time(300));
  EXPECT_FALSE(server->set_parameter(rclcpp::Parameter("travel_time_ms", 500)).successful);
  EXPECT_EQ(server->get_parameter("travel_time_ms").as_int(), 300);
}
