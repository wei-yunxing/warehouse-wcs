// station_sim 各种核对日志记录的种类名和字段（06 第 7.4 节的 station_sim 表）。
// 只决定写什么；公共字段由 encode_record 写在前面，何时写出由调用方决定。

#ifndef WCS_SIM__STATION_SIM_RECORDS_HPP_
#define WCS_SIM__STATION_SIM_RECORDS_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "wcs_sim/check_log_encoding.hpp"
#include "wcs_sim/station_types.hpp"

namespace wcs
{
namespace sim
{

/// 一条记录中公共字段以外的内容，直接交给 encode_record。
struct StationRecord
{
  std::string kind;
  std::vector<RecordField> fields;
};

/// 日志的第一条记录。
/// @param station_id 本工作站的编号，已检查过
StationRecord make_start(const std::string & station_id);

/// 收到目标、做任何判断之前的记录。
/// @param goal 收到的目标；运行编号不检查格式，按原值写进 request_run_id。
///   op_type 不是 LOAD、UNLOAD 时写成 INVALID_<原值>，下面各函数相同
StationRecord make_goal_received(const StationGoal & goal);

/// 因运行编号不符而拒绝目标的记录。
/// @param goal 被拒绝的目标
/// @param detail 拒绝的原因
StationRecord make_reject_run_id(const StationGoal & goal, const std::string & detail);

/// 开始执行动作的记录，写在第一次调用 TransferCargo 之前。
/// @param goal 要执行的目标
StationRecord make_exec_start(const StationGoal & goal);

/// 调用 TransferCargo 之前的记录。
/// @param call 这次调用的内容
StationRecord make_transfer_call(const TransferCall & call);

/// 收到 TransferCargo 应答的记录。
/// @param op_id 操作号
/// @param call_no 应答对应本操作的第几次调用
/// @param result 应答中的原始整数，不解释；不认识的值也照写，留给离线核对
/// @param detail 应答中的说明
StationRecord make_transfer_reply(
  const std::string & op_id, std::int64_t call_no, std::uint8_t result,
  const std::string & detail);

/// 调用 TransferCargo 报错的记录。
/// @param op_id 操作号
/// @param call_no 报错的是本操作的第几次调用
/// @param detail 报错的说明
StationRecord make_transfer_error(
  const std::string & op_id, std::int64_t call_no, const std::string & detail);

/// 给出结果的记录。
/// @param op_id 操作号
/// @param code 结果码
/// @param detail 结果的说明
/// @throws std::logic_error code 不是合法取值。这是程序自身的错误，要在写进日志之前发现
StationRecord make_result(
  const std::string & op_id, StationResultCode code, const std::string & detail);

/// 返回旧结果的记录。参数和异常同 make_result。
StationRecord make_old_result(
  const std::string & op_id, StationResultCode code, const std::string & detail);

/// 同一操作号带来不同内容（冲突）的记录。
/// @param goal 这次收到的目标，不是操作号原来对应的内容
/// @param code 对冲突答复的结果码
/// @param detail 答复的说明
/// @throws std::logic_error code 不是合法取值，同 make_result
StationRecord make_conflict(
  const StationGoal & goal, StationResultCode code, const std::string & detail);

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__STATION_SIM_RECORDS_HPP_
