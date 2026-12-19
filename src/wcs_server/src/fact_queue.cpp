// 待处理队列的实现。

#include "wcs_server/fact_queue.hpp"

#include <optional>

namespace wcs
{
namespace server
{

void FactQueue::push(const ShellFact & fact)
{
  facts_.push_back(fact);
}

std::optional<ShellFact> FactQueue::take_next()
{
  if (facts_.empty()) {
    return std::nullopt;
  }
  // 先复制再删除：返回的事实不再属于队列，处理它的过程中可以放心往队列里放新事实。
  const ShellFact fact = facts_.front();
  facts_.pop_front();
  return fact;
}

bool FactQueue::is_empty() const
{
  return facts_.empty();
}

}  // namespace server
}  // namespace wcs
