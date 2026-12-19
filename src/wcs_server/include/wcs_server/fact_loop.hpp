// 按顺序清空待处理队列（03 第 7 节“外壳的处理顺序”）。

#ifndef WCS_SERVER__FACT_LOOP_HPP_
#define WCS_SERVER__FACT_LOOP_HPP_

#include <functional>

#include "wcs_server/fact_queue.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

/// 清队列停下来的原因。
enum class DrainResult
{
  QUEUE_EMPTY,        // 队列已经清空
  SHUTDOWN_REQUESTED  // 看到关闭请求，没有处理的事实留在队列中
};

/// 从队列中逐条取出事实，交给处理函数。
///
/// 处理函数可以往队列里放新事实，但不能再调用本类的函数：
/// 那样会在一个事实处理到一半时去处理下一个，破坏串行处理。
class FactLoop
{
public:
  /// @param queue 待处理队列，由调用方持有，必须比本对象活得更久
  /// @param handle_fact 处理一个事实
  /// @param is_shutdown_requested 查询关闭标志
  FactLoop(
    FactQueue & queue,
    const std::function<void(const ShellFact &)> & handle_fact,
    const std::function<bool()> & is_shutdown_requested);

  /// 一直处理到队列为空，包括处理期间新放入的事实。
  ///
  /// 取每个事实之前先查关闭标志（04 第 4.7 节）。
  /// 处理函数抛出的异常原样传给调用方，这时抛出异常的事实已经取出，其余的留在队列中。
  DrainResult drain();

  /// 先清空队列，再执行服务或定时器回调自己的处理。
  ///
  /// 自己的处理产生的新事实留在队列中，由执行器的下一次调度处理，
  /// 这样服务的应答反映的是本次处理之后的状态，不混入后续事实的影响。
  ///
  /// @return 是否执行了 handle_own；看到关闭请求时不执行，返回 false
  bool drain_then_run(const std::function<void()> & handle_own);

private:
  FactQueue & queue_;
  std::function<void(const ShellFact &)> handle_fact_;
  std::function<bool()> is_shutdown_requested_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__FACT_LOOP_HPP_
