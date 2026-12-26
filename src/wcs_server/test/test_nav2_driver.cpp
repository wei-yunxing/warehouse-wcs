// Nav2 驱动的测试：同一进程内用真实的动作服务器收发，核对服务器收到的内容和驱动上报的事实
// （03 第 5、7 节，04 第 4.5 节）。

#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"

#include "wcs_core/orchestrator.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/device_config.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/nav2_driver.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"

using nav2_msgs::action::NavigateToPose;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using wcs::core::StationRole;
using wcs::server::CallbackFailure;
using wcs::server::CallbackKind;
using wcs::server::CancelReplied;
using wcs::server::CheckLogRecord;
using wcs::server::CheckRecorder;
using wcs::server::DeviceConfig;
using wcs::server::DeviceFactSink;
using wcs::server::FactQueue;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::LogLevel;
using wcs::server::Nav2Driver;
using wcs::server::NavGoal;
using wcs::server::NavResultReceived;
using wcs::server::SendCall;
using wcs::server::ServerCheck;
using wcs::server::ShellFact;
using wcs::server::StationConfig;
using wcs::server::StationPose;
using wcs::server::WriteLog;

namespace
{

using Lines = std::vector<std::string>;
using ServerGoalHandle = rclcpp_action::ServerGoalHandle<NavigateToPose>;

/// 等待条件成立的上限。只在出错时才会等这么久。
constexpr std::chrono::seconds WAIT_LIMIT(10);

/// 确认“没有发生”时的收发时长。等待不足时测试会误通过，不会误报失败。
constexpr milliseconds QUIET_PERIOD(200);

/// 通信上下文，每个测试一个。
class RosSession
{
public:
  RosSession() {rclcpp::init(0, nullptr);}
  ~RosSession() {rclcpp::shutdown();}
};

/// 一辆车的动作服务器：记下收到的请求，怎样答复由测试决定。
class NavServer
{
public:
  NavServer(rclcpp::Node & node, const std::string & amr_id)
  : action_server_(rclcpp_action::create_server<NavigateToPose>(
        &node, "/" + amr_id + "/navigate_to_pose",
        [this](
          const rclcpp_action::GoalUUID & goal_id,
          const std::shared_ptr<const NavigateToPose::Goal> & goal) {
          goal_ids_.push_back(goal_id);
          goals_.push_back(*goal);
          return goal_response_;
        },
        [this](const std::shared_ptr<ServerGoalHandle> & handle) {
          canceled_ids_.push_back(handle->get_goal_id());
          return cancel_response_;
        },
        [this](const std::shared_ptr<ServerGoalHandle> & handle) {handles_.push_back(handle);}))
  {
  }

