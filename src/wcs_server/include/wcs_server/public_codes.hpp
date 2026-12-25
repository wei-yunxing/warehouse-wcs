// 内核取值与对外取值的对照（05 第 1.3 节）。
//
// 每张表都逐个列出，不从枚举序号或说明文字推导：内核改名时，对外的取值不能跟着变。

#ifndef WCS_SERVER__PUBLIC_CODES_HPP_
#define WCS_SERVER__PUBLIC_CODES_HPP_

#include <cstdint>
#include <optional>
#include <string_view>

#include "wcs_core/enums.hpp"
#include "wcs_core/handle_result.hpp"

namespace wcs
{
namespace server
{

/// 操作员陈述的货物位置，数值与 05 ResolveOrder 的 CARGO_* 相同。
enum class CargoInput : std::uint8_t
{
  AT_SOURCE = 1,
  ON_AMR = 2,
  AT_DEST = 3
};

/// 内核应答原因对应的 reason_code（05 第 1.3 节代码表）。
///
/// @return 代码；没有对外代码时返回 std::nullopt：INTERNAL_ERROR（程序自身错误的原因
///   不出现在对外代码中），以及没有定义的取值
std::optional<std::string_view> public_reason_code(core::ReplyReason reason);

/// 订单状态的对外名称，例如 "NEEDS_RECONCILIATION"。
/// @return 名称；不是合法取值时返回 std::nullopt
std::optional<std::string_view> order_state_name(core::OrderState state);

/// 车辆状态的对外名称，例如 "QUARANTINED"。
/// @return 名称；不是合法取值时返回 std::nullopt
std::optional<std::string_view> vehicle_state_name(core::VehicleState state);

/// 货物位置的对外名称，例如 "SOURCE"。
/// @return 名称；不是合法取值时返回 std::nullopt
std::optional<std::string_view> cargo_location_name(core::CargoLocation location);

/// 操作状态的对外名称，例如 "ISSUED"。
/// @return 名称；不是合法取值时返回 std::nullopt
std::optional<std::string_view> operation_status_name(core::OperationStatus status);

/// 把 ResolveOrder 请求中的货物位置换成内核取值。
/// 0 和其他没有定义的值都得到 UNKNOWN，由内核按“未说明货物位置”拒绝（T26）。
core::CargoLocation to_cargo_location(std::uint8_t input);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__PUBLIC_CODES_HPP_
