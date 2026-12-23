// station_sim 运行编号核对和操作表的测试：覆盖 04 第 4.7 节两张表的每一行。
// 结论和表中的记录都先写成一行文字，再整行精确比对，任何一个字段不对都能看出来。

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "wcs_sim/station_operation_table.hpp"
#include "wcs_sim/station_types.hpp"

using wcs::sim::check_run_id;
using wcs::sim::OperationTable;
using wcs::sim::RunIdCheck;
using wcs::sim::StationGoal;
using wcs::sim::StationGoalAction;
using wcs::sim::StationGoalDecision;
using wcs::sim::StationOperation;
using wcs::sim::StationResult;
using wcs::sim::StationResultCode;

namespace
{

const char RUN_ID[] = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char OTHER_RUN_ID[] = "00000000000000000000000000000000";
const std::optional<std::string> NO_REFUSAL = std::nullopt;
const std::optional<std::string> REFUSAL = "核对日志已停写，本次未执行";

const char CONFLICT_FAULT[] = "REPLY_CONFLICT FAULT 操作号已用于不同内容，原操作可能已有效果";
const char CONFLICT_REJECTED[] = "REPLY_CONFLICT REJECTED 操作号已用于不同内容，本次未执行";
const char BUSY[] = "REJECTED 工作站正在执行其他操作，本次未执行";
const char INVALID_TYPE[] = "REJECTED 操作类型不合法，本次未执行";

const std::vector<StationResultCode> ALL_CODES = {
  StationResultCode::SUCCEEDED, StationResultCode::REJECTED, StationResultCode::FAILED,
  StationResultCode::FAULT};

// 各字符串互不相同，字段用错时才能发现。
StationGoal make_goal(const std::string & op_id)
{
  return {op_id, RUN_ID, "ORDER-1", wcs::sim::OP_TYPE_LOAD, "CARGO-1", "AMR-1"};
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

std::string describe_result(const std::optional<StationResult> & result)
{
  return result.has_value() ? describe_code(result->code) + " " + result->detail : "无结果";
}

std::string describe_action(StationGoalAction action)
{
  switch (action) {
    case StationGoalAction::EXECUTE:
      return "EXECUTE";
    case StationGoalAction::WAIT:
      return "WAIT";
    case StationGoalAction::REJECT:
      return "REJECT";
    case StationGoalAction::REPLY_OLD:
      return "REPLY_OLD";
    case StationGoalAction::REPLY_CONFLICT:
      return "REPLY_CONFLICT";
  }
  return "未知动作";
}

// 送入一个目标，把结论写成“动作 结果码 说明”，没有答复时写成“动作 无结果”。
std::string accept(
  OperationTable & table, const StationGoal & goal,
  const std::optional<std::string> & refusal = NO_REFUSAL)
{
  const StationGoalDecision decision = table.accept(goal, refusal);
  return describe_action(decision.action) + " " + describe_result(decision.reply);
}

std::string describe_goal(const StationGoal & goal)
{
  return goal.op_id + "|" + goal.run_id + "|" + goal.order_id + "|" +
         std::to_string(goal.op_type) + "|" + goal.cargo_id + "|" + goal.amr_id;
}

std::string describe_operation(const OperationTable & table, const std::string & op_id)
{
  const std::optional<StationOperation> operation = table.find(op_id);
  if (!operation.has_value()) {
    return "没有这个操作";
  }
  return describe_goal(operation->goal) + "|" + describe_result(operation->result);
}

// 表中应有的一项：内容是 goal，结果写成文字。
std::string expected_operation(const StationGoal & goal, const std::string & result)
{
  return describe_goal(goal) + "|" + result;
}

// 每次只改一个内容字段，操作号和运行编号不变。
std::vector<StationGoal> make_changed_goals(const StationGoal & goal)
{
  std::vector<StationGoal> changed(4, goal);
  changed[0].order_id = "ORDER-2";
  changed[1].op_type = wcs::sim::OP_TYPE_UNLOAD;
  changed[2].cargo_id = "CARGO-2";
  changed[3].amr_id = "AMR-2";
  return changed;
}

}  // namespace

TEST(StationOperationTable, RunId_FourConclusions)
{
  EXPECT_EQ(check_run_id("", std::nullopt), RunIdCheck::INVALID);
  EXPECT_EQ(check_run_id(RUN_ID, std::nullopt), RunIdCheck::FIRST);
  EXPECT_EQ(check_run_id(RUN_ID, RUN_ID), RunIdCheck::MATCHED);
  EXPECT_EQ(check_run_id(OTHER_RUN_ID, RUN_ID), RunIdCheck::MISMATCHED);
}

TEST(StationOperationTable, RunIdWrongFormat_InvalidEvenIfBound)
{
  const std::string prefix(31, 'a');
  std::vector<std::string> cases = {
    "", prefix, prefix + "aa", prefix + "\n",
    std::string(16, 'a') + std::string(1, '\0') + std::string(15, 'a')};
  // 大写字母，以及紧邻 0–9、a–f 两端的字符。
  for (const char character : std::string("AFg /:`")) {
    cases.push_back(prefix + character);
  }
  for (const std::string & run_id : cases) {
    SCOPED_TRACE(run_id);
    EXPECT_EQ(check_run_id(run_id, std::nullopt), RunIdCheck::INVALID);
    EXPECT_EQ(check_run_id(run_id, RUN_ID), RunIdCheck::INVALID);
  }
  // 对照：换成范围两端的合法字符就接受。
  for (const char character : std::string("09af")) {
    EXPECT_EQ(check_run_id(prefix + character, std::nullopt), RunIdCheck::FIRST);
  }
}

TEST(StationOperationTable, NewGoal_RecordedAndExecuted)
{
  for (const std::uint8_t op_type : {wcs::sim::OP_TYPE_LOAD, wcs::sim::OP_TYPE_UNLOAD}) {
    OperationTable table;
    StationGoal goal = make_goal("OP-1");
    goal.op_type = op_type;
    EXPECT_EQ(accept(table, goal), "EXECUTE 无结果");
    EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(goal, "无结果"));
  }
}

