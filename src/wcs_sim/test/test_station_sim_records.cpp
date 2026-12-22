// station_sim 核对日志记录种类的测试：编码后的整行与 06 第 7.4 节的字段表逐字节比对。

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "wcs_sim/check_log_encoding.hpp"
#include "wcs_sim/station_sim_records.hpp"
#include "wcs_sim/station_types.hpp"

using wcs::sim::StationGoal;
using wcs::sim::StationRecord;
using wcs::sim::StationResultCode;
using wcs::sim::TransferCall;

namespace
{

// 各字符串互不相同，字段写错位置时才能发现。
StationGoal make_goal()
{
  StationGoal goal;
  goal.op_id = "OP-1";
  goal.run_id = "RUN-1";
  goal.order_id = "ORDER-1";
  goal.op_type = 1;
  goal.cargo_id = "CARGO-1";
  goal.amr_id = "AMR-1";
  return goal;
}

std::string encode(const StationRecord & record)
{
  return wcs::sim::encode_record(1, 2, std::nullopt, record.kind, record.fields);
}

// 没有发生替换时应得的整行；fields 是公共字段之后的部分。
std::string make_line(const std::string & kind, const std::string & fields)
{
  return R"({"seq":1,"mono_ns":2,"run_id":null,"kind":")" + kind + R"(","replaced":[],)" +
         fields + "}\n";
}

}  // namespace

TEST(StationSimRecords, Start_FieldsMatchSpec)
{
  EXPECT_EQ(
    encode(wcs::sim::make_start("STATION_A")),
    make_line("START", R"("process":"station_sim","station_id":"STATION_A")"));
}

TEST(StationSimRecords, GoalReceived_FieldsMatchSpec)
{
  EXPECT_EQ(
    encode(wcs::sim::make_goal_received(make_goal())),
    make_line(
      "GOAL_RECEIVED",
      R"("op_id":"OP-1","request_run_id":"RUN-1","order_id":"ORDER-1","op_type":"LOAD",)"
      R"("cargo_id":"CARGO-1","amr_id":"AMR-1")"));
}

TEST(StationSimRecords, RejectRunId_FieldsMatchSpec)
{
  EXPECT_EQ(
    encode(wcs::sim::make_reject_run_id(make_goal(), "DETAIL-1")),
    make_line(
      "REJECT_RUN_ID", R"("op_id":"OP-1","request_run_id":"RUN-1","detail":"DETAIL-1")"));
}

TEST(StationSimRecords, ExecStart_FieldsMatchSpec)
{
  EXPECT_EQ(
    encode(wcs::sim::make_exec_start(make_goal())),
    make_line(
      "EXEC_START",
      R"("op_id":"OP-1","order_id":"ORDER-1","op_type":"LOAD","cargo_id":"CARGO-1",)"
      R"("amr_id":"AMR-1")"));
}

TEST(StationSimRecords, TransferCall_FieldsMatchSpec)
{
  TransferCall call;
  call.op_id = "OP-1";
  call.call_no = 3;
  call.cargo_id = "CARGO-1";
  call.from_location = "FROM-1";
  call.to_location = "TO-1";
  EXPECT_EQ(
    encode(wcs::sim::make_transfer_call(call)),
    make_line(
      "TRANSFER_CALL",
      R"("op_id":"OP-1","call_no":3,"cargo_id":"CARGO-1","from_location":"FROM-1",)"
      R"("to_location":"TO-1")"));
}

TEST(StationSimRecords, TransferReply_RawResultWritten)
{
  // 0 和 255 不对应任何结论，也照写。
  const std::vector<std::uint8_t> results = {0, 4, 255};
  for (const std::uint8_t result : results) {
    EXPECT_EQ(
      encode(wcs::sim::make_transfer_reply("OP-1", 3, result, "DETAIL-1")),
      make_line(
        "TRANSFER_REPLY",
        R"("op_id":"OP-1","call_no":3,"result":)" + std::to_string(result) +
        R"(,"detail":"DETAIL-1")"));
  }
}

TEST(StationSimRecords, TransferError_FieldsMatchSpec)
{
  EXPECT_EQ(
    encode(wcs::sim::make_transfer_error("OP-1", 3, "DETAIL-1")),
    make_line("TRANSFER_ERROR", R"("op_id":"OP-1","call_no":3,"detail":"DETAIL-1")"));
}

