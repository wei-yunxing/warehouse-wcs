// 停止受理状态（04 第 4.6 节）。
//
// 只进入一次，保留首个原因和触发现场；不提供恢复，保持到进程结束。
// 这里只记状态、给出要发的报警和日志；停止之后各种输入怎样处理，由处理路径决定。

#ifndef WCS_SERVER__STOP_STATE_HPP_
#define WCS_SERVER__STOP_STATE_HPP_

#include <optional>
#include <string>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/operation_records.hpp"

namespace wcs
{
namespace server
{

/// 进入停止受理的条件，顺序与 04 第 4.6 节的六项相同。
/// 最后一项不是程序自身错误，只借用停止受理的处理。
enum class StopTrigger
{
  PROGRAM_ERROR,       // 内核报告程序自身错误
  INVARIANT_VIOLATED,  // 检查器报告违反
  STEP_THREW,          // 处理路径中任一步抛出异常
  DUPLICATE_GOAL,      // 整批预检发现重复的目标命令
  BROKEN_ASSOCIATION,  // 外壳的记录或关联缺失、矛盾
  CHECK_LOG_FAILED     // 核对日志写入失败
};

/// 触发条件的中文说明，写进停止受理报警和 SystemStatus。
std::string describe_trigger(StopTrigger trigger);

/// 一次停止原因。
struct StopCause
{
  StopTrigger trigger = StopTrigger::STEP_THREW;
  std::string reason;    // 具体原因
  std::string input;     // 触发停止的输入
  std::string step;      // 出错时所处的步骤
  std::string order_id;  // 能核实时才填，否则为空
  std::string op_id;     // 能核实时才填，否则为空
  // 被停止覆盖的内核原应答，只写进停止受理报警（04 第 4.6 节应答表）；没有应答时为空
  std::string kernel_reply{};
};

/// 一个停止原因的一行写法：“触发条件：具体原因”。
std::string describe_cause(const StopCause & cause);

/// 检查器报告违反时保存的现场，供复现。
struct ViolationScene
{
  core::Event event;
  core::CoreStateCopy before;
  core::CoreStateCopy after;
  std::vector<core::InvariantViolation> violations;
};

class StopState
{
public:
  bool is_stopped() const;

  /// 首个原因；没有停止时为空。
  const std::optional<StopCause> & first_cause() const;

  /// 首个原因是检查器违反时保存的现场，否则为空。
  const std::optional<ViolationScene> & violation_scene() const;

  /// 进入停止受理。
  ///
  /// @param cause 本次发现的原因
  /// @param scene 检查器违反时给出现场
  /// @return 第一次进入时是一条“停止受理”报警；已经停止时只是一条警告日志，
  ///   首个原因和现场不变
  std::vector<ShellAction> enter(
    StopCause cause, std::optional<ViolationScene> scene = std::nullopt);

private:
  std::optional<StopCause> first_cause_;
  std::optional<ViolationScene> violation_scene_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__STOP_STATE_HPP_
