// 工作站驱动的测试：同一进程内用真实的动作服务器收发，核对服务器收到的内容和驱动上报的事实
// （03 第 5、7 节，04 第 4.5 节，06 第 7.4 节）。

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "wcs_interfaces/action/station_operation.hpp"

#include "driver_test_bench.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/device_config.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/ros_station_driver.hpp"

using wcs::core::OpType;
using wcs::core::StationRole;
using wcs::server::CallbackKind;
using wcs::server::CheckLogRecord;
using wcs::server::DeviceConfig;
using wcs::server::RosStationDriver;
using wcs::server::SendCall;
using wcs::server::ServerCheck;
using wcs::server::StationConfig;
using wcs::server::StationGoal;
using wcs::server::StationPose;
using wcs::server::WriteLog;
using wcs_interfaces::action::StationOperation;

namespace
{

using ServerGoalHandle = rclcpp_action::ServerGoalHandle<StationOperation>;

/// 一个工作站的动作服务器：记下收到的目标，怎样答复由测试决定。
class OperateServer
{
public:
  OperateServer(rclcpp::Node & node, const std::string & station_id)
  : action_server_(rclcpp_action::create_server<StationOperation>(
        &node, "/stations/" + station_id + "/operate",
        [this](
          const rclcpp_action::GoalUUID &,
          const std::shared_ptr<const StationOperation::Goal> & goal) {
          goals_.push_back(*goal);
          return goal_response_;
        },
        [](const std::shared_ptr<ServerGoalHandle> &) {
          return rclcpp_action::CancelResponse::REJECT;
        },
        [this](const std::shared_ptr<ServerGoalHandle> & handle) {handles_.push_back(handle);}))
  {
  }

  rclcpp_action::GoalResponse goal_response_ = rclcpp_action::GoalResponse::ACCEPT_AND_EXECUTE;
  std::vector<StationOperation::Goal> goals_;
  std::vector<std::shared_ptr<ServerGoalHandle>> handles_;  // 已受理的目标，按到达次序

private:
  // 声明在最后，先释放：句柄若在动作服务器仍在时析构，服务器会给客户端补发“已取消”。
  rclcpp_action::Server<StationOperation>::SharedPtr action_server_;
};

DeviceConfig make_config()
{
  DeviceConfig config;
  config.stations = {
    StationConfig{"station_a", StationRole{true, false}, StationPose{}},
    StationConfig{"station_b", StationRole{false, true}, StationPose{}}};
  config.amr_ids = {"amr_1"};
  return config;
}

/// 发往 station_a 的装货目标，只有操作号不同。
StationGoal make_load(const std::string & op_id)
{
  return StationGoal{op_id, "order_1", "run_1", "station_a", "amr_1", OpType::LOAD, "cargo_1"};
}

std::shared_ptr<StationOperation::Result> make_result(
  std::uint8_t code, const std::string & detail)
{
  const auto result = std::make_shared<StationOperation::Result>();
  result->code = code;
  result->detail = detail;
  return result;
}

/// 把记录写成日志中的一行，比对全部字段。公共字段用固定值。
std::string encode(const CheckLogRecord & record)
{
  return wcs::server::encode_record(1, 2, "RUN", record.kind, record.fields);
}

class RosStationDriverTest : public DriverTestBench
{
protected:
  RosStationDriverTest()
  : driver_(
      std::make_unique<RosStationDriver>(
        *driver_node_, make_config(), sink_,
        [this](const WriteLog & log) {driver_logs_.push_back(log);}))
  {
  }

  /// 启动两个工作站的动作服务器，等到驱动都能看到。
  void start_servers()
  {
    server_a_ = std::make_unique<OperateServer>(*server_node_, "station_a");
    server_b_ = std::make_unique<OperateServer>(*server_node_, "station_b");
    ASSERT_TRUE(
      spin_until(
        [this]() {
          return driver_->check_server("station_a") == ServerCheck::READY &&
          driver_->check_server("station_b") == ServerCheck::READY;
        }));
  }

  /// 向 station_a 发送一个目标，等到驱动收到受理。
  void send_accepted(const std::string & op_id)
  {
    const std::size_t old_count = queued_facts().size();
    ASSERT_EQ(driver_->send_op(make_load(op_id)), SendCall::CALLED);
    ASSERT_TRUE(wait_facts(old_count + 1));
    ASSERT_EQ(queued_facts().back(), "accepted " + op_id);
  }

  std::unique_ptr<OperateServer> server_a_;
  std::unique_ptr<OperateServer> server_b_;
  std::unique_ptr<RosStationDriver> driver_;  // 声明在最后，先于动作服务器释放
};

}  // namespace

TEST_F(RosStationDriverTest, HasDevice_OnlyConfiguredStations)
{
  EXPECT_TRUE(driver_->has_device("station_a"));
  EXPECT_TRUE(driver_->has_device("station_b"));
  EXPECT_FALSE(driver_->has_device("station_c"));
  EXPECT_FALSE(driver_->has_device("amr_1"));
}

