// 对外输出的次序和出错处理（04 第 4.6 节“对外输出出错”，05 第 1.3 节）。
//
// 用真实的内核和处理路径，只替换通信库：每次通信库调用记成一行，整个列表精确比对。

#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/device_status_view.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/output_publisher.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"
#include "wcs_server/system_status.hpp"

using wcs::core::EventRecord;
using wcs::core::HandleResult;
using wcs::core::InvariantViolation;
using wcs::server::ActionStatus;
using wcs::server::CommCall;
using wcs::server::DeviceStatusView;
using wcs::server::GoalAccepted;
using wcs::server::LogLevel;
using wcs::server::NavResultReceived;
using wcs::server::OrderEvent;
using wcs::server::OutputPublisher;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::ServiceOutput;
using wcs::server::StopCause;
using wcs::server::StopTrigger;
using wcs::server::SystemStatus;
using wcs::server::TopicPort;
using wcs::server::WriteLog;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char * const SUBMIT = "/wcs/submit_order";
const char * const GET_ORDER = "/wcs/get_order";

/// 内存分配失败的派生类型，通信库的内存分配异常就是这样定义的。
class DerivedBadAlloc : public std::bad_alloc
{
public:
  const char * what() const noexcept override
  {
    return "派生的内存分配失败";
  }
};

void throw_comm_error()
{
  throw std::runtime_error("注入的错误");
}

void throw_bad_alloc()
{
  throw std::bad_alloc();
}

void throw_derived_bad_alloc()
{
  throw DerivedBadAlloc();
}

void throw_non_standard()
{
  throw 7;
}

/// 代替节点。每项输出写成一行；可以指定某一行在准备或调用时做什么，用来抛出异常、
/// 提出关闭请求或读取当时的状态。
class FakeTopics : public TopicPort
{
public:
  CommCall prepare_order_event(const OrderEvent & event) override
  {
    EXPECT_EQ(event.run_id, RUN_ID);
    return prepare(
      "event " + std::to_string(event.seq) + " " + event.trigger +
      (event.is_stop_triggering_batch ? " #停止" : ""));
  }

  CommCall prepare_system_status(const SystemStatus & status) override
  {
    EXPECT_EQ(status.run_id, RUN_ID);
    return prepare(
      std::string("status ") + (status.is_stopped ? "停止 " : "受理 ") +
      (status.is_shutting_down ? "关闭 " : "") + std::to_string(status.stop_event_seq));
  }

  CommCall prepare_device_status(const DeviceStatusView & view) override
  {
    return prepare("device " + view.device_id);
  }

  CommCall prepare(const std::string & line)
  {
    run_action(on_prepare, line);
    return [this, line]() {
             calls.push_back(line);
             timeline.push_back(line);
             run_action(on_call, line);
           };
  }

  Lines calls;     // 通信库的调用，按发生顺序；抛出异常的也算调用过
  Lines timeline;  // calls 和日志合在一起，用来核对日志写在哪次调用之前
  std::map<std::string, std::function<void()>> on_prepare;
  std::map<std::string, std::function<void()>> on_call;

private:
  static void run_action(
    const std::map<std::string, std::function<void()>> & actions, const std::string & line)
  {
    const auto action = actions.find(line);
    if (action != actions.end()) {
      action->second();
    }
  }
};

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

/// 设备全部上线，还没有发布过任何内容。
struct OutputBench
{
  OutputBench()
  {
    bring_up(bench);
  }

  ServiceOutput reply(const std::string & service_name)
  {
    return ServiceOutput{
      service_name, [this, service_name]() {return topics.prepare("reply " + service_name);}};
  }

  /// 处理一个没有登记过的操作的受理：第一次使系统停止受理，之后只写日志。
  ProcessingReport handle_unknown_op()
  {
    return bench.processor.handle_fact(GoalAccepted{"ORD-000009-01-LOAD"});
  }

  Bench bench;
  FakeTopics topics;
  Lines logs;
  OutputPublisher publisher{
    RUN_ID, bench.processor, bench.stop_state, topics, bench.is_shutdown_requested,
    [this](const WriteLog & log) {
      logs.push_back(to_line(log));
      topics.timeline.push_back("log " + to_line(log));
    }};
};

