// 消息转换的实现。

#include "wcs_server/ros_messages.hpp"

#include <cstdint>

#include "wcs_server/operation_records.hpp"
#include "wcs_server/public_codes.hpp"

namespace wcs
{
namespace server
{

namespace
{

using wcs_interfaces::srv::CancelOrder;
using wcs_interfaces::srv::GetAmr;
using wcs_interfaces::srv::GetOrder;
using wcs_interfaces::srv::ReleaseAmr;
using wcs_interfaces::srv::ResolveOrder;
using wcs_interfaces::srv::SubmitOrder;
using DeviceStatusMessage = wcs_interfaces::msg::DeviceStatus;
using OrderEventMessage = wcs_interfaces::msg::OrderEvent;

// 外壳的枚举不包含 ROS 头文件，数值各写了一份；在这里核对，接口改了数值就编译不过。
// 四个修改类服务各有一份 OUTCOME_*，逐个核对。
static_assert(
  static_cast<int>(ReplyOutcome::PROCESSED) == SubmitOrder::Response::OUTCOME_PROCESSED);
static_assert(
  static_cast<int>(ReplyOutcome::NOT_PROCESSED) == SubmitOrder::Response::OUTCOME_NOT_PROCESSED);
static_assert(
  static_cast<int>(ReplyOutcome::UNCERTAIN) == SubmitOrder::Response::OUTCOME_UNCERTAIN);
static_assert(
  static_cast<int>(ReplyOutcome::PROCESSED) == CancelOrder::Response::OUTCOME_PROCESSED);
static_assert(
  static_cast<int>(ReplyOutcome::NOT_PROCESSED) == CancelOrder::Response::OUTCOME_NOT_PROCESSED);
static_assert(
  static_cast<int>(ReplyOutcome::UNCERTAIN) == CancelOrder::Response::OUTCOME_UNCERTAIN);
static_assert(
  static_cast<int>(ReplyOutcome::PROCESSED) == ResolveOrder::Response::OUTCOME_PROCESSED);
static_assert(
  static_cast<int>(ReplyOutcome::NOT_PROCESSED) == ResolveOrder::Response::OUTCOME_NOT_PROCESSED);
static_assert(
  static_cast<int>(ReplyOutcome::UNCERTAIN) == ResolveOrder::Response::OUTCOME_UNCERTAIN);
static_assert(
  static_cast<int>(ReplyOutcome::PROCESSED) == ReleaseAmr::Response::OUTCOME_PROCESSED);
static_assert(
  static_cast<int>(ReplyOutcome::NOT_PROCESSED) == ReleaseAmr::Response::OUTCOME_NOT_PROCESSED);
static_assert(
  static_cast<int>(ReplyOutcome::UNCERTAIN) == ReleaseAmr::Response::OUTCOME_UNCERTAIN);

static_assert(static_cast<int>(CargoInput::AT_SOURCE) == ResolveOrder::Request::CARGO_AT_SOURCE);
static_assert(static_cast<int>(CargoInput::ON_AMR) == ResolveOrder::Request::CARGO_ON_AMR);
static_assert(static_cast<int>(CargoInput::AT_DEST) == ResolveOrder::Request::CARGO_AT_DEST);

// 0 在外壳中没有对应的枚举值，AmrView 直接用 0 表示不适用或不可用。
static_assert(GetAmr::Response::SEND_STATE_UNSPECIFIED == 0);
static_assert(static_cast<int>(SendStage::NOT_SENT) == GetAmr::Response::SEND_STATE_NOT_SENT);
static_assert(
  static_cast<int>(SendStage::WAITING_ACCEPT) == GetAmr::Response::SEND_STATE_WAITING_ACCEPT);
static_assert(static_cast<int>(SendStage::ACCEPTED) == GetAmr::Response::SEND_STATE_ACCEPTED);
static_assert(static_cast<int>(SendStage::REJECTED) == GetAmr::Response::SEND_STATE_REJECTED);
static_assert(static_cast<int>(SendStage::ENDED) == GetAmr::Response::SEND_STATE_ENDED);

static_assert(
  static_cast<int>(OrderEventKind::STATE_CHANGE) == OrderEventMessage::KIND_STATE_CHANGE);
static_assert(static_cast<int>(OrderEventKind::RECORD) == OrderEventMessage::KIND_RECORD);
static_assert(static_cast<int>(OrderEventKind::ALARM) == OrderEventMessage::KIND_ALARM);
static_assert(static_cast<int>(OrderEventKind::SYSTEM) == OrderEventMessage::KIND_SYSTEM);

static_assert(static_cast<int>(DeviceState::READY) == DeviceStatusMessage::READY);
static_assert(static_cast<int>(DeviceState::BUSY) == DeviceStatusMessage::BUSY);
static_assert(static_cast<int>(DeviceState::ERROR) == DeviceStatusMessage::ERROR);
static_assert(static_cast<int>(DeviceState::OFFLINE) == DeviceStatusMessage::OFFLINE);

/// 四个修改类应答开头的共同字段。四个应答类型没有共同基类，只能用模板。
template<typename Response>
void set_common_fields(const ServiceReply & reply, Response & response)
{
  response.outcome = static_cast<std::uint8_t>(reply.outcome);
  response.accepted = reply.accepted;
  response.reason_code = reply.reason_code;
  response.reason = reply.reason;
}

}  // namespace

core::OrderSubmitted make_submit_event(const SubmitOrder::Request & request)
{
  core::OrderSubmitted event;
  event.client_request_id = request.client_request_id;
  event.source_station = request.source_station;
  event.dest_station = request.dest_station;
  event.cargo_id = request.cargo_id;
  return event;
}

core::CancelRequested make_cancel_event(const CancelOrder::Request & request)
{
  core::CancelRequested event;
  event.order_id = request.order_id;
  return event;
}

core::ResolveRequested make_resolve_event(const ResolveOrder::Request & request)
{
  core::ResolveRequested event;
  event.order_id = request.order_id;
  event.active_op_id = request.active_op_id;
  // 接口和内核的数值不同，不能强转（05 第 1.3 节）。
  event.cargo_location = to_cargo_location(request.cargo_location);
  event.device_stopped = request.device_stopped;
  event.abort = request.abort;
  event.note = request.note;
  return event;
}

core::ReleaseAmrRequested make_release_event(const ReleaseAmr::Request & request)
{
  core::ReleaseAmrRequested event;
  event.amr_id = request.amr_id;
  event.quarantine_op_id = request.quarantine_op_id;
  event.note = request.note;
  return event;
}

SubmitOrder::Response make_submit_response(const SubmitReply & reply)
{
  SubmitOrder::Response response;
  set_common_fields(reply.common, response);
  response.order_id = reply.order_id;
  return response;
}

CancelOrder::Response make_cancel_response(const ServiceReply & reply)
{
  CancelOrder::Response response;
  set_common_fields(reply, response);
  return response;
}

ResolveOrder::Response make_resolve_response(const ResolveReply & reply)
{
  ResolveOrder::Response response;
  set_common_fields(reply.common, response);
  response.new_state = reply.new_state;
  return response;
}

ReleaseAmr::Response make_release_response(const ServiceReply & reply)
{
  ReleaseAmr::Response response;
  set_common_fields(reply, response);
  return response;
}

GetOrder::Response make_order_response(const OrderView & view)
{
  GetOrder::Response response;
  response.found = view.is_found;
  response.state = view.state;
  response.amr_id = view.amr_id;
  response.active_op_id = view.active_op_id;
  response.cargo_location = view.cargo_location;
  response.last_error = view.last_error;
  response.unavailable_fields = view.unavailable_fields;
  return response;
}

GetAmr::Response make_amr_response(const AmrView & view)
{
  GetAmr::Response response;
  response.found = view.is_found;
  response.state = view.state;
  response.online = view.is_online;
  response.ready = view.is_ready;
  response.order_id = view.order_id;
  response.quarantine_op_id = view.quarantine_op_id;
  response.quarantine_op_send_state = view.quarantine_op_send_state;
  response.unavailable_fields = view.unavailable_fields;
  return response;
}

wcs_interfaces::msg::OrderEvent make_order_event_message(
  const OrderEvent & event, const rclcpp::Time & stamp)
{
  OrderEventMessage message;
  message.run_id = event.run_id;
  message.seq = event.seq;
  message.kind = static_cast<std::uint8_t>(event.kind);
  message.order_id = event.order_id;
  message.from_state = event.from_state;
  message.to_state = event.to_state;
  message.trigger = event.trigger;
  message.trigger_op_id = event.trigger_op_id;
  message.reason = event.reason;
  message.stop_triggering_batch = event.is_stop_triggering_batch;
  message.stamp = stamp;
  return message;
}

wcs_interfaces::msg::DeviceStatus make_device_status_message(const DeviceStatusView & view)
{
  DeviceStatusMessage message;
  message.device_id = view.device_id;
  message.protocol = view.protocol;
  message.state = static_cast<std::uint8_t>(view.state);
  message.online = view.is_online;
  message.ready = view.is_ready;
  message.current_op_id = view.current_op_id;
  message.unavailable_fields = view.unavailable_fields;
  return message;
}

wcs_interfaces::msg::SystemStatus make_system_status_message(const SystemStatus & status)
{
  wcs_interfaces::msg::SystemStatus message;
  message.run_id = status.run_id;
  message.stopped = status.is_stopped;
  message.shutting_down = status.is_shutting_down;
  message.stop_reason = status.stop_reason;
  message.stop_trigger = status.stop_trigger;
  message.stop_event_seq = status.stop_event_seq;
  return message;
}

}  // namespace server
}  // namespace wcs
