// 动作结果翻译的实现。

#include "wcs_server/device_outcome.hpp"

#include <optional>
#include <string>

namespace wcs
{
namespace server
{

core::NavFinished translate_nav_result(const NavResultReceived & received)
{
  switch (received.status) {
    case ActionStatus::SUCCEEDED:
      return core::NavFinished{received.op_id, core::NavResult::SUCCEEDED, ""};
    case ActionStatus::ABORTED:
      return core::NavFinished{received.op_id, core::NavResult::FAILED, ""};
    case ActionStatus::CANCELED:
      return core::NavFinished{received.op_id, core::NavResult::CANCELED, ""};
    case ActionStatus::UNKNOWN:
      break;
  }
  // 没有列出的取值也会走到这里：驱动原样转换，不保证是上面四种之一。
  return core::NavFinished{
    received.op_id, ILLEGAL_NAV_RESULT,
    "外壳：导航动作的外层状态不是终结状态，原值 " +
    std::to_string(static_cast<int>(received.status))};
}

std::optional<core::StationFinished> translate_station_result(
  const StationResultReceived & received)
{
  if (received.status != ActionStatus::SUCCEEDED || !received.has_result) {
    return std::nullopt;
  }
  return core::StationFinished{
    received.op_id, static_cast<core::StationResultCode>(received.code), received.detail};
}

std::string describe_contract_violation(const StationResultReceived & received)
{
  std::string text =
    "装卸结果不符合契约：动作外层状态 " + std::to_string(static_cast<int>(received.status));
  if (!received.has_result) {
    return text + "，没有结果体";
  }
  return text + "，结果体 code " + std::to_string(static_cast<int>(received.code)) +
         "，detail“" + received.detail + "”";
}

}  // namespace server
}  // namespace wcs
