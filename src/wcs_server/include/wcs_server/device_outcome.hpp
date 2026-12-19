// 把动作结果翻译成内核事件（03 第 5 节“结果映射”，04 第 4.5 节“工作站结果契约”）。
// 只做翻译，不保存任何状态。

#ifndef WCS_SERVER__DEVICE_OUTCOME_HPP_
#define WCS_SERVER__DEVICE_OUTCOME_HPP_

#include <optional>
#include <string>

#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

/// 固定的非法导航结果码，不在 NavResult 的取值内，内核收到后只记录并报警。
/// 不能原样转换外层状态：UNKNOWN 的原值 0 会被内核当作成功。
constexpr core::NavResult ILLEGAL_NAV_RESULT = static_cast<core::NavResult>(255);

/// 翻译导航结果。成功、中止、已取消以外的外层状态都得到 ILLEGAL_NAV_RESULT。
core::NavFinished translate_nav_result(const NavResultReceived & received);

/// 翻译装卸结果。只有外层为 SUCCEEDED 且有结果体时才是业务结果，
/// 这时 code 和 detail 原样传给内核，包括非法的 code（由内核按 FAULT 判断）。
///
/// @return 交给内核的事件；不符合契约时返回 std::nullopt，不能转写成失败
std::optional<core::StationFinished> translate_station_result(
  const StationResultReceived & received);

/// 写出不符合契约的装卸结果的具体内容，用作报警原因。
std::string describe_contract_violation(const StationResultReceived & received);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__DEVICE_OUTCOME_HPP_
