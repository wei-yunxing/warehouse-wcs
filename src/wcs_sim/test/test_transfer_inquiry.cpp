// station_sim 移货查明的测试：覆盖 04 第 4.7 节结果码表的每一行。
// 结论先写成一行文字，再整行精确比对。时间都是构造的，不等待真实时间。

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "wcs_sim/station_operation_table.hpp"
#include "wcs_sim/station_types.hpp"
#include "wcs_sim/transfer_inquiry.hpp"

using wcs::sim::InquiryAction;
using wcs::sim::InquiryDecision;
using wcs::sim::StationGoal;
using wcs::sim::StationResultCode;
using wcs::sim::TRANSFER_MOVED;
using wcs::sim::TRANSFER_NOT_MOVED;
using wcs::sim::TRANSFER_REJECTED_CONFLICT;
using wcs::sim::TRANSFER_REJECTED_RUN_ID;
using wcs::sim::TransferInquiry;

namespace
{

// 重发间隔 200 毫秒，时限 1000 毫秒。
const wcs::sim::TransferTiming TIMING = {
  std::chrono::milliseconds(200), std::chrono::milliseconds(1000)};

const char NONE[] = "NONE";
const char SUCCEEDED[] = "FINISH SUCCEEDED [已移动]";
const char TIME_LIMIT_FAULT[] = "FINISH FAULT [无法确认货物是否已移动]";
const char RUN_ID_FAILED[] =
  "FINISH FAILED [sim_world 运行编号不符，须整体重启]"
  " 错误日志 [操作 OP-1: sim_world 运行编号不符，须整体重启]";

StationGoal make_goal(std::uint8_t op_type)
{
  return {"OP-1", "RUN-1", "ORDER-1", op_type, "CARGO-1", "AMR-1"};
}

TransferInquiry make_inquiry()
{
  return TransferInquiry(make_goal(wcs::sim::OP_TYPE_LOAD), "STATION_A", TIMING);
}

// 装货时第 call_no 次调用应有的完整内容。
std::string load_call(int call_no)
{
  return "CALL OP-1|" + std::to_string(call_no) + "|CARGO-1|STATION_A|AMR-1";
}

std::string describe_code(StationResultCode code)
{
  switch (code) {
    case StationResultCode::SUCCEEDED:
      return "SUCCEEDED";
    case StationResultCode::REJECTED:
      return "REJECTED";
    case StationResultCode::FAILED:
      return "FAILED";
    case StationResultCode::FAULT:
      return "FAULT";
  }
  return "未知结果码";
}

std::string describe_action(InquiryAction action)
{
  switch (action) {
    case InquiryAction::NONE:
      return "NONE";
    case InquiryAction::CALL:
      return "CALL";
    case InquiryAction::FINISH:
      return "FINISH";
  }
  return "未知动作";
}

// 有值的部分都写出来，所以不该有值的部分有了值，也会比对失败。
std::string describe(const InquiryDecision & decision)
{
  std::string text = describe_action(decision.action);
  if (decision.call.has_value()) {
    text += " " + decision.call->op_id + "|" + std::to_string(decision.call->call_no) + "|" +
      decision.call->cargo_id + "|" + decision.call->from_location + "|" +
      decision.call->to_location;
  }
  if (decision.result.has_value()) {
    text += " " + describe_code(decision.result->code) + " [" + decision.result->detail + "]";
  }
  if (decision.error_message.has_value()) {
    text += " 错误日志 [" + decision.error_message.value() + "]";
  }
  return text;
}

// 在第 time_ms 毫秒检查一次。起点不取 0，把时间误当成从零点算起时才能发现。
std::string check(TransferInquiry & inquiry, int time_ms, bool is_service_ready = true)
{
  const std::chrono::steady_clock::time_point origin{std::chrono::hours(5)};
  return describe(
    inquiry.check(origin + std::chrono::milliseconds(time_ms), is_service_ready));
}

std::string reply(
  TransferInquiry & inquiry, std::int64_t call_no, std::uint8_t result,
  const std::string & detail = "")
{
  return describe(inquiry.handle_reply(call_no, result, detail));
}

// 在 0、200、400……毫秒各发出一次调用，共 count 次。
void make_calls(TransferInquiry & inquiry, int count)
{
  for (int call_no = 1; call_no <= count; ++call_no) {
    ASSERT_EQ(check(inquiry, (call_no - 1) * 200), load_call(call_no));
  }
}

}  // namespace

