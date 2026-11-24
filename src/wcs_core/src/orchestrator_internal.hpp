// Orchestrator 的几个实现文件共用的辅助函数和常量的声明。不安装，只在 src/ 内使用。
//
// orchestrator.cpp 按事件类型拆成了多个 .cpp（09 第 2.1 节）。只在一个 .cpp 中使用的辅助函数
// 留在该文件的匿名命名空间；被多个 .cpp 使用的在这里声明，实现只写一份，
// 位置见下面各组的注释。函数的用途和参数说明写在定义处，这里不重复。

#ifndef ORCHESTRATOR_INTERNAL_HPP_
#define ORCHESTRATOR_INTERNAL_HPP_

#include <optional>
#include <string>

#include "wcs_core/enums.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/models.hpp"

namespace wcs
{
namespace core
{

// 以下五个函数的定义在 orchestrator.cpp。

HandleResult make_rejected_result(ReplyReason reason);

HandleResult make_unchanged_order_result(
  const Order & order, const std::string & trigger, bool accepted, ReplyReason reason,
  const std::string & record_reason);

HandleResult make_record_only_result(
  const std::string & trigger, const std::optional<Order> & order, const std::string & reason,
  bool raise_alarm);

std::optional<OpType> retry_op_type_for_state(OrderState state);

bool is_valid_order_state(OrderState state);

// 以下三项的定义在 orchestrator_timer.cpp，与解析编号的函数放在一起。

extern const char CANCEL_TIMER_PREFIX[];
extern const char BACKOFF_TIMER_PREFIX[];

std::string make_timer_id(const char * prefix, const std::string & order_id);

}  // namespace core
}  // namespace wcs

#endif  // ORCHESTRATOR_INTERNAL_HPP_
