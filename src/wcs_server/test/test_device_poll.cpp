// 设备轮询：由检查结果推出上线、离线（03 第 5 节；07 第 1 节“设备在线、就绪”L1）。

#include <gtest/gtest.h>

#include <functional>
#include <set>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/events.hpp"
#include "wcs_server/device_poll.hpp"
#include "wcs_server/startup_params.hpp"

using wcs::core::DeviceOffline;
using wcs::core::DeviceOnline;
using wcs::core::DeviceReadyChanged;
using wcs::core::OrderState;
using wcs::server::DevicePoll;
using wcs::server::LogLevel;
using wcs::server::make_timer_creation_error;
using wcs::server::ParamsError;
using wcs::server::ParamsErrorKind;
using wcs::server::PollRoundEnded;
using wcs::server::ServerCheck;
using wcs::server::ShellFact;
using wcs::server::WriteLog;

namespace
{

/// 按设备编号决定检查结果：在 ready 中为可用，在 failing 中为检查报错，其余为不可用。
/// 借用调用记录的回调：它在检查返回之前执行。
struct Availability
{
  explicit Availability(PortScript & script_to_watch)
  : script(script_to_watch)
  {
    script.on_call = [this](const std::string & line) {
        if (line.rfind("check ", 0) != 0) {
          return;
        }
        const std::string device_id = line.substr(6);
        if (device_id == throwing) {
          throw std::runtime_error("检查抛出异常");
        }
        script.check_result = ServerCheck::NOT_READY;
        if (ready.count(device_id) > 0) {
          script.check_result = ServerCheck::READY;
        }
        if (failing.count(device_id) > 0) {
          script.check_result = ServerCheck::CHECK_FAILED;
        }
      };
  }

  PortScript & script;
  std::set<std::string> ready;
  std::set<std::string> failing;
  std::string throwing;  // 检查这台设备时抛出异常
};

/// 只有轮询和它的依赖。编号有意这样取：工作站排在车辆前面的字母序，
/// 所以顺序断言能区分“先车辆后工作站”和“全部放在一起排序”。
struct PollBench
{
  PortScript script;
  Availability availability{script};
  FakeAmrDriver amr_driver{script};
  FakeStationDriver station_driver{script};
  wcs::server::FactQueue queue;
  bool is_shutdown = false;
  bool has_context = true;  // 通信上下文有效
  DevicePoll poll{
    {"robot2", "robot10", "robot1"}, {"dock_2", "dock_1"}, amr_driver, station_driver, queue,
    [this]() {return is_shutdown;}, [this]() {return has_context;}};
};

/// 把事实写成一行文字，方便整体比较。
std::string describe_fact(const ShellFact & fact)
{
  if (const auto * online = std::get_if<DeviceOnline>(&fact)) {
    return "online " + online->device_id;
  }
  if (const auto * offline = std::get_if<DeviceOffline>(&fact)) {
    return "offline " + offline->device_id;
  }
  if (const auto * changed = std::get_if<DeviceReadyChanged>(&fact)) {
    return (changed->ready ? "ready " : "not ready ") + changed->device_id;
  }
  if (std::holds_alternative<PollRoundEnded>(fact)) {
    return "round end";
  }
  return "other";
}

/// 取出队列中的全部事实。
Lines take_all(wcs::server::FactQueue & queue)
{
  Lines lines;
  while (const auto fact = queue.take_next()) {
    lines.push_back(describe_fact(fact.value()));
  }
  return lines;
}

Lines run_and_take(PollBench & bench)
{
  bench.poll.run_round();
  return take_all(bench.queue);
}

/// 处理路径装配上的轮询，设备与装配中登记的相同。
DevicePoll make_poll(Bench & bench)
{
  return DevicePoll(
    {"robot1", "robot2"}, {"station_1", "station_2", "station_3", "station_4"},
    bench.amr_driver, bench.station_driver, bench.queue, bench.is_shutdown_requested,
    bench.is_context_valid);
}

/// 像节点的定时器回调那样：先清队列，再检查一轮，然后把这一轮的事实处理完。
void poll_once(Bench & bench, DevicePoll & poll)
{
  bench.loop.drain_then_run([&poll]() {poll.run_round();});
  bench.loop.drain();
}

}  // namespace

TEST(DevicePoll, FirstRound_OnlyAvailableDevicesReported)
{
  PollBench bench;
  bench.availability.ready = {"robot2", "dock_1"};

  EXPECT_EQ(
    run_and_take(bench),
    (Lines{"online robot2", "ready robot2", "online dock_1", "ready dock_1", "round end"}));
}

TEST(DevicePoll, FirstRoundNoneAvailable_OnlyRoundEnded)
{
  PollBench bench;

  EXPECT_TRUE(bench.poll.run_round().empty());

  EXPECT_EQ(take_all(bench.queue), (Lines{"round end"}));
}

