// 测试用的假驱动和假计时器：不通信、不计时，只按顺序记下收到的调用（ADR-08）。

#ifndef FAKE_PORTS_HPP_
#define FAKE_PORTS_HPP_

#include <functional>
#include <set>
#include <string>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/command_executor.hpp"
#include "wcs_server/device_drivers.hpp"

/// 全部假实现共用的调用记录和预设行为。
/// 放在一起，才能核对不同驱动和计时器之间的先后顺序。
struct PortScript
{
  std::vector<std::string> calls;  // 按发生顺序，一次调用一行

  // 写成功的核对日志记录，按顺序。
  std::vector<wcs::server::CheckLogRecord> records;
  // calls 的内容和写记录合在一起，按发生顺序，用来核对记录写在哪次调用之前。
  // 记录写成“log <种类> <操作号> <命令> <阶段>”，没有的部分不写；写失败的以“log-failed”开头。
  std::vector<std::string> timeline;
  // 描述与它相同的记录写入失败，例如“SEND_STAGE <操作号> SEND_NAV CALLED”。
  std::string failing_record;

  std::set<std::string> devices = {"robot1", "robot2", "station_1", "station_2"};
  wcs::server::ServerCheck check_result = wcs::server::ServerCheck::READY;
  wcs::server::SendCall send_result = wcs::server::SendCall::CALLED;

  // 在记下调用之后、返回之前执行，用来提出关闭请求或抛出异常。参数是刚记下的那一行。
  std::function<void(const std::string &)> on_call = [](const std::string &) {};

  void add_call(const std::string & line);

  /// 代替真实的核对日志，接到 CheckRecorder 上。@return 是否写成功
  bool write_record(const wcs::server::CheckLogRecord & record);
};

class FakeAmrDriver : public wcs::server::AmrDriver
{
public:
  explicit FakeAmrDriver(PortScript & script);
  bool has_device(const std::string & amr_id) const override;
  wcs::server::ServerCheck check_server(const std::string & amr_id) override;
  wcs::server::SendCall send_nav(const wcs::server::NavGoal & goal) override;
  wcs::server::SendCall cancel_nav(const std::string & op_id) override;

private:
  PortScript & script_;
};

class FakeStationDriver : public wcs::server::StationDriver
{
public:
  explicit FakeStationDriver(PortScript & script);
  bool has_device(const std::string & station_id) const override;
  wcs::server::ServerCheck check_server(const std::string & station_id) override;
  wcs::server::SendCall send_op(const wcs::server::StationGoal & goal) override;

private:
  PortScript & script_;
};

class FakeTimers : public wcs::server::TimerPort
{
public:
  explicit FakeTimers(PortScript & script);
  void start(const wcs::core::StartTimer & timer) override;
  void cancel(const std::string & timer_id) override;

private:
  PortScript & script_;
};

class FakeResponseTimers : public wcs::server::ResponseTimerPort
{
public:
  explicit FakeResponseTimers(PortScript & script);
  void start(const std::string & op_id) override;

private:
  PortScript & script_;
};

#endif  // FAKE_PORTS_HPP_
