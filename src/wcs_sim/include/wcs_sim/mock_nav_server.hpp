// 虚拟导航服务器：对外提供与 Nav2 相同的 NavigateToPose 动作，用计时代替真实行驶（03 第 5 节）。

#ifndef WCS_SIM__MOCK_NAV_SERVER_HPP_
#define WCS_SIM__MOCK_NAV_SERVER_HPP_

#include <chrono>
#include <memory>
#include <string>

#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"

namespace wcs
{
namespace sim
{

/// 一台车的虚拟导航服务器。
///
/// 一律受理目标，不检查位姿，不发送反馈；同一时刻只有一个目标在执行，新目标抢占旧目标。
/// 命名空间由启动方设置，决定这个节点代表哪台车。
/// 所有回调都在同一个执行器线程中运行，所以成员不加锁。
class MockNavServer : public rclcpp::Node
{
public:
  /// 声明参数并创建动作服务器。
  ///
  /// @param options 节点选项，可带命名空间和参数 travel_time_ms
  /// @throws rclcpp::exceptions::InvalidParameterValueException travel_time_ms 超出范围
  /// @throws rclcpp::exceptions::InvalidParameterTypeException travel_time_ms 不是整数
  explicit MockNavServer(const rclcpp::NodeOptions & options);

  /// 是否有回调因异常失败过。为 true 时进程应以非零状态退出。
  bool has_failed() const {return has_failed_;}

private:
  using NavigateToPose = nav2_msgs::action::NavigateToPose;
  using GoalHandle = rclcpp_action::ServerGoalHandle<NavigateToPose>;

  /// 受理回调：把新目标记为当前目标，再结束被它抢占的旧目标。
  void start_goal(const std::shared_ptr<GoalHandle> & goal);

  /// 定时器回调：当前目标已到达或已受理取消时结束它。
  void check_current_goal();

  /// 回调中捕获到异常时调用，按通信上下文是否仍有效区分程序出错和正在关闭。
  void handle_callback_error(const std::string & callback_name, const std::string & reason);

  const std::chrono::milliseconds travel_time_;
  bool has_failed_ = false;

  // 声明顺序不能调换：成员按声明的相反顺序析构，动作服务器和定时器必须先于目标句柄释放。
  // 句柄在动作服务器仍在时析构，rclcpp 会替未结束的目标给客户端补发“已取消”，
  // 编排节点的外壳会把它当成设备给出的真实结果（04 第 4.7 节要求的是“已受理没有结果”）。
  std::shared_ptr<GoalHandle> current_goal_;  // 没有进行中的目标时为空
  std::chrono::steady_clock::time_point accepted_at_;  // 当前目标的受理时刻
  rclcpp_action::Server<NavigateToPose>::SharedPtr action_server_;
  rclcpp::TimerBase::SharedPtr check_timer_;
};

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__MOCK_NAV_SERVER_HPP_
