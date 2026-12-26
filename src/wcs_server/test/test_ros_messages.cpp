// ROS 消息与外壳类型转换的测试（05 第 1.3 节）。不收发消息。
//
// 同一个对象里各字段的值互不相同，相邻的布尔值取相反的值：填反或漏填时断言会失败。
// 期望的数值照 05 直接写出，不从枚举推导。

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "rclcpp/time.hpp"

#include "wcs_server/ros_messages.hpp"

using wcs::core::CargoLocation;
using wcs::server::AmrView;
using wcs::server::DeviceState;
using wcs::server::DeviceStatusView;
using wcs::server::make_amr_response;
using wcs::server::make_cancel_event;
using wcs::server::make_cancel_response;
using wcs::server::make_device_status_message;
using wcs::server::make_order_event_message;
using wcs::server::make_order_response;
using wcs::server::make_release_event;
using wcs::server::make_release_response;
using wcs::server::make_resolve_event;
using wcs::server::make_resolve_response;
using wcs::server::make_submit_event;
using wcs::server::make_submit_response;
using wcs::server::make_system_status_message;
using wcs::server::OrderEvent;
using wcs::server::OrderEventKind;
using wcs::server::OrderView;
using wcs::server::ReplyOutcome;
using wcs::server::ResolveReply;
using wcs::server::ServiceReply;
using wcs::server::SubmitReply;
using wcs::server::SystemStatus;
using wcs_interfaces::srv::CancelOrder;
using wcs_interfaces::srv::ReleaseAmr;
using wcs_interfaces::srv::ResolveOrder;
using wcs_interfaces::srv::SubmitOrder;

namespace
{

/// 一份应答和它的 outcome 应当写成的数值。
struct ReplyCase
{
  ServiceReply reply;
  std::uint8_t outcome_number;
};

/// 三种 outcome 各一份。
std::vector<ReplyCase> make_reply_cases()
{
  return {
    {{ReplyOutcome::PROCESSED, true, "NONE", "已接受"}, 1},
    {{ReplyOutcome::NOT_PROCESSED, false, "SYSTEM_STOPPED", "系统已停止受理"}, 2},
    {{ReplyOutcome::UNCERTAIN, false, "STOPPED_DURING_PROCESSING", "结果不确定"}, 3}};
}

template<typename Response>
void expect_common_fields(const Response & response, const ReplyCase & expected)
{
  EXPECT_EQ(response.outcome, expected.outcome_number);
  EXPECT_EQ(response.accepted, expected.reply.accepted);
  EXPECT_EQ(response.reason_code, expected.reply.reason_code);
  EXPECT_EQ(response.reason, expected.reply.reason);
}

ResolveOrder::Request make_resolve_request(std::uint8_t cargo_location)
{
  ResolveOrder::Request request;
  request.order_id = "O-1";
  request.active_op_id = "O-1/2";
  request.cargo_location = cargo_location;
  request.note = "现场已核实";
  return request;
}

}  // namespace

TEST(RequestConversion, SubmitOrder_CopiesEveryField)
{
  SubmitOrder::Request request;
  request.client_request_id = "request-1";
  request.source_station = "station-in";
  request.dest_station = "station-out";
  request.cargo_id = "cargo-1";

  const auto event = make_submit_event(request);

  EXPECT_EQ(event.client_request_id, "request-1");
  EXPECT_EQ(event.source_station, "station-in");
  EXPECT_EQ(event.dest_station, "station-out");
  EXPECT_EQ(event.cargo_id, "cargo-1");
}

TEST(RequestConversion, SubmitOrder_KeepsChineseEmptyAndSpaces)
{
  SubmitOrder::Request request;
  request.client_request_id = "";
  request.source_station = " 取货站 ";
  request.dest_station = "";
  request.cargo_id = "货物甲";

  const auto event = make_submit_event(request);

  EXPECT_EQ(event.client_request_id, "");
  EXPECT_EQ(event.source_station, " 取货站 ");
  EXPECT_EQ(event.dest_station, "");
  EXPECT_EQ(event.cargo_id, "货物甲");
}

