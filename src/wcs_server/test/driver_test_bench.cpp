// 驱动测试公共夹具的实现。

#include "driver_test_bench.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>

#include "rclcpp/rclcpp.hpp"

using std::chrono::milliseconds;
using std::chrono::steady_clock;
using wcs::server::CallbackFailure;
using wcs::server::CallbackKind;
using wcs::server::CancelReplied;
using wcs::server::CheckLogRecord;
using wcs::server::FactQueue;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::LogLevel;
using wcs::server::NavResultReceived;
using wcs::server::ShellFact;
using wcs::server::StationResultReceived;
using wcs::server::WriteLog;

namespace
{

/// 等待条件成立的上限。只在出错时才会等这么久。
constexpr std::chrono::seconds WAIT_LIMIT(10);

/// 确认“没有发生”时的收发时长。等待不足时测试会误通过，不会误报失败。
constexpr milliseconds QUIET_PERIOD(200);

}  // namespace

RosSession::RosSession()
{
  rclcpp::init(0, nullptr);
}

RosSession::~RosSession()
{
  rclcpp::shutdown();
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
  if (const auto * result = std::get_if<StationResultReceived>(&fact)) {
    return "station-result " + result->op_id + " " +
           std::to_string(static_cast<int>(result->status)) +
           (result->has_result ? " has-result " : " no-result ") +
           std::to_string(result->code) + " [" + result->detail + "]";
  }
  return "unexpected fact";
}

DriverTestBench::DriverTestBench()
: recorder_([this](const CheckLogRecord & record) {return write_record(record);}),
  sink_(recorder_, queue_, [this](const WriteLog & log) {sink_logs_.push_back(log);}),
  driver_node_(std::make_shared<rclcpp::Node>("driver_node")),
  server_node_(std::make_shared<rclcpp::Node>("server_node")),
  executor_holder_(std::make_unique<rclcpp::executors::SingleThreadedExecutor>()),
  executor_(*executor_holder_)
{
  executor_.add_node(driver_node_);
  executor_.add_node(server_node_);
}

void DriverTestBench::TearDown()
{
  executor_holder_.reset();
}

bool DriverTestBench::spin_until(const std::function<bool()> & condition)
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

void DriverTestBench::spin_quiet_period()
{
  const auto deadline = steady_clock::now() + QUIET_PERIOD;
  while (steady_clock::now() < deadline) {
    executor_.spin_once(milliseconds(10));
  }
}

Lines DriverTestBench::queued_facts() const
{
  FactQueue copy = queue_;
  Lines lines;
  while (const std::optional<ShellFact> fact = copy.take_next()) {
    lines.push_back(describe_fact(fact.value()));
  }
  return lines;
}

bool DriverTestBench::wait_facts(std::size_t count)
{
  return spin_until([this, count]() {return queued_facts().size() >= count;});
}

bool DriverTestBench::write_record(const CheckLogRecord & record)
{
  if (record.kind == failing_kind_) {
    throw std::runtime_error("RECORD-ERROR");
  }
  records_.push_back(record);
  record_kinds_.push_back(record.kind);
  return true;
}

void DriverTestBench::expect_callback_failure(CallbackKind kind, const std::string & op_id)
{
  const std::optional<CallbackFailure> failure = sink_.take_callback_failure();
  ASSERT_TRUE(failure.has_value());
  EXPECT_EQ(failure->kind, kind);
  EXPECT_EQ(failure->op_id, op_id);
  EXPECT_EQ(failure->reason, "RECORD-ERROR");
  EXPECT_FALSE(failure->is_fact_queued);
}

void DriverTestBench::expect_single_driver_log(const std::string & text)
{
  ASSERT_EQ(driver_logs_.size(), 1u);
  EXPECT_EQ(driver_logs_[0].level, LogLevel::INFO);
  EXPECT_EQ(driver_logs_[0].text, text);
}
