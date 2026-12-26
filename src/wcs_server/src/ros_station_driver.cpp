// 工作站驱动的实现。

#include "wcs_server/ros_station_driver.hpp"

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>

#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "wcs_interfaces/action/station_operation.hpp"

#include "wcs_core/enums.hpp"
#include "wcs_server/comm_call.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

namespace
{

using core::StationResultCode;
using wcs_interfaces::action::StationOperation;

// 内核不包含 ROS 头文件，结果码各写了一份；在这里核对，接口改了数值就编译不过。
static_assert(
  static_cast<int>(StationResultCode::SUCCEEDED) == StationOperation::Result::SUCCEEDED);
static_assert(
  static_cast<int>(StationResultCode::REJECTED) == StationOperation::Result::REJECTED);
static_assert(static_cast<int>(StationResultCode::FAILED) == StationOperation::Result::FAILED);
static_assert(static_cast<int>(StationResultCode::FAULT) == StationOperation::Result::FAULT);

/// 内核的操作类型转成接口中的取值。两边的数值不同，不能直接转换。
/// @throws std::logic_error 不是装货或卸货；整批预检已经保证不会出现
std::uint8_t get_message_op_type(const StationGoal & goal)
{
  // 不写 default：以后增加操作类型时，编译器会提醒这里漏了。
  switch (goal.op_type) {
    case core::OpType::LOAD:
      return StationOperation::Goal::LOAD;
    case core::OpType::UNLOAD:
      return StationOperation::Goal::UNLOAD;
    case core::OpType::NAV_SOURCE:
    case core::OpType::NAV_DEST:
      break;
  }
  throw std::logic_error("装卸目标的操作类型不是装货或卸货: " + goal.op_id);
}

StationOperation::Goal make_goal_message(const StationGoal & goal)
{
  StationOperation::Goal message;
  message.op_id = goal.op_id;
  message.order_id = goal.order_id;
  message.op_type = get_message_op_type(goal);
  message.cargo_id = goal.cargo_id;
  message.amr_id = goal.amr_id;
  message.run_id = goal.run_id;
  return message;
}

}  // namespace

RosStationDriver::RosStationDriver(
  rclcpp::Node & node, const DeviceConfig & config, DeviceFactSink & sink,
  const std::function<void(const WriteLog &)> & write_log)
: sink_(sink),
  write_log_(write_log),
  context_(node.get_node_base_interface()->get_context())
{
  for (const StationConfig & station : config.stations) {
    clients_[station.id] = rclcpp_action::create_client<StationOperation>(
      &node, "/stations/" + station.id + "/operate");
  }
}

bool RosStationDriver::has_device(const std::string & station_id) const
{
  return clients_.count(station_id) > 0;
}

ServerCheck RosStationDriver::check_server(const std::string & station_id)
{
  const StationClient & client = get_client(station_id);
  return run_server_check(
    [&client]() {return client.action_server_is_ready();},
    "检查工作站 " + station_id + " 的动作服务器", write_log_);
}

SendCall RosStationDriver::send_op(const StationGoal & goal)
{
  StationClient & client = get_client(goal.station_id);
  const StationOperation::Goal message = make_goal_message(goal);

  // 应答和结果里没有操作号，由回调记住。
  // 回调的内容都在 run_callback 中执行：受理回调抛出异常，客户端就不会再请求结果。
  StationClient::SendGoalOptions options;
  options.goal_response_callback =
    [this, op_id = goal.op_id](const StationGoalHandle::SharedPtr & handle) {
      // 目标被拒绝时，客户端给的是空指针。
      sink_.run_callback(
        CallbackKind::GOAL_RESPONSE, op_id,
        [&]() {handle_goal_response(op_id, handle != nullptr);});
    };
  options.result_callback =
    [this, op_id = goal.op_id](const StationGoalHandle::WrappedResult & result) {
      sink_.run_callback(
        CallbackKind::STATION_RESULT, op_id, [&]() {handle_result(op_id, result);});
    };

  return run_send_call(
    [&client, &message, &options]() {client.async_send_goal(message, options);},
    [this]() {return context_->is_valid();},
    "向工作站 " + goal.station_id + " 发送装卸目标（操作 " + goal.op_id + "）", write_log_);
}

RosStationDriver::StationClient & RosStationDriver::get_client(
  const std::string & station_id) const
{
  const auto found = clients_.find(station_id);
  if (found == clients_.end()) {
    throw std::logic_error("设备配置中没有这个工作站: " + station_id);
  }
  return *found->second;
}

void RosStationDriver::handle_goal_response(const std::string & op_id, bool is_accepted)
{
  if (is_accepted) {
    sink_.report(GoalAccepted{op_id});
  } else {
    sink_.report(GoalRejected{op_id});
  }
}

void RosStationDriver::handle_result(
  const std::string & op_id, const StationGoalHandle::WrappedResult & result)
{
  // 全部原样上报，不看外层状态，也不看结果码是否合法：判断由外壳做，核实时以原始内容为准。
  StationResultReceived received;
  received.op_id = op_id;
  received.status = static_cast<ActionStatus>(result.code);
  if (result.result != nullptr) {
    received.has_result = true;
    received.code = result.result->code;
    received.detail = result.result->detail;
  }
  sink_.report(received);
}

}  // namespace server
}  // namespace wcs
