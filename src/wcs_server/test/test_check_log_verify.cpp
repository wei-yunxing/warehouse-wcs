// 核实清单的生成和写出的测试（04 第 4.7 节，06 第 7.4 节）。
// 每条记录编码成整行后逐字节比对，条数和次序也一起比对。

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_log_verify.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/device_observations.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"

using wcs::core::CancelRequested;
using wcs::core::CargoLocation;
using wcs::core::DeviceOffline;
using wcs::core::DeviceOnline;
using wcs::core::DeviceReadyChanged;
using wcs::core::NavFinished;
using wcs::core::NavResult;
using wcs::core::OperationStatus;
using wcs::core::OpType;
using wcs::core::OrderState;
using wcs::core::VehicleState;
using wcs::server::ActionStatus;
using wcs::server::CancelReplied;
using wcs::server::CheckLogRecord;
using wcs::server::CheckRecorder;
using wcs::server::DeviceObservations;
using wcs::server::FactQueue;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::make_verify_records;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecords;
using wcs::server::PollRoundEnded;
using wcs::server::ShellFact;
using wcs::server::StationResultReceived;
using wcs::server::StopCause;
using wcs::server::StopState;
using wcs::server::StopTrigger;
using wcs::server::UnfinishedWork;
using wcs::server::UnsentReason;
using wcs::server::write_verify_list;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

using Lines = std::vector<std::string>;

/// 一份清单的全部来源。
struct Case
{
  wcs::core::CoreStateCopy state;
  std::map<std::string, wcs::core::Station> stations;
  OperationRecords records;
  FactQueue queue;
  DeviceObservations observations;
  UnfinishedWork unfinished;
  StopState stop_state;
  std::optional<std::int64_t> shutdown_mono_ns;
};

std::string encode(const CheckLogRecord & record)
{
  return wcs::server::encode_record(1, 2, RUN_ID, record.kind, record.fields);
}

std::vector<CheckLogRecord> build(const Case & input)
{
  return make_verify_records(
    {input.state, input.stations, input.records, input.queue, input.observations,
      input.unfinished, input.stop_state, input.shutdown_mono_ns});
}

Lines lines_of(const std::vector<CheckLogRecord> & list)
{
  Lines lines;
  for (const CheckLogRecord & record : list) {
    lines.push_back(encode(record));
  }
  return lines;
}

// ---------- 期望的整行 ----------

std::string make_line(const std::string & kind, const std::string & fields)
{
  return std::string(R"({"seq":1,"mono_ns":2,"run_id":")") + RUN_ID + R"(","kind":")" + kind +
         R"(","replaced":[],)" + fields + "}\n";
}

std::string quoted(const std::string & text)
{
  return "\"" + text + "\"";
}

std::string begin_line(
  const std::string & shutdown, const std::string & stopped, const std::string & reason)
{
  return make_line(
    "VERIFY_BEGIN",
    R"("shutdown_mono_ns":)" + shutdown + R"(,"stopped":)" + stopped + R"(,"first_reason":)" +
    reason);
}

std::string end_line(std::size_t items)
{
  return make_line("VERIFY_END", R"("items":)" + std::to_string(items));
}

/// 没有关闭时间、没有停止受理时的整份清单。
Lines framed(const Lines & items)
{
  Lines lines = {begin_line("null", "false", "null")};
  lines.insert(lines.end(), items.begin(), items.end());
  lines.push_back(end_line(items.size()));
  return lines;
}

// 以下各函数的参数都是 JSON 文字；unavailable 是数组方括号里的内容。

std::string kernel_op(
  const std::string & op_id, const std::string & order_id, const std::string & op_type,
  const std::string & status, const std::string & device_id, const std::string & unavailable = "")
{
  return make_line(
    "VERIFY_ITEM",
    R"("category":"KERNEL_OP","op_id":)" + op_id + R"(,"order_id":)" + order_id +
    R"(,"op_type":)" + op_type + R"(,"status":)" + status + R"(,"device_id":)" + device_id +
    R"(,"unavailable":[)" + unavailable + "]");
}

/// 订单号固定为 order-1，设备固定为 device-1。
std::string shell_op(
  const std::string & op_id, const std::string & command, const std::string & send_state,
  const std::string & unavailable = "")
{
  return make_line(
    "VERIFY_ITEM",
    R"("category":"SHELL_OP","op_id":)" + quoted(op_id) +
    R"(,"order_id":"order-1","device_id":"device-1","command":)" + command +
    R"(,"send_state":)" + send_state + R"(,"unavailable":[)" + unavailable + "]");
}

/// fields 是 op_id 之后、unavailable 之前的全部内容。
std::string late_result(
  const std::string & op_id, const std::string & fields, const std::string & unavailable = "")
{
  return make_line(
    "VERIFY_ITEM",
    R"("category":"LATE_RESULT","op_id":)" + quoted(op_id) + "," + fields +
    R"(,"unavailable":[)" + unavailable + "]");
}

std::string cancel_item(
  const std::string & op_id, const std::string & attempt, const std::string & return_code)
{
  return make_line(
    "VERIFY_ITEM",
    R"("category":"CANCEL","op_id":)" + quoted(op_id) +
    R"(,"order_id":"order-1","amr_id":"device-1","intent":true,"attempt":)" + quoted(attempt) +
    R"(,"return_code":)" + return_code + R"(,"unavailable":[])");
}

