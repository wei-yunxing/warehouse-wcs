// 外壳总装的接线：请求和查询经过清队列、处理、应答、发布的次序
// （03 第 7 节，04 第 4.6、4.7 节，05 第 1.3 节）。
//
// 处理规则和输出出错的细节由各部分自己的测试覆盖。这里用真实的内核和假驱动，
// 应答、发布和设备调用按发生顺序记进同一份列表，整个列表精确比对。

#include <gtest/gtest.h>

#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/device_status_view.hpp"
#include "wcs_server/kernel_gateway.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/output_publisher.hpp"
#include "wcs_server/server_shell.hpp"
#include "wcs_server/service_reply.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/status_view.hpp"
#include "wcs_server/system_status.hpp"

using wcs::core::CancelRequested;
using wcs::core::CargoLocation;
using wcs::core::CoreStateCopy;
using wcs::core::DeviceOffline;
using wcs::core::DeviceOnline;
using wcs::core::DeviceReadyChanged;
using wcs::core::OrderState;
using wcs::core::OrderSubmitted;
using wcs::core::ReleaseAmrRequested;
using wcs::core::ResolveRequested;
using wcs::server::ActionStatus;
using wcs::server::AmrView;
using wcs::server::CommCall;
using wcs::server::GoalAccepted;
using wcs::server::LogLevel;
using wcs::server::NavResultReceived;
using wcs::server::OrderView;
using wcs::server::ResolveReply;
using wcs::server::ServerCheck;
using wcs::server::ServerShell;
using wcs::server::ServiceReply;
using wcs::server::ShellHooks;
using wcs::server::ShellPorts;
using wcs::server::StationResultReceived;
using wcs::server::SubmitReply;
using wcs::server::SystemStatus;
using wcs::server::WriteLog;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char * const UNKNOWN_OP = "ORD-000009-01-LOAD";  // 没有登记过，它的受理使系统停止受理

// 订单 1 的导航已经发出时，两种查询的应答。
const char * const ORDER_1_RUNNING =
  "reply get_order 找到|TO_SOURCE|robot1|ORD-000001-01-NAV_SOURCE|SOURCE||不可用：";
const char * const ROBOT_1_RUNNING =
  "reply get_amr 找到|ASSIGNED|在线|就绪|ORD-000001||0|不可用：";

const char * const UNREADABLE_ORDER =
  "reply get_order 没有||||||不可用：found,state,amr_id,active_op_id,cargo_location,last_error,";
const char * const UNREADABLE_AMR =
  "reply get_amr 没有||离线|未就绪|||0|不可用："
  "found,state,online,ready,order_id,quarantine_op_id,quarantine_op_send_state,";

/// 包在 FakeKernel 外面：数复制状态的次数，并能在每次复制之后改动内容或抛出异常。
class ProbeKernel : public wcs::server::KernelGateway
{
public:
  explicit ProbeKernel(FakeKernel & kernel)
  : kernel_(kernel)
  {
  }

  CoreStateCopy copy_state() override
  {
    CoreStateCopy state = kernel_.copy_state();
    ++copy_count;
    on_copy(state);
    return state;
  }

  wcs::core::HandleResult handle(const wcs::core::Event & event) override
  {
    return kernel_.handle(event);
  }

  std::vector<wcs::core::InvariantViolation> check(
    const CoreStateCopy & before, const wcs::core::Event & event,
    const wcs::core::HandleResult & result, const CoreStateCopy & after) override
  {
    return kernel_.check(before, event, result, after);
  }

  int copy_count = 0;
  std::function<void(CoreStateCopy &)> on_copy = [](CoreStateCopy &) {};

private:
  FakeKernel & kernel_;
};

/// 代替三个话题，每次发布写成一行。
class FakeTopics : public wcs::server::TopicPort
{
public:
  explicit FakeTopics(PortScript & script)
  : script_(script)
  {
  }

  CommCall prepare_order_event(const wcs::server::OrderEvent & event) override
  {
    EXPECT_EQ(event.run_id, RUN_ID);
    return call(
      "event " + std::to_string(event.seq) + " " + event.trigger +
      (event.is_stop_triggering_batch ? " #停止" : ""));
  }

  CommCall prepare_system_status(const SystemStatus & status) override
  {
    EXPECT_EQ(status.run_id, RUN_ID);
    last_status = status;
    return call(
      std::string("status ") + (status.is_stopped ? "停止 " : "受理 ") +
      (status.is_shutting_down ? "关闭 " : "") + std::to_string(status.stop_event_seq));
  }

  CommCall prepare_device_status(const wcs::server::DeviceStatusView & view) override
  {
    return call("device " + view.device_id);
  }

