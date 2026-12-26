// 系统状态的实现。

#include "wcs_server/system_status.hpp"

#include <optional>
#include <string>

namespace wcs
{
namespace server
{
namespace
{

/// 触发停止的输入、所处步骤和能核实的订单号、操作号。
std::string describe_scene(const StopCause & cause)
{
  std::string text = "输入“" + cause.input + "”，步骤“" + cause.step + "”";
  if (!cause.order_id.empty()) {
    text += "，订单 " + cause.order_id;
  }
  if (!cause.op_id.empty()) {
    text += "，操作 " + cause.op_id;
  }
  return text;
}

bool is_same(const SystemStatus & left, const SystemStatus & right)
{
  return left.run_id == right.run_id && left.is_stopped == right.is_stopped &&
         left.is_shutting_down == right.is_shutting_down &&
         left.stop_reason == right.stop_reason && left.stop_trigger == right.stop_trigger &&
         left.stop_event_seq == right.stop_event_seq;
}

}  // namespace

SystemStatusFeed::SystemStatusFeed(const std::string & run_id)
: run_id_(run_id)
{
}

std::optional<SystemStatus> SystemStatusFeed::update(
  const StopState & stop_state, const OrderEventStream & events)
{
  const SystemStatus status = make_status(stop_state, events);
  if (last_.has_value() && is_same(last_.value(), status)) {
    return std::nullopt;
  }
  last_ = status;
  is_published_ = false;
  return status;
}

std::optional<SystemStatus> SystemStatusFeed::take_unpublished(
  const StopState & stop_state, const OrderEventStream & events)
{
  if (!last_.has_value() || is_published_) {
    return std::nullopt;
  }
  // 记为上一次给出的内容，否则补发之后 update 会把同样的内容再给出一次。
  last_ = make_status(stop_state, events);
  return last_;
}

void SystemStatusFeed::note_result(bool is_published)
{
  is_published_ = is_published;
}

SystemStatus SystemStatusFeed::make_status(
  const StopState & stop_state, const OrderEventStream & events) const
{
  SystemStatus status;
  status.run_id = run_id_;
  status.is_stopped = stop_state.is_stopped();
  status.is_shutting_down = events.is_shutdown_noted();
  if (stop_state.first_cause().has_value()) {
    const StopCause & cause = stop_state.first_cause().value();
    status.stop_reason = describe_cause(cause);
    status.stop_trigger = describe_scene(cause);
  }
  status.stop_event_seq = events.stop_event_seq();
  return status;
}

}  // namespace server
}  // namespace wcs