/// 带事实内容的条目：values 中没有列出的字段应当是 null。16 个字段的次序在这里写出。
std::string fact_item(
  const std::string & category, const std::map<std::string, std::string> & values,
  const std::string & unavailable = "")
{
  std::string fields = R"("category":)" + quoted(category);
  std::size_t used = 0;
  for (const char * const name : {"name", "op_id", "order_id", "device_id", "cargo_id", "online",
      "ready", "timer_id", "generation", "accepted", "nav_result", "status", "has_result",
      "code", "return_code", "detail"})
  {
    const auto found = values.find(name);
    used += found == values.end() ? 0 : 1;
    fields += std::string(",\"") + name + "\":" + (found == values.end() ? "null" : found->second);
  }
  EXPECT_EQ(used, values.size()) << "期望值中有写错的字段名";
  return make_line("VERIFY_ITEM", fields + R"(,"unavailable":[)" + unavailable + "]");
}

/// 一条 ORDER 的期望值。默认值对应 add_order 建出的订单，没有车辆和当前操作。
struct OrderFields
{
  std::string order_id = R"("order-1")";
  std::string state = R"("QUEUED")";
  std::string cargo_id = R"("cargo-1")";
  std::string cargo_location = R"("SOURCE")";
  std::string source_station = R"("station-a")";
  std::string dest_station = R"("station-b")";
  std::string amr_id = R"("")";
  std::string waiting_retry = "false";
  std::string active_op_id = "null";
  std::string unavailable;
};

std::string order_item(const OrderFields & order)
{
  return make_line(
    "VERIFY_ITEM",
    R"("category":"ORDER","order_id":)" + order.order_id + R"(,"state":)" + order.state +
    R"(,"cargo_id":)" + order.cargo_id + R"(,"cargo_location":)" + order.cargo_location +
    R"(,"source_station":)" + order.source_station + R"(,"dest_station":)" + order.dest_station +
    R"(,"amr_id":)" + order.amr_id + R"(,"waiting_retry":)" + order.waiting_retry +
    R"(,"active_op_id":)" + order.active_op_id + R"(,"unavailable":[)" + order.unavailable + "]");
}

std::string quarantine_item(
  const std::string & amr_id, const std::string & op_id, const std::string & send_state,
  const std::string & unavailable = "")
{
  return make_line(
    "VERIFY_ITEM",
    R"("category":"QUARANTINE","amr_id":)" + quoted(amr_id) + R"(,"quarantine_op_id":)" + op_id +
    R"(,"send_state":)" + send_state + R"(,"unavailable":[)" + unavailable + "]");
}

std::string device_item(
  const std::string & device_id, const std::string & kernel_online,
  const std::string & kernel_ready, const std::string & online, const std::string & ready,
  const std::string & unavailable = "")
{
  return make_line(
    "VERIFY_ITEM",
    R"("category":"DEVICE_AFTER_STOP","device_id":)" + quoted(device_id) +
    R"(,"kernel_online":)" + kernel_online + R"(,"kernel_ready":)" + kernel_ready +
    R"(,"online":)" + online + R"(,"ready":)" + ready + R"(,"unavailable":[)" + unavailable + "]");
}

/// 参数是字符串的内容，不带引号。
std::string blocked_record(
  const std::string & order_id, const std::string & from_state, const std::string & to_state,
  const std::string & trigger, const std::string & trigger_op_id, const std::string & reason)
{
  return make_line(
    "VERIFY_ITEM",
    R"("category":"BLOCKED_RECORD","order_id":)" + quoted(order_id) + R"(,"from_state":)" +
    quoted(from_state) + R"(,"to_state":)" + quoted(to_state) + R"(,"trigger":)" +
    quoted(trigger) + R"(,"trigger_op_id":)" + quoted(trigger_op_id) + R"(,"reason":)" +
    quoted(reason) + R"(,"unavailable":[])");
}

/// 参数是字符串的内容，不带引号。
std::string blocked_alarm(const std::string & order_id, const std::string & reason)
{
  return make_line(
    "VERIFY_ITEM",
    R"("category":"BLOCKED_ALARM","order_id":)" + quoted(order_id) + R"(,"reason":)" +
    quoted(reason) + R"(,"unavailable":[])");
}

// ---------- 来源的准备 ----------

wcs::core::Operation make_operation(
  const std::string & op_id, OpType op_type = OpType::NAV_SOURCE,
  OperationStatus status = OperationStatus::ISSUED)
{
  wcs::core::Operation operation;
  operation.op_id = op_id;
  operation.order_id = "order-1";
  operation.device_id = "device-1";
  operation.op_type = op_type;
  operation.status = status;
  return operation;
}

void add_kernel_op(
  Case & input, const std::string & op_id, OperationStatus status,
  OpType op_type = OpType::NAV_SOURCE)
{
  input.state.operations[op_id] = make_operation(op_id, op_type, status);
}

/// 登记一个目标，还没有发出。
void add_goal(Case & input, const std::string & op_id, OpType op_type = OpType::NAV_SOURCE)
{
  input.records.register_operation(make_operation(op_id, op_type));
}

/// 登记并正常调用过发送，等待受理。
void add_sent_goal(Case & input, const std::string & op_id, OpType op_type = OpType::NAV_SOURCE)
{
  add_goal(input, op_id, op_type);
  input.records.mark_send_called(op_id);
  input.records.mark_send_returned(op_id);
}