TEST(StationSimRecords, ResultCodes_WrittenByName)
{
  // 下标就是 05 第 1.3 节的数值。
  const std::vector<std::string> names = {"SUCCEEDED", "REJECTED", "FAILED", "FAULT"};
  int value = 0;
  for (const std::string & name : names) {
    const StationResultCode code = static_cast<StationResultCode>(value);
    EXPECT_EQ(
      encode(wcs::sim::make_result("OP-1", code, "DETAIL-1")),
      make_line("RESULT", R"("op_id":"OP-1","code":")" + name + R"(","detail":"DETAIL-1")"));
    ++value;
  }
}

TEST(StationSimRecords, OldResult_FieldsMatchSpec)
{
  EXPECT_EQ(
    encode(wcs::sim::make_old_result("OP-1", StationResultCode::FAILED, "DETAIL-1")),
    make_line("OLD_RESULT", R"("op_id":"OP-1","code":"FAILED","detail":"DETAIL-1")"));
}

TEST(StationSimRecords, Conflict_FieldsMatchSpec)
{
  EXPECT_EQ(
    encode(wcs::sim::make_conflict(make_goal(), StationResultCode::REJECTED, "DETAIL-1")),
    make_line(
      "CONFLICT",
      R"("op_id":"OP-1","order_id":"ORDER-1","op_type":"LOAD","cargo_id":"CARGO-1",)"
      R"("amr_id":"AMR-1","code":"REJECTED","detail":"DETAIL-1")"));
}

TEST(StationSimRecords, OpTypes_InvalidKeepsRawValue)
{
  struct OpTypeCase
  {
    std::uint8_t op_type;
    std::string text;
  };
  const std::vector<OpTypeCase> cases = {
    {0, "INVALID_0"}, {1, "LOAD"}, {2, "UNLOAD"}, {3, "INVALID_3"}, {255, "INVALID_255"}};
  for (const OpTypeCase & item : cases) {
    StationGoal goal = make_goal();
    goal.op_type = item.op_type;
    const std::string tail =
      R"("order_id":"ORDER-1","op_type":")" + item.text +
      R"(","cargo_id":"CARGO-1","amr_id":"AMR-1")";
    EXPECT_EQ(
      encode(wcs::sim::make_goal_received(goal)),
      make_line("GOAL_RECEIVED", R"("op_id":"OP-1","request_run_id":"RUN-1",)" + tail));
    EXPECT_EQ(
      encode(wcs::sim::make_exec_start(goal)),
      make_line("EXEC_START", R"("op_id":"OP-1",)" + tail));
    EXPECT_EQ(
      encode(wcs::sim::make_conflict(goal, StationResultCode::REJECTED, "DETAIL-1")),
      make_line(
        "CONFLICT",
        R"("op_id":"OP-1",)" + tail + R"(,"code":"REJECTED","detail":"DETAIL-1")"));
  }
}

TEST(StationSimRecords, RequestRunIdWithInvalidByte_ListedInReplaced)
{
  StationGoal goal = make_goal();
  goal.run_id = "RUN\xFF";
  EXPECT_EQ(
    encode(wcs::sim::make_reject_run_id(goal, "DETAIL-1")),
    R"({"seq":1,"mono_ns":2,"run_id":null,"kind":"REJECT_RUN_ID",)"
    R"("replaced":["request_run_id"],"op_id":"OP-1","request_run_id":"RUN)"
    "\xEF\xBF\xBD"
    R"(","detail":"DETAIL-1"})"
    "\n");
}

TEST(StationSimRecords, InvalidResultCode_Throws)
{
  const StationResultCode invalid = static_cast<StationResultCode>(4);
  EXPECT_THROW(wcs::sim::make_result("OP-1", invalid, "DETAIL-1"), std::logic_error);
  EXPECT_THROW(wcs::sim::make_old_result("OP-1", invalid, "DETAIL-1"), std::logic_error);
  EXPECT_THROW(wcs::sim::make_conflict(make_goal(), invalid, "DETAIL-1"), std::logic_error);
}
