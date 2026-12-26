// Nav2 驱动的实现。

#include "wcs_server/nav2_driver.hpp"

#include <cmath>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>

#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"

#include "wcs_server/comm_call.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

namespace
{

using nav2_msgs::action::NavigateToPose;
using rclcpp_action::GoalStatus;
using CancelResponse = rclcpp_action::Client<NavigateToPose>::CancelResponse;

// 外壳的逻辑不包含 ROS 头文件，常量各写了一份；在这里核对，接口改了数值就编译不过。
static_assert(static_cast<std::int8_t>(ActionStatus::UNKNOWN) == GoalStatus::STATUS_UNKNOWN);
static_assert(static_cast<std::int8_t>(ActionStatus::SUCCEEDED) == GoalStatus::STATUS_SUCCEEDED);
static_assert(static_cast<std::int8_t>(ActionStatus::CANCELED) == GoalStatus::STATUS_CANCELED);
static_assert(static_cast<std::int8_t>(ActionStatus::ABORTED) == GoalStatus::STATUS_ABORTED);
static_assert(static_cast<std::int8_t>(CancelReturnCode::NONE) == CancelResponse::ERROR_NONE);
static_assert(
  static_cast<std::int8_t>(CancelReturnCode::REJECTED) == CancelResponse::ERROR_REJECTED);
static_assert(
  static_cast<std::int8_t>(CancelReturnCode::UNKNOWN_GOAL_ID) ==
  CancelResponse::ERROR_UNKNOWN_GOAL_ID);
static_assert(
  static_cast<std::int8_t>(CancelReturnCode::GOAL_TERMINATED) ==
  CancelResponse::ERROR_GOAL_TERMINATED);

/// 把配置中的位姿填成导航目标，没有写到的字段保持默认值。
/// 时间戳留 0，表示使用最新的坐标变换；行为树留空，表示用 Nav2 的默认行为树。
NavigateToPose::Goal make_goal_message(const StationPose & pose)
{
  NavigateToPose::Goal message;
  message.pose.header.frame_id = "map";
  message.pose.pose.position.x = pose.x;
  message.pose.pose.position.y = pose.y;
  // 只绕竖直轴转 yaw：四元数的 z、w 是半角的正弦和余弦，x、y 为 0。
  message.pose.pose.orientation.z = std::sin(pose.yaw / 2.0);
  message.pose.pose.orientation.w = std::cos(pose.yaw / 2.0);
  return message;
}

}  // namespace

Nav2Driver::Nav2Driver(
  rclcpp::Node & node, const DeviceConfig & config, DeviceFactSink & sink,
  const std::function<void(const WriteLog &)> & write_log)
: sink_(sink),
  write_log_(write_log),
  context_(node.get_node_base_interface()->get_context())
{
  for (const StationConfig & station : config.stations) {
    poses_[station.id] = station.pose;
  }
  for (const std::string & amr_id : config.amr_ids) {
    clients_[amr_id] =
      rclcpp_action::create_client<NavigateToPose>(&node, "/" + amr_id + "/navigate_to_pose");
  }
}

bool Nav2Driver::has_device(const std::string & amr_id) const
{
  return clients_.count(amr_id) > 0;
}

ServerCheck Nav2Driver::check_server(const std::string & amr_id)
{
  const NavClient & client = get_client(amr_id);
  return run_server_check(
    [&client]() {return client.action_server_is_ready();},
    "检查车辆 " + amr_id + " 的导航服务器", write_log_);
}

SendCall Nav2Driver::send_nav(const NavGoal & goal)
{
  NavClient & client = get_client(goal.amr_id);
  const auto pose = poses_.find(goal.target);
  if (pose == poses_.end()) {
    throw std::logic_error("设备配置中没有这个工作站: " + goal.target);
  }
  const NavigateToPose::Goal message = make_goal_message(pose->second);

  // 应答和结果里没有操作号，由回调记住。
  // 回调的内容都在 run_callback 中执行：受理回调抛出异常，客户端就不会再请求结果。
  NavClient::SendGoalOptions options;
  options.goal_response_callback =
    [this, op_id = goal.op_id, amr_id = goal.amr_id](const NavGoalHandle::SharedPtr & handle) {
      sink_.run_callback(
        CallbackKind::GOAL_RESPONSE, op_id,
        [&]() {handle_goal_response(op_id, amr_id, handle);});
    };
  options.result_callback =
    [this, op_id = goal.op_id](const NavGoalHandle::WrappedResult & result) {
      sink_.run_callback(
        CallbackKind::NAV_RESULT, op_id, [&]() {handle_result(op_id, result);});
    };

  return run_send_call(
    [&client, &message, &options]() {client.async_send_goal(message, options);},
    [this]() {return context_->is_valid();},
    "向车辆 " + goal.amr_id + " 发送导航目标（操作 " + goal.op_id + "）", write_log_);
}

SendCall Nav2Driver::cancel_nav(const std::string & op_id)
{
  const auto found = accepted_goals_.find(op_id);
  if (found == accepted_goals_.end()) {
    throw std::logic_error("没有这个操作的已受理目标: " + op_id);
  }
  const AcceptedGoal & goal = found->second;
  NavClient & client = get_client(goal.amr_id);

  const NavClient::CancelCallback handle_reply =
    [this, op_id, goal_id = goal.handle->get_goal_id()](
    const NavClient::CancelResponse::SharedPtr & response) {
      sink_.run_callback(
        CallbackKind::CANCEL_REPLY, op_id,
        [&]() {handle_cancel_reply(op_id, goal_id, *response);});
    };

  return run_send_call(
    [&client, &goal, &handle_reply]() {client.async_cancel_goal(goal.handle, handle_reply);},
    [this]() {return context_->is_valid();},
    "取消车辆 " + goal.amr_id + " 的导航目标（操作 " + op_id + "）", write_log_);
}

Nav2Driver::NavClient & Nav2Driver::get_client(const std::string & amr_id) const
{
  const auto found = clients_.find(amr_id);
  if (found == clients_.end()) {
    throw std::logic_error("设备配置中没有这辆车: " + amr_id);
  }
  return *found->second;
}

void Nav2Driver::handle_goal_response(
  const std::string & op_id, const std::string & amr_id, const NavGoalHandle::SharedPtr & handle)
{
  // 目标被拒绝时，客户端给的是空指针。
  if (handle == nullptr) {
    sink_.report(GoalRejected{op_id});
    return;
  }
  // 先保存句柄再上报：外壳从队列中看到“已受理”时，一定已经可以取消。
  accepted_goals_[op_id] = AcceptedGoal{amr_id, handle};
  sink_.report(GoalAccepted{op_id});
}

void Nav2Driver::handle_result(
  const std::string & op_id, const NavGoalHandle::WrappedResult & result)
{
  // 这时客户端持有句柄的锁，不能调用句柄的 get_status()，状态只取自 result。
  sink_.report(NavResultReceived{op_id, static_cast<ActionStatus>(result.code)});
}

void Nav2Driver::handle_cancel_reply(
  const std::string & op_id, const rclcpp_action::GoalUUID & goal_id,
  const NavClient::CancelResponse & response)
{
  CancelReplied reply;
  reply.op_id = op_id;
  reply.return_code = response.return_code;
  for (const auto & goal_info : response.goals_canceling) {
    if (goal_info.goal_id.uuid == goal_id) {
      reply.is_goal_listed = true;
    }
  }
  sink_.report(reply);
}

}  // namespace server
}  // namespace wcs