wcs::core::Order & add_order(Case & input, const std::string & order_id, OrderState state)
{
  wcs::core::Order & order = input.state.orders[order_id];
  order.order_id = order_id;
  order.cargo_id = "cargo-1";
  order.source_station = "station-a";
  order.dest_station = "station-b";
  order.state = state;
  return order;
}

/// 给订单一个内核中存在的当前操作。
void add_current_op(
  Case & input, const std::string & order_id, const std::string & op_id, OperationStatus status,
  OpType op_type = OpType::NAV_SOURCE)
{
  input.state.orders.at(order_id).active_op_id = op_id;
  add_kernel_op(input, op_id, status, op_type);
  input.state.operations[op_id].order_id = order_id;
}

void add_vehicle(
  Case & input, const std::string & amr_id, VehicleState state,
  const std::optional<std::string> & quarantine_op_id = std::nullopt)
{
  wcs::core::Vehicle & vehicle = input.state.vehicles[amr_id];
  vehicle.amr_id = amr_id;
  vehicle.state = state;
  vehicle.quarantine_op_id = quarantine_op_id;
}

/// 11 类各有内容：两个内核操作、一个等待受理且要求过取消的目标和它的一个迟到结果，
/// 一个没交给内核的事件、一个队列中的事实、一张订单、一台隔离车辆（也有停止后的变化）、
/// 被拦截的一条记录和一条报警。
void fill_all_categories(Case & input)
{
  add_kernel_op(input, "op-1", OperationStatus::ISSUED);
  add_kernel_op(input, "op-2", OperationStatus::UNDETERMINED, OpType::LOAD);
  add_sent_goal(input, "op-1");
  input.records.request_cancel("op-1");
  input.unfinished.late_results.push_back(
    {NavResultReceived{"op-1", ActionStatus::SUCCEEDED}, true, false});
  input.unfinished.events_not_handed.push_back(DeviceOnline{"device-9"});
  input.queue.push(PollRoundEnded{});
  add_order(input, "order-1", OrderState::QUEUED);
  add_vehicle(input, "device-1", VehicleState::QUARANTINED, "op-1");
  input.observations.record(DeviceOnline{"device-1"});
  wcs::core::HandleResult blocked;
  blocked.changes.events.push_back(
    {"order-1", std::nullopt, std::nullopt, "DeviceOnline", std::nullopt, "原因"});
  blocked.commands.push_back(wcs::core::RaiseAlarm{"order-1", "报警"});
  input.unfinished.blocked_result = blocked;
}

/// 假写入器：记下每次调用的整行，第 failing_call 次（从 0 起）返回失败。
struct FakeWriter
{
  Lines calls;
  std::optional<std::size_t> failing_call;

  CheckRecorder::WriteRecord bind()
  {
    return [this](const CheckLogRecord & record) {
             calls.push_back(encode(record));
             return failing_call != calls.size() - 1;
           };
  }
};

}  // namespace

// ---------- 开头和结尾 ----------

TEST(VerifyList, NothingToVerify_OnlyBeginAndEnd)
{
  Case input;

  EXPECT_EQ(lines_of(build(input)), framed({}));
}

TEST(VerifyList, ShutdownAndStopped_BeginFields)
{
  const StopCause cause{StopTrigger::PROGRAM_ERROR, "首个原因", "输入", "步骤", "", ""};
  const std::string reason = quoted("内核报告程序自身错误：首个原因");

  Case both;
  both.shutdown_mono_ns = 123456789;
  both.stop_state.enter(cause);
  EXPECT_EQ(
    lines_of(build(both)), (Lines{begin_line("123456789", "true", reason), end_line(0)}));

  // 两者互不决定：关闭请求和停止受理各自可以单独出现。
  Case shutdown_only;
  shutdown_only.shutdown_mono_ns = 123456789;
  EXPECT_EQ(
    lines_of(build(shutdown_only)),
    (Lines{begin_line("123456789", "false", "null"), end_line(0)}));

  Case stop_only;
  stop_only.stop_state.enter(cause);
  EXPECT_EQ(
    lines_of(build(stop_only)), (Lines{begin_line("null", "true", reason), end_line(0)}));
}

// ---------- KERNEL_OP ----------

TEST(VerifyList, KernelOps_UnfinishedAndDamagedListed)
{
  Case input;
  add_kernel_op(input, "op-1", OperationStatus::ISSUED);
  add_kernel_op(input, "op-2", OperationStatus::SUCCEEDED);
  add_kernel_op(input, "op-3", OperationStatus::FAILED);
  add_kernel_op(input, "op-4", OperationStatus::CANCELED);
  add_kernel_op(input, "op-5", OperationStatus::UNDETERMINED, OpType::LOAD);
  add_kernel_op(input, "op-6", OperationStatus::ABANDONED, OpType::UNLOAD);
  add_kernel_op(input, "op-7", static_cast<OperationStatus>(99), OpType::NAV_DEST);
  add_kernel_op(input, "op-8", OperationStatus::ISSUED, static_cast<OpType>(99));
  add_kernel_op(input, "op-9", OperationStatus::ISSUED);
  input.state.operations["op-9"].order_id = "";
  input.state.operations["op-9"].device_id = "";

  const std::string order = quoted("order-1");
  const std::string device = quoted("device-1");
  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {kernel_op(quoted("op-1"), order, quoted("NAV_SOURCE"), quoted("ISSUED"), device),
        kernel_op(quoted("op-5"), order, quoted("LOAD"), quoted("UNDETERMINED"), device),
        kernel_op(quoted("op-6"), order, quoted("UNLOAD"), quoted("ABANDONED"), device),
        kernel_op(
          quoted("op-7"), order, quoted("NAV_DEST"), "null", device, quoted("status")),
        kernel_op(
          quoted("op-8"), order, "null", quoted("ISSUED"), device, quoted("op_type")),
        kernel_op(
          quoted("op-9"), "null", quoted("NAV_SOURCE"), quoted("ISSUED"), "null",
          quoted("order_id") + "," + quoted("device_id"))}));
}

