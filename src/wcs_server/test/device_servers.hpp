// 动作服务器的测试替身：每个设备一个，记下收到的目标，怎样答复由测试决定。

#ifndef DEVICE_SERVERS_HPP_
#define DEVICE_SERVERS_HPP_

#include <memory>
#include <string>
#include <vector>

#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "wcs_interfaces/action/station_operation.hpp"

/// 一辆车的动作服务器：记下收到的请求，怎样答复由测试决定。
class NavServer
{
  using NavigateToPose = nav2_msgs::action::NavigateToPose;
  using ServerGoalHandle = rclcpp_action::ServerGoalHandle<NavigateToPose>;

public:
  NavServer(rclcpp::Node & node, const std::string & amr_id)
  : action_server_(rclcpp_action::create_server<NavigateToPose>(
        &node, "/" + amr_id + "/navigate_to_pose",
        [this](
          const rclcpp_action::GoalUUID & goal_id,
          const std::shared_ptr<const NavigateToPose::Goal> & goal) {
          goal_ids_.push_back(goal_id);
          goals_.push_back(*goal);
          return goal_response_;
        },
        [this](const std::shared_ptr<ServerGoalHandle> & handle) {
          canceled_ids_.push_back(handle->get_goal_id());
          return cancel_response_;
        },
        [this](const std::shared_ptr<ServerGoalHandle> & handle) {handles_.push_back(handle);}))
  {
  }

  rclcpp_action::GoalResponse goal_response_ = rclcpp_action::GoalResponse::ACCEPT_AND_EXECUTE;
  rclcpp_action::CancelResponse cancel_response_ = rclcpp_action::CancelResponse::ACCEPT;
  std::vector<rclcpp_action::GoalUUID> goal_ids_;
  std::vector<NavigateToPose::Goal> goals_;
  std::vector<rclcpp_action::GoalUUID> canceled_ids_;
  std::vector<std::shared_ptr<ServerGoalHandle>> handles_;  // 已受理的目标，按到达次序

private:
  // 声明在最后，先释放：句柄若在动作服务器仍在时析构，服务器会给客户端补发“已取消”。
  rclcpp_action::Server<NavigateToPose>::SharedPtr action_server_;
};

/// 一个工作站的动作服务器：记下收到的目标，怎样答复由测试决定。
class OperateServer
{
  using StationOperation = wcs_interfaces::action::StationOperation;
  using ServerGoalHandle = rclcpp_action::ServerGoalHandle<StationOperation>;

public:
  OperateServer(rclcpp::Node & node, const std::string & station_id)
  : action_server_(rclcpp_action::create_server<StationOperation>(
        &node, "/stations/" + station_id + "/operate",
        [this](
          const rclcpp_action::GoalUUID &,
          const std::shared_ptr<const StationOperation::Goal> & goal) {
          goals_.push_back(*goal);
          return goal_response_;
        },
        [](const std::shared_ptr<ServerGoalHandle> &) {
          return rclcpp_action::CancelResponse::REJECT;
        },
        [this](const std::shared_ptr<ServerGoalHandle> & handle) {handles_.push_back(handle);}))
  {
  }

  rclcpp_action::GoalResponse goal_response_ = rclcpp_action::GoalResponse::ACCEPT_AND_EXECUTE;
  std::vector<StationOperation::Goal> goals_;
  std::vector<std::shared_ptr<ServerGoalHandle>> handles_;  // 已受理的目标，按到达次序

private:
  // 声明在最后，先释放：句柄若在动作服务器仍在时析构，服务器会给客户端补发“已取消”。
  rclcpp_action::Server<StationOperation>::SharedPtr action_server_;
};

#endif  // DEVICE_SERVERS_HPP_
