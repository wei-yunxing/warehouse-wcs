// 外壳待处理队列中的事实（03 第 7 节“外壳的处理顺序”）。
//
// 驱动回调只把看到的内容写成事实放进队列，不在回调里判断含义，也不调用内核。
// 哪些事实要变成内核事件、哪些只更新外壳的记录，由取出事实的一方决定（04 第 4.5 节）。

#ifndef WCS_SERVER__SHELL_FACTS_HPP_
#define WCS_SERVER__SHELL_FACTS_HPP_

#include <cstdint>
#include <string>
#include <variant>

#include "wcs_core/events.hpp"

namespace wcs
{
namespace server
{

/// 动作服务器受理了目标。
struct GoalAccepted
{
  std::string op_id;
};

/// 动作服务器明确拒绝受理目标。
struct GoalRejected
{
  std::string op_id;
};

/// 收到取消请求的回包。它不是原导航的终结结果（04 第 4.5 节）。
struct CancelReplied
{
  std::string op_id;
  std::int8_t return_code = 0;   // 原值，含义见 action_msgs/CancelGoal
  bool is_goal_listed = false;   // 返回的目标列表中是否有这个目标，只作诊断
};

/// 动作结果的外层状态，数值与 action_msgs/GoalStatus 相同。
/// 驱动原样转换，所以可能出现下面没有列出的取值。
enum class ActionStatus : std::int8_t
{
  UNKNOWN = 0,
  SUCCEEDED = 4,
  CANCELED = 5,
  ABORTED = 6
};

/// 收到导航动作的结果。NavigateToPose 的结果体没有内容，只有外层状态有用。
struct NavResultReceived
{
  std::string op_id;
  ActionStatus status = ActionStatus::UNKNOWN;
};

/// 收到装卸动作的结果。保留全部原始内容：不符合契约的结果不交给内核，
/// 但人工核实时要以日志中的原始结果为准（03 第 7 节“按操作记录”）。
struct StationResultReceived
{
  std::string op_id;
  ActionStatus status = ActionStatus::UNKNOWN;
  bool has_result = false;  // 是否有结果体；没有时 code 和 detail 没有意义
  std::uint8_t code = 0;
  std::string detail;
};

/// 代投失败：外壳确认目标没有发出，替设备报告一次失败（04 第 4.5 节）。
struct SubstituteFailure
{
  std::string op_id;
  std::string detail;  // 写进设备说明的原因
};

/// 一轮设备轮询的事实已全部放进队列。处理到它时这一轮的变化都已生效，才发布设备状态。
struct PollRoundEnded
{
};

/// 队列中的全部事实。处理时用 std::visit，漏掉任何一种编译期就会报错。
/// core::TimerFired 在队列中一般表示时长为 0 的业务定时器到期，其他定时器到期由回调直接处理；
/// 回调看到关闭请求时也放进队列，留给核实清单。
using ShellFact = std::variant<
  GoalAccepted,
  GoalRejected,
  CancelReplied,
  NavResultReceived,
  StationResultReceived,
  SubstituteFailure,
  core::TimerFired,
  core::DeviceOnline,
  core::DeviceOffline,
  core::DeviceReadyChanged,
  PollRoundEnded>;

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__SHELL_FACTS_HPP_
