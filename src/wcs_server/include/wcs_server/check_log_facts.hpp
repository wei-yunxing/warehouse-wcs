// 核实清单中的“事实内容”：把一个内核事件或一个外壳事实写成固定的一组字段（06 第 7.4 节）。
// 只决定写什么：属于清单的哪一类、何时写出，由调用方决定。

#ifndef WCS_SERVER__CHECK_LOG_FACTS_HPP_
#define WCS_SERVER__CHECK_LOG_FACTS_HPP_

#include <string>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

/// 一个事件或事实的事实内容。
struct FactFields
{
  // 全部 16 个字段，次序固定；事件或事实没有带的写 null，空串照样是空串
  std::vector<RecordField> fields;
  // 取值已损坏、因此写成 null 的字段名
  std::vector<std::string> unavailable;
};

/// 一个内核事件的事实内容，name 是事件类型名。
FactFields make_event_fields(const core::Event & event);

/// 一个外壳事实的事实内容。其中的内核事件与 make_event_fields 写法相同。
FactFields make_fact_fields(const ShellFact & fact);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__CHECK_LOG_FACTS_HPP_