TEST(DevicePoll, BecomesAvailable_OnlineThenReady)
{
  PollBench bench;
  run_and_take(bench);
  bench.availability.ready = {"robot1"};

  EXPECT_EQ(run_and_take(bench), (Lines{"online robot1", "ready robot1", "round end"}));
}

TEST(DevicePoll, BecomesUnavailable_OfflineOnly)
{
  PollBench bench;
  bench.availability.ready = {"robot1"};
  run_and_take(bench);
  bench.availability.ready.clear();

  EXPECT_EQ(run_and_take(bench), (Lines{"offline robot1", "round end"}));
}

TEST(DevicePoll, NoChange_NoEvent)
{
  PollBench bench;
  bench.availability.ready = {"robot1", "dock_1"};
  run_and_take(bench);

  EXPECT_EQ(run_and_take(bench), (Lines{"round end"}));
}

TEST(DevicePoll, OnlineAndOfflineSameRound_OfflineFirst)
{
  PollBench bench;
  bench.availability.ready = {"robot2", "dock_1"};
  run_and_take(bench);
  bench.availability.ready = {"robot1", "dock_2"};

  EXPECT_EQ(
    run_and_take(bench),
    (Lines{"offline robot2", "offline dock_1", "online robot1", "ready robot1",
      "online dock_2", "ready dock_2", "round end"}));
}

TEST(DevicePoll, SeveralDevices_VehiclesThenStationsById)
{
  PollBench bench;
  bench.availability.ready = {"robot1", "robot2", "robot10", "dock_1", "dock_2"};

  const Lines facts = run_and_take(bench);

  // 按字符串排序，所以 robot10 在 robot2 前面。
  EXPECT_EQ(
    bench.script.calls,
    (Lines{"check robot1", "check robot10", "check robot2", "check dock_1", "check dock_2"}));
  EXPECT_EQ(
    facts,
    (Lines{"online robot1", "ready robot1", "online robot10", "ready robot10", "online robot2",
      "ready robot2", "online dock_1", "ready dock_1", "online dock_2", "ready dock_2",
      "round end"}));
}

TEST(DevicePoll, CheckFails_TreatedOfflineAndRestChecked)
{
  PollBench bench;
  bench.availability.ready = {"robot1", "robot10", "dock_1"};
  run_and_take(bench);
  bench.availability.failing = {"robot1"};
  bench.availability.ready.insert("robot2");
  bench.script.calls.clear();

  const std::vector<WriteLog> logs = bench.poll.run_round();

  EXPECT_EQ(
    take_all(bench.queue),
    (Lines{"offline robot1", "online robot2", "ready robot2", "round end"}));
  EXPECT_EQ(bench.script.calls.size(), 5u);
  ASSERT_EQ(logs.size(), 1u);
  EXPECT_EQ(logs.front().level, LogLevel::WARNING);
  EXPECT_EQ(logs.front().text, "设备 robot1：可用性检查报错，本轮按离线处理");

  // 持续报错：不再投递离线，每轮仍记一条警告。
  EXPECT_EQ(bench.poll.run_round().size(), 1u);
  EXPECT_EQ(take_all(bench.queue), (Lines{"round end"}));
}

TEST(DevicePoll, CheckThrows_NothingRecordedOrQueued)
{
  PollBench bench;
  bench.availability.ready = {"robot1", "dock_1"};
  bench.availability.throwing = "dock_2";

  EXPECT_THROW(bench.poll.run_round(), std::runtime_error);
  EXPECT_TRUE(bench.queue.is_empty());

  // 抛出时记录没有改，下一轮照样报告这两台上线。
  bench.availability.throwing.clear();
  EXPECT_EQ(
    run_and_take(bench),
    (Lines{"online robot1", "ready robot1", "online dock_1", "ready dock_1", "round end"}));
}

TEST(DevicePoll, ShutdownRequested_NoCheck)
{
  PollBench bench;
  bench.availability.ready = {"robot1"};
  bench.is_shutdown = true;

  EXPECT_TRUE(bench.poll.run_round().empty());
  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_TRUE(bench.queue.is_empty());

  // 被跳过的一轮没有改动记录。
  bench.is_shutdown = false;
  EXPECT_EQ(run_and_take(bench), (Lines{"online robot1", "ready robot1", "round end"}));
}

// 上下文失效不是设备离线：一台也不查，不投递，记录留着给恢复之后的那一轮比较。
TEST(DevicePoll, ContextInvalid_ThrowsNothingCheckedNorChanged)
{
  PollBench bench;
  bench.availability.ready = {"robot1", "dock_1"};
  run_and_take(bench);
  bench.queue.push(DeviceOffline{"earlier"});  // 之前留在队列中的事实
  bench.availability.ready = {"robot2", "dock_1"};
  bench.script.calls.clear();
  bench.has_context = false;

  std::string message;
  try {
    bench.poll.run_round();
  } catch (const std::runtime_error & error) {
    message = error.what();
  }

  EXPECT_EQ(message, "没有关闭请求，通信上下文却已关闭，本轮设备轮询没有执行");
  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_EQ(take_all(bench.queue), (Lines{"offline earlier"}));

  bench.has_context = true;
  EXPECT_EQ(
    run_and_take(bench), (Lines{"offline robot1", "online robot2", "ready robot2", "round end"}));
}