  /// 对通信库的一次调用，发生时记下 line。
  CommCall call(const std::string & line)
  {
    return [this, line]() {script_.add_call(line);};
  }

  SystemStatus last_status;  // 停止原因和触发现场从这里核对

private:
  PortScript & script_;
};

std::string to_line(const ServiceReply & reply)
{
  return std::to_string(static_cast<int>(reply.outcome)) +
         (reply.accepted ? " 接受 " : " 不接受 ") + reply.reason_code;
}

std::string join_unavailable(const std::vector<std::string> & fields)
{
  std::string text = "|不可用：";
  for (const std::string & field : fields) {
    text += field + ",";
  }
  return text;
}

std::string to_line(const OrderView & view)
{
  return std::string("reply get_order ") + (view.is_found ? "找到|" : "没有|") + view.state + "|" +
         view.amr_id + "|" + view.active_op_id + "|" + view.cargo_location + "|" +
         view.last_error + join_unavailable(view.unavailable_fields);
}

std::string to_line(const AmrView & view)
{
  return std::string("reply get_amr ") + (view.is_found ? "找到|" : "没有|") + view.state +
         (view.is_online ? "|在线" : "|离线") + (view.is_ready ? "|就绪|" : "|未就绪|") +
         view.order_id + "|" + view.quarantine_op_id + "|" +
         std::to_string(view.quarantine_op_send_state) +
         join_unavailable(view.unavailable_fields);
}

std::string to_line(const WriteLog & log)
{
  switch (log.level) {
    case LogLevel::INFO:
      return "INFO " + log.text;
    case LogLevel::WARNING:
      return "WARNING " + log.text;
    case LogLevel::ERROR:
      return "ERROR " + log.text;
  }
  return "未知级别 " + log.text;
}

/// 被测的外壳。设备全部在线、就绪，第一份 SystemStatus 已经发布，调用记录已清掉。
///
/// 只借用 Bench 中的内核、假驱动、假计时器、队列和记录器，不用它的处理路径。
struct ShellBench
{
  ShellBench()
  {
    // 直接交给内核：只准备初始状态，不占用事件的 seq。
    for (const std::string & device_id : bench.script.devices) {
      bench.orchestrator.handle(DeviceOnline{device_id});
      bench.orchestrator.handle(DeviceReadyChanged{device_id, true});
    }
    shell.publish_initial_status();
    EXPECT_EQ(take_calls(), Lines{"status 受理 0"});
  }

  // 每个请求和查询一个函数，应答写成一行。

  void submit()
  {
    shell.submit_order(
      OrderSubmitted{"request-1", "station_1", "station_2", "cargo_1"},
      [this](const SubmitReply & reply) {
        return topics.call("reply submit_order " + to_line(reply.common) + " " + reply.order_id);
      });
  }

  void cancel(const std::string & order_id)
  {
    shell.cancel_order(
      CancelRequested{order_id}, [this](const ServiceReply & reply) {
        return topics.call("reply cancel_order " + to_line(reply));
      });
  }

  /// 核验：货在取货站，设备已停止，不放弃订单。
  void resolve(const std::string & order_id)
  {
    shell.resolve_order(
      ResolveRequested{order_id, LOAD_1, CargoLocation::SOURCE, true, false, "备注"},
      [this](const ResolveReply & reply) {
        return topics.call(
          "reply resolve_order " + to_line(reply.common) + " " + reply.new_state);
      });
  }

  void release(const std::string & amr_id)
  {
    shell.release_amr(
      ReleaseAmrRequested{amr_id, NAV_1, "备注"}, [this](const ServiceReply & reply) {
        return topics.call("reply release_amr " + to_line(reply));
      });
  }

  void get_order(const std::string & order_id)
  {
    shell.get_order(
      order_id, [this](const OrderView & view) {return topics.call(to_line(view));});
  }

  void get_amr(const std::string & amr_id)
  {
    shell.get_amr(amr_id, [this](const AmrView & view) {return topics.call(to_line(view));});
  }

  /// 取走到目前为止的应答、发布和设备调用，不含内核的调用。
  Lines take_calls()
  {
    const Lines lines = port_calls(bench);
    bench.script.calls.clear();
    return lines;
  }

  Bench bench;
  ProbeKernel kernel{bench.kernel};
  FakeTopics topics{bench.script};
  Lines logs;
  ServerShell shell{
    RUN_ID,
    ShellPorts{
      kernel, bench.amr_driver, bench.station_driver, bench.timer_port, bench.response_timers,
      topics, bench.queue, bench.recorder},
    ShellHooks{
      bench.is_shutdown_requested, bench.is_context_valid,
      [this](const WriteLog & log) {logs.push_back(to_line(log));}}};
};