TEST(TransferInquiry, Load_FirstCallFromStationToAmr)
{
  TransferInquiry inquiry = make_inquiry();
  EXPECT_EQ(check(inquiry, 0), "CALL OP-1|1|CARGO-1|STATION_A|AMR-1");
}

TEST(TransferInquiry, Unload_FirstCallFromAmrToStation)
{
  TransferInquiry inquiry(make_goal(wcs::sim::OP_TYPE_UNLOAD), "STATION_A", TIMING);
  EXPECT_EQ(check(inquiry, 0), "CALL OP-1|1|CARGO-1|AMR-1|STATION_A");
}

TEST(TransferInquiry, NeverCalledServiceUnavailable_Failed)
{
  TransferInquiry inquiry = make_inquiry();
  EXPECT_EQ(check(inquiry, 0, false), "FINISH FAILED [sim_world 不可用，未发出移货请求]");
  EXPECT_EQ(check(inquiry, 1, true), NONE);
}

TEST(TransferInquiry, RetryInterval_CountedFromLastCall)
{
  TransferInquiry inquiry = make_inquiry();
  EXPECT_EQ(check(inquiry, 0), load_call(1));
  EXPECT_EQ(check(inquiry, 199), NONE);
  EXPECT_EQ(check(inquiry, 200), load_call(2));
  EXPECT_EQ(check(inquiry, 399), NONE);
  EXPECT_EQ(check(inquiry, 450), load_call(3));  // 检查来得晚，下一次从 450 起算
  EXPECT_EQ(check(inquiry, 649), NONE);
  EXPECT_EQ(check(inquiry, 650), load_call(4));
}

TEST(TransferInquiry, TimeLimit_CountedFromFirstCall)
{
  // 第一次检查在 3000 毫秒，之前的时间不算；最后一次调用在 3900 毫秒，也不从它起算。
  TransferInquiry inquiry = make_inquiry();
  EXPECT_EQ(check(inquiry, 3000), load_call(1));
  EXPECT_EQ(check(inquiry, 3900), load_call(2));
  EXPECT_EQ(check(inquiry, 3999), NONE);
  EXPECT_EQ(check(inquiry, 4000), TIME_LIMIT_FAULT);
}

TEST(TransferInquiry, TimeLimitAndRetryTogether_FaultWithoutCall)
{
  TransferInquiry inquiry = make_inquiry();
  EXPECT_EQ(check(inquiry, 0), load_call(1));
  EXPECT_EQ(check(inquiry, 800), load_call(2));
  EXPECT_EQ(check(inquiry, 1000), TIME_LIMIT_FAULT);
}

TEST(TransferInquiry, ServiceUnavailableMidway_RetriedOnRecovery)
{
  TransferInquiry inquiry = make_inquiry();
  make_calls(inquiry, 1);
  EXPECT_EQ(check(inquiry, 200, false), NONE);
  EXPECT_EQ(check(inquiry, 500, false), NONE);
  EXPECT_EQ(check(inquiry, 501, true), load_call(2));
}

TEST(TransferInquiry, ServiceUnavailableUntilLimit_Fault)
{
  TransferInquiry inquiry = make_inquiry();
  make_calls(inquiry, 1);
  EXPECT_EQ(check(inquiry, 999, false), NONE);
  EXPECT_EQ(check(inquiry, 1000, false), TIME_LIMIT_FAULT);
}

TEST(TransferInquiry, Moved_SucceededWithOriginalDetail)
{
  TransferInquiry inquiry = make_inquiry();
  make_calls(inquiry, 1);
  EXPECT_EQ(reply(inquiry, 1, TRANSFER_MOVED, "已移动"), SUCCEEDED);
}