// ---------- SHELL_OP ----------

TEST(VerifyList, ShellOps_EachStageRow)
{
  Case input;
  add_sent_goal(input, "op-a");  // 发送正常返回，等待受理
  add_goal(input, "op-b", OpType::LOAD);  // 调用过发送，没有正常返回
  input.records.mark_send_called("op-b");
  add_sent_goal(input, "op-c", OpType::NAV_DEST);
  input.records.handle_accepted(GoalAccepted{"op-c"});
  // 这三种看不看内核状态都要列出：让内核给出 FAILED。
  for (const char * const op_id : {"op-a", "op-b", "op-c"}) {
    add_kernel_op(input, op_id, OperationStatus::FAILED);
  }
  add_sent_goal(input, "op-d");
  input.records.handle_rejected(GoalRejected{"op-d"});
  add_goal(input, "op-e", OpType::UNLOAD);
  input.records.record_unsent("op-e", UnsentReason::SERVER_UNAVAILABLE);
  add_goal(input, "op-f");
  input.records.record_unsent("op-f", UnsentReason::STOP_BLOCKED);
  add_goal(input, "op-g");
  input.records.record_unsent("op-g", UnsentReason::SHUTDOWN_BLOCKED);
  add_goal(input, "op-h");  // 没有发出，也没有原因
  add_sent_goal(input, "op-i");  // 已经收到结果
  input.records.handle_nav_result({"op-i", ActionStatus::SUCCEEDED});

  const std::string nav = quoted("SEND_NAV");
  const std::string station = quoted("SEND_STATION_OP");
  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {shell_op("op-a", nav, quoted("WAITING_ACCEPTANCE")),
        shell_op("op-b", station, quoted("CALLED_UNKNOWN")),
        shell_op("op-c", nav, quoted("ACCEPTED_NO_RESULT")),
        shell_op("op-d", nav, quoted("PENDING_SUBSTITUTE")),
        shell_op("op-e", station, quoted("PENDING_SUBSTITUTE")),
        shell_op("op-f", nav, quoted("NOT_SENT_STOPPED")),
        shell_op("op-g", nav, quoted("NOT_SENT_SHUTDOWN")),
        shell_op("op-h", nav, "null", quoted("send_state"))}));
}

TEST(VerifyList, ShellOps_PendingSubstituteOnlyWithoutKernelResult)
{
  struct Sample
  {
    std::string name;
    std::optional<OperationStatus> status;  // 内核中没有这个操作时为空
    bool is_listed;
  };
  const std::vector<Sample> samples = {
    {"ISSUED", OperationStatus::ISSUED, true},
    {"UNDETERMINED", OperationStatus::UNDETERMINED, true},
    {"ABANDONED", OperationStatus::ABANDONED, true},
    {"FAILED", OperationStatus::FAILED, false},
    {"SUCCEEDED", OperationStatus::SUCCEEDED, false},
    {"CANCELED", OperationStatus::CANCELED, false},
    {"", std::nullopt, true}};
  for (const bool is_rejected : {true, false}) {
    for (const Sample & sample : samples) {
      SCOPED_TRACE(sample.name + (is_rejected ? " 被拒绝受理" : " 服务器不可用"));
      Case input;
      if (is_rejected) {
        add_sent_goal(input, "op-1");
        input.records.handle_rejected(GoalRejected{"op-1"});
      } else {
        add_goal(input, "op-1");
        input.records.record_unsent("op-1", UnsentReason::SERVER_UNAVAILABLE);
      }
      Lines expected;
      if (sample.status.has_value()) {
        add_kernel_op(input, "op-1", sample.status.value());
        // 内核中还没有结果的，内核操作本身也在清单中。
        if (sample.is_listed) {
          expected.push_back(
            kernel_op(
              quoted("op-1"), quoted("order-1"), quoted("NAV_SOURCE"), quoted(sample.name),
              quoted("device-1")));
        }
      }
      if (sample.is_listed) {
        expected.push_back(shell_op("op-1", quoted("SEND_NAV"), quoted("PENDING_SUBSTITUTE")));
      }

      EXPECT_EQ(lines_of(build(input)), framed(expected));
    }
  }
}

TEST(VerifyList, ShellOps_InvalidOpType_CommandUnavailable)
{
  Case input;
  add_goal(input, "op-1", static_cast<OpType>(99));
  input.records.record_unsent("op-1", UnsentReason::STOP_BLOCKED);

  EXPECT_EQ(
    lines_of(build(input)),
    framed({shell_op("op-1", "null", quoted("NOT_SENT_STOPPED"), quoted("command"))}));
}

