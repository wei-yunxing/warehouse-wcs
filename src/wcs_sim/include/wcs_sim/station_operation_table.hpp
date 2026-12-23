// station_sim 对一个装卸目标的判断（04 第 4.7 节）：先核对运行编号，再查操作表。
// 只做判断，不写日志、不答复、不调用 TransferCargo，这些都由调用方按结论去做。

#ifndef WCS_SIM__STATION_OPERATION_TABLE_HPP_
#define WCS_SIM__STATION_OPERATION_TABLE_HPP_

#include <map>
#include <optional>
#include <string>

#include "wcs_sim/station_types.hpp"

namespace wcs
{
namespace sim
{

/// 目标所带运行编号的核对结论（04 第 4.7 节“运行编号”表的四行）。
enum class RunIdCheck
{
  INVALID,     // 空串或格式不对
  FIRST,       // 格式正确，本设备还没有绑定过编号
  MATCHED,     // 与绑定的相同
  MISMATCHED,  // 格式正确，但与绑定的不同
};

/// 核对目标所带的运行编号。只判断，不记住编号；绑定由调用方完成。
/// @param run_id 收到的原值
/// @param bound 本设备已绑定的编号，还没有绑定时不带值
RunIdCheck check_run_id(const std::string & run_id, const std::optional<std::string> & bound);

/// 给一个操作的结果。
struct StationResult
{
  StationResultCode code;
  std::string detail;
};

/// 操作表中的一项。
struct StationOperation
{
  StationGoal goal;                     // 第一次收到这个操作号时的内容
  std::optional<StationResult> result;  // 没有值表示仍在执行；REJECTED 即“已拒绝，未执行”
};

/// 对一个目标应当怎样做。
enum class StationGoalAction
{
  EXECUTE,         // 开始执行
  WAIT,            // 等原执行结束，给出同一结果
  REJECT,          // 新操作号，不执行
  REPLY_OLD,       // 返回原结果
  REPLY_CONFLICT,  // 操作号已用于不同内容
};

/// 对一个目标的判断结论。EXECUTE、WAIT 没有 reply，其他三种都有。
struct StationGoalDecision
{
  StationGoalAction action;
  std::optional<StationResult> reply;
};

/// 一个工作站收到过的全部操作，用来对重复目标去重。
/// 它不能证明货物移动过，那只以 sim_world 为准（04 第 4.7 节）。
///
/// 同一时刻最多一个操作正在执行。不加锁：全部成员函数须在同一个线程中调用。
class OperationTable
{
public:
  /// 判断一个目标应当怎样做；新操作号在返回之前记入操作表。
  /// @param goal 收到的目标，运行编号须已核对通过；其他字段不保证合法
  /// @param refusal 工作站处于拒绝状态时的说明文字，不在拒绝状态时不带值
  StationGoalDecision accept(const StationGoal & goal, const std::optional<std::string> & refusal);

  /// 给正在执行的操作记下结果。结果一旦给出就不再改变。
  /// 开始执行记录写不进、改记“已拒绝，未执行”时也用它，所以不限制结果码。
  /// @throws std::logic_error 操作不存在，或已经有结果；操作表不变
  void set_result(const std::string & op_id, const StationResult & result);

  /// 没有这个操作时返回空。
  std::optional<StationOperation> find(const std::string & op_id) const;

private:
  std::map<std::string, StationOperation> operations_;  // 键为操作号
  bool is_executing_ = false;  // 为 true 时，表中恰好有一个操作没有结果
};

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__STATION_OPERATION_TABLE_HPP_
