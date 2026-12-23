// station_sim 运行编号核对和操作表的实现（04 第 1.1、4.7 节）。

#include "wcs_sim/station_operation_table.hpp"

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>

namespace wcs
{
namespace sim
{

namespace
{

constexpr std::size_t RUN_ID_LENGTH = 32;

// 不用 std::isxdigit：它接受大写字母，传入负的 char 还是未定义行为。
bool is_run_id_character(char character)
{
  return ('0' <= character && character <= '9') || ('a' <= character && character <= 'f');
}

bool is_valid_run_id(const std::string & text)
{
  if (text.size() != RUN_ID_LENGTH) {
    return false;
  }
  for (const char character : text) {
    if (!is_run_id_character(character)) {
      return false;
    }
  }
  return true;
}

// 工作站编号由目标发往哪个工作站确定，不用比较。运行编号不算内容：调用方已单独核对过。
bool is_same_content(const StationGoal & first, const StationGoal & second)
{
  return first.order_id == second.order_id && first.op_type == second.op_type &&
         first.cargo_id == second.cargo_id && first.amr_id == second.amr_id;
}

// 是否能断定原操作没有物理效果。断定不了时一律当作可能有，不能让对方以为货没有动过。
bool has_no_effect(const std::optional<StationResult> & result)
{
  if (!result.has_value()) {
    return false;
  }
  switch (result->code) {
    case StationResultCode::FAILED:
    case StationResultCode::REJECTED:
      return true;
    case StationResultCode::SUCCEEDED:
    case StationResultCode::FAULT:
      return false;
  }
  return false;
}

// 操作号已在表中时的结论。只读原记录，任何情况都不改它。
StationGoalDecision decide_known(const StationOperation & original, const StationGoal & goal)
{
  if (!is_same_content(original.goal, goal)) {
    if (has_no_effect(original.result)) {
      return {
        StationGoalAction::REPLY_CONFLICT,
        StationResult{StationResultCode::REJECTED, "操作号已用于不同内容，本次未执行"}};
    }
    return {
      StationGoalAction::REPLY_CONFLICT,
      StationResult{StationResultCode::FAULT, "操作号已用于不同内容，原操作可能已有效果"}};
  }
  if (!original.result.has_value()) {
    return {StationGoalAction::WAIT, std::nullopt};
  }
  return {StationGoalAction::REPLY_OLD, original.result};
}

// 新操作号不能执行的原因，可以执行时返回空。几个原因同时成立时取最前面的一个。
std::optional<std::string> find_reject_reason(
  const StationGoal & goal, const std::optional<std::string> & refusal, bool is_executing)
{
  if (refusal.has_value()) {
    return refusal;
  }
  if (goal.op_type != OP_TYPE_LOAD && goal.op_type != OP_TYPE_UNLOAD) {
    return "操作类型不合法，本次未执行";
  }
  if (is_executing) {
    return "工作站正在执行其他操作，本次未执行";
  }
  return std::nullopt;
}

}  // namespace

RunIdCheck check_run_id(const std::string & run_id, const std::optional<std::string> & bound)
{
  if (!is_valid_run_id(run_id)) {
    return RunIdCheck::INVALID;
  }
  if (!bound.has_value()) {
    return RunIdCheck::FIRST;
  }
  return run_id == bound.value() ? RunIdCheck::MATCHED : RunIdCheck::MISMATCHED;
}

StationGoalDecision OperationTable::accept(
  const StationGoal & goal, const std::optional<std::string> & refusal)
{
  // 先查同号，再看拒绝状态：拒绝状态不改变已经发生的事实（04 第 4.7 节）。
  const auto known = operations_.find(goal.op_id);
  if (known != operations_.end()) {
    return decide_known(known->second, goal);
  }

  const std::optional<std::string> reason = find_reject_reason(goal, refusal, is_executing_);
  if (reason.has_value()) {
    // 被拒的也要记入：同号再来时答复同样的结果，不能这次拒绝、下次却执行。
    const StationResult rejected = {StationResultCode::REJECTED, reason.value()};
    operations_.emplace(goal.op_id, StationOperation{goal, rejected});
    return {StationGoalAction::REJECT, rejected};
  }

  operations_.emplace(goal.op_id, StationOperation{goal, std::nullopt});
  is_executing_ = true;
  return {StationGoalAction::EXECUTE, std::nullopt};
}

void OperationTable::set_result(const std::string & op_id, const StationResult & result)
{
  const auto known = operations_.find(op_id);
  if (known == operations_.end()) {
    throw std::logic_error("操作表中没有这个操作: " + op_id);
  }
  if (known->second.result.has_value()) {
    throw std::logic_error("操作已经有结果: " + op_id);
  }
  known->second.result = result;
  // 没有结果的只会是正在执行的那一个，所以不用再比对操作号。
  is_executing_ = false;
}

std::optional<StationOperation> OperationTable::find(const std::string & op_id) const
{
  const auto known = operations_.find(op_id);
  if (known == operations_.end()) {
    return std::nullopt;
  }
  return known->second;
}

}  // namespace sim
}  // namespace wcs