TEST_F(RosStationDriverTest, CheckServer_FollowsServerAndContext)
{
  EXPECT_EQ(driver_->check_server("station_a"), ServerCheck::NOT_READY);
  server_a_ = std::make_unique<OperateServer>(*server_node_, "station_a");
  ASSERT_TRUE(
    spin_until([this]() {return driver_->check_server("station_a") == ServerCheck::READY;}));
  EXPECT_EQ(driver_->check_server("station_b"), ServerCheck::NOT_READY);

  server_a_.reset();
  ASSERT_TRUE(
    spin_until([this]() {return driver_->check_server("station_a") == ServerCheck::NOT_READY;}));

  start_servers();
  rclcpp::shutdown();
  EXPECT_EQ(driver_->check_server("station_a"), ServerCheck::NOT_READY);
  EXPECT_TRUE(driver_logs_.empty());
}

TEST_F(RosStationDriverTest, SendOp_AllFieldsSentToNamedStation)
{
  start_servers();
  ASSERT_EQ(
    driver_->send_op(
      StationGoal{"op_1", "order_1", "run_1", "station_a", "amr_1", OpType::LOAD, "cargo_1"}),
    SendCall::CALLED);
  ASSERT_TRUE(wait_facts(1));
  spin_quiet_period();
  ASSERT_EQ(server_a_->goals_.size(), 1u);
  EXPECT_EQ(server_b_->goals_.size(), 0u);
  EXPECT_EQ(server_a_->goals_[0].op_id, "op_1");
  EXPECT_EQ(server_a_->goals_[0].order_id, "order_1");
  EXPECT_EQ(server_a_->goals_[0].op_type, StationOperation::Goal::LOAD);
  EXPECT_EQ(server_a_->goals_[0].cargo_id, "cargo_1");
  EXPECT_EQ(server_a_->goals_[0].amr_id, "amr_1");
  EXPECT_EQ(server_a_->goals_[0].run_id, "run_1");

  ASSERT_EQ(
    driver_->send_op(
      StationGoal{"op_2", "order_2", "run_2", "station_b", "amr_2", OpType::UNLOAD, "cargo_2"}),
    SendCall::CALLED);
  ASSERT_TRUE(wait_facts(2));
  spin_quiet_period();
  EXPECT_EQ(server_a_->goals_.size(), 1u);
  ASSERT_EQ(server_b_->goals_.size(), 1u);
  EXPECT_EQ(server_b_->goals_[0].op_id, "op_2");
  EXPECT_EQ(server_b_->goals_[0].order_id, "order_2");
  EXPECT_EQ(server_b_->goals_[0].op_type, StationOperation::Goal::UNLOAD);
  EXPECT_EQ(server_b_->goals_[0].cargo_id, "cargo_2");
  EXPECT_EQ(server_b_->goals_[0].amr_id, "amr_2");
  EXPECT_EQ(server_b_->goals_[0].run_id, "run_2");

  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1", "accepted op_2"}));
  EXPECT_EQ(record_kinds_, (Lines{"GOAL_RESPONSE", "GOAL_RESPONSE"}));
  EXPECT_TRUE(driver_logs_.empty());
}

TEST_F(RosStationDriverTest, Rejected_ReportedWithoutResult)
{
  start_servers();
  server_a_->goal_response_ = rclcpp_action::GoalResponse::REJECT;
  ASSERT_EQ(driver_->send_op(make_load("op_1")), SendCall::CALLED);
  ASSERT_TRUE(wait_facts(1));
  spin_quiet_period();
  EXPECT_EQ(queued_facts(), (Lines{"rejected op_1"}));
  EXPECT_EQ(record_kinds_, (Lines{"GOAL_RESPONSE"}));
  EXPECT_TRUE(driver_logs_.empty());
}

// 结果码 9 不合法、外层“已中止”时的 0 只是默认值，驱动都不判断，原样上报。
TEST_F(RosStationDriverTest, Results_ReportedUnchanged)
{
  struct ResultCase
  {
    bool is_succeeded;  // 外层状态：成功为 4，中止为 6
    std::uint8_t code;
    std::string detail;
  };
  const std::vector<ResultCase> cases = {
    {true, 0, ""}, {true, 1, "工位忙"}, {true, 2, "DETAIL-2"}, {true, 3, "DETAIL-3"},
    {true, 9, "DETAIL-9"}, {false, 0, ""}, {false, 2, "DETAIL-ABORTED"}};
  start_servers();
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const ResultCase & expected = cases[i];
    const std::string op_id = "op_" + std::to_string(i);
    SCOPED_TRACE(op_id);
    send_accepted(op_id);
    const auto result = make_result(expected.code, expected.detail);
    if (expected.is_succeeded) {
      server_a_->handles_.at(i)->succeed(result);
    } else {
      server_a_->handles_.at(i)->abort(result);
    }
    ASSERT_TRUE(wait_facts(2 * (i + 1)));

    const std::string status = expected.is_succeeded ? "4" : "6";
    const std::string code = std::to_string(expected.code);
    EXPECT_EQ(
      queued_facts().back(),
      "station-result " + op_id + " " + status + " has-result " + code + " [" +
      expected.detail + "]");
    EXPECT_EQ(
      encode(records_.back()),
      R"({"seq":1,"mono_ns":2,"run_id":"RUN","kind":"RAW_RESULT","replaced":[],"op_id":")" +
      op_id + R"(","action":"STATION","status":)" + status + R"(,"has_result":true,"code":)" +
      code + R"(,"detail":")" + expected.detail + "\"}\n");
  }
  EXPECT_TRUE(driver_logs_.empty());
  EXPECT_FALSE(sink_.take_callback_failure().has_value());
}

