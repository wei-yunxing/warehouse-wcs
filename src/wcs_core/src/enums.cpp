// 枚举相关函数的实现，见 enums.hpp。

#include "wcs_core/enums.hpp"

namespace wcs
{
namespace core
{

std::optional<std::string_view> op_type_name(OpType type)
{
  // 不写 default：新增枚举值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (type) {
    case OpType::NAV_SOURCE:
      return "NAV_SOURCE";
    case OpType::LOAD:
      return "LOAD";
    case OpType::NAV_DEST:
      return "NAV_DEST";
    case OpType::UNLOAD:
      return "UNLOAD";
  }
  // 走到这里说明 type 是强转出来的非法值。
  return std::nullopt;
}

bool is_terminal(OrderState state)
{
  // 不写 default：新增订单状态后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (state) {
    case OrderState::COMPLETED:
    case OrderState::FAILED:
    case OrderState::CANCELED:
      return true;
    case OrderState::QUEUED:
    case OrderState::TO_SOURCE:
    case OrderState::LOADING:
    case OrderState::TO_DEST:
    case OrderState::UNLOADING:
    case OrderState::CANCELING:
    case OrderState::NEEDS_RECONCILIATION:
      return false;
  }
  // 走到这里说明 state 是强转出来的非法值，按活动订单处理，理由见头文件。
  return false;
}

}  // namespace core
}  // namespace wcs