TEST(RequestConversion, CancelOrder_CopiesOrderId)
{
  CancelOrder::Request request;
  request.order_id = "O-7";
  EXPECT_EQ(make_cancel_event(request).order_id, "O-7");

  request.order_id = "";
  EXPECT_EQ(make_cancel_event(request).order_id, "");
}

TEST(RequestConversion, ResolveOrder_DeviceStoppedWithoutAbort_CopiesEveryField)
{
  ResolveOrder::Request request = make_resolve_request(2);
  request.device_stopped = true;
  request.abort = false;

  const auto event = make_resolve_event(request);

  EXPECT_EQ(event.order_id, "O-1");
  EXPECT_EQ(event.active_op_id, "O-1/2");
  EXPECT_EQ(event.cargo_location, CargoLocation::AMR);
  EXPECT_TRUE(event.device_stopped);
  EXPECT_FALSE(event.abort);
  EXPECT_EQ(event.note, "现场已核实");
}

TEST(RequestConversion, ResolveOrder_AbortWithoutDeviceStopped_CopiesBothFlags)
{
  ResolveOrder::Request request = make_resolve_request(1);
  request.device_stopped = false;
  request.abort = true;

  const auto event = make_resolve_event(request);

  EXPECT_FALSE(event.device_stopped);
  EXPECT_TRUE(event.abort);
}

TEST(RequestConversion, ResolveOrder_ValidCargoValues_MapToKernelLocation)
{
  EXPECT_EQ(make_resolve_event(make_resolve_request(1)).cargo_location, CargoLocation::SOURCE);
  EXPECT_EQ(make_resolve_event(make_resolve_request(2)).cargo_location, CargoLocation::AMR);
  EXPECT_EQ(make_resolve_event(make_resolve_request(3)).cargo_location, CargoLocation::DEST);
}

// 映射成 UNKNOWN 之后由内核拒绝。
TEST(RequestConversion, T26_InvalidCargoValues_MapToUnknown)
{
  EXPECT_EQ(make_resolve_event(make_resolve_request(0)).cargo_location, CargoLocation::UNKNOWN);
  EXPECT_EQ(make_resolve_event(make_resolve_request(4)).cargo_location, CargoLocation::UNKNOWN);
  EXPECT_EQ(make_resolve_event(make_resolve_request(255)).cargo_location, CargoLocation::UNKNOWN);
}

TEST(RequestConversion, ReleaseAmr_CopiesEveryField)
{
  ReleaseAmr::Request request;
  request.amr_id = "amr-1";
  request.quarantine_op_id = "O-2/1";
  request.note = "车辆已停止";

  const auto event = make_release_event(request);

  EXPECT_EQ(event.amr_id, "amr-1");
  EXPECT_EQ(event.quarantine_op_id, "O-2/1");
  EXPECT_EQ(event.note, "车辆已停止");
}

TEST(ResponseConversion, SubmitOrder_CopiesEveryFieldForEachOutcome)
{
  for (const ReplyCase & expected : make_reply_cases()) {
    SubmitReply reply;
    reply.common = expected.reply;
    reply.order_id = "O-3";

    const auto response = make_submit_response(reply);

    expect_common_fields(response, expected);
    EXPECT_EQ(response.order_id, "O-3");
  }
}

TEST(ResponseConversion, CancelOrder_CopiesCommonFieldsForEachOutcome)
{
  for (const ReplyCase & expected : make_reply_cases()) {
    expect_common_fields(make_cancel_response(expected.reply), expected);
  }
}

TEST(ResponseConversion, ResolveOrder_CopiesEveryFieldForEachOutcome)
{
  for (const ReplyCase & expected : make_reply_cases()) {
    ResolveReply reply;
    reply.common = expected.reply;
    reply.new_state = "TO_DEST";

    const auto response = make_resolve_response(reply);

    expect_common_fields(response, expected);
    EXPECT_EQ(response.new_state, "TO_DEST");
  }
}

TEST(ResponseConversion, ReleaseAmr_CopiesCommonFieldsForEachOutcome)
{
  for (const ReplyCase & expected : make_reply_cases()) {
    expect_common_fields(make_release_response(expected.reply), expected);
  }
}