// 驱动不保存句柄。客户端发送新目标时会清掉没人引用的句柄，第一个目标不能因此收不到结果。
TEST_F(RosStationDriverTest, TwoGoalsInFlight_ResultsMatchedInReverse)
{
  start_servers();
  send_accepted("op_1");
  send_accepted("op_2");
  server_a_->handles_.at(1)->succeed(make_result(2, "DETAIL-SECOND"));
  ASSERT_TRUE(wait_facts(3));
  server_a_->handles_.at(0)->succeed(make_result(0, "DETAIL-FIRST"));
  ASSERT_TRUE(wait_facts(4));
  EXPECT_EQ(
    queued_facts(),
    (Lines{"accepted op_1", "accepted op_2", "station-result op_2 4 has-result 2 [DETAIL-SECOND]",
      "station-result op_1 4 has-result 0 [DETAIL-FIRST]"}));
}

// 这些都是程序错误，不能当成通信异常：既不调用通信库，也不写通信异常的日志。
TEST_F(RosStationDriverTest, InvalidGoals_ThrowWithoutRequest)
{
  start_servers();
  EXPECT_THROW(driver_->check_server("station_c"), std::logic_error);
  StationGoal goal = make_load("op_1");
  goal.station_id = "station_c";
  EXPECT_THROW(driver_->send_op(goal), std::logic_error);
  for (const OpType op_type : {OpType::NAV_SOURCE, OpType::NAV_DEST}) {
    goal = make_load("op_1");
    goal.op_type = op_type;
    EXPECT_THROW(driver_->send_op(goal), std::logic_error);
  }

  spin_quiet_period();
  EXPECT_EQ(server_a_->goals_.size(), 0u);
  EXPECT_EQ(server_b_->goals_.size(), 0u);
  EXPECT_TRUE(queued_facts().empty());
  EXPECT_TRUE(driver_logs_.empty());
}

// 受理回调的异常若逃出去，客户端就不会请求结果。
TEST_F(RosStationDriverTest, ResponseCallbackThrows_ResultStillReceived)
{
  start_servers();
  failing_kind_ = "GOAL_RESPONSE";
  ASSERT_EQ(driver_->send_op(make_load("op_1")), SendCall::CALLED);
  bool is_logged = false;
  ASSERT_NO_THROW(is_logged = spin_until([this]() {return !sink_logs_.empty();}));
  ASSERT_TRUE(is_logged);
  expect_callback_failure(CallbackKind::GOAL_RESPONSE, "op_1");
  EXPECT_TRUE(queued_facts().empty());

  server_a_->handles_.at(0)->succeed(make_result(0, ""));
  ASSERT_TRUE(wait_facts(1));
  EXPECT_EQ(queued_facts(), (Lines{"station-result op_1 4 has-result 0 []"}));
}

TEST_F(RosStationDriverTest, ResultCallbackThrows_FailureKept)
{
  start_servers();
  send_accepted("op_1");
  failing_kind_ = "RAW_RESULT";
  server_a_->handles_.at(0)->succeed(make_result(0, ""));
  bool is_logged = false;
  ASSERT_NO_THROW(is_logged = spin_until([this]() {return !sink_logs_.empty();}));
  ASSERT_TRUE(is_logged);
  expect_callback_failure(CallbackKind::STATION_RESULT, "op_1");
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1"}));
}

// 一个目标等结果，一个等受理应答。
TEST_F(RosStationDriverTest, DestroyedWithGoalsInFlight_NoCallbackAfterwards)
{
  start_servers();
  send_accepted("op_1");
  // 执行器会暂时持有已就绪的客户端。先移出节点并收发一轮，让它放手，
  // 相当于 09 第 2.6 节要求的“先停止执行器，再销毁”。
  executor_.remove_node(driver_node_);
  spin_quiet_period();
  ASSERT_EQ(driver_->send_op(make_load("op_2")), SendCall::CALLED);
  const std::size_t record_count = record_kinds_.size();
  driver_.reset();

  executor_.add_node(driver_node_);
  server_a_->handles_.at(0)->succeed(make_result(0, ""));
  spin_quiet_period();
  EXPECT_EQ(queued_facts(), (Lines{"accepted op_1"}));
  EXPECT_EQ(record_kinds_.size(), record_count);
  EXPECT_FALSE(sink_.take_callback_failure().has_value());
}
