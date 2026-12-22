// station_sim 核对日志记录种类的实现：字段和顺序照 06 第 7.4 节的 station_sim 表。

#include "wcs_sim/station_sim_records.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>

namespace wcs
{
namespace sim
{

namespace
{

std::string op_type_text(std::uint8_t op_type)
{
  if (op_type == OP_TYPE_LOAD) {
    return "LOAD";
  }
  if (op_type == OP_TYPE_UNLOAD) {
    return "UNLOAD";
  }
  // 目标来自外部，值不对时留下原值，离线核对才看得出收到了什么。
  return "INVALID_" + std::to_string(op_type);
}

std::string result_code_name(StationResultCode code)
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
  // 结果码由本进程自己给出，走到这里是程序错误，不能写成一个看似正常的名字。
  throw std::logic_error(
          "结果码不是合法取值: " + std::to_string(static_cast<int>(code)));
}

}  // namespace

StationRecord make_start(const std::string & station_id)
{
  return {"START", {{"process", "station_sim"}, {"station_id", station_id}}};
}

StationRecord make_goal_received(const StationGoal & goal)
{
  return {"GOAL_RECEIVED", {
      {"op_id", goal.op_id},
      {"request_run_id", goal.run_id},
      {"order_id", goal.order_id},
      {"op_type", op_type_text(goal.op_type)},
      {"cargo_id", goal.cargo_id},
      {"amr_id", goal.amr_id}}};
}

StationRecord make_reject_run_id(const StationGoal & goal, const std::string & detail)
{
  return {"REJECT_RUN_ID", {
      {"op_id", goal.op_id},
      {"request_run_id", goal.run_id},
      {"detail", detail}}};
}

StationRecord make_exec_start(const StationGoal & goal)
{
  return {"EXEC_START", {
      {"op_id", goal.op_id},
      {"order_id", goal.order_id},
      {"op_type", op_type_text(goal.op_type)},
      {"cargo_id", goal.cargo_id},
      {"amr_id", goal.amr_id}}};
}

StationRecord make_transfer_call(const TransferCall & call)
{
  return {"TRANSFER_CALL", {
      {"op_id", call.op_id},
      {"call_no", call.call_no},
      {"cargo_id", call.cargo_id},
      {"from_location", call.from_location},
      {"to_location", call.to_location}}};
}

StationRecord make_transfer_reply(
  const std::string & op_id, std::int64_t call_no, std::uint8_t result,
  const std::string & detail)
{
  return {"TRANSFER_REPLY", {
      {"op_id", op_id},
      {"call_no", call_no},
      {"result", static_cast<std::int64_t>(result)},
      {"detail", detail}}};
}

StationRecord make_transfer_error(
  const std::string & op_id, std::int64_t call_no, const std::string & detail)
{
  return {"TRANSFER_ERROR", {{"op_id", op_id}, {"call_no", call_no}, {"detail", detail}}};
}

StationRecord make_result(
  const std::string & op_id, StationResultCode code, const std::string & detail)
{
  return {"RESULT", {{"op_id", op_id}, {"code", result_code_name(code)}, {"detail", detail}}};
}

StationRecord make_old_result(
  const std::string & op_id, StationResultCode code, const std::string & detail)
{
  return {"OLD_RESULT", {{"op_id", op_id}, {"code", result_code_name(code)}, {"detail", detail}}};
}

StationRecord make_conflict(
  const StationGoal & goal, StationResultCode code, const std::string & detail)
{
  return {"CONFLICT", {
      {"op_id", goal.op_id},
      {"order_id", goal.order_id},
      {"op_type", op_type_text(goal.op_type)},
      {"cargo_id", goal.cargo_id},
      {"amr_id", goal.amr_id},
      {"code", result_code_name(code)},
      {"detail", detail}}};
}

}  // namespace sim
}  // namespace wcs
