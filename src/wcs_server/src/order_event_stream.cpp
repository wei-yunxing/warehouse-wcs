// 事件流的实现。

#include "wcs_server/order_event_stream.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_server/public_codes.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 订单状态的对外写法。没有状态时为空串。
/// 不合法的状态写出原值，不能留空：from_state 为空、to_state 有值是订单创建（T01）的写法。
std::string write_state(
  const std::optional<core::OrderState> & state, const std::string & order_id,
  std::vector<WriteLog> & logs)
{
  if (!state.has_value()) {
    return "";
  }
  const std::optional<std::string_view> name = order_state_name(state.value());
  if (name.has_value()) {
    return std::string(name.value());
  }
  const std::string value = std::to_string(static_cast<int>(state.value()));
  const std::string text =
    "订单 " + order_id + " 的事件记录中，订单状态不是合法取值，原值 " + value;
  logs.push_back(WriteLog{LogLevel::WARNING, text});
  return "INVALID_" + value;
}

OrderEvent make_record_event(const core::EventRecord & record, std::vector<WriteLog> & logs)
{
  OrderEvent event;
  // 比较内核的原始取值，不比较写出的文字。T01 没有原状态，也算状态变化。
  const bool is_changed =
    record.to_state.has_value() && record.to_state != record.from_state;
  event.kind = is_changed ? OrderEventKind::STATE_CHANGE : OrderEventKind::RECORD;
  event.order_id = record.order_id.value_or("");
  event.from_state = write_state(record.from_state, event.order_id, logs);
  event.to_state = write_state(record.to_state, event.order_id, logs);
  event.trigger = record.trigger;
  event.trigger_op_id = record.trigger_op_id.value_or("");  // I4：只有成功推进才有
  event.reason = record.reason;
  return event;
}

OrderEvent make_kernel_alarm_event(const core::RaiseAlarm & alarm)
{
  OrderEvent event;
  event.kind = OrderEventKind::ALARM;
  event.order_id = alarm.order_id;
  event.trigger = "RaiseAlarm";
  event.reason = alarm.reason;
  return event;
}

/// 外壳报警对外的触发源名称（05 第 1.3 节的固定名称）。
std::string shell_alarm_trigger(ShellAlarmKind kind)
{
  switch (kind) {
    case ShellAlarmKind::GOAL_RESPONSE_PENDING:
      return "GoalResponsePending";
    case ShellAlarmKind::STATION_RESULT_CONTRACT:
      return "StationResultContract";
    case ShellAlarmKind::SYSTEM_STOPPED:
      return "SystemStopped";
  }
  return "INVALID_" + std::to_string(static_cast<int>(kind));
}

OrderEvent make_shell_alarm_event(const RaiseShellAlarm & alarm)
{
  OrderEvent event;
  event.kind = OrderEventKind::ALARM;
  event.order_id = alarm.order_id;
  event.trigger = shell_alarm_trigger(alarm.kind);
  event.trigger_op_id = alarm.op_id;
  event.reason = alarm.reason;
  return event;
}

/// 把没有发布的内核记录或内核报警写成一行日志。
WriteLog describe_held_back(const OrderEvent & event)
{
  std::string text = "系统正在关闭，命令被拦截，以下内容不发布：触发源 " + event.trigger;
  if (!event.order_id.empty()) {
    text += "，订单 " + event.order_id;
  }
  if (!event.to_state.empty()) {
    text += "，状态 " + (event.from_state.empty() ? "（无）" : event.from_state) + " -> " +
      event.to_state;
  }
  if (!event.trigger_op_id.empty()) {
    text += "，操作 " + event.trigger_op_id;
  }
  return WriteLog{LogLevel::WARNING, text + "，原因：" + event.reason};
}

}  // namespace

OrderEventStream::OrderEventStream(const std::string & run_id)
: run_id_(run_id)
{
}

EventBatch OrderEventStream::take(const ProcessingReport & report)
{
  EventBatch batch;
  const bool is_stopping = report.outcome == ProcessingOutcome::STOPPED;

  std::vector<OrderEvent> kernel_events;
  if (report.result.has_value()) {
    // 内核抛出异常时没有结果，不补造记录。
    for (const core::EventRecord & record : report.result.value().changes.events) {
      kernel_events.push_back(make_record_event(record, batch.logs));
    }
  }
  for (const core::RaiseAlarm & alarm : report.kernel_alarms) {
    kernel_events.push_back(make_kernel_alarm_event(alarm));
  }
  for (OrderEvent & event : kernel_events) {
    if (report.outcome == ProcessingOutcome::SHUTDOWN_BLOCKED) {
      batch.logs.push_back(describe_held_back(event));
      continue;
    }
    event.is_stop_triggering_batch = is_stopping;
    assign_seq(event);
    batch.events.push_back(event);
  }

  for (std::size_t index = 0; index < report.shell_alarms.size(); ++index) {
    if (report.shutdown_seen_at == index) {
      append_notice(batch);
    }
    const RaiseShellAlarm & alarm = report.shell_alarms.at(index);
    OrderEvent event = make_shell_alarm_event(alarm);
    event.is_stop_triggering_batch = is_stopping;
    assign_seq(event);
    if (alarm.kind == ShellAlarmKind::SYSTEM_STOPPED) {
      stop_event_seq_ = event.seq;
    }
    batch.events.push_back(event);
  }
  if (report.shutdown_seen_at.has_value()) {
    append_notice(batch);  // 全部外壳报警都在看到关闭之前；上面已经加过时，这里不会重复
  }
  return batch;
}

void OrderEventStream::append_notice(EventBatch & batch)
{
  const std::optional<OrderEvent> notice = note_shutdown();
  if (notice.has_value()) {
    batch.events.push_back(notice.value());
  }
}

std::optional<OrderEvent> OrderEventStream::note_shutdown()
{
  if (is_shutdown_noted_) {
    return std::nullopt;
  }
  is_shutdown_noted_ = true;
  OrderEvent event;  // 停止标记保持为 false，即使与停止受理发生在同一次处理中
  event.kind = OrderEventKind::SYSTEM;
  event.trigger = "ShuttingDown";
  event.reason = "系统正在关闭，不再处理新的请求";
  assign_seq(event);
  return event;
}

bool OrderEventStream::is_shutdown_noted() const
{
  return is_shutdown_noted_;
}

std::uint64_t OrderEventStream::stop_event_seq() const
{
  return stop_event_seq_;
}

void OrderEventStream::assign_seq(OrderEvent & event)
{
  ++last_seq_;
  event.run_id = run_id_;
  event.seq = last_seq_;
}

}  // namespace server
}  // namespace wcs