// ---------- LATE_RESULT ----------

TEST(VerifyList, LateResults_InOccurrenceOrder)
{
  Case input;
  add_sent_goal(input, "op-nav");
  input.records.handle_nav_result({"op-nav", ActionStatus::SUCCEEDED});
  add_sent_goal(input, "op-load", OpType::LOAD);
  input.records.handle_station_result({"op-load", ActionStatus::ABORTED, true, 3, "故障"});
  input.unfinished.late_results = {
    {NavResultReceived{"op-nav", ActionStatus::SUCCEEDED}, true, false},
    {StationResultReceived{"op-load", ActionStatus::ABORTED, true, 3, "故障"}, false, true},
    {StationResultReceived{"op-x", ActionStatus::SUCCEEDED, false, 2, "残留"}, true, true},
    // 同一个操作的另一个结果：两条都列出。
    {NavResultReceived{"op-nav", ActionStatus::ABORTED}, true, false}};

  const std::string owner = R"("order_id":"order-1","device_id":"device-1",)";
  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {late_result(
          "op-nav",
          owner + R"("after":"STOP","action":"NAVIGATE","status":4,)"
          R"("has_result":null,"code":null,"detail":null)"),
        late_result(
          "op-load",
          owner + R"("after":"SHUTDOWN","action":"STATION","status":6,)"
          R"("has_result":true,"code":3,"detail":"故障")"),
        late_result(
          "op-x",
          R"("order_id":null,"device_id":null,"after":"STOP_AND_SHUTDOWN",)"
          R"("action":"STATION","status":4,"has_result":false,"code":null,"detail":null)",
          quoted("order_id") + "," + quoted("device_id")),
        late_result(
          "op-nav",
          owner + R"("after":"STOP","action":"NAVIGATE","status":6,)"
          R"("has_result":null,"code":null,"detail":null)")}));
}

// ---------- CANCEL ----------

TEST(VerifyList, Cancels_AttemptByPriority)
{
  Case input;
  OperationRecords & records = input.records;
  for (const char * const op_id : {"op-a", "op-b", "op-c", "op-d", "op-e", "op-g", "op-h",
      "op-i"})
  {
    add_sent_goal(input, op_id);
    records.handle_accepted(GoalAccepted{op_id});
  }
  records.request_cancel("op-a");
  records.handle_cancel_replied(CancelReplied{"op-a", 2, true});
  records.request_cancel("op-b");
  records.report_cancel_call_failed("op-b");
  records.request_cancel("op-c");
  records.record_blocked_cancel("op-d", UnsentReason::SHUTDOWN_BLOCKED);
  records.record_blocked_cancel("op-e", UnsentReason::STOP_BLOCKED);
  add_sent_goal(input, "op-f");  // 还在等待受理，只登记意图
  records.request_cancel("op-f");
  records.request_cancel("op-g");  // 调用报错之后又有回包
  records.report_cancel_call_failed("op-g");
  records.handle_cancel_replied(CancelReplied{"op-g", -128, false});
  records.request_cancel("op-h");  // 实际调用之后又被拦截
  records.record_blocked_cancel("op-h", UnsentReason::STOP_BLOCKED);
  // op-i 没有要求过取消。全部收到结果，清单中就没有 SHELL_OP。
  for (const char * const op_id : {"op-a", "op-b", "op-c", "op-d", "op-e", "op-f", "op-g",
      "op-h", "op-i"})
  {
    records.handle_nav_result({op_id, ActionStatus::CANCELED});
  }

  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {cancel_item("op-a", "REPLIED", "2"),
        cancel_item("op-b", "CALL_FAILED", "null"),
        cancel_item("op-c", "CALLED_NO_REPLY", "null"),
        cancel_item("op-d", "NOT_SENT_SHUTDOWN", "null"),
        cancel_item("op-e", "NOT_SENT_STOPPED", "null"),
        cancel_item("op-f", "NONE", "null"),
        cancel_item("op-g", "REPLIED", "-128"),
        cancel_item("op-h", "CALLED_NO_REPLY", "null")}));
}

// ---------- EVENT_NOT_HANDED、QUEUED_FACT ----------

TEST(VerifyList, EventsNotHanded_InOrderWithUnavailable)
{
  Case input;
  input.unfinished.events_not_handed = {
    NavFinished{"op-1", static_cast<NavResult>(99), "reason-1"},
    CancelRequested{"order-2"}};

  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {fact_item(
          "EVENT_NOT_HANDED",
          {{"name", quoted("NavFinished")}, {"op_id", quoted("op-1")},
            {"detail", quoted("reason-1")}},
          quoted("nav_result")),
        fact_item(
          "EVENT_NOT_HANDED",
          {{"name", quoted("CancelRequested")}, {"order_id", quoted("order-2")}})}));
}