/// 启动完成：第一份 SystemStatus 已经发布，调用记录已清掉。
struct StartedBench : OutputBench
{
  StartedBench()
  {
    publisher.publish_initial_status();
    topics.calls.clear();
    topics.timeline.clear();
  }
};

/// 提交订单 1，把内核记录换成触发源为 A、B、C 的三条。
ProcessingReport submit_with_three_events(Bench & bench)
{
  bench.kernel.change_result = [](HandleResult & result) {
      result.changes.events.clear();
      for (const char * trigger : {"A", "B", "C"}) {
        EventRecord record;
        record.trigger = trigger;
        result.changes.events.push_back(record);
      }
    };
  // 换掉记录之后，检查器会按 I4 报告违反；这里只关心输出，所以固定为没有违反。
  bench.kernel.check_result = std::vector<InvariantViolation>{};
  const ProcessingReport report = submit(bench, 1);
  bench.kernel.change_result = [](HandleResult &) {};
  bench.kernel.check_result.reset();
  EXPECT_EQ(report.outcome, ProcessingOutcome::COMPLETED);
  return report;
}

std::vector<DeviceStatusView> make_views(const Lines & device_ids)
{
  std::vector<DeviceStatusView> views;
  for (const std::string & device_id : device_ids) {
    DeviceStatusView view;
    view.device_id = device_id;
    views.push_back(view);
  }
  return views;
}

/// 首个原因是 subject 这一项输出中的程序自身错误。
void expect_stopped_by(
  const OutputBench & output, const std::string & subject, const std::string & reason)
{
  ASSERT_TRUE(output.bench.stop_state.is_stopped());
  const StopCause & cause = output.bench.stop_state.first_cause().value();
  EXPECT_EQ(cause.trigger, StopTrigger::STEP_THREW);
  EXPECT_EQ(cause.input, "对外输出");
  EXPECT_EQ(cause.step, subject);
  EXPECT_EQ(cause.reason, subject + "时出现内部错误：" + reason);
}

/// 已经停止之后，又一次程序自身错误留下的两条日志。
Lines own_error_logs_after_stop(const std::string & subject, const std::string & reason)
{
  const std::string text = subject + "时出现内部错误：" + reason;
  return {
    "ERROR " + text,
    "WARNING 系统已经停止受理，又出现一个原因，首个原因不变。本次：处理步骤抛出异常，"
    "输入“对外输出”，步骤“" + subject + "”，" + text};
}

/// 停止受理报警的运行日志，触发条件为“处理步骤抛出异常”。
std::string stop_alarm_log(int seq, const std::string & reason)
{
  return "ERROR 报警（seq " + std::to_string(seq) +
         "，SystemStopped）：系统停止受理。触发条件：处理步骤抛出异常；首个原因：" + reason +
         "。在途和已放弃的操作仍可能在执行，须核实设备和货物";
}

/// 三条事件中的第二条出现程序自身错误：在准备时（is_in_prepare）或调用时执行 fault。
void check_second_event_own_error(
  bool is_in_prepare, const std::function<void()> & fault, const std::string & reason)
{
  StartedBench output;
  const ProcessingReport report = submit_with_three_events(output.bench);
  (is_in_prepare ? output.topics.on_prepare : output.topics.on_call)["event 2 B"] = fault;
  bool is_stopped_at_third = false;
  output.topics.on_call["event 3 C"] = [&output, &is_stopped_at_third]() {
      is_stopped_at_third = output.bench.stop_state.is_stopped();
    };

  output.publisher.reply_and_publish(output.reply(SUBMIT), report);

  Lines expected = {"reply /wcs/submit_order", "event 1 A"};
  if (!is_in_prepare) {
    expected.push_back("event 2 B");
  }
  expected.insert(
    expected.end(),
    {"event 3 C", "status 停止 0", "event 4 SystemStopped #停止", "status 停止 4"});
  EXPECT_EQ(output.topics.calls, expected);
  EXPECT_TRUE(is_stopped_at_third);  // 立即停止，不等其余的输出做完
  const std::string subject = "发布话题 /wcs/order_events（seq 2）";
  expect_stopped_by(output, subject, reason);
  const std::string problem = subject + "时出现内部错误：" + reason;
  EXPECT_EQ(output.logs, (Lines{"ERROR " + problem, stop_alarm_log(4, problem)}));
}

