// 依赖 ROS 通信的测试共用的夹具：一对节点和执行器、待处理队列、核对日志的记录器，
// 以及收发消息的函数。动作服务器和驱动本身由各测试的夹具提供。

#ifndef DRIVER_TEST_BENCH_HPP_
#define DRIVER_TEST_BENCH_HPP_

#include <gtest/gtest.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"

#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"

using Lines = std::vector<std::string>;

/// 通信上下文，每个测试一个。
class RosSession
{
public:
  RosSession();
  ~RosSession();
};

/// 把一条事实写成一行，包含它的全部字段。
std::string describe_fact(const wcs::server::ShellFact & fact);

/// 依赖 ROS 通信的测试夹具的基类。
///
/// 派生类持有动作服务器和驱动，它们用到这里的节点和 sink_。销毁的次序是：执行器（TearDown）、
/// 派生类的驱动和动作服务器、这里的节点和其余成员、最后是通信上下文。
class DriverTestBench : public ::testing::Test
{
protected:
  DriverTestBench();

  /// 先销毁执行器。它会暂时持有已就绪的客户端，要在驱动之前放手（09 第 2.6 节）；
  /// 而基类的成员在派生类的成员之后才析构，靠声明次序做不到。
  void TearDown() override;

  /// 收发消息直到条件成立；超过上限返回 false。
  bool spin_until(const std::function<bool()> & condition);

  /// 收发消息一段固定的时间，只用来确认“没有发生”。
  void spin_quiet_period();

  /// 队列中现有的事实，不取走。
  Lines queued_facts() const;

  /// 收发直到队列中有 count 条事实。
  bool wait_facts(std::size_t count);

  /// 写核对日志：记下内容和种类；轮到 failing_kind_ 时抛出异常。
  bool write_record(const wcs::server::CheckLogRecord & record);

  /// 锁存了一次失败，种类和操作号都对，事实没有入队。
  void expect_callback_failure(wcs::server::CallbackKind kind, const std::string & op_id);

  /// 驱动恰好写了一条 INFO 日志，全文为 text。
  void expect_single_driver_log(const std::string & text);

  RosSession session_;  // 声明在最前：下面的节点和执行器都要在它有效时创建和销毁
  std::string failing_kind_;
  std::vector<wcs::server::CheckLogRecord> records_;
  Lines record_kinds_;
  std::vector<wcs::server::WriteLog> sink_logs_;
  std::vector<wcs::server::WriteLog> driver_logs_;
  wcs::server::FactQueue queue_;
  wcs::server::CheckRecorder recorder_;
  wcs::server::DeviceFactSink sink_;
  rclcpp::Node::SharedPtr driver_node_;
  rclcpp::Node::SharedPtr server_node_;
  std::unique_ptr<rclcpp::executors::SingleThreadedExecutor> executor_holder_;
  rclcpp::executors::SingleThreadedExecutor & executor_;  // 指向上一行，TearDown 之后不能再用
};

#endif  // DRIVER_TEST_BENCH_HPP_