TEST(VerifyList, QueuedFacts_FirstInFirstOut_QueueKept)
{
  Case input;
  input.queue.push(PollRoundEnded{});
  input.queue.push(GoalAccepted{"op-1"});

  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {fact_item("QUEUED_FACT", {{"name", quoted("PollRoundEnded")}}),
        fact_item(
          "QUEUED_FACT",
          {{"name", quoted("GoalAccepted")}, {"op_id", quoted("op-1")}, {"accepted", "true"}})}));

  // 生成清单没有取走队列中的事实。
  const std::optional<ShellFact> first = input.queue.take_next();
  const std::optional<ShellFact> second = input.queue.take_next();
  ASSERT_TRUE(first.has_value() && second.has_value());
  EXPECT_TRUE(std::holds_alternative<PollRoundEnded>(first.value()));
  ASSERT_TRUE(std::holds_alternative<GoalAccepted>(second.value()));
  EXPECT_EQ(std::get<GoalAccepted>(second.value()).op_id, "op-1");
  EXPECT_TRUE(input.queue.is_empty());
}

// ---------- ORDER ----------

TEST(VerifyList, Orders_TerminalNotListed)
{
  Case input;
  add_order(input, "order-1", OrderState::COMPLETED);
  add_order(input, "order-2", OrderState::FAILED);
  add_order(input, "order-3", OrderState::CANCELED);
  add_order(input, "order-4", OrderState::QUEUED);
  add_order(input, "order-5", OrderState::CANCELING);
  add_current_op(input, "order-5", "op-5", OperationStatus::FAILED);
  add_order(input, "order-6", OrderState::NEEDS_RECONCILIATION);
  add_current_op(input, "order-6", "op-6", OperationStatus::FAILED);
  add_order(input, "order-7", static_cast<OrderState>(99));

  OrderFields queued;
  queued.order_id = quoted("order-4");
  OrderFields canceling;
  canceling.order_id = quoted("order-5");
  canceling.state = quoted("CANCELING");
  canceling.active_op_id = quoted("op-5");
  OrderFields reconciling;
  reconciling.order_id = quoted("order-6");
  reconciling.state = quoted("NEEDS_RECONCILIATION");
  reconciling.active_op_id = quoted("op-6");
  OrderFields invalid;
  invalid.order_id = quoted("order-7");
  invalid.state = "null";
  invalid.waiting_retry = "null";
  invalid.unavailable = quoted("state") + "," + quoted("waiting_retry");

  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {order_item(queued), order_item(canceling), order_item(reconciling), order_item(invalid)}));
}

TEST(VerifyList, Orders_WaitingRetryEachRow)
{
  struct Sample
  {
    OrderState state;
    std::string state_text;                  // JSON 文字
    std::optional<OperationStatus> status;   // 没有当前操作时为空
    std::string waiting_retry;               // JSON 文字
    std::string kernel_status;               // 内核操作也在清单中时它的状态文字，否则为空
  };
  const std::string idle = quoted("TO_SOURCE");
  const std::vector<Sample> samples = {
    // 订单状态不合法：即使当前操作是 ISSUED，也判断不了。
    {static_cast<OrderState>(99), "null", OperationStatus::ISSUED, "null", quoted("ISSUED")},
    {OrderState::QUEUED, quoted("QUEUED"), OperationStatus::FAILED, "false", ""},
    {OrderState::TO_SOURCE, idle, std::nullopt, "null", ""},
    {OrderState::TO_SOURCE, idle, static_cast<OperationStatus>(99), "null", "null"},
    {OrderState::TO_SOURCE, idle, OperationStatus::ISSUED, "false", quoted("ISSUED")},
    {OrderState::TO_SOURCE, idle, OperationStatus::FAILED, "true", ""},
    {OrderState::LOADING, quoted("LOADING"), OperationStatus::FAILED, "true", ""},
    {OrderState::TO_DEST, quoted("TO_DEST"), OperationStatus::FAILED, "true", ""},
    {OrderState::UNLOADING, quoted("UNLOADING"), OperationStatus::FAILED, "true", ""},
    // 动作状态下只有 ISSUED 和 FAILED 能判断。
    {OrderState::LOADING, quoted("LOADING"), OperationStatus::SUCCEEDED, "null", ""},
    {OrderState::TO_DEST, quoted("TO_DEST"), OperationStatus::CANCELED, "null", ""},
    {OrderState::UNLOADING, quoted("UNLOADING"), OperationStatus::UNDETERMINED, "null",
      quoted("UNDETERMINED")},
    {OrderState::UNLOADING, quoted("UNLOADING"), OperationStatus::ABANDONED, "null",
      quoted("ABANDONED")}};
  // 各动作状态的当前操作类型；其他状态用不到，取 NAV_SOURCE。
  const std::map<OrderState, std::pair<OpType, std::string>> op_types = {
    {OrderState::LOADING, {OpType::LOAD, "LOAD"}},
    {OrderState::TO_DEST, {OpType::NAV_DEST, "NAV_DEST"}},
    {OrderState::UNLOADING, {OpType::UNLOAD, "UNLOAD"}}};

  for (std::size_t index = 0; index < samples.size(); ++index) {
    SCOPED_TRACE(index);
    const Sample & sample = samples.at(index);
    const auto found = op_types.find(sample.state);
    const std::pair<OpType, std::string> op_type =
      found != op_types.end() ? found->second :
      std::pair<OpType, std::string>{OpType::NAV_SOURCE, "NAV_SOURCE"};
    Case input;
    add_order(input, "order-1", sample.state);
    OrderFields order;
    order.state = sample.state_text;
    order.waiting_retry = sample.waiting_retry;
    Lines expected;
    if (sample.status.has_value()) {
      add_current_op(input, "order-1", "op-1", sample.status.value(), op_type.first);
      order.active_op_id = quoted("op-1");
    }
    if (!sample.kernel_status.empty()) {
      expected.push_back(
        kernel_op(
          quoted("op-1"), quoted("order-1"), quoted(op_type.second), sample.kernel_status,
          quoted("device-1"), sample.kernel_status == "null" ? quoted("status") : ""));
    }
    if (sample.state_text == "null") {
      order.unavailable = quoted("state") + "," + quoted("waiting_retry");
    } else if (sample.waiting_retry == "null") {
      order.unavailable = quoted("waiting_retry");
    }
    expected.push_back(order_item(order));

    EXPECT_EQ(lines_of(build(input)), framed(expected));
  }
}