/// 查询应答准备失败使系统停止受理，停止受理报警自己又在调用时执行 fault。
/// 核对其余输出不变，并且之后处理别的事实时不再有新的报警。
void check_stop_alarm_failure(const std::function<void()> & fault, const Lines & alarm_logs)
{
  StartedBench output;
  output.topics.on_prepare["reply /wcs/get_order"] = throw_comm_error;
  output.topics.on_call["event 1 SystemStopped #停止"] = fault;

  output.publisher.send_reply(output.reply(GET_ORDER));
  output.publisher.publish_report(output.handle_unknown_op());

  // 报警没有发出去，状态仍给出已经分配的 seq。
  EXPECT_EQ(
    output.topics.calls,
    (Lines{"status 停止 0", "event 1 SystemStopped #停止", "status 停止 1"}));
  const std::string subject = "发送服务 /wcs/get_order 的应答";
  expect_stopped_by(output, subject, "注入的错误");
  // 报警的日志在发布之前写出，发布失败时它仍然在。
  const std::string problem = subject + "时出现内部错误：注入的错误";
  ASSERT_GE(output.logs.size(), alarm_logs.size() + 2);
  EXPECT_EQ(output.logs.at(0), "ERROR " + problem);
  EXPECT_EQ(output.logs.at(1), stop_alarm_log(1, problem));
  EXPECT_EQ(
    Lines(output.logs.begin() + 2, output.logs.begin() + 2 + alarm_logs.size()), alarm_logs);
}

/// 第一次发布 SystemStatus 时出错，返回逃到调用方的异常。
std::string start_with_fault(bool is_in_prepare, const std::function<void()> & fault)
{
  OutputBench output;
  (is_in_prepare ? output.topics.on_prepare : output.topics.on_call)["status 受理 0"] = fault;
  std::string escaped = "没有异常";
  try {
    output.publisher.publish_initial_status();
  } catch (const std::bad_alloc &) {
    escaped = "bad_alloc";
  } catch (const std::runtime_error & error) {
    escaped = std::string("runtime_error ") + error.what();
  } catch (int value) {
    escaped = "int " + std::to_string(value);
  }
  EXPECT_FALSE(output.bench.stop_state.is_stopped());
  EXPECT_EQ(output.logs, Lines{});
  return escaped;
}

}  // namespace

// ---------- 正常的次序 ----------

TEST(OutputPublisher, SubmitAccepted_ReplyBeforeEvents)
{
  StartedBench output;

  output.publisher.reply_and_publish(output.reply(SUBMIT), submit(output.bench, 1));

  EXPECT_EQ(
    output.topics.calls,
    (Lines{"reply /wcs/submit_order", "event 1 OrderSubmitted", "event 2 SchedulePoll"}));
  EXPECT_EQ(output.logs, Lines{});
}

TEST(OutputPublisher, StoppedDuringProcessing_StatusBeforeAndAfterAlarm)
{
  StartedBench output;

  output.publisher.publish_report(output.handle_unknown_op());

  EXPECT_EQ(
    output.topics.calls,
    (Lines{"status 停止 0", "event 1 SystemStopped #停止", "status 停止 1"}));
  EXPECT_EQ(
    output.logs, Lines{stop_alarm_log(1, "外壳没有操作 ORD-000009-01-LOAD 的记录")});
}

