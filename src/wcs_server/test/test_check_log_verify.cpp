// 核实清单骨架、与操作有关的四类和写出的测试（04 第 4.7 节，06 第 7.4 节）。
// 每条记录编码成整行后逐字节比对，条数和次序也一起比对。

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_log_verify.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"

using wcs::core::OperationStatus;
using wcs::core::OpType;
using wcs::server::ActionStatus;
using wcs::server::CancelReplied;
using wcs::server::CheckLogRecord;
using wcs::server::CheckRecorder;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::make_verify_records;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecords;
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
  OperationRecords records;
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
    {input.state, input.records, input.unfinished, input.stop_state, input.shutdown_mono_ns});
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

/// 全部类别都有内容：两个内核操作、一个等待受理且要求过取消的目标和它的一个迟到结果。
void fill_all_categories(Case & input)
{
  add_kernel_op(input, "op-1", OperationStatus::ISSUED);
  add_kernel_op(input, "op-2", OperationStatus::UNDETERMINED, OpType::LOAD);
  add_sent_goal(input, "op-1");
  input.records.request_cancel("op-1");
  input.unfinished.late_results.push_back(
    {NavResultReceived{"op-1", ActionStatus::SUCCEEDED}, true, false});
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
    {StationResultReceived{"op-x", ActionStatus::SUCCEEDED, false, 2, "残留"}, true, true}};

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
          quoted("order_id") + "," + quoted("device_id"))}));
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
        cancel_item("op-1", "NONE", "null")}));
}

TEST(VerifyList, WriteFails_NothingAfterIt)
{
  Case input;
  fill_all_categories(input);
  const std::vector<CheckLogRecord> list = build(input);
  const Lines all = lines_of(list);
  ASSERT_EQ(all.size(), 7u);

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