// 每个字段都精确比对，damages 中的文字不会混进任何一个字段。
TEST(ResponseConversion, GetOrder_CopiesEveryFieldAndOmitsDamages)
{
  OrderView view;
  view.is_found = true;
  view.state = "LOADING";
  view.amr_id = "amr-1";
  view.active_op_id = "O-4/2";
  view.cargo_location = "SOURCE";
  view.last_error = "装货超时";
  view.unavailable_fields = {"state", "amr_id", "cargo_location"};
  view.damages = {"损坏说明"};

  const auto response = make_order_response(view);

  EXPECT_TRUE(response.found);
  EXPECT_EQ(response.state, "LOADING");
  EXPECT_EQ(response.amr_id, "amr-1");
  EXPECT_EQ(response.active_op_id, "O-4/2");
  EXPECT_EQ(response.cargo_location, "SOURCE");
  EXPECT_EQ(response.last_error, "装货超时");
  EXPECT_EQ(
    response.unavailable_fields,
    (std::vector<std::string>{"state", "amr_id", "cargo_location"}));
}

TEST(ResponseConversion, GetOrder_NotFound_AllEmpty)
{
  const auto response = make_order_response(OrderView{});

  EXPECT_FALSE(response.found);
  EXPECT_EQ(response.state, "");
  EXPECT_EQ(response.amr_id, "");
  EXPECT_EQ(response.active_op_id, "");
  EXPECT_EQ(response.cargo_location, "");
  EXPECT_EQ(response.last_error, "");
  EXPECT_TRUE(response.unavailable_fields.empty());
}

TEST(ResponseConversion, GetAmr_CopiesEveryFieldAndOmitsDamages)
{
  AmrView view;
  view.is_found = true;
  view.state = "QUARANTINED";
  view.is_online = true;
  view.is_ready = false;
  view.order_id = "O-5";
  view.quarantine_op_id = "O-5/1";
  view.quarantine_op_send_state = 4;
  view.unavailable_fields = {"state", "order_id"};
  view.damages = {"损坏说明"};

  const auto response = make_amr_response(view);

  EXPECT_TRUE(response.found);
  EXPECT_EQ(response.state, "QUARANTINED");
  EXPECT_TRUE(response.online);
  EXPECT_FALSE(response.ready);
  EXPECT_EQ(response.order_id, "O-5");
  EXPECT_EQ(response.quarantine_op_id, "O-5/1");
  EXPECT_EQ(response.quarantine_op_send_state, 4);
  EXPECT_EQ(response.unavailable_fields, (std::vector<std::string>{"state", "order_id"}));
}

TEST(ResponseConversion, GetAmr_OfflineAndReady_CopiesBothFlags)
{
  AmrView view;
  view.is_found = true;
  view.is_online = false;
  view.is_ready = true;

  const auto response = make_amr_response(view);

  EXPECT_FALSE(response.online);
  EXPECT_TRUE(response.ready);
}

TEST(ResponseConversion, GetAmr_NotFound_AllEmpty)
{
  const auto response = make_amr_response(AmrView{});

  EXPECT_FALSE(response.found);
  EXPECT_EQ(response.state, "");
  EXPECT_FALSE(response.online);
  EXPECT_FALSE(response.ready);
  EXPECT_EQ(response.order_id, "");
  EXPECT_EQ(response.quarantine_op_id, "");
  EXPECT_EQ(response.quarantine_op_send_state, 0);
  EXPECT_TRUE(response.unavailable_fields.empty());
}

TEST(TopicConversion, OrderEvent_CopiesEveryField)
{
  OrderEvent event;
  event.run_id = "run-1";
  event.seq = 4294967301U;  // 2^32 + 5：放不进 32 位
  event.kind = OrderEventKind::STATE_CHANGE;
  event.order_id = "O-6";
  event.from_state = "QUEUED";
  event.to_state = "TO_SOURCE";
  event.trigger = "SchedulePoll";
  event.trigger_op_id = "O-6/1";
  event.reason = "分配成功";
  event.is_stop_triggering_batch = true;

  const auto message =
    make_order_event_message(event, rclcpp::Time(1700000000, 123456789U, RCL_SYSTEM_TIME));

  EXPECT_EQ(message.run_id, "run-1");
  EXPECT_EQ(message.seq, 4294967301U);
  EXPECT_EQ(message.kind, 1);
  EXPECT_EQ(message.order_id, "O-6");
  EXPECT_EQ(message.from_state, "QUEUED");
  EXPECT_EQ(message.to_state, "TO_SOURCE");
  EXPECT_EQ(message.trigger, "SchedulePoll");
  EXPECT_EQ(message.trigger_op_id, "O-6/1");
  EXPECT_EQ(message.reason, "分配成功");
  EXPECT_TRUE(message.stop_triggering_batch);
  EXPECT_EQ(message.stamp.sec, 1700000000);
  EXPECT_EQ(message.stamp.nanosec, 123456789U);
}