/// 订单 1 的导航已经发出，用去 seq 1、2。
struct RunningBench : ShellBench
{
  RunningBench()
  {
    submit();
    EXPECT_EQ(order_state(bench, ORDER_1), OrderState::TO_SOURCE);
    bench.script.calls.clear();
    kernel.copy_count = 0;
  }
};

/// 订单 1 装货返回 FAULT，正在等待人工核验（T13）。
struct ReconciliationBench : RunningBench
{
  ReconciliationBench()
  {
    bench.queue.push(GoalAccepted{NAV_1});
    bench.queue.push(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
    bench.queue.push(StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 3, "故障"});
    get_order(ORDER_1);
    EXPECT_EQ(order_state(bench, ORDER_1), OrderState::NEEDS_RECONCILIATION);
    EXPECT_FALSE(topics.last_status.is_stopped);
    bench.script.calls.clear();
    logs.clear();
    kernel.copy_count = 0;
  }
};

/// 第 number 次复制状态时抛出异常，从现在起数。
void throw_at_copy(ShellBench & output, int number)
{
  output.kernel.copy_count = 0;
  output.kernel.on_copy = [&output, number](CoreStateCopy &) {
      if (output.kernel.copy_count == number) {
        throw std::runtime_error("注入的错误");
      }
    };
}

/// 停止受理的首个原因和触发现场。
void expect_stopped_by(
  const ShellBench & output, const std::string & reason, const std::string & scene)
{
  EXPECT_TRUE(output.topics.last_status.is_stopped);
  EXPECT_EQ(output.topics.last_status.stop_reason, reason);
  EXPECT_EQ(output.topics.last_status.stop_trigger, scene);
}

}  // namespace

// ---------- 修改类请求 ----------

TEST(ServerShell, SubmitWithQueuedOffline_FactFirstThenReplyThenEvents)
{
  ShellBench output;
  output.bench.queue.push(DeviceOffline{"robot1"});

  output.submit();

  // 派的是 robot2：离线在请求之前已经生效。
  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "event 1 DeviceOffline", "check robot2",
    "nav ORD-000001-01-NAV_SOURCE ORD-000001 robot2 station_1",
    "response ORD-000001-01-NAV_SOURCE", "reply submit_order 1 接受 NONE ORD-000001",
    "event 2 OrderSubmitted", "event 3 SchedulePoll"}));
  EXPECT_EQ(output.logs, Lines{});
}

TEST(ServerShell, SubmitServerNotReady_SubstituteFailureLeftForNextDrain)
{
  ShellBench output;
  output.bench.script.check_result = ServerCheck::NOT_READY;

  output.submit();

  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "check robot1", "reply submit_order 1 接受 NONE ORD-000001", "event 1 OrderSubmitted",
    "event 2 SchedulePoll"}));
  EXPECT_FALSE(output.bench.queue.is_empty());
  EXPECT_EQ(order_state(output.bench, ORDER_1), OrderState::TO_SOURCE);

  output.get_amr("robot9");  // 下一次清队列，查的是不相关的车

  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "timer backoff-ORD-000001 2s gen1", "event 3 NavFinished",
    "reply get_amr 没有||离线|未就绪|||0|不可用："}));
  EXPECT_TRUE(output.bench.queue.is_empty());
}

TEST(ServerShell, RequestsForMissingTargets_RejectedWithOwnCode)
{
  ShellBench output;

  output.cancel("ORD-000009");
  output.release("robot9");
  output.resolve("ORD-000009");

  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "reply cancel_order 1 不接受 ORDER_NOT_FOUND", "reply release_amr 1 不接受 AMR_NOT_FOUND",
    "reply resolve_order 1 不接受 ORDER_NOT_FOUND "}));
}

TEST(ServerShell, ResolveAccepted_ReplyHasStateAfterProcessing)
{
  ReconciliationBench output;

  output.resolve(ORDER_1);

  // T20：货在取货站、不放弃订单，进入新一轮，应答给出的是处理之后的状态。
  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "check robot1", "nav ORD-000001-03-NAV_SOURCE ORD-000001 robot1 station_1",
    "response ORD-000001-03-NAV_SOURCE", "reply resolve_order 1 接受 NONE TO_SOURCE",
    "event 6 ResolveRequested"}));
}

