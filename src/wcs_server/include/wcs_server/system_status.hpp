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

/// 记住上一次给出的内容和它有没有发布成功：有变化时要求再发布，
/// 没有发布成功的，由每轮设备轮询结束时补发（04 第 4.6 节“对外输出出错”）。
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
  /// 没有发布成功的内容不由这里再次给出：否则通信库持续报错时，每处理一个输入就要重试一次。
  ///
  /// @return 第一次调用，或任一字段与上一次给出的不同时返回内容；没有变化时返回 std::nullopt
  std::optional<SystemStatus> update(
    const StopState & stop_state, const OrderEventStream & events);

  /// 取得要补发的内容。每轮设备轮询结束时调用一次。
  ///
  /// @return 上一次给出的还没有发布成功时，返回当时的最新内容（不是上一次的旧内容）；
  ///   已经发布成功，或还没有给出过内容时返回 std::nullopt
  std::optional<SystemStatus> take_unpublished(
    const StopState & stop_state, const OrderEventStream & events);

  /// 记下一次发布的结果。每发布一次之后调用，只有最后一次的结果算数：
  /// 订阅端只保留最后收到的一条，先失败后成功时它已经是新内容，先成功后失败时仍是旧内容。
  void note_result(bool is_published);

private:
  /// 按当时的停止状态和事件流生成内容。
  SystemStatus make_status(const StopState & stop_state, const OrderEventStream & events) const;

  std::string run_id_;
  std::optional<SystemStatus> last_;  // 上一次给出的内容，不论有没有发布成功
  bool is_published_ = false;         // last_ 是否已经发布成功
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__SYSTEM_STATUS_HPP_