TEST(VerifyList, Orders_FieldsHeldAndDamaged)
{
  Case input;
  add_order(input, "order-1", OrderState::QUEUED);
  add_vehicle(input, "device-1", VehicleState::ASSIGNED);
  input.state.amr_owners["device-1"] = "order-1";
  add_order(input, "order-2", OrderState::QUEUED);
  input.state.amr_owners["amr-unknown"] = "order-2";  // 持有未登记的车
  add_order(input, "order-3", OrderState::TO_SOURCE).active_op_id = "op-missing";
  add_order(input, "order-4", OrderState::QUEUED).cargo_location = static_cast<CargoLocation>(99);
  wcs::core::Order & blank = add_order(input, "order-5", OrderState::QUEUED);
  blank.cargo_id = "";
  blank.source_station = "";
  blank.dest_station = "";

  OrderFields held;
  held.amr_id = quoted("device-1");
  OrderFields unregistered;
  unregistered.order_id = quoted("order-2");
  unregistered.amr_id = "null";
  unregistered.unavailable = quoted("amr_id");
  OrderFields missing_op;
  missing_op.order_id = quoted("order-3");
  missing_op.state = quoted("TO_SOURCE");
  missing_op.waiting_retry = "null";
  missing_op.unavailable = quoted("waiting_retry") + "," + quoted("active_op_id");
  OrderFields bad_location;
  bad_location.order_id = quoted("order-4");
  bad_location.cargo_location = "null";
  bad_location.unavailable = quoted("cargo_location");
  OrderFields empty_fields;
  empty_fields.order_id = quoted("order-5");
  empty_fields.cargo_id = "null";
  empty_fields.source_station = "null";
  empty_fields.dest_station = "null";
  empty_fields.unavailable =
    quoted("cargo_id") + "," + quoted("source_station") + "," + quoted("dest_station");

  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {order_item(held), order_item(unregistered), order_item(missing_op),
        order_item(bad_location), order_item(empty_fields)}));
}

// ---------- QUARANTINE ----------

TEST(VerifyList, Quarantines_OpAndSendState)
{
  Case input;
  // 订单和操作都已结束，清单中不出现 ORDER、KERNEL_OP。
  add_order(input, "order-1", OrderState::CANCELED);
  for (const char * const suffix : {"1", "2"}) {
    const std::string op_id = std::string("op-") + suffix;
    add_kernel_op(input, op_id, OperationStatus::CANCELED);
    input.state.operations[op_id].device_id = std::string("amr-") + suffix;
  }
  // amr-1 的外壳记录完好且已收到结果；amr-2 没有外壳记录；amr-3 没有隔离操作号。
  input.records.register_operation(input.state.operations.at("op-1"));
  input.records.mark_send_called("op-1");
  input.records.handle_nav_result({"op-1", ActionStatus::CANCELED});
  add_vehicle(input, "amr-1", VehicleState::QUARANTINED, "op-1");
  add_vehicle(input, "amr-2", VehicleState::QUARANTINED, "op-2");
  add_vehicle(input, "amr-3", VehicleState::QUARANTINED);
  add_vehicle(input, "amr-4", VehicleState::ASSIGNED, "op-1");  // 不在隔离中
  add_vehicle(input, "amr-5", VehicleState::QUARANTINED, "op-missing");  // 内核中没有这个操作
  // amr-6 的目标被拒绝受理；device-1 的目标已受理、没有结果，所以也在 SHELL_OP 中。
  add_kernel_op(input, "op-6", OperationStatus::CANCELED);
  input.state.operations["op-6"].device_id = "amr-6";
  input.records.register_operation(input.state.operations.at("op-6"));
  input.records.mark_send_called("op-6");
  input.records.handle_rejected(GoalRejected{"op-6"});
  add_vehicle(input, "amr-6", VehicleState::QUARANTINED, "op-6");
  add_kernel_op(input, "op-7", OperationStatus::CANCELED);
  input.records.register_operation(input.state.operations.at("op-7"));
  input.records.mark_send_called("op-7");
  input.records.handle_accepted(GoalAccepted{"op-7"});
  add_vehicle(input, "device-1", VehicleState::QUARANTINED, "op-7");

  const std::string both_missing = quoted("quarantine_op_id") + "," + quoted("send_state");
  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {shell_op("op-7", quoted("SEND_NAV"), quoted("ACCEPTED_NO_RESULT")),
        quarantine_item("amr-1", quoted("op-1"), "5"),
        quarantine_item("amr-2", quoted("op-2"), "null", quoted("send_state")),
        quarantine_item("amr-3", "null", "null", both_missing),
        quarantine_item("amr-5", "null", "null", both_missing),
        quarantine_item("amr-6", quoted("op-6"), "4"),
        quarantine_item("device-1", quoted("op-7"), "3")}));
}