TEST(ServerShell, ResolveOrderUnreadable_NoReplyThenStopped)
{
  ReconciliationBench output;
  throw_at_copy(output, 3);  // 处理前、处理后各一次，第三次是为应答读订单

  output.resolve(ORDER_1);

  ASSERT_EQ(output.kernel.copy_count, 3);
  EXPECT_EQ(handle_count(output.bench), 1u);
  for (const std::string & line : output.take_calls()) {
    EXPECT_NE(line.rfind("reply ", 0), 0u) << line;
  }
  const std::string subject = "发送服务 /wcs/resolve_order 的应答";
  expect_stopped_by(
    output, "处理步骤抛出异常：" + subject + "时出现内部错误：注入的错误",
    "输入“对外输出”，步骤“" + subject + "”");
}

TEST(ServerShell, ResolveStoppedDuringProcessing_ReplyWithoutReadingAgain)
{
  ReconciliationBench output;
  throw_at_copy(output, 2);  // 处理后复制状态

  output.resolve(ORDER_1);

  EXPECT_EQ(output.kernel.copy_count, 2);  // 之后没有再读内核
  EXPECT_EQ(handle_count(output.bench), 1u);
  const Lines calls = output.take_calls();
  ASSERT_FALSE(calls.empty());
  EXPECT_EQ(calls.front(), "reply resolve_order 3 不接受 STOPPED_DURING_PROCESSING ");
  EXPECT_TRUE(output.topics.last_status.is_stopped);
}

TEST(ServerShell, ReplyCommErrors_LoggedWithOwnServiceName)
{
  ShellBench output;
  output.bench.script.on_call = [](const std::string & line) {
      if (line.rfind("reply ", 0) == 0) {
        throw std::runtime_error("注入的错误");
      }
    };

  output.submit();
  output.cancel("ORD-000009");
  output.resolve("ORD-000009");
  output.release("robot9");
  output.get_order("ORD-000009");
  output.get_amr("robot9");

  Lines expected;
  for (const char * name : {
    "submit_order", "cancel_order", "resolve_order", "release_amr", "get_order", "get_amr"})
  {
    expected.push_back(
      std::string("ERROR 发送服务 /wcs/") + name + " 的应答时通信库报错：注入的错误");
  }
  EXPECT_EQ(output.logs, expected);
  EXPECT_FALSE(output.topics.last_status.is_stopped);
}

// ---------- 请求遇到关闭 ----------

TEST(ServerShell, RequestsAfterShutdown_NotProcessedAndOneNotice)
{
  RunningBench output;
  output.bench.queue.push(GoalAccepted{NAV_1});
  output.bench.is_shutdown = true;

  output.submit();
  output.cancel(ORDER_1);
  output.resolve(ORDER_1);
  output.release("robot1");

  // 直接比对全部调用：其中没有内核的调用。
  EXPECT_EQ(
    output.bench.script.calls,
    (Lines{
    "reply submit_order 2 不接受 SHUTTING_DOWN ", "event 3 ShuttingDown", "status 受理 关闭 0",
    "reply cancel_order 2 不接受 SHUTTING_DOWN", "reply resolve_order 2 不接受 SHUTTING_DOWN ",
    "reply release_amr 2 不接受 SHUTTING_DOWN"}));
  EXPECT_FALSE(output.bench.queue.is_empty());
}

TEST(ServerShell, StoppedThenShutdownWhileDraining_ReplyUsesStoppedCode)
{
  ShellBench output;
  output.bench.queue.push(GoalAccepted{UNKNOWN_OP});
  on_line(output.bench, "status 停止 1", [&output]() {output.bench.is_shutdown = true;});

  output.submit();

  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "status 停止 0", "event 1 SystemStopped #停止", "status 停止 1",
    "reply submit_order 2 不接受 SYSTEM_STOPPED ", "event 2 ShuttingDown",
    "status 停止 关闭 1"}));
}

// ---------- 查询 ----------

TEST(ServerShell, GetOrderWithQueuedResult_ReplyAfterFact)
{
  RunningBench output;
  output.bench.queue.push(GoalAccepted{NAV_1});
  output.bench.queue.push(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});

  output.get_order(ORDER_1);

  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "check station_1",
    std::string("station ORD-000001-02-LOAD ORD-000001 ") + RUN_ID +
    " station_1 robot1 LOAD cargo_1",
    "response ORD-000001-02-LOAD", "event 3 NavFinished",
    "reply get_order 找到|LOADING|robot1|ORD-000001-02-LOAD|SOURCE||不可用："}));
}

TEST(ServerShell, GetAmrWithQueuedOffline_ReplyAfterFact)
{
  RunningBench output;
  output.bench.queue.push(DeviceOffline{"robot1"});

  output.get_amr("robot1");

  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "event 3 DeviceOffline", "reply get_amr 找到|ASSIGNED|离线|未就绪|ORD-000001||0|不可用："}));
}