TEST(OutputPublisher, Logs_ReportLogsBeforeReplyBatchLogsAfter)
{
  StartedBench output;
  EventRecord record;
  record.trigger = "A";
  record.order_id = ORDER_1;
  record.to_state = static_cast<wcs::core::OrderState>(99);  // 使事件批次带一条警告
  ProcessingReport report;
  report.is_handle_called = true;
  report.result = HandleResult{};
  report.result.value().changes.events.push_back(record);
  report.logs = {WriteLog{LogLevel::INFO, "第一条"}, WriteLog{LogLevel::WARNING, "第二条"}};

  output.publisher.reply_and_publish(output.reply(SUBMIT), report);

  EXPECT_EQ(
    output.topics.timeline,
    (Lines{
    "log INFO 第一条", "log WARNING 第二条", "reply /wcs/submit_order",
    "log WARNING 订单 ORD-000001 的事件记录中，订单状态不是合法取值，原值 99",
    "event 1 A"}));
}

// ---------- 报警写进运行日志和事件流 ----------

TEST(OutputPublisher, KernelAlarm_LoggedBeforePublished)
{
  // 非法的导航结果：内核留一条记录，并报警。
  StartedBench output;
  start_order(output.bench);

  output.publisher.publish_report(
    output.bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::UNKNOWN}));

  ASSERT_EQ(output.logs.size(), 1u);
  EXPECT_EQ(output.logs.front().rfind("ERROR 报警（seq 2，RaiseAlarm）", 0), 0u);
  EXPECT_EQ(
    output.topics.timeline,
    (Lines{"log " + output.logs.front(), "event 1 NavFinished", "event 2 RaiseAlarm"}));
}

TEST(OutputPublisher, ShellAlarm_LogHasOrderAndOperation)
{
  StartedBench output;
  start_order(output.bench);

  output.publisher.publish_report(output.bench.processor.handle_response_timeout(NAV_1));

  EXPECT_EQ(output.topics.calls, Lines{"event 1 GoalResponsePending"});
  EXPECT_EQ(
    output.logs,
    Lines{
    "ERROR 报警（seq 1，GoalResponsePending），订单 ORD-000001，"
    "操作 ORD-000001-01-NAV_SOURCE：设备 robot1：目标 ORD-000001-01-NAV_SOURCE 已发送，"
    "超过时限仍没有收到受理应答"});
}

// ---------- 通信库报错：只写错误日志 ----------

TEST(OutputPublisher, EventCommError_OthersPublishedAndNextSeqContinues)
{
  StartedBench output;
  const ProcessingReport report = submit_with_three_events(output.bench);
  const Lines timeline = output.bench.script.timeline;
  output.topics.on_call["event 2 B"] = throw_comm_error;

  output.publisher.publish_report(report);

  EXPECT_EQ(output.topics.calls, (Lines{"event 1 A", "event 2 B", "event 3 C"}));
  EXPECT_EQ(
    output.logs,
    Lines{"ERROR 发布话题 /wcs/order_events（seq 2）时通信库报错：注入的错误"});
  EXPECT_FALSE(output.bench.stop_state.is_stopped());
  // 这一次的命令和快照都不变：没有补发，也没有多写记录。
  EXPECT_EQ(output.bench.script.timeline, timeline);

  // 之后的请求照常处理，seq 2 不再使用。
  output.topics.calls.clear();
  output.publisher.reply_and_publish(output.reply(SUBMIT), submit(output.bench, 2));
  EXPECT_EQ(
    output.topics.calls,
    (Lines{"reply /wcs/submit_order", "event 4 OrderSubmitted", "event 5 SchedulePoll"}));
}

TEST(OutputPublisher, RequestReplyCommError_EventsStillPublished)
{
  StartedBench output;
  output.topics.on_call["reply /wcs/submit_order"] = throw_comm_error;

  output.publisher.reply_and_publish(output.reply(SUBMIT), submit(output.bench, 1));

  EXPECT_EQ(
    output.topics.calls,
    (Lines{"reply /wcs/submit_order", "event 1 OrderSubmitted", "event 2 SchedulePoll"}));
  EXPECT_EQ(output.logs, Lines{"ERROR 发送服务 /wcs/submit_order 的应答时通信库报错：注入的错误"});
  EXPECT_FALSE(output.bench.stop_state.is_stopped());
}

