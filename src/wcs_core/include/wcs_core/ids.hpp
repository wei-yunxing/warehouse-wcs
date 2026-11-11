// 订单号和操作号的生成（04 第 1.1 节）。
// 序号由调用者管理（订单序号、Order::next_op_seq）；这里只负责把序号拼成规定的格式。

#ifndef WCS_CORE__IDS_HPP_
#define WCS_CORE__IDS_HPP_

#include <optional>
#include <string>

#include "wcs_core/enums.hpp"

namespace wcs
{
namespace core
{

/// 订单序号的最大值：订单号只有 6 位数字，更大的序号放不下。
constexpr int MAX_ORDER_SEQ = 999999;

/// 生成订单号：`ORD-` 加 6 位补零序号，例如 1 -> "ORD-000001"。
/// @param order_seq 订单序号，范围 1 到 MAX_ORDER_SEQ
/// @return 订单号；序号超出范围时返回空
std::optional<std::string> make_order_id(int order_seq);

/// 生成操作号：`订单号-订单内操作序号-操作类型`，例如 "ORD-000001-03-LOAD"。
/// 操作序号至少 2 位，补零；超过 99 时位数自然增加（"100"），不截断。
/// @param order_id 订单号，必须是 `ORD-` 加恰好 6 位数字
/// @param op_seq   订单内操作序号，从 1 开始
/// @param type     操作类型
/// @return 操作号；订单号格式不对、序号小于 1、操作类型不是合法枚举值时返回空
std::optional<std::string> make_op_id(
  const std::string & order_id, int op_seq, OpType type);

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__IDS_HPP_
