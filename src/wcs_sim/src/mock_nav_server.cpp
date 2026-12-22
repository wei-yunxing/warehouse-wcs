// 虚拟导航服务器的实现：收发动作消息和计时；目标该怎样结束由 mock_nav_logic 判断。

#include "wcs_sim/mock_nav_server.hpp"

#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <utility>

#include "rcl_interfaces/msg/integer_range.hpp"
#include "rcl_interfaces/msg/parameter_descriptor.hpp"

#include "wcs_sim/mock_nav_logic.hpp"

namespace wcs
{
namespace sim
{

namespace
{

// 相对名：完整动作名由节点的命名空间决定（05 第 1.1 节）。
const char ACTION_NAME[] = "navigate_to_pose";

// 参数的范围和默认值见 06 第 8.2 节。
const char TRAVEL_TIME_PARAMETER[] = "travel_time_ms";
constexpr std::int64_t MIN_TRAVEL_TIME_MS = 1;
constexpr std::int64_t MAX_TRAVEL_TIME_MS = 3600000;
constexpr std::int64_t DEFAULT_TRAVEL_TIME_MS = 2000;

// 检查周期决定目标最多晚多久结束，对以秒计的行驶时长可以忽略。
constexpr std::chrono::milliseconds CHECK_PERIOD(50);

/// 声明行驶时长参数并返回生效的值。范围和类型由 rclcpp 检查，不合法时抛出异常。
std::chrono::milliseconds declare_travel_time(rclcpp::Node & node)
{
  rcl_interfaces::msg::IntegerRange range;
  range.from_value = MIN_TRAVEL_TIME_MS;
  range.to_value = MAX_TRAVEL_TIME_MS;

  rcl_interfaces::msg::ParameterDescriptor descriptor;
  descriptor.description = "行驶时长（毫秒），从受理目标到以成功结束";
  // 只读：行驶途中改时长，正在计时的目标何时到达就说不清了。
  descriptor.read_only = true;
  descriptor.integer_range.push_back(range);

  return std::chrono::milliseconds(
    node.declare_parameter<std::int64_t>(
      TRAVEL_TIME_PARAMETER, DEFAULT_TRAVEL_TIME_MS, descriptor));
}

}  // namespace

MockNavServer::MockNavServer(const rclcpp::NodeOptions & options)
: rclcpp::Node("mock_nav_server", options),
  // 参数不合法时在这里抛出，动作服务器还没有创建，外界不会短暂地看到它在线。
  travel_time_(declare_travel_time(*this))
{
  // 前两个回调只返回固定值，没有会抛异常的操作，所以不写捕获。
  const auto handle_goal =
    [](const rclcpp_action::GoalUUID &, std::shared_ptr<const NavigateToPose::Goal>) {
      return rclcpp_action::GoalResponse::ACCEPT_AND_EXECUTE;
    };
  // 只表示同意取消，不在这里结束目标：这个回调返回之后，rclcpp 才把目标改为取消中，
  // 提前调用 canceled() 会抛异常。真正的结束由定时器完成。
  const auto handle_cancel =
    [](const std::shared_ptr<GoalHandle>) {
      return rclcpp_action::CancelResponse::ACCEPT;
    };
  const auto handle_accepted =
    [this](const std::shared_ptr<GoalHandle> goal) {
      try {
        start_goal(goal);
      } catch (const std::exception & error) {
        handle_callback_error("受理回调", error.what());
      } catch (...) {
        handle_callback_error("受理回调", "未知异常");
      }
    };
  action_server_ = rclcpp_action::create_server<NavigateToPose>(
    this, ACTION_NAME, handle_goal, handle_cancel, handle_accepted);

  check_timer_ = create_wall_timer(
    CHECK_PERIOD,
    [this]() {
      try {
        check_current_goal();
      } catch (const std::exception & error) {
        handle_callback_error("定时器回调", error.what());
      } catch (...) {
        handle_callback_error("定时器回调", "未知异常");
      }
    });

  // 第二个参数为 true 表示只补全命名空间：动作由多个服务和话题组成，不按这个名字重映射。
  const std::string full_action_name =
    get_node_topics_interface()->resolve_topic_name(ACTION_NAME, true);
  RCLCPP_INFO(
    get_logger(), "虚拟导航服务器已启动：动作 %s，%s=%s", full_action_name.c_str(),
    TRAVEL_TIME_PARAMETER, std::to_string(travel_time_.count()).c_str());
}

void MockNavServer::start_goal(const std::shared_ptr<GoalHandle> & goal)
{
  const auto accepted_at = std::chrono::steady_clock::now();
  // 先保存新目标，再结束旧目标。结束旧目标可能抛异常（例如正好在关闭）；那时新句柄若还没保存，
  // 就会在动作服务器仍在时析构，并给客户端补发“已取消”。
  const std::shared_ptr<GoalHandle> preempted_goal = std::move(current_goal_);
  current_goal_ = goal;
  accepted_at_ = accepted_at;
  RCLCPP_INFO(
    get_logger(), "受理目标 %s", rclcpp_action::to_string(goal->get_goal_id()).c_str());

  if (!preempted_goal) {
    return;
  }
  const std::string preempted_id = rclcpp_action::to_string(preempted_goal->get_goal_id());
  const auto result = std::make_shared<NavigateToPose::Result>();
  switch (decide_preempted_end(preempted_goal->is_canceling())) {
    case PreemptedEnd::CANCELED:
      preempted_goal->canceled(result);
      RCLCPP_INFO(get_logger(), "目标 %s 被抢占，以已取消结束", preempted_id.c_str());
      break;
    case PreemptedEnd::ABORTED:
      preempted_goal->abort(result);
      RCLCPP_INFO(get_logger(), "目标 %s 被抢占，以中止结束", preempted_id.c_str());
      break;
  }
}

void MockNavServer::check_current_goal()
{
  if (!current_goal_) {
    return;
  }
  const auto elapsed = std::chrono::steady_clock::now() - accepted_at_;
  const GoalAction action =
    decide_goal_action(current_goal_->is_canceling(), elapsed, travel_time_);
  if (action == GoalAction::CONTINUE) {
    return;
  }

  // 先移出成员再结束：结束时抛异常，也不会留下一个已结束的目标，让下一次检查重复结束它。
  const std::shared_ptr<GoalHandle> finished_goal = std::move(current_goal_);
  const std::string finished_id = rclcpp_action::to_string(finished_goal->get_goal_id());
  const auto result = std::make_shared<NavigateToPose::Result>();
  switch (action) {
    case GoalAction::CONTINUE:
      break;  // 上面已经返回；列出它是为了新增取值时编译器能提示遗漏
    case GoalAction::SUCCEED:
      finished_goal->succeed(result);
      RCLCPP_INFO(get_logger(), "目标 %s 以成功结束", finished_id.c_str());
      break;
    case GoalAction::CANCEL:
      finished_goal->canceled(result);
      RCLCPP_INFO(get_logger(), "目标 %s 以已取消结束", finished_id.c_str());
      break;
  }
}

void MockNavServer::handle_callback_error(
  const std::string & callback_name, const std::string & reason)
{
  const auto context = get_node_base_interface()->get_context();
  if (!context->is_valid()) {
    // 收到退出信号后通信已经关闭，此时发不出结果是预期的，不算程序出错。
    RCLCPP_INFO(
      get_logger(), "正在关闭，%s没有完成：%s", callback_name.c_str(), reason.c_str());
    return;
  }
  // 先记下失败再做其他事：即使后面的步骤也抛异常，main 仍能以非零状态退出。
  has_failed_ = true;
  RCLCPP_ERROR(get_logger(), "%s出错，进程退出：%s", callback_name.c_str(), reason.c_str());
  // 关闭上下文使 spin 返回。不带着出错的状态继续运行（09 第 2.3 节）。
  context->shutdown("mock_nav_server 的回调出错");
}

}  // namespace sim
}  // namespace wcs
