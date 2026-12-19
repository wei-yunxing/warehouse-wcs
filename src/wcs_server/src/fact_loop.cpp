// 清队列的实现。

#include "wcs_server/fact_loop.hpp"

#include <functional>
#include <optional>

namespace wcs
{
namespace server
{

FactLoop::FactLoop(
  FactQueue & queue,
  const std::function<void(const ShellFact &)> & handle_fact,
  const std::function<bool()> & is_shutdown_requested)
: queue_(queue),
  handle_fact_(handle_fact),
  is_shutdown_requested_(is_shutdown_requested)
{
}

DrainResult FactLoop::drain()
{
  // 不按进入时的条数处理：已排队的拒绝要在取消超时之前生效，它引出的代投失败也一样，
  // 否则会先按 T24 隔离车辆，随后又按 V04 解除，多一次误报警。
  while (!is_shutdown_requested_()) {
    const std::optional<ShellFact> fact = queue_.take_next();
    if (!fact.has_value()) {
      return DrainResult::QUEUE_EMPTY;
    }
    handle_fact_(fact.value());
  }
  return DrainResult::SHUTDOWN_REQUESTED;
}

bool FactLoop::drain_then_run(const std::function<void()> & handle_own)
{
  // 返回 QUEUE_EMPTY 时刚查过关闭标志，这里不用再查一次。
  if (drain() == DrainResult::SHUTDOWN_REQUESTED) {
    return false;
  }
  handle_own();
  return true;
}

}  // namespace server
}  // namespace wcs
