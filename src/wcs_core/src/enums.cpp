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

}  // namespace core
}  // namespace wcs