  rclcpp_action::GoalResponse goal_response_ = rclcpp_action::GoalResponse::ACCEPT_AND_EXECUTE;
  rclcpp_action::CancelResponse cancel_response_ = rclcpp_action::CancelResponse::ACCEPT;
  std::vector<rclcpp_action::GoalUUID> goal_ids_;
  std::vector<NavigateToPose::Goal> goals_;
  std::vector<rclcpp_action::GoalUUID> canceled_ids_;
  std::vector<std::shared_ptr<ServerGoalHandle>> handles_;  // 已受理的目标，按到达次序

private:
  // 声明在最后，先释放：句柄若在动作服务器仍在时析构，服务器会给客户端补发“已取消”。
  rclcpp_action::Server<NavigateToPose>::SharedPtr action_server_;
};

/// 两个工作站的 x、y、yaw 都不同，yaw 一正一负。
DeviceConfig make_config()
{
  DeviceConfig config;
  config.stations = {
    StationConfig{"station_a", StationRole{true, false}, StationPose{1.5, -2.25, 0.8}},
    StationConfig{"station_b", StationRole{false, true}, StationPose{-4.0, 7.5, -2.1}}};
  config.amr_ids = {"amr_1", "amr_2"};
  return config;
}

std::string describe_fact(const ShellFact & fact)
{
  if (const auto * accepted = std::get_if<GoalAccepted>(&fact)) {
    return "accepted " + accepted->op_id;
  }
  if (const auto * rejected = std::get_if<GoalRejected>(&fact)) {
    return "rejected " + rejected->op_id;
  }
  if (const auto * reply = std::get_if<CancelReplied>(&fact)) {
    return "cancel-reply " + reply->op_id + " " + std::to_string(reply->return_code) +
           (reply->is_goal_listed ? " listed" : " not-listed");
  }
  if (const auto * result = std::get_if<NavResultReceived>(&fact)) {
    return "result " + result->op_id + " " + std::to_string(static_cast<int>(result->status));
  }
  return "unexpected fact";
}

class Nav2DriverTest : public ::testing::Test
{
protected:
  Nav2DriverTest()
  : recorder_([this](const CheckLogRecord & record) {return write_record(record);}),
    sink_(recorder_, queue_, [this](const WriteLog & log) {sink_logs_.push_back(log);}),
    driver_node_(std::make_shared<rclcpp::Node>("driver_node")),
    server_node_(std::make_shared<rclcpp::Node>("server_node")),
    driver_(
      std::make_unique<Nav2Driver>(
        *driver_node_, make_config(), sink_,
        [this](const WriteLog & log) {driver_logs_.push_back(log);}))
  {
    executor_.add_node(driver_node_);
    executor_.add_node(server_node_);
  }

