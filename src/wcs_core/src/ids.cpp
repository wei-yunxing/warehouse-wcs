// 订单号和操作号的生成，见 ids.hpp。

#include "wcs_core/ids.hpp"

#include <cstddef>
#include <string>
#include <string_view>

namespace wcs
{
namespace core
{

namespace
{

constexpr std::string_view ORDER_ID_PREFIX = "ORD-";
constexpr std::size_t ORDER_SEQ_DIGITS = 6;
constexpr std::size_t OP_SEQ_MIN_DIGITS = 2;

/// 把非负整数写成十进制，不足 min_digits 位时在左边补零。
std::string to_padded_string(int value, std::size_t min_digits)
{
  std::string digits = std::to_string(value);
  if (digits.size() < min_digits) {
    digits.insert(0, min_digits - digits.size(), '0');
  }
  return digits;
}

/// 订单号必须恰好是 "ORD-" 加 6 位数字。逐字符检查，不用正则，方便逐行讲清。
bool is_valid_order_id(const std::string & order_id)
{
  if (order_id.size() != ORDER_ID_PREFIX.size() + ORDER_SEQ_DIGITS) {
    return false;
  }
  if (order_id.compare(0, ORDER_ID_PREFIX.size(), ORDER_ID_PREFIX) != 0) {
    return false;
  }
  for (std::size_t i = ORDER_ID_PREFIX.size(); i < order_id.size(); ++i) {
    if (order_id[i] < '0' || order_id[i] > '9') {
      return false;
    }
  }
  return true;
}

}  // namespace

std::optional<std::string> make_order_id(int order_seq)
{
  // 序号从 1 开始；超过 6 位放不下，拒绝而不是悄悄变宽（04 第 1.1 节只规定了 6 位）。
  if (order_seq < 1 || order_seq > MAX_ORDER_SEQ) {
    return std::nullopt;
  }
  return std::string(ORDER_ID_PREFIX) + to_padded_string(order_seq, ORDER_SEQ_DIGITS);
}

std::optional<std::string> make_op_id(
  const std::string & order_id, int op_seq, OpType type)
{
  if (!is_valid_order_id(order_id)) {
    return std::nullopt;
  }
  // 操作序号从 1 开始，永不回退（04 第 1.1 节）。
  if (op_seq < 1) {
    return std::nullopt;
  }
  const std::optional<std::string_view> type_name = op_type_name(type);
  if (!type_name.has_value()) {
    return std::nullopt;
  }
  // 位数随序号增长而不是截断：各段之间用 "-" 分隔，不同序号永远得到不同的操作号。
  std::string op_id = order_id + "-" + to_padded_string(op_seq, OP_SEQ_MIN_DIGITS) + "-";
  op_id.append(type_name.value());
  return op_id;
}

}  // namespace core
}  // namespace wcs
