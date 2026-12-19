// 外壳的待处理队列（03 第 7 节“外壳的处理顺序”）。

#ifndef WCS_SERVER__FACT_QUEUE_HPP_
#define WCS_SERVER__FACT_QUEUE_HPP_

#include <deque>
#include <optional>

#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

/// 先进先出的事实队列。只在执行器线程中使用，所以不加锁。
class FactQueue
{
public:
  /// 把事实放到队尾。
  void push(const ShellFact & fact);

  /// 取出最早放入的事实；队列为空时返回 std::nullopt。
  std::optional<ShellFact> take_next();

  /// 队列是否为空。不为空时，外壳据此另行安排一次清队列，不等下一个外部回调。
  bool is_empty() const;

private:
  std::deque<ShellFact> facts_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__FACT_QUEUE_HPP_
