// 执行循环和结束步骤的测试：在测试进程内触发回调抛异常和提交失败，真实进程中不容易造出这两种情形。

#include <gtest/gtest.h>
#include <stdlib.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include "rclcpp/rclcpp.hpp"

#include "faulty_system_calls.hpp"
#include "wcs_sim/station_sim_core.hpp"
#include "wcs_sim/station_sim_node.hpp"
#include "wcs_sim/station_sim_run.hpp"

namespace
{

const char MAIN[] = "station_sim.STATION_A.jsonl";
const char COMMITTED[] = "station_sim.STATION_A.committed";
const char ERRORS[] = "station_sim.STATION_A.errors.jsonl";
const char END_KIND[] = "\"kind\":\"END\"";

class StationSimRunTest : public ::testing::Test
{
protected:
  static void SetUpTestSuite() {rclcpp::init(0, nullptr);}
  static void TearDownTestSuite() {rclcpp::shutdown();}

  void SetUp() override
  {
    std::string pattern = std::string(WCS_TEST_TMP_DIR) + "/station_sim_run_XXXXXX";
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    const wcs::sim::DiagnosticLog ignore = {
      [](const std::string &) {}, [](const std::string &) {}};
    core_.emplace("STATION_A", directory_, system_, ignore);
    ASSERT_EQ(core_->start(), std::nullopt);
    station_node_ = std::make_shared<wcs::sim::StationSimNode>(
      core_.value(), "STATION_A", rclcpp::NodeOptions());
    // 用例的定时器放在另一个节点上，不改动被测的节点。
    timer_node_ = std::make_shared<rclcpp::Node>("test_timer");
    executor_.add_node(station_node_);
    executor_.add_node(timer_node_);
  }

  void TearDown() override
  {
    executor_.remove_node(timer_node_);
    executor_.remove_node(station_node_);
    timer_.reset();
    timer_node_.reset();
    station_node_.reset();
    core_.reset();
    std::filesystem::remove_all(directory_);
  }

  bool run()
  {
    return wcs::sim::run_station_sim(
      executor_, core_.value(), is_stop_requested_, timer_node_->get_logger());
  }

  bool has_file(const std::string & name) const
  {
    return std::filesystem::exists(directory_ + "/" + name);
  }

  bool is_in_main_file(const std::string & text) const
  {
    std::ifstream stream(directory_ + "/" + MAIN, std::ios::binary);
    const std::string content{
      std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    return content.find(text) != std::string::npos;
  }

  std::string directory_;
  FaultySystemCalls system_;  // 没有设定失败时，照常操作文件
  std::optional<wcs::sim::StationSimCore> core_;
  std::atomic<bool> is_stop_requested_{false};
  std::shared_ptr<wcs::sim::StationSimNode> station_node_;
  rclcpp::Node::SharedPtr timer_node_;
  rclcpp::TimerBase::SharedPtr timer_;
  rclcpp::executors::SingleThreadedExecutor executor_;
};

}  // namespace

TEST_F(StationSimRunTest, StopRequestedWhileRunning_Committed)
{
  timer_ = timer_node_->create_wall_timer(
    std::chrono::milliseconds(20), [this]() {is_stop_requested_ = true;});
  EXPECT_TRUE(run());
  EXPECT_TRUE(has_file(COMMITTED));
  EXPECT_FALSE(has_file(ERRORS));
  EXPECT_TRUE(is_in_main_file(END_KIND));
}

TEST_F(StationSimRunTest, StopRequestedBeforehand_CommittedWithoutCallbacks)
{
  int callback_count = 0;
  timer_ = timer_node_->create_wall_timer(
    std::chrono::milliseconds(1), [&callback_count]() {++callback_count;});
  // 先让定时器到时间：这样只要处理过一次回调，计数就不会是 0。
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  ASSERT_TRUE(timer_->is_ready());
  is_stop_requested_ = true;
  EXPECT_TRUE(run());
  EXPECT_EQ(callback_count, 0);
  EXPECT_TRUE(has_file(COMMITTED));
  EXPECT_FALSE(has_file(ERRORS));
}

// 状态已经不可信，不能留下看起来完整的日志。
TEST_F(StationSimRunTest, CallbackThrows_NotCommitted)
{
  timer_ = timer_node_->create_wall_timer(
    std::chrono::milliseconds(20), []() {throw std::runtime_error("用例抛出的异常");});
  EXPECT_FALSE(run());
  EXPECT_FALSE(has_file(COMMITTED));
  EXPECT_FALSE(is_in_main_file(END_KIND));
  // 对照：主文件读得到，上一条不是因为读错了文件才成立。
  EXPECT_TRUE(is_in_main_file("\"kind\":\"START\""));
}

TEST_F(StationSimRunTest, FinishFails_NotCommitted)
{
  // 对主文件的刷新依次是：开头的记录之后、结束记录之前、结束记录之后。让最后一次失败，
  // 这时结束记录已经写出，只有提交标记能说明日志不完整。
  system_.fail_at("fsync", MAIN, 3, EIO);
  is_stop_requested_ = true;
  EXPECT_FALSE(run());
  EXPECT_FALSE(has_file(COMMITTED));
  EXPECT_TRUE(has_file(ERRORS));
}