TEST(ServerShell, GetOrderAfterShutdown_RepliedFromCurrentStateThenNotice)
{
  RunningBench output;
  output.bench.queue.push(GoalAccepted{NAV_1});
  output.bench.queue.push(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  output.bench.is_shutdown = true;

  output.get_order(ORDER_1);

  EXPECT_EQ(
    output.take_calls(), (Lines{ORDER_1_RUNNING, "event 3 ShuttingDown", "status 受理 关闭 0"}));
  EXPECT_FALSE(output.bench.queue.is_empty());
}

TEST(ServerShell, GetAmrAfterShutdown_RepliedFromCurrentStateThenNotice)
{
  RunningBench output;
  output.bench.queue.push(DeviceOffline{"robot1"});
  output.bench.is_shutdown = true;

  output.get_amr("robot1");

  EXPECT_EQ(
    output.take_calls(), (Lines{ROBOT_1_RUNNING, "event 3 ShuttingDown", "status 受理 关闭 0"}));
  EXPECT_FALSE(output.bench.queue.is_empty());
}

TEST(ServerShell, GetOrderUnreadable_RepliedUnavailableThenStopped)
{
  RunningBench output;
  throw_at_copy(output, 1);

  output.get_order(ORDER_1);

  ASSERT_EQ(output.kernel.copy_count, 1);
  EXPECT_EQ(
    output.take_calls(),
    (Lines{UNREADABLE_ORDER, "status 停止 0", "event 3 SystemStopped #停止", "status 停止 3"}));
  expect_stopped_by(
    output, "处理步骤抛出异常：读取内核状态时抛出异常：注入的错误",
    "输入“查询订单 ORD-000001”，步骤“读取内核状态”");
}

TEST(ServerShell, GetAmrNonStandardException_RepliedUnavailableThenStopped)
{
  RunningBench output;
  output.kernel.on_copy = [](CoreStateCopy &) {throw 7;};

  output.get_amr("robot1");

  ASSERT_EQ(output.kernel.copy_count, 1);
  EXPECT_EQ(
    output.take_calls(),
    (Lines{UNREADABLE_AMR, "status 停止 0", "event 3 SystemStopped #停止", "status 停止 3"}));
  expect_stopped_by(
    output, "处理步骤抛出异常：读取内核状态时抛出的不是标准异常",
    "输入“查询车辆 robot1”，步骤“读取内核状态”");
}

TEST(ServerShell, DamagesFoundByTwoQueries_FirstStopsSecondOnlyLogged)
{
  RunningBench output;
  output.kernel.on_copy = [](CoreStateCopy & state) {
      state.orders.at(ORDER_1).state = static_cast<OrderState>(99);
      state.vehicles.at("robot1").state = wcs::core::VehicleState::QUARANTINED;
    };
  const std::string reason =
    "外壳的记录或关联缺失、矛盾：订单 ORD-000001 的状态不是合法取值，原值 99";
  const std::string scene = "输入“查询订单 ORD-000001”，步骤“核对记录的关联”";

  output.get_order(ORDER_1);

  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "reply get_order 找到||robot1|ORD-000001-01-NAV_SOURCE|SOURCE||不可用：state,",
    "status 停止 0", "event 3 SystemStopped #停止", "status 停止 3"}));
  expect_stopped_by(output, reason, scene);
  EXPECT_EQ(output.logs, Lines{});

  output.get_amr("robot1");

  EXPECT_EQ(
    output.take_calls(),
    Lines{
    "reply get_amr 找到|QUARANTINED|在线|就绪|ORD-000001||0|不可用："
    "quarantine_op_id,quarantine_op_send_state,"});
  expect_stopped_by(output, reason, scene);
  EXPECT_EQ(
    output.logs,
    Lines{
    "WARNING 系统已经停止受理，又出现一个原因，首个原因不变。本次：外壳的记录或关联缺失、矛盾，"
    "输入“查询车辆 robot1”，步骤“核对记录的关联”，隔离的车辆 robot1 没有隔离操作号"});
}

TEST(ServerShell, AfterStop_RequestRejectedQueriesReplied)
{
  RunningBench output;
  output.bench.queue.push(GoalAccepted{UNKNOWN_OP});

  output.cancel(ORDER_1);
  output.get_order(ORDER_1);
  output.get_amr("robot1");

  EXPECT_EQ(
    output.take_calls(),
    (Lines{
    "status 停止 0", "event 3 SystemStopped #停止", "status 停止 3",
    "reply cancel_order 2 不接受 SYSTEM_STOPPED", ORDER_1_RUNNING, ROBOT_1_RUNNING}));
}
