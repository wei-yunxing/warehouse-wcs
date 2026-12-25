// 由处理报告生成要发布的 OrderEvent，并分配 seq（05 第 1.3 节，03 第 7 节）。
// 只生成内容，不发布；发布时间 stamp 由节点在发布时填。

#ifndef WCS_SERVER__ORDER_EVENT_STREAM_HPP_
#define WCS_SERVER__ORDER_EVENT_STREAM_HPP_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/handle_result.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"

namespace wcs
{
namespace server
{

/// 事件种类，数值与 05 OrderEvent 的 KIND_* 相同。
enum class OrderEventKind : std::uint8_t
{
  STATE_CHANGE = 1,  // 订单状态变化
  RECORD = 2,        // 不改变订单状态的事件记录
  ALARM = 3,         // 报警
  SYSTEM = 4         // 系统通知：提出正常关闭
};

/// 一条事件，字段与 05 OrderEvent 相同，只缺 stamp。没有内容的字段为空串。
struct OrderEvent
{
  std::string run_id;
  std::uint64_t seq = 0;
  OrderEventKind kind = OrderEventKind::RECORD;
  std::string order_id;
  std::string from_state;
  std::string to_state;
  std::string trigger;
  std::string trigger_op_id;
  std::string reason;
  bool is_stop_triggering_batch = false;
};

/// 一次处理之后要发布的事件和要写的日志。
struct EventBatch
{
  std::vector<OrderEvent> events;  // 按 seq 递增，逐条发布
  std::vector<WriteLog> logs;      // 被关闭拦截、只写日志的内容，以及不合法的订单状态
};

/// 把一条内核事件记录写成对外的事件。只填内容，run_id、seq 和停止标记保持默认值。
///
/// @param logs 订单状态不是合法取值时追加一条警告，状态写成 "INVALID_<原值>"
OrderEvent make_record_event(const core::EventRecord & record, std::vector<WriteLog> & logs);

/// 一次运行的事件流。全部种类共用一个从 1 起连续递增的 seq。
class OrderEventStream
{
public:
  /// @param run_id 本次运行的运行编号，写进每一条事件
  explicit OrderEventStream(const std::string & run_id);

  /// 处理完一个输入之后调用一次，按处理的先后顺序。
  ///
  /// 顺序为：内核记录、内核报警、外壳报警和关闭通知（后两种按发生顺序）。
  /// 被正常关闭拦截的一批，内核记录和内核报警只写日志，不占用 seq。
  EventBatch take(const ProcessingReport & report);

  /// 看到关闭请求，但没有对应的处理报告时调用（例如清队列之前）。
  /// @return 第一次看到时返回关闭通知；已经通知过时返回 std::nullopt
  std::optional<OrderEvent> note_shutdown();

  /// 是否已经看到过关闭请求。
  bool is_shutdown_noted() const;

  /// 停止受理报警的 seq；还没有分配时为 0，不能据此判断是否已经停止。
  std::uint64_t stop_event_seq() const;

private:
  /// 填写运行编号和下一个 seq。只对确实要发布的事件调用。
  void assign_seq(OrderEvent & event);

  /// 还没有通知过时，把关闭通知接在 batch 的末尾。
  void append_notice(EventBatch & batch);

  std::string run_id_;
  std::uint64_t last_seq_ = 0;
  std::uint64_t stop_event_seq_ = 0;
  bool is_shutdown_noted_ = false;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__ORDER_EVENT_STREAM_HPP_