TEST(StationOperationTable, SameContentExecuting_Waits)
{
  OperationTable table;
  const StationGoal goal = make_goal("OP-1");
  accept(table, goal);
  EXPECT_EQ(accept(table, goal), "WAIT 无结果");
  EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(goal, "无结果"));
}

TEST(StationOperationTable, SameContentFinished_RepliesOldResult)
{
  for (const StationResultCode code : ALL_CODES) {
    OperationTable table;
    const StationGoal goal = make_goal("OP-1");
    accept(table, goal);
    table.set_result("OP-1", {code, "原说明"});
    const std::string result = describe_code(code) + " 原说明";
    EXPECT_EQ(accept(table, goal), "REPLY_OLD " + result);
    EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(goal, result));
  }
}

TEST(StationOperationTable, AnyContentFieldChanged_Conflict)
{
  const StationGoal goal = make_goal("OP-1");
  for (const StationGoal & changed : make_changed_goals(goal)) {
    SCOPED_TRACE(describe_goal(changed));
    OperationTable table;
    accept(table, goal);
    EXPECT_EQ(accept(table, changed), CONFLICT_FAULT);
    EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(goal, "无结果"));
    EXPECT_EQ(accept(table, goal), "WAIT 无结果");
  }
}

TEST(StationOperationTable, ConflictAfterResult_CodeDependsOnOriginal)
{
  for (const StationResultCode code : ALL_CODES) {
    OperationTable table;
    const StationGoal goal = make_goal("OP-1");
    accept(table, goal);
    table.set_result("OP-1", {code, "原说明"});
    const bool is_without_effect =
      code == StationResultCode::FAILED || code == StationResultCode::REJECTED;
    const std::string result = describe_code(code) + " 原说明";
    SCOPED_TRACE(result);
    EXPECT_EQ(
      accept(table, make_changed_goals(goal)[2]),
      is_without_effect ? CONFLICT_REJECTED : CONFLICT_FAULT);
    EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(goal, result));
    EXPECT_EQ(accept(table, goal), "REPLY_OLD " + result);
  }
}

TEST(StationOperationTable, OnlyRunIdDiffers_SameContent)
{
  OperationTable table;
  const StationGoal goal = make_goal("OP-1");
  StationGoal other_run = goal;
  other_run.run_id = OTHER_RUN_ID;
  accept(table, goal);
  EXPECT_EQ(accept(table, other_run), "WAIT 无结果");
  table.set_result("OP-1", {StationResultCode::SUCCEEDED, "已移动"});
  EXPECT_EQ(accept(table, other_run), "REPLY_OLD SUCCEEDED 已移动");
  EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(goal, "SUCCEEDED 已移动"));
}

TEST(StationOperationTable, RefusalNewGoal_RejectedAndRecorded)
{
  OperationTable table;
  const StationGoal goal = make_goal("OP-1");
  const std::string result = "REJECTED " + REFUSAL.value();
  EXPECT_EQ(accept(table, goal, REFUSAL), "REJECT " + result);
  EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(goal, result));
  // 同号再来：同内容答复原结果，异内容算冲突，都不会执行。
  EXPECT_EQ(accept(table, goal), "REPLY_OLD " + result);
  EXPECT_EQ(accept(table, make_changed_goals(goal)[0]), CONFLICT_REJECTED);
}

