// 仿真工作站对外动作的 ROS 实现（04 第 4.7 节）：答复动作目标，调用 sim_world 的 TransferCargo。

#ifndef WCS_SIM__ROS_STATION_PORT_HPP_
#define WCS_SIM__ROS_STATION_PORT_HPP_

#include <map>
#include <memory>
#include <optional>
#include <string>

#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "wcs_interfaces/action/station_operation.hpp"
#include "wcs_interfaces/srv/transfer_cargo.hpp"

#include "wcs_sim/station_sim_core.hpp"

namespace wcs
{
namespace sim
{

/// 把 StationSimCore 的对外动作转成 ROS 调用，不做业务判断。
///
/// 不加锁：全部成员函数和移货应答的回调须在同一个执行器线程中运行。
class RosStationPort : public StationPort
{
public:
  using GoalHandle = rclcpp_action::ServerGoalHandle<wcs_interfaces::action::StationOperation>;

  /// 创建 TransferCargo 客户端。
  /// @param node 用来创建客户端和写日志，必须比本对象活得久
  /// @param core 移货应答交给它，必须比本对象活得久
  RosStationPort(rclcpp::Node & node, StationSimCore & core);

  // 应答的回调捕获了 this，复制之后会指向原来的对象。
  RosStationPort(const RosStationPort &) = delete;
  RosStationPort & operator=(const RosStationPort &) = delete;

  /// 保存一个已受理的目标，直到答复它。
  /// @return 分配给它的编号，从 1 递增，不重复
  GoalId add_goal(const std::shared_ptr<GoalHandle> & goal);

  bool is_transfer_ready() override;

  std::optional<std::string> call_transfer(
    const TransferCall & call, const std::string & run_id) override;

  /// @throws std::logic_error 没有这个编号的目标，或者它已经答复过
  void reply_goal(GoalId goal_id, const StationResult & result) override;

private:
  using TransferCargo = wcs_interfaces::srv::TransferCargo;

  rclcpp::Logger logger_;
  StationSimCore & core_;
  GoalId last_goal_id_ = 0;
  // 句柄由本对象和 rclcpp 的动作服务器共同使用，所以类型是 shared_ptr。
  std::map<GoalId, std::shared_ptr<GoalHandle>> goals_;  // 还没有答复的目标
  // 声明在 goals_ 之后，先释放：应答的回调会用到 goals_。
  rclcpp::Client<TransferCargo>::SharedPtr transfer_client_;
};

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__ROS_STATION_PORT_HPP_
