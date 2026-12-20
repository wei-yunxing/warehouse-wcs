// SystemStatus 的内容，以及什么时候要再发布一次（05 第 1.3 节）。只生成内容，不发布。

#ifndef WCS_SERVER__SYSTEM_STATUS_HPP_
#define WCS_SERVER__SYSTEM_STATUS_HPP_

#include <cstdint>
#include <optional>
#include <string>

#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/stop_state.hpp"

namespace wcs
{
namespace server
{

/// 运行和停止信息，字段与 05 SystemStatus 相同。
struct SystemStatus
{
  std::string run_id;
  bool is_stopped = false;
  bool is_shutting_down = false;
  std::string stop_reason;           // “触发条件：具体原因”，没有停止时为空
  std::string stop_trigger;          // 输入、步骤和能核实的订单号、操作号，没有停止时为空
  std::uint64_t stop_event_seq = 0;  // 0 表示还没有分配，不能据此判断是否停止
};

/// 记住上一次给出的内容，只在有变化时要求再发布。
class SystemStatusFeed
{
public:
  /// @param run_id 本次运行的运行编号
  explicit SystemStatusFeed(const std::string & run_id);

  /// 取得要发布的内容。启动时调用一次，之后每次处理完一个输入、每次生成事件之后都调用。
  ///
  /// 停止受理立即生效，不等停止受理报警分到 seq：这时先给出 seq 为 0 的内容，
  /// 分到之后再给出一次。
  ///
  /// @return 第一次调用，或任一字段有变化时返回内容；没有变化时返回 std::nullopt
  std::optional<SystemStatus> update(
    const StopState & stop_state, const OrderEventStream & events);

private:
  std::string run_id_;
  std::optional<SystemStatus> last_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__SYSTEM_STATUS_HPP_