TEST(DevicePoll, ContextInvalidAfterShutdown_ReturnsWithoutThrow)
{
  PollBench bench;
  bench.availability.ready = {"robot1"};
  bench.is_shutdown = true;
  bench.has_context = false;

  std::vector<WriteLog> logs = {WriteLog{}};
  EXPECT_NO_THROW(logs = bench.poll.run_round());

  EXPECT_TRUE(logs.empty());
  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_TRUE(bench.queue.is_empty());
}

TEST(DevicePoll, Stopped_ChangesRecordedNotHandled)
{
  Bench bench;
  Availability availability(bench.script);
  availability.ready = bench.script.devices;
  DevicePoll poll = make_poll(bench);
  poll_once(bench, poll);
  stop_system(bench);
  availability.ready.erase("robot1");
  bench.reports.clear();

  poll_once(bench, poll);

  EXPECT_EQ(handle_count(bench), 0u);
  EXPECT_EQ(bench.observations.find("robot1").value().is_online, false);
  EXPECT_TRUE(bench.orchestrator.resources().find_vehicle("robot1").value().online);
  ASSERT_EQ(bench.reports.size(), 2u);  // 离线和一轮结束
  EXPECT_EQ(bench.reports.at(0).logs.size(), 1u);
  EXPECT_TRUE(bench.reports.at(1).logs.empty());

  // 恢复可用：轮询保存的结果已经是离线，所以再次报告上线，停止后的记录跟着更新。
  availability.ready.insert("robot1");
  poll_once(bench, poll);
  EXPECT_EQ(handle_count(bench), 0u);
  EXPECT_EQ(bench.observations.find("robot1").value().is_online, true);
  EXPECT_EQ(bench.observations.find("robot1").value().is_ready, true);
}

TEST(DevicePoll, OfflineFirst_OrderNotGivenToOfflineDevice)
{
  Bench bench;
  Availability availability(bench.script);
  availability.ready = {"robot1"};
  DevicePoll poll = make_poll(bench);
  poll_once(bench, poll);
  submit(bench, 1);  // 工作站都离线，订单排队
  ASSERT_EQ(order_state(bench, ORDER_1), OrderState::QUEUED);
  bench.script.calls.clear();

  // 同一轮中 robot1 离线、两个工作站上线。
  availability.ready = {"station_1", "station_2"};
  poll_once(bench, poll);

  EXPECT_EQ(order_state(bench, ORDER_1), OrderState::QUEUED);
  for (const std::string & line : bench.script.calls) {
    EXPECT_NE(line.rfind("nav ", 0), 0u) << line;
  }
}

TEST(DevicePoll, QueuedFactsHandledBeforeRound)
{
  Bench bench;
  bring_up(bench);
  DevicePoll poll = make_poll(bench);
  bench.queue.push(DeviceReadyChanged{"robot1", false});

  bench.loop.drain_then_run([&poll]() {poll.run_round();});

  ASSERT_GE(bench.script.calls.size(), 5u);
  EXPECT_EQ(bench.script.calls.at(1), "handle DeviceReadyChanged");
  EXPECT_EQ(bench.script.calls.at(4), "check robot1");
}

TEST(DevicePoll, ImmediateCheck_DoesNotChangePollRecord)
{
  Bench bench;
  Availability availability(bench.script);
  availability.ready = bench.script.devices;
  DevicePoll poll = make_poll(bench);
  poll_once(bench, poll);

  // 发送前的即时检查发现服务器不可用（04 第 4.5 节）。
  availability.ready.erase("robot1");
  submit(bench, 1);
  bench.loop.drain();
  availability.ready.insert("robot1");
  poll.run_round();

  EXPECT_EQ(take_all(bench.queue), (Lines{"round end"}));
}

TEST(DevicePoll, TimerCreationFails_ReportsNameAndReason)
{
  const ParamsError error = make_timer_creation_error("config/wcs_params.yaml", "资源不足");

  EXPECT_EQ(error.kind, ParamsErrorKind::TIMER_CREATION_FAILED);
  EXPECT_EQ(error.path, "config/wcs_params.yaml");
  EXPECT_EQ(error.name, "device_poll_period_sec");
  EXPECT_EQ(error.reason, "设备轮询定时器创建失败：资源不足");
  EXPECT_FALSE(error.line.has_value());
  EXPECT_FALSE(error.column.has_value());
}