TEST(StationOperationTable, RefusalKnownGoal_ConclusionUnchanged)
{
  OperationTable table;
  const StationGoal goal = make_goal("OP-1");
  const StationGoal changed = make_changed_goals(goal)[3];
  accept(table, goal);
  EXPECT_EQ(accept(table, goal, REFUSAL), "WAIT 无结果");
  EXPECT_EQ(accept(table, changed, REFUSAL), CONFLICT_FAULT);
  table.set_result("OP-1", {StationResultCode::FAILED, "原说明"});
  EXPECT_EQ(accept(table, goal, REFUSAL), "REPLY_OLD FAILED 原说明");
  EXPECT_EQ(accept(table, changed, REFUSAL), CONFLICT_REJECTED);
  EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(goal, "FAILED 原说明"));
}

TEST(StationOperationTable, UnknownOpType_RejectedAndRecorded)
{
  for (const int op_type : {0, 3, 255}) {
    SCOPED_TRACE(op_type);
    OperationTable table;
    StationGoal goal = make_goal("OP-1");
    goal.op_type = static_cast<std::uint8_t>(op_type);
    EXPECT_EQ(accept(table, goal), std::string("REJECT ") + INVALID_TYPE);
    EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(goal, INVALID_TYPE));
  }
}

TEST(StationOperationTable, StationBusy_NewGoalRejectedAndRecorded)
{
  OperationTable table;
  const StationGoal first = make_goal("OP-1");
  const StationGoal second = make_goal("OP-2");
  accept(table, first);
  EXPECT_EQ(accept(table, second), std::string("REJECT ") + BUSY);
  EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(first, "无结果"));
  EXPECT_EQ(describe_operation(table, "OP-2"), expected_operation(second, BUSY));
}

TEST(StationOperationTable, SeveralRejectReasons_FirstOneReported)
{
  OperationTable table;
  accept(table, make_goal("OP-1"));
  StationGoal goal = make_goal("OP-2");
  goal.op_type = 0;
  EXPECT_EQ(accept(table, goal, REFUSAL), "REJECT REJECTED " + REFUSAL.value());
  goal.op_id = "OP-3";
  EXPECT_EQ(accept(table, goal), std::string("REJECT ") + INVALID_TYPE);
}

TEST(StationOperationTable, ResultGiven_NextGoalExecuted)
{
  OperationTable table;
  accept(table, make_goal("OP-1"));
  accept(table, make_goal("OP-2"));  // 设备忙，被拒
  table.set_result("OP-1", {StationResultCode::SUCCEEDED, "已移动"});
  EXPECT_EQ(accept(table, make_goal("OP-3")), "EXECUTE 无结果");
  // 被拒的仍是被拒，不会因为工作站空出来而执行。
  EXPECT_EQ(accept(table, make_goal("OP-2")), std::string("REPLY_OLD ") + BUSY);
}

TEST(StationOperationTable, RejectedGoal_StationNotOccupied)
{
  OperationTable table;
  accept(table, make_goal("OP-1"), REFUSAL);
  EXPECT_EQ(accept(table, make_goal("OP-2")), "EXECUTE 无结果");
}

TEST(StationOperationTable, SetResultWronglyUsed_ThrowsAndTableUnchanged)
{
  OperationTable table;
  const StationResult other = {StationResultCode::FAULT, "另一个结果"};
  const StationGoal finished = make_goal("OP-1");
  const StationGoal executing = make_goal("OP-2");
  const StationGoal rejected = make_goal("OP-3");
  accept(table, finished);
  table.set_result("OP-1", {StationResultCode::SUCCEEDED, "已移动"});
  accept(table, executing);
  accept(table, rejected);

  EXPECT_THROW(table.set_result("OP-9", other), std::logic_error);
  EXPECT_THROW(table.set_result("OP-1", other), std::logic_error);
  EXPECT_THROW(table.set_result("OP-3", other), std::logic_error);
  EXPECT_EQ(describe_operation(table, "OP-9"), "没有这个操作");
  EXPECT_EQ(describe_operation(table, "OP-1"), expected_operation(finished, "SUCCEEDED 已移动"));
  EXPECT_EQ(describe_operation(table, "OP-2"), expected_operation(executing, "无结果"));
  EXPECT_EQ(describe_operation(table, "OP-3"), expected_operation(rejected, BUSY));
  // OP-2 仍占着工作站。
  EXPECT_EQ(accept(table, make_goal("OP-4")), std::string("REJECT ") + BUSY);
}

TEST(StationOperationTable, FindUnknownOperation_Empty)
{
  OperationTable table;
  EXPECT_FALSE(table.find("OP-1").has_value());
  accept(table, make_goal("OP-1"));
  EXPECT_FALSE(table.find("").has_value());
}