TEST(OutputPublisher, QueryReplyCommError_NextQueryReplied)
{
  StartedBench output;
  output.topics.on_call["reply /wcs/get_order"] = throw_comm_error;

  output.publisher.send_reply(output.reply(GET_ORDER));
  output.publisher.send_reply(output.reply("/wcs/get_amr"));

  EXPECT_EQ(output.topics.calls, (Lines{"reply /wcs/get_order", "reply /wcs/get_amr"}));
  EXPECT_EQ(output.logs, Lines{"ERROR 发送服务 /wcs/get_order 的应答时通信库报错：注入的错误"});
  EXPECT_FALSE(output.bench.stop_state.is_stopped());
}

TEST(OutputPublisher, DeviceStatusCommError_OtherDevicesPublished)
{
  StartedBench output;
  output.topics.on_call["device robot2"] = throw_comm_error;

  output.publisher.finish_poll_round(make_views({"robot1", "robot2", "station_1"}));

  EXPECT_EQ(output.topics.calls, (Lines{"device robot1", "device robot2", "device station_1"}));
  EXPECT_EQ(
    output.logs,
    Lines{"ERROR 发布话题 /wcs/device_status（设备 robot2）时通信库报错：注入的错误"});
  EXPECT_FALSE(output.bench.stop_state.is_stopped());
}

// ---------- 程序自身错误：立即停止受理，其余的输出做完再报告 ----------

TEST(OutputPublisher, EventCallBadAlloc_StopsAfterOtherOutputs)
{
  check_second_event_own_error(false, throw_bad_alloc, "内存分配失败");
}

TEST(OutputPublisher, EventCallDerivedBadAlloc_StopsAfterOtherOutputs)
{
  check_second_event_own_error(false, throw_derived_bad_alloc, "内存分配失败");
}

TEST(OutputPublisher, EventCallNonStandard_StopsAfterOtherOutputs)
{
  check_second_event_own_error(false, throw_non_standard, "抛出的不是标准异常");
}

TEST(OutputPublisher, EventPrepareStandard_StopsWithoutCall)
{
  check_second_event_own_error(true, throw_comm_error, "注入的错误");
}

TEST(OutputPublisher, EventPrepareNonStandard_StopsWithoutCall)
{
  check_second_event_own_error(true, throw_non_standard, "抛出的不是标准异常");
}

TEST(OutputPublisher, RequestReplyPrepareError_NotSentEventsPublishedThenStopped)
{
  StartedBench output;
  output.topics.on_prepare["reply /wcs/submit_order"] = throw_comm_error;

  output.publisher.reply_and_publish(output.reply(SUBMIT), submit(output.bench, 1));

  EXPECT_EQ(
    output.topics.calls,
    (Lines{
    "event 1 OrderSubmitted", "event 2 SchedulePoll", "status 停止 0",
    "event 3 SystemStopped #停止", "status 停止 3"}));
  expect_stopped_by(output, "发送服务 /wcs/submit_order 的应答", "注入的错误");
}

TEST(OutputPublisher, QueryReplyPrepareError_NotSentThenStopped)
{
  StartedBench output;
  output.topics.on_prepare["reply /wcs/get_order"] = throw_comm_error;

  output.publisher.send_reply(output.reply(GET_ORDER));

  EXPECT_EQ(
    output.topics.calls,
    (Lines{"status 停止 0", "event 1 SystemStopped #停止", "status 停止 1"}));
  expect_stopped_by(output, "发送服务 /wcs/get_order 的应答", "注入的错误");
}

TEST(OutputPublisher, EmptyCommCall_TreatedAsOwnError)
{
  StartedBench output;

  output.publisher.send_reply(ServiceOutput{GET_ORDER, []() {return CommCall();}});

  EXPECT_EQ(
    output.topics.calls,
    (Lines{"status 停止 0", "event 1 SystemStopped #停止", "status 停止 1"}));
  expect_stopped_by(
    output, "发送服务 /wcs/get_order 的应答", "没有给出对通信库的调用");
}