TEST(TransferInquiry, NotMoved_FailedWithOriginalDetailAndErrorMessage)
{
  for (const std::string detail : {"货物实际在 STATION_B", "", "第一行\n第二行"}) {
    SCOPED_TRACE(detail);
    TransferInquiry inquiry = make_inquiry();
    make_calls(inquiry, 1);
    EXPECT_EQ(
      reply(inquiry, 1, TRANSFER_NOT_MOVED, detail),
      "FINISH FAILED [" + detail + "] 错误日志 [操作 OP-1 没有移动货物: " + detail + "]");
  }
}

TEST(TransferInquiry, RejectedConflict_Fault)
{
  TransferInquiry inquiry = make_inquiry();
  make_calls(inquiry, 1);
  EXPECT_EQ(
    reply(inquiry, 1, TRANSFER_REJECTED_CONFLICT, "应答的说明"),
    "FINISH FAULT [操作号在 sim_world 已用于不同内容，无法确认货物是否已移动]");
}

TEST(TransferInquiry, UndefinedResult_InquiredAgainAfterInterval)
{
  for (const int result : {0, 5, 255}) {
    SCOPED_TRACE(result);
    TransferInquiry inquiry = make_inquiry();
    make_calls(inquiry, 1);
    EXPECT_EQ(reply(inquiry, 1, static_cast<std::uint8_t>(result), "说明"), NONE);
    EXPECT_EQ(check(inquiry, 199), NONE);
    EXPECT_EQ(check(inquiry, 200), load_call(2));
    EXPECT_EQ(reply(inquiry, 2, TRANSFER_MOVED, "已移动"), SUCCEEDED);
  }
}

TEST(TransferInquiry, FirstCallRepliedAfterThirdCall_Accepted)
{
  TransferInquiry moved = make_inquiry();
  make_calls(moved, 3);
  EXPECT_EQ(reply(moved, 1, TRANSFER_MOVED, "已移动"), SUCCEEDED);

  TransferInquiry not_moved = make_inquiry();
  make_calls(not_moved, 3);
  EXPECT_EQ(
    reply(not_moved, 1, TRANSFER_NOT_MOVED, "原因"),
    "FINISH FAILED [原因] 错误日志 [操作 OP-1 没有移动货物: 原因]");
}

TEST(TransferInquiry, OnlyCallRejectedRunId_Failed)
{
  TransferInquiry inquiry = make_inquiry();
  make_calls(inquiry, 1);
  EXPECT_EQ(reply(inquiry, 1, TRANSFER_REJECTED_RUN_ID, "应答的说明"), RUN_ID_FAILED);
}

TEST(TransferInquiry, BothCallsRejectedRunId_FailedInEitherOrder)
{
  for (const int first : {1, 2}) {
    SCOPED_TRACE(first);
    TransferInquiry inquiry = make_inquiry();
    make_calls(inquiry, 2);
    EXPECT_EQ(reply(inquiry, first, TRANSFER_REJECTED_RUN_ID), NONE);
    EXPECT_EQ(reply(inquiry, 3 - first, TRANSFER_REJECTED_RUN_ID), RUN_ID_FAILED);
  }
}

TEST(TransferInquiry, OneCallRejectedRunIdTwice_FaultAtLimit)
{
  // 另一次没有应答，可能已经移动了货物；同一次的拒绝送入两遍也不能代替它。
  TransferInquiry inquiry = make_inquiry();
  make_calls(inquiry, 2);
  EXPECT_EQ(reply(inquiry, 2, TRANSFER_REJECTED_RUN_ID), NONE);
  EXPECT_EQ(check(inquiry, 999, false), NONE);
  EXPECT_EQ(reply(inquiry, 2, TRANSFER_REJECTED_RUN_ID), NONE);
  EXPECT_EQ(check(inquiry, 1000), TIME_LIMIT_FAULT);
}

TEST(TransferInquiry, RejectedRunIdAndUndefinedResult_FaultAtLimit)
{
  // 得到 0 的那一次之后又被拒，仍算没有查明。
  for (const int undefined : {1, 2}) {
    SCOPED_TRACE(undefined);
    TransferInquiry inquiry = make_inquiry();
    make_calls(inquiry, 2);
    EXPECT_EQ(reply(inquiry, undefined, 0), NONE);
    EXPECT_EQ(reply(inquiry, 3 - undefined, TRANSFER_REJECTED_RUN_ID), NONE);
    EXPECT_EQ(reply(inquiry, undefined, TRANSFER_REJECTED_RUN_ID), NONE);
    EXPECT_EQ(check(inquiry, 1000), TIME_LIMIT_FAULT);
  }
}