TEST(TopicConversion, OrderEvent_EachKind_HasInterfaceNumber)
{
  const std::vector<std::pair<OrderEventKind, std::uint8_t>> table = {
    {OrderEventKind::STATE_CHANGE, 1},
    {OrderEventKind::RECORD, 2},
    {OrderEventKind::ALARM, 3},
    {OrderEventKind::SYSTEM, 4}};
  for (const auto & [kind, number] : table) {
    OrderEvent event;
    event.kind = kind;

    const auto message = make_order_event_message(event, rclcpp::Time(0, 0U, RCL_SYSTEM_TIME));

    EXPECT_EQ(message.kind, number);
    EXPECT_FALSE(message.stop_triggering_batch);
  }
}

TEST(TopicConversion, DeviceStatus_CopiesEveryField)
{
  DeviceStatusView view;
  view.device_id = "amr-1";
  view.protocol = "nav2";
  view.state = DeviceState::BUSY;
  view.is_online = true;
  view.is_ready = false;
  view.current_op_id = "O-8/1";
  view.unavailable_fields = {"state", "current_op_id"};
  view.damages = {"损坏说明"};

  const auto message = make_device_status_message(view);

  EXPECT_EQ(message.device_id, "amr-1");
  EXPECT_EQ(message.protocol, "nav2");
  EXPECT_EQ(message.state, 2);
  EXPECT_TRUE(message.online);
  EXPECT_FALSE(message.ready);
  EXPECT_EQ(message.current_op_id, "O-8/1");
  EXPECT_EQ(message.unavailable_fields, (std::vector<std::string>{"state", "current_op_id"}));
}

TEST(TopicConversion, DeviceStatus_OfflineAndReady_CopiesBothFlags)
{
  DeviceStatusView view;
  view.is_online = false;
  view.is_ready = true;

  const auto message = make_device_status_message(view);

  EXPECT_FALSE(message.online);
  EXPECT_TRUE(message.ready);
}

TEST(TopicConversion, DeviceStatus_EachState_HasInterfaceNumber)
{
  const std::vector<std::pair<DeviceState, std::uint8_t>> table = {
    {DeviceState::NONE, 0},
    {DeviceState::READY, 1},
    {DeviceState::BUSY, 2},
    {DeviceState::ERROR, 3},
    {DeviceState::OFFLINE, 4}};
  for (const auto & [state, number] : table) {
    DeviceStatusView view;
    view.state = state;

    EXPECT_EQ(make_device_status_message(view).state, number);
  }
}

TEST(TopicConversion, SystemStatus_Stopped_CopiesEveryField)
{
  SystemStatus status;
  status.run_id = "run-2";
  status.is_stopped = true;
  status.is_shutting_down = false;
  status.stop_reason = "检查器违反：I2";
  status.stop_trigger = "NavFinished O-9/1";
  status.stop_event_seq = 4294967303U;  // 2^32 + 7

  const auto message = make_system_status_message(status);

  EXPECT_EQ(message.run_id, "run-2");
  EXPECT_TRUE(message.stopped);
  EXPECT_FALSE(message.shutting_down);
  EXPECT_EQ(message.stop_reason, "检查器违反：I2");
  EXPECT_EQ(message.stop_trigger, "NavFinished O-9/1");
  EXPECT_EQ(message.stop_event_seq, 4294967303U);
}

TEST(TopicConversion, SystemStatus_ShuttingDown_CopiesBothFlags)
{
  SystemStatus status;
  status.is_stopped = false;
  status.is_shutting_down = true;

  const auto message = make_system_status_message(status);

  EXPECT_FALSE(message.stopped);
  EXPECT_TRUE(message.shutting_down);
}
