// 编排节点的实现。

#include "wcs_server/wcs_server_node.hpp"

#include <functional>
#include <map>
#include <memory>
#include <string>

#include "rclcpp/rclcpp.hpp"

#include "wcs_core/events.hpp"
#include "wcs_server/output_publisher.hpp"
#include "wcs_server/ros_messages.hpp"
#include "wcs_server/service_reply.hpp"
#include "wcs_server/status_view.hpp"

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

/// 返回发送一个应答的调用，里面只有 send_response 这一次通信库调用。
///
/// 应答按值传入，捕获的副本才能修改：send_response 要求非 const 引用，
/// 参数若是 const 引用，捕获到的副本仍是 const，编译不过。
template<typename ServiceT>
CommCall make_send_call(
  rclcpp::Service<ServiceT> & service, const std::shared_ptr<rmw_request_id_t> & header,
  typename ServiceT::Response response)
{
  return [&service, header, response]() mutable {service.send_response(*header, response);};
}

}  // namespace

WcsServerNode::WcsServerNode(
  const NodeSettings & settings, KernelGateway & kernel,
  const std::map<std::string, core::Station> & stations, CheckRecorder & recorder,
  const std::function<bool()> & is_shutdown_requested, const rclcpp::NodeOptions & options)
: rclcpp::Node("wcs_server", options),
  device_poll_period_(settings.device_poll_period),
  is_shutdown_requested_(is_shutdown_requested),
  context_(get_node_base_interface()->get_context()),
  sink_(recorder, queue_, [this](const WriteLog & log) {write_log(log);}),
  topics_(*this),
  amr_driver_(
    *this, settings.devices, sink_, [this](const WriteLog & log) {write_log(log);}),
  station_driver_(
    *this, settings.devices, sink_, [this](const WriteLog & log) {write_log(log);}),
  timer_port_(
    *this, [this](const core::TimerFired & fired) {shell_.handle_timer_expired(fired);}),
  response_timer_port_(
    *this, settings.goal_response_timeout,
    [this](const std::string & op_id) {shell_.handle_response_timeout(op_id);}),
  shell_(
    settings.run_id, settings.devices.amr_ids,
    ShellPorts{
      kernel, stations, amr_driver_, station_driver_, timer_port_, response_timer_port_,
      topics_, queue_, recorder, sink_},
    ShellHooks{
      is_shutdown_requested_,
      // 查节点自己的上下文，不用 rclcpp::ok()：它查的是全局默认的那一个。
      [this]() {return context_->is_valid();},
      [this](const WriteLog & log) {write_log(log);}})
{
  create_command_services();
  create_query_services();
}

void WcsServerNode::start_polling()
{
  // create_wall_timer 用单调时钟，不受仿真时间影响（04 第 4.5 节）。
  poll_timer_ = create_wall_timer(device_poll_period_, [this]() {shell_.run_poll_round();});
}

void WcsServerNode::publish_initial_status()
{
  shell_.publish_initial_status();
}

bool WcsServerNode::run_between_callbacks()
{
  return shell_.run_between_callbacks();
}

// ---------- 服务 ----------
//
// 六个回调都只带请求头和请求。这种形式 rclcpp 不自动应答，由返回的调用自己发送；
// 不调用就是没有应答。这样发送中的异常落在 OutputPublisher 里，应答生成失败时也能做到
// 不给出应答（04 第 4.6 节“对外输出出错”）。
//
// 两个参数按值接收 shared_ptr：rclcpp 按参数类型是否完全相同来判断是哪一种回调
// （any_service_callback.hpp），写成引用就认不出来。

void WcsServerNode::create_command_services()
{
  submit_order_ = create_service<SubmitOrder>(
    "/wcs/submit_order",
    [this](
      const std::shared_ptr<rmw_request_id_t> header,
      const std::shared_ptr<SubmitOrder::Request> request) {
      shell_.submit_order(
        make_submit_event(*request), [this, &header](const SubmitReply & reply) {
          return make_send_call<SubmitOrder>(*submit_order_, header, make_submit_response(reply));
        });
    });
  cancel_order_ = create_service<CancelOrder>(
    "/wcs/cancel_order",
    [this](
      const std::shared_ptr<rmw_request_id_t> header,
      const std::shared_ptr<CancelOrder::Request> request) {
      shell_.cancel_order(
        make_cancel_event(*request), [this, &header](const ServiceReply & reply) {
          return make_send_call<CancelOrder>(*cancel_order_, header, make_cancel_response(reply));
        });
    });
  resolve_order_ = create_service<ResolveOrder>(
    "/wcs/resolve_order",
    [this](
      const std::shared_ptr<rmw_request_id_t> header,
      const std::shared_ptr<ResolveOrder::Request> request) {
      shell_.resolve_order(
        make_resolve_event(*request), [this, &header](const ResolveReply & reply) {
          return make_send_call<ResolveOrder>(
            *resolve_order_, header, make_resolve_response(reply));
        });
    });
  release_amr_ = create_service<ReleaseAmr>(
    "/wcs/release_amr",
    [this](
      const std::shared_ptr<rmw_request_id_t> header,
      const std::shared_ptr<ReleaseAmr::Request> request) {
      shell_.release_amr(
        make_release_event(*request), [this, &header](const ServiceReply & reply) {
          return make_send_call<ReleaseAmr>(*release_amr_, header, make_release_response(reply));
        });
    });
}

void WcsServerNode::create_query_services()
{
  get_order_ = create_service<GetOrder>(
    "/wcs/get_order",
    [this](
      const std::shared_ptr<rmw_request_id_t> header,
      const std::shared_ptr<GetOrder::Request> request) {
      shell_.get_order(
        request->order_id, [this, &header](const OrderView & view) {
          return make_send_call<GetOrder>(*get_order_, header, make_order_response(view));
        });
    });
  get_amr_ = create_service<GetAmr>(
    "/wcs/get_amr",
    [this](
      const std::shared_ptr<rmw_request_id_t> header,
      const std::shared_ptr<GetAmr::Request> request) {
      shell_.get_amr(
        request->amr_id, [this, &header](const AmrView & view) {
          return make_send_call<GetAmr>(*get_amr_, header, make_amr_response(view));
        });
    });
}

// ---------- 日志 ----------

void write_run_log(const rclcpp::Logger & logger, const WriteLog & log)
{
  // 文字作为参数传入，不当格式串：设备说明等外部内容里可能有百分号。
  switch (log.level) {
    case LogLevel::INFO:
      RCLCPP_INFO(logger, "%s", log.text.c_str());
      break;
    case LogLevel::WARNING:
      RCLCPP_WARN(logger, "%s", log.text.c_str());
      break;
    case LogLevel::ERROR:
      RCLCPP_ERROR(logger, "%s", log.text.c_str());
      break;
  }
}

void WcsServerNode::write_log(const WriteLog & log) const
{
  write_run_log(get_logger(), log);
}

}  // namespace server
}  // namespace wcs