TEST(TransferInquiry, OneCallRejectedRunIdOtherMoved_Succeeded)
{
  TransferInquiry inquiry = make_inquiry();
  make_calls(inquiry, 2);
  EXPECT_EQ(reply(inquiry, 1, TRANSFER_REJECTED_RUN_ID), NONE);
  EXPECT_EQ(reply(inquiry, 2, TRANSFER_MOVED, "已移动"), SUCCEEDED);
}

TEST(TransferInquiry, MovedAfterLimitBeforeCheck_Succeeded)
{
  // handle_reply 不带时间，用“时限内最后一次检查”和“时限过后的检查”夹住这个应答。
  TransferInquiry inquiry = make_inquiry();
  make_calls(inquiry, 1);
  EXPECT_EQ(check(inquiry, 999, false), NONE);
  EXPECT_EQ(reply(inquiry, 1, TRANSFER_MOVED, "已移动"), SUCCEEDED);
  EXPECT_EQ(check(inquiry, 5000), NONE);
}

TEST(TransferInquiry, ResultGiven_LaterInputsIgnored)
{
  const std::vector<std::uint8_t> results = {
    TRANSFER_MOVED, TRANSFER_NOT_MOVED, TRANSFER_REJECTED_RUN_ID, TRANSFER_REJECTED_CONFLICT};
  // 四种应答各给出一次结果，另加到时限给出的一次（用 0 表示）。
  for (const int cause : {1, 2, 3, 4, 0}) {
    SCOPED_TRACE(cause);
    TransferInquiry inquiry = make_inquiry();
    make_calls(inquiry, 1);
    const std::string conclusion = cause == 0 ?
      check(inquiry, 1000) : reply(inquiry, 1, static_cast<std::uint8_t>(cause));
    EXPECT_EQ(conclusion.rfind("FINISH ", 0), 0u);
    for (const std::uint8_t result : results) {
      EXPECT_EQ(reply(inquiry, 1, result, "迟到"), NONE);
    }
    EXPECT_EQ(check(inquiry, 1200), NONE);
    EXPECT_EQ(check(inquiry, 9000, false), NONE);
  }
}

TEST(TransferInquiry, UnknownOpType_Throws)
{
  for (const int op_type : {0, 3}) {
    const StationGoal goal = make_goal(static_cast<std::uint8_t>(op_type));
    EXPECT_THROW(TransferInquiry(goal, "STATION_A", TIMING), std::logic_error);
  }
}

TEST(TransferInquiry, CallNeverMade_ReplyThrowsAndStateUnchanged)
{
  TransferInquiry inquiry = make_inquiry();
  EXPECT_THROW(reply(inquiry, 1, TRANSFER_MOVED), std::logic_error);
  make_calls(inquiry, 2);
  for (const int call_no : {0, -1, 3}) {
    SCOPED_TRACE(call_no);
    EXPECT_THROW(reply(inquiry, call_no, TRANSFER_MOVED), std::logic_error);
    EXPECT_THROW(reply(inquiry, call_no, TRANSFER_REJECTED_RUN_ID), std::logic_error);
    EXPECT_THROW(reply(inquiry, call_no, 0), std::logic_error);
  }
  // 上面的都没有记下：两次调用都被拒时，仍按“每一次都被拒”给出结果。
  EXPECT_EQ(check(inquiry, 399), NONE);
  EXPECT_EQ(reply(inquiry, 1, TRANSFER_REJECTED_RUN_ID), NONE);
  EXPECT_EQ(reply(inquiry, 2, TRANSFER_REJECTED_RUN_ID), RUN_ID_FAILED);
  EXPECT_THROW(reply(inquiry, 3, TRANSFER_MOVED), std::logic_error);  // 给出结果之后也一样
}