TEST(OutputPublisher, DeviceStatusPrepareError_StopReportedAfterWholeRound)
{
  StartedBench output;
  output.topics.on_prepare["device robot2"] = throw_comm_error;

  output.publisher.finish_poll_round(make_views({"robot1", "robot2", "station_1"}));

  EXPECT_EQ(
    output.topics.calls,
    (Lines{
    "device robot1", "device station_1", "status 停止 0", "event 1 SystemStopped #停止",
    "status 停止 1"}));
  expect_stopped_by(output, "发布话题 /wcs/device_status（设备 robot2）", "注入的错误");
}

TEST(OutputPublisher, TwoOwnErrors_FirstCauseKeptAndOneAlarm)
{
  StartedBench output;
  const ProcessingReport report = submit_with_three_events(output.bench);
  output.topics.on_prepare["event 2 B"] = throw_comm_error;
  output.topics.on_call["event 3 C"] = throw_non_standard;

  output.publisher.publish_report(report);

  EXPECT_EQ(
    output.topics.calls,
    (Lines{
    "event 1 A", "event 3 C", "status 停止 0", "event 4 SystemStopped #停止",
    "status 停止 4"}));
  const std::string first = "发布话题 /wcs/order_events（seq 2）";
  expect_stopped_by(output, first, "注入的错误");
  const std::string first_problem = first + "时出现内部错误：注入的错误";
  Lines expected = {"ERROR " + first_problem};
  const Lines second =
    own_error_logs_after_stop("发布话题 /wcs/order_events（seq 3）", "抛出的不是标准异常");
  expected.insert(expected.end(), second.begin(), second.end());
  expected.push_back(stop_alarm_log(4, first_problem));
  EXPECT_EQ(output.logs, expected);
}

TEST(OutputPublisher, StopAlarmCommError_SeqKeptAndNoSecondAlarm)
{
  check_stop_alarm_failure(
    throw_comm_error, {"ERROR 发布话题 /wcs/order_events（seq 1）时通信库报错：注入的错误"});
}

TEST(OutputPublisher, StopAlarmBadAlloc_SeqKeptAndNoSecondAlarm)
{
  check_stop_alarm_failure(
    throw_bad_alloc,
    own_error_logs_after_stop("发布话题 /wcs/order_events（seq 1）", "内存分配失败"));
}

TEST(OutputPublisher, OwnErrorAfterStop_OnlyLogged)
{
  StartedBench output;
  output.publisher.publish_report(output.handle_unknown_op());
  const std::string first_reason = output.bench.stop_state.first_cause().value().reason;
  const ProcessingReport report = submit(output.bench, 1);
  ASSERT_EQ(report.outcome, ProcessingOutcome::RECORDED_ONLY);
  ASSERT_EQ(report.logs.size(), 1u);  // “本次请求未处理”
  output.topics.calls.clear();
  output.logs.clear();
  output.topics.on_prepare["reply /wcs/submit_order"] = throw_comm_error;

  output.publisher.reply_and_publish(output.reply(SUBMIT), report);

  EXPECT_EQ(output.topics.calls, Lines{});
  EXPECT_EQ(output.bench.stop_state.first_cause().value().reason, first_reason);
  Lines expected = {to_line(report.logs.front())};
  const Lines error =
    own_error_logs_after_stop("发送服务 /wcs/submit_order 的应答", "注入的错误");
  expected.insert(expected.end(), error.begin(), error.end());
  EXPECT_EQ(output.logs, expected);
}

// ---------- SystemStatus 的补发 ----------

TEST(OutputPublisher, StatusFailsTwice_RetriedOnlyAtRoundEndUntilPublished)
{
  StartedBench output;
  output.topics.on_call["status 停止 1"] = throw_comm_error;
  output.publisher.publish_report(output.handle_unknown_op());
  ASSERT_EQ(output.topics.calls.back(), "status 停止 1");
  output.topics.calls.clear();

  output.publisher.publish_report(output.handle_unknown_op());  // 处理别的输入时不补发
  EXPECT_EQ(output.topics.calls, Lines{});

  output.publisher.finish_poll_round(make_views({"robot1"}));
  EXPECT_EQ(output.topics.calls, (Lines{"device robot1", "status 停止 1"}));

  output.topics.calls.clear();
  output.topics.on_call.clear();
  output.publisher.finish_poll_round({});
  EXPECT_EQ(output.topics.calls, Lines{"status 停止 1"});

  output.topics.calls.clear();
  output.publisher.finish_poll_round({});
  output.publisher.publish_report(output.handle_unknown_op());
  EXPECT_EQ(output.topics.calls, Lines{});
}