// ---------- DEVICE_AFTER_STOP ----------

TEST(VerifyList, DevicesAfterStop_KernelAndSeen)
{
  Case input;
  // 内核中冻结的值与停止后看到的值都不同，写反时能看出来。
  add_vehicle(input, "amr-1", VehicleState::AVAILABLE);
  input.state.vehicles["amr-1"].online = true;
  input.state.vehicles["amr-1"].ready = false;
  input.stations["station-a"] = {"station-a", false, true};
  input.observations.record(DeviceOnline{"station-a"});
  input.observations.record(DeviceReadyChanged{"ghost", false});
  input.observations.record(DeviceOffline{"amr-1"});
  input.observations.record(DeviceReadyChanged{"amr-1", true});

  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {device_item("amr-1", "true", "false", "false", "true"),
        device_item(
          "ghost", "null", "null", "null", "false",
          quoted("kernel_online") + "," + quoted("kernel_ready")),
        device_item("station-a", "false", "true", "true", "null")}));
}

// ---------- BLOCKED_RECORD、BLOCKED_ALARM ----------

TEST(VerifyList, Blocked_RecordsThenAlarms)
{
  Case input;
  wcs::core::HandleResult blocked;
  blocked.changes.events = {
    {"order-1", OrderState::TO_SOURCE, static_cast<OrderState>(99), "NavFinished", "op-1",
      "原因一"},
    {std::nullopt, std::nullopt, std::nullopt, "", std::nullopt, ""}};
  blocked.commands = {
    wcs::core::CancelTimer{"timer-1"},
    wcs::core::RaiseAlarm{"order-2", "报警一"},
    wcs::core::CancelNav{"op-1"},
    wcs::core::RaiseAlarm{"", ""}};
  input.unfinished.blocked_result = blocked;

  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {blocked_record("order-1", "TO_SOURCE", "INVALID_99", "NavFinished", "op-1", "原因一"),
        blocked_record("", "", "", "", "", ""),
        blocked_alarm("order-2", "报警一"),
        blocked_alarm("", "")}));
}

// ---------- 整份清单和写出 ----------

TEST(VerifyList, AllCategories_InTableOrder)
{
  Case input;
  fill_all_categories(input);

  const std::string order = quoted("order-1");
  const std::string device = quoted("device-1");
  EXPECT_EQ(
    lines_of(build(input)),
    framed(
      {kernel_op(quoted("op-1"), order, quoted("NAV_SOURCE"), quoted("ISSUED"), device),
        kernel_op(quoted("op-2"), order, quoted("LOAD"), quoted("UNDETERMINED"), device),
        shell_op("op-1", quoted("SEND_NAV"), quoted("WAITING_ACCEPTANCE")),
        late_result(
          "op-1",
          R"("order_id":"order-1","device_id":"device-1","after":"STOP",)"
          R"("action":"NAVIGATE","status":4,"has_result":null,"code":null,"detail":null)"),
        cancel_item("op-1", "NONE", "null"),
        fact_item(
          "EVENT_NOT_HANDED",
          {{"name", quoted("DeviceOnline")}, {"device_id", quoted("device-9")},
            {"online", "true"}}),
        fact_item("QUEUED_FACT", {{"name", quoted("PollRoundEnded")}}),
        order_item(OrderFields{}),
        quarantine_item("device-1", quoted("op-1"), "2"),
        device_item("device-1", "false", "false", "true", "null"),
        blocked_record("order-1", "", "", "DeviceOnline", "", "原因"),
        blocked_alarm("order-1", "报警")}));
}

TEST(VerifyList, WriteFails_NothingAfterIt)
{
  Case input;
  fill_all_categories(input);
  const std::vector<CheckLogRecord> list = build(input);
  const Lines all = lines_of(list);
  ASSERT_EQ(all.size(), 14u);

  for (std::size_t failing = 0; failing < all.size(); ++failing) {
    SCOPED_TRACE(failing);
    FakeWriter writer;
    writer.failing_call = failing;
    CheckRecorder recorder(writer.bind());

    EXPECT_FALSE(write_verify_list(list, recorder));

    // 失败的那一条是最后一次调用：之前的都已写出，之后没有再调用。
    EXPECT_EQ(writer.calls, Lines(all.begin(), all.begin() + failing + 1));
    // 失败留在 recorder 中，没有被取走。
    EXPECT_TRUE(recorder.has_failure());
  }
}

TEST(VerifyList, Write_AllOrNothingWhenAlreadyStopped)
{
  Case input;
  fill_all_categories(input);
  const std::vector<CheckLogRecord> list = build(input);

  FakeWriter writer;
  CheckRecorder recorder(writer.bind());
  EXPECT_TRUE(write_verify_list(list, recorder));
  EXPECT_EQ(writer.calls, lines_of(list));
  EXPECT_FALSE(recorder.has_failure());

  FakeWriter stopped;
  stopped.failing_call = 0;
  CheckRecorder stopped_recorder(stopped.bind());
  ASSERT_FALSE(stopped_recorder.write(list.front(), "op-1"));
  stopped.calls.clear();

  EXPECT_FALSE(write_verify_list(list, stopped_recorder));
  EXPECT_TRUE(stopped.calls.empty());
}