  /// 启动两辆车的动作服务器，等到驱动都能看到。
  void start_servers()
  {
    server_1_ = std::make_unique<NavServer>(*server_node_, "amr_1");
    server_2_ = std::make_unique<NavServer>(*server_node_, "amr_2");
    ASSERT_TRUE(
      spin_until(
        [this]() {
          return driver_->check_server("amr_1") == ServerCheck::READY &&
          driver_->check_server("amr_2") == ServerCheck::READY;
        }));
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

  /// 收发消息一段固定的时间，只用来确认“没有发生”。
  void spin_quiet_period()
  {
    const auto deadline = steady_clock::now() + QUIET_PERIOD;
    while (steady_clock::now() < deadline) {
      executor_.spin_once(milliseconds(10));
    }
  }

  /// 队列中现有的事实，不取走。
  Lines queued_facts() const
  {
    FactQueue copy = queue_;
    Lines lines;
    while (const std::optional<ShellFact> fact = copy.take_next()) {
      lines.push_back(describe_fact(fact.value()));
    }
    return lines;
  }

  /// 收发直到队列中有 count 条事实。
  bool wait_facts(std::size_t count)
  {
    return spin_until([this, count]() {return queued_facts().size() >= count;});
  }

  /// 向车辆 amr_1 发送一个目标，等到驱动收到受理。
  void send_accepted(const std::string & op_id, const std::string & target)
  {
    const std::size_t old_count = queued_facts().size();
    ASSERT_EQ(driver_->send_nav(NavGoal{op_id, "order_1", "amr_1", target}), SendCall::CALLED);
    ASSERT_TRUE(wait_facts(old_count + 1));
    ASSERT_EQ(queued_facts().back(), "accepted " + op_id);
  }

  /// 写核对日志：记下种类；轮到 failing_kind_ 时抛出异常。
  bool write_record(const CheckLogRecord & record)
  {
    if (record.kind == failing_kind_) {
      throw std::runtime_error("RECORD-ERROR");
    }
    record_kinds_.push_back(record.kind);
    return true;
  }

  /// 锁存了一次失败，种类和操作号都对，事实没有入队。
  void expect_callback_failure(CallbackKind kind, const std::string & op_id)
  {
    const std::optional<CallbackFailure> failure = sink_.take_callback_failure();
    ASSERT_TRUE(failure.has_value());
    EXPECT_EQ(failure->kind, kind);
    EXPECT_EQ(failure->op_id, op_id);
    EXPECT_EQ(failure->reason, "RECORD-ERROR");
    EXPECT_FALSE(failure->is_fact_queued);
  }

  /// 驱动恰好写了一条 INFO 日志，全文为 text。
  void expect_single_driver_log(const std::string & text)
  {
    ASSERT_EQ(driver_logs_.size(), 1u);
    EXPECT_EQ(driver_logs_[0].level, LogLevel::INFO);
    EXPECT_EQ(driver_logs_[0].text, text);
  }

  RosSession session_;  // 声明在最前：下面的节点和执行器都要在它有效时创建和销毁
  std::string failing_kind_;
  Lines record_kinds_;
  std::vector<WriteLog> sink_logs_;
  std::vector<WriteLog> driver_logs_;
  FactQueue queue_;
  CheckRecorder recorder_;
  DeviceFactSink sink_;
  rclcpp::Node::SharedPtr driver_node_;
  rclcpp::Node::SharedPtr server_node_;
  std::unique_ptr<NavServer> server_1_;
  std::unique_ptr<NavServer> server_2_;
  std::unique_ptr<Nav2Driver> driver_;
  rclcpp::executors::SingleThreadedExecutor executor_;
};

/// 核对一个目标的全部字段。四元数的期望值另行算出，不用被测代码的公式。
void expect_goal(
  const NavigateToPose::Goal & goal, double x, double y, double orientation_z,
  double orientation_w)
{
  EXPECT_EQ(goal.pose.header.frame_id, "map");
  EXPECT_EQ(goal.pose.header.stamp.sec, 0);
  EXPECT_EQ(goal.pose.header.stamp.nanosec, 0u);
  EXPECT_EQ(goal.pose.pose.position.x, x);
  EXPECT_EQ(goal.pose.pose.position.y, y);
  EXPECT_EQ(goal.pose.pose.position.z, 0.0);
  EXPECT_EQ(goal.pose.pose.orientation.x, 0.0);
  EXPECT_EQ(goal.pose.pose.orientation.y, 0.0);
  EXPECT_NEAR(goal.pose.pose.orientation.z, orientation_z, 1e-9);
  EXPECT_NEAR(goal.pose.pose.orientation.w, orientation_w, 1e-9);
  EXPECT_EQ(goal.behavior_tree, "");
}

}  // namespace

TEST_F(Nav2DriverTest, HasDevice_OnlyConfiguredAmrs)
{
  EXPECT_TRUE(driver_->has_device("amr_1"));
  EXPECT_TRUE(driver_->has_device("amr_2"));
  EXPECT_FALSE(driver_->has_device("amr_3"));
  EXPECT_FALSE(driver_->has_device("station_a"));
}

TEST_F(Nav2DriverTest, CheckServer_FollowsServerAndContext)
{
  EXPECT_EQ(driver_->check_server("amr_1"), ServerCheck::NOT_READY);
  server_1_ = std::make_unique<NavServer>(*server_node_, "amr_1");
  ASSERT_TRUE(
    spin_until([this]() {return driver_->check_server("amr_1") == ServerCheck::READY;}));
  EXPECT_EQ(driver_->check_server("amr_2"), ServerCheck::NOT_READY);

  server_1_.reset();
  ASSERT_TRUE(
    spin_until([this]() {return driver_->check_server("amr_1") == ServerCheck::NOT_READY;}));

  start_servers();
  rclcpp::shutdown();
  EXPECT_EQ(driver_->check_server("amr_1"), ServerCheck::NOT_READY);
  EXPECT_TRUE(driver_logs_.empty());
}

TEST_F(Nav2DriverTest, SendNav_PoseOfTargetSentToNamedAmr)
{
  start_servers();
  ASSERT_EQ(
    driver_->send_nav(NavGoal{"op_1", "order_1", "amr_1", "station_a"}), SendCall::CALLED);
  ASSERT_EQ(
    driver_->send_nav(NavGoal{"op_2", "order_1", "amr_1", "station_b"}), SendCall::CALLED);
  ASSERT_TRUE(wait_facts(2));
  spin_quiet_period();
  ASSERT_EQ(server_1_->goals_.size(), 2u);
  EXPECT_EQ(server_2_->goals_.size(), 0u);
  expect_goal(server_1_->goals_[0], 1.5, -2.25, 0.3894183423086505, 0.9210609940028851);
  expect_goal(server_1_->goals_[1], -4.0, 7.5, -0.8674232255940169, 0.4975710478917027);

  ASSERT_EQ(
    driver_->send_nav(NavGoal{"op_3", "order_2", "amr_2", "station_a"}), SendCall::CALLED);
  ASSERT_TRUE(wait_facts(3));
  spin_quiet_period();
  EXPECT_EQ(server_1_->goals_.size(), 2u);
  ASSERT_EQ(server_2_->goals_.size(), 1u);
  expect_goal(server_2_->goals_[0], 1.5, -2.25, 0.3894183423086505, 0.9210609940028851);
  EXPECT_TRUE(driver_logs_.empty());
}

TEST_F(Nav2DriverTest, Rejected_ReportedWithoutResult)
{
  start_servers();
  server_1_->goal_response_ = rclcpp_action::GoalResponse::REJECT;
  ASSERT_EQ(
    driver_->send_nav(NavGoal{"op_1", "order_1", "amr_1", "station_a"}), SendCall::CALLED);
  ASSERT_TRUE(wait_facts(1));
  spin_quiet_period();
  EXPECT_EQ(queued_facts(), (Lines{"rejected op_1"}));
  EXPECT_EQ(record_kinds_, (Lines{"GOAL_RESPONSE"}));
  // 没有保存句柄：取消按“从未受理”处理。
  EXPECT_THROW(driver_->cancel_nav("op_1"), std::logic_error);
  spin_quiet_period();
  EXPECT_TRUE(server_1_->canceled_ids_.empty());
  EXPECT_TRUE(driver_logs_.empty());
}

TEST_F(Nav2DriverTest, Results_StatusKept)
{
  start_servers();
  send_accepted("op_1", "station_a");
  send_accepted("op_2", "station_b");
  send_accepted("op_3", "station_a");
  EXPECT_EQ(record_kinds_, (Lines{"GOAL_RESPONSE", "GOAL_RESPONSE", "GOAL_RESPONSE"}));

  const auto result = std::make_shared<NavigateToPose::Result>();
  server_1_->handles_.at(0)->succeed(result);
  ASSERT_TRUE(wait_facts(4));
  server_1_->handles_.at(1)->abort(result);
  ASSERT_TRUE(wait_facts(5));
  // 服务器只有在同意取消之后才能给出“已取消”。
  ASSERT_EQ(driver_->cancel_nav("op_3"), SendCall::CALLED);
  ASSERT_TRUE(wait_facts(6));
  server_1_->handles_.at(2)->canceled(result);
  ASSERT_TRUE(wait_facts(7));

  EXPECT_EQ(
    queued_facts(),
    (Lines{"accepted op_1", "accepted op_2", "accepted op_3", "result op_1 4", "result op_2 6",
      "cancel-reply op_3 0 listed", "result op_3 5"}));
  EXPECT_EQ(
    record_kinds_,
    (Lines{"GOAL_RESPONSE", "GOAL_RESPONSE", "GOAL_RESPONSE", "RAW_RESULT", "RAW_RESULT",
      "CANCEL_REPLY", "RAW_RESULT"}));
  EXPECT_TRUE(driver_logs_.empty());
  EXPECT_FALSE(sink_.take_callback_failure().has_value());
}

TEST_F(Nav2DriverTest, Cancel_OnlyNamedGoal)
{
  start_servers();
  send_accepted("op_1", "station_a");
  send_accepted("op_2", "station_b");
  ASSERT_EQ(driver_->cancel_nav("op_2"), SendCall::CALLED);
  ASSERT_TRUE(wait_facts(3));
  spin_quiet_period();
  ASSERT_EQ(server_1_->canceled_ids_.size(), 1u);
  EXPECT_EQ(server_1_->canceled_ids_[0], server_1_->goal_ids_.at(1));
  EXPECT_FALSE(server_1_->handles_.at(0)->is_canceling());
  // 同意取消只是回包，不是导航结果：服务器还没有给出结果，队列中就没有。
  EXPECT_EQ(
    queued_facts(), (Lines{"accepted op_1", "accepted op_2", "cancel-reply op_2 0 listed"}));

  // 另一个目标照常做完。
  server_1_->handles_.at(0)->succeed(std::make_shared<NavigateToPose::Result>());
  ASSERT_TRUE(wait_facts(4));
  EXPECT_EQ(queued_facts().back(), "result op_1 4");
}

TEST_F(Nav2DriverTest, CancelRefused_ReplyKeptAndGoalContinues)
{
  start_servers();
  server_1_->cancel_response_ = rclcpp_action::CancelResponse::REJECT;
  send_accepted("op_1", "station_a");
  ASSERT_EQ(driver_->cancel_nav("op_1"), SendCall::CALLED);
  ASSERT_TRUE(wait_facts(2));
  spin_quiet_period();
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1", "cancel-reply op_1 1 not-listed"}));
  EXPECT_EQ(record_kinds_, (Lines{"GOAL_RESPONSE", "CANCEL_REPLY"}));

  server_1_->handles_.at(0)->succeed(std::make_shared<NavigateToPose::Result>());
  ASSERT_TRUE(wait_facts(3));
  EXPECT_EQ(queued_facts().back(), "result op_1 4");
}

TEST_F(Nav2DriverTest, CancelAfterResult_CallFailed)
{
  start_servers();
  send_accepted("op_1", "station_a");
  server_1_->handles_.at(0)->succeed(std::make_shared<NavigateToPose::Result>());
  ASSERT_TRUE(wait_facts(2));

  SendCall call = SendCall::CALLED;
  ASSERT_NO_THROW(call = driver_->cancel_nav("op_1"));
  EXPECT_EQ(call, SendCall::CALL_FAILED);
  expect_single_driver_log(
    "取消车辆 amr_1 的导航目标（操作 op_1）报错：Goal handle is not known to this client.");
  spin_quiet_period();
  EXPECT_TRUE(server_1_->canceled_ids_.empty());
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1", "result op_1 4"}));
}

TEST_F(Nav2DriverTest, CancelAfterResultAndShutdown_ContextClosed)
{
  start_servers();
  send_accepted("op_1", "station_a");
  server_1_->handles_.at(0)->succeed(std::make_shared<NavigateToPose::Result>());
  ASSERT_TRUE(wait_facts(2));

  rclcpp::shutdown();
  SendCall call = SendCall::CALLED;
  ASSERT_NO_THROW(call = driver_->cancel_nav("op_1"));
  EXPECT_EQ(call, SendCall::CONTEXT_CLOSED);
  expect_single_driver_log(
    "取消车辆 amr_1 的导航目标（操作 op_1）报错：Goal handle is not known to this client.");
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1", "result op_1 4"}));
}

// 这些都是程序错误，不能当成通信异常：既不调用通信库，也不写通信异常的日志。
TEST_F(Nav2DriverTest, UnknownNames_ThrowWithoutRequest)
{
  start_servers();
  send_accepted("op_1", "station_a");
  EXPECT_THROW(driver_->check_server("amr_3"), std::logic_error);
  EXPECT_THROW(
    driver_->send_nav(NavGoal{"op_2", "order_1", "amr_3", "station_a"}), std::logic_error);
  EXPECT_THROW(
    driver_->send_nav(NavGoal{"op_2", "order_1", "amr_1", "station_c"}), std::logic_error);
  EXPECT_THROW(driver_->cancel_nav("op_2"), std::logic_error);

  spin_quiet_period();
  EXPECT_EQ(server_1_->goals_.size(), 1u);
  EXPECT_EQ(server_2_->goals_.size(), 0u);
  EXPECT_TRUE(server_1_->canceled_ids_.empty());
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1"}));
  EXPECT_TRUE(driver_logs_.empty());
}

// 还没有收到受理应答时没有句柄，外壳应当只登记取消意图，不来调用。
TEST_F(Nav2DriverTest, CancelBeforeResponse_Throws)
{
  start_servers();
  ASSERT_EQ(
    driver_->send_nav(NavGoal{"op_1", "order_1", "amr_1", "station_a"}), SendCall::CALLED);
  EXPECT_THROW(driver_->cancel_nav("op_1"), std::logic_error);
  ASSERT_TRUE(wait_facts(1));
  spin_quiet_period();
  EXPECT_TRUE(server_1_->canceled_ids_.empty());
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1"}));
}

// 受理回调的异常若逃出去，客户端就不会请求结果。
TEST_F(Nav2DriverTest, ResponseCallbackThrows_ResultStillReceived)
{
  start_servers();
  failing_kind_ = "GOAL_RESPONSE";
  ASSERT_EQ(
    driver_->send_nav(NavGoal{"op_1", "order_1", "amr_1", "station_a"}), SendCall::CALLED);
  bool is_logged = false;
  ASSERT_NO_THROW(is_logged = spin_until([this]() {return !sink_logs_.empty();}));
  ASSERT_TRUE(is_logged);
  expect_callback_failure(CallbackKind::GOAL_RESPONSE, "op_1");
  EXPECT_TRUE(queued_facts().empty());

  server_1_->handles_.at(0)->succeed(std::make_shared<NavigateToPose::Result>());
  ASSERT_TRUE(wait_facts(1));
  EXPECT_EQ(queued_facts(), (Lines{"result op_1 4"}));
}

TEST_F(Nav2DriverTest, CancelCallbackThrows_FailureKept)
{
  start_servers();
  send_accepted("op_1", "station_a");
  failing_kind_ = "CANCEL_REPLY";
  ASSERT_EQ(driver_->cancel_nav("op_1"), SendCall::CALLED);
  bool is_logged = false;
  ASSERT_NO_THROW(is_logged = spin_until([this]() {return !sink_logs_.empty();}));
  ASSERT_TRUE(is_logged);
  expect_callback_failure(CallbackKind::CANCEL_REPLY, "op_1");

  server_1_->handles_.at(0)->canceled(std::make_shared<NavigateToPose::Result>());
  ASSERT_TRUE(wait_facts(2));
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1", "result op_1 5"}));
}

TEST_F(Nav2DriverTest, ResultCallbackThrows_FailureKept)
{
  start_servers();
  send_accepted("op_1", "station_a");
  failing_kind_ = "RAW_RESULT";
  server_1_->handles_.at(0)->succeed(std::make_shared<NavigateToPose::Result>());
  bool is_logged = false;
  ASSERT_NO_THROW(is_logged = spin_until([this]() {return !sink_logs_.empty();}));
  ASSERT_TRUE(is_logged);
  expect_callback_failure(CallbackKind::NAV_RESULT, "op_1");
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1"}));
}

// 一个目标等结果，一个等受理应答，一个等取消回包。
TEST_F(Nav2DriverTest, DestroyedWithGoalsInFlight_NoCallbackAfterwards)
{
  start_servers();
  send_accepted("op_1", "station_a");
  send_accepted("op_2", "station_b");
  // 执行器会暂时持有已就绪的客户端。先移出节点并收发一轮，让它放手，
  // 相当于 09 第 2.6 节要求的“先停止执行器，再销毁”。
  executor_.remove_node(driver_node_);
  spin_quiet_period();
  ASSERT_EQ(
    driver_->send_nav(NavGoal{"op_3", "order_1", "amr_1", "station_a"}), SendCall::CALLED);
  ASSERT_EQ(driver_->cancel_nav("op_2"), SendCall::CALLED);
  const std::size_t record_count = record_kinds_.size();
  driver_.reset();

  executor_.add_node(driver_node_);
  server_1_->handles_.at(0)->succeed(std::make_shared<NavigateToPose::Result>());
  spin_quiet_period();
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1", "accepted op_2"}));
  EXPECT_EQ(record_kinds_.size(), record_count);
  EXPECT_FALSE(sink_.take_callback_failure().has_value());
}