TEST(OutputPublisher, LaterStatusPublished_EarlierFailureNotRetried)
{
  StartedBench output;
  output.topics.on_call["status 停止 0"] = throw_comm_error;
  output.publisher.publish_report(output.handle_unknown_op());
  ASSERT_EQ(output.topics.calls.back(), "status 停止 1");
  output.topics.calls.clear();

  output.publisher.finish_poll_round(make_views({"robot1"}));

  EXPECT_EQ(output.topics.calls, Lines{"device robot1"});
}

// ---------- 启动时的第一次发布 ----------

TEST(OutputPublisher, InitialStatusPublished_NotRepeated)
{
  OutputBench output;

  output.publisher.publish_initial_status();
  output.publisher.finish_poll_round({});

  EXPECT_EQ(output.topics.calls, Lines{"status 受理 0"});
  EXPECT_EQ(output.logs, Lines{});
}

TEST(OutputPublisher, InitialStatusError_EscapesUnchangedWithoutStop)
{
  EXPECT_EQ(start_with_fault(false, throw_comm_error), "runtime_error 注入的错误");
  EXPECT_EQ(start_with_fault(false, throw_bad_alloc), "bad_alloc");
  EXPECT_EQ(start_with_fault(false, throw_non_standard), "int 7");
  EXPECT_EQ(start_with_fault(true, throw_comm_error), "runtime_error 注入的错误");
}

// ---------- 正常关闭 ----------

TEST(OutputPublisher, ShutdownDuringRound_NextDeviceNotStarted)
{
  StartedBench output;
  output.topics.on_call["device robot1"] = [&output]() {output.bench.is_shutdown = true;};

  output.publisher.finish_poll_round(make_views({"robot1", "robot2"}));

  EXPECT_EQ(output.topics.calls, Lines{"device robot1"});
}

TEST(OutputPublisher, ShutdownWithUnpublishedStatus_NotRetriedButNoticeStatusPublished)
{
  StartedBench output;
  output.topics.on_call["status 停止 1"] = throw_comm_error;
  output.publisher.publish_report(output.handle_unknown_op());
  output.topics.calls.clear();
  output.topics.on_call.clear();
  output.topics.on_call["device robot1"] = [&output]() {output.bench.is_shutdown = true;};

  output.publisher.finish_poll_round(make_views({"robot1"}));
  EXPECT_EQ(output.topics.calls, Lines{"device robot1"});

  output.topics.calls.clear();
  output.publisher.publish_shutdown_notice();
  EXPECT_EQ(output.topics.calls, (Lines{"event 2 ShuttingDown", "status 停止 关闭 1"}));
}

TEST(OutputPublisher, ShutdownStatusPrepareError_StopReportedAfterNotice)
{
  StartedBench output;
  output.bench.is_shutdown = true;
  output.topics.on_prepare["status 受理 关闭 0"] = throw_comm_error;

  output.publisher.publish_shutdown_notice();

  EXPECT_EQ(
    output.topics.calls,
    (Lines{
    "event 1 ShuttingDown", "status 停止 关闭 0", "event 2 SystemStopped #停止",
    "status 停止 关闭 2"}));
  expect_stopped_by(output, "发布话题 /wcs/system_status", "注入的错误");
}

TEST(OutputPublisher, ShutdownNoticeTwice_PublishedOnce)
{
  StartedBench output;
  output.bench.is_shutdown = true;

  output.publisher.publish_shutdown_notice();
  output.publisher.publish_shutdown_notice();

  EXPECT_EQ(output.topics.calls, (Lines{"event 1 ShuttingDown", "status 受理 关闭 0"}));
}
