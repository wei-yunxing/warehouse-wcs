// 整批预检：执行之前核对一批命令的全部关联和参数（04 第 4.6 节“处理路径”）。
// 只读，不发送、不登记：任何一条不通过时，整批都不执行，也不留下痕迹。

#ifndef WCS_SERVER__PREFLIGHT_HPP_
#define WCS_SERVER__PREFLIGHT_HPP_

#include <cstddef>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/operation_records.hpp"

namespace wcs
{
namespace server
{

/// 预检要核对的全部资料，都只读。
struct PreflightContext
{
  const core::CoreStateCopy & state;  // 处理之后的内核状态
  const OperationRecords & records;
  const BusinessTimers & timers;
  const AmrDriver & amr_driver;
  const StationDriver & station_driver;
  const std::string & run_id;
};

/// 已解析的 SendNav。operation 用来登记外壳的操作记录。
struct ResolvedNav
{
  core::Operation operation;
  NavGoal goal;
};

/// 已解析的 SendStationOp。
struct ResolvedStationOp
{
  core::Operation operation;
  StationGoal goal;
};

/// 通过预检的一条命令。后四种不需要补充资料，原样保留。
using ResolvedCommand = std::variant<
  ResolvedNav,
  ResolvedStationOp,
  core::CancelNav,
  core::StartTimer,
  core::CancelTimer,
  core::RaiseAlarm>;

/// 预检发现的首个问题。
struct PreflightFailure
{
  std::size_t command_index = 0;  // 第几条命令，从 0 开始
  std::string reason;
  // 是否为重复的目标命令，它和其他预检失败是不同的停止受理条件（04 第 4.6 节）
  bool is_duplicate_goal = false;
};

/// 按顺序核对整批命令。
///
/// @return 全部通过时返回已解析的命令，与输入一一对应；否则只返回首个问题
std::variant<std::vector<ResolvedCommand>, PreflightFailure> check_batch(
  const std::vector<core::Command> & commands, const PreflightContext & context);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__PREFLIGHT_HPP_
