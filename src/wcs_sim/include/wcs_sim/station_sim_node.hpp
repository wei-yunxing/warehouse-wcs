// 仿真工作站的 ROS 节点：对外提供 StationOperation 动作和 QueryOperation 服务（03 第 5 节）。

#ifndef WCS_SIM__STATION_SIM_NODE_HPP_
#define WCS_SIM__STATION_SIM_NODE_HPP_

#include <memory>
#include <string>

#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "wcs_interfaces/action/station_operation.hpp"
#include "wcs_interfaces/srv/query_operation.hpp"

#include "wcs_sim/ros_station_port.hpp"
#include "wcs_sim/station_sim_core.hpp"

namespace wcs
{
namespace sim
{

/// 一个仿真工作站的节点。只转换消息和定时，业务判断都在 StationSimCore 中。
///
/// 所有回调都在同一个执行器线程中运行，所以成员不加锁。
/// 回调中不捕获异常：异常说明程序自身出错，让它从执行器抛出，由主程序以非零状态退出，
/// 不带着出错的状态继续答复。
class StationSimNode : public rclcpp::Node
{
public:
  /// 声明参数，让 core 开始接受目标，再创建动作服务器、查询服务和定时器。
  ///
  /// @param core 已成功 start()；必须比本对象活得久。本对象销毁之后只能再调用它的 finish()
  /// @param station_id 本工作站的编号，已检查过，与 core 的相同
  /// @param options 节点选项，可带 06 第 8.2 节的三个时间参数
  /// @throws rclcpp::exceptions::InvalidParameterValueException 时间参数超出范围
  /// @throws rclcpp::exceptions::InvalidParameterTypeException 时间参数不是整数
  /// @throws std::logic_error core 还没有成功启动，或已经开始
  StationSimNode(
    StationSimCore & core, const std::string & station_id, const rclcpp::NodeOptions & options);

private:
  using StationOperation = wcs_interfaces::action::StationOperation;
  using QueryOperation = wcs_interfaces::srv::QueryOperation;

  /// 受理回调：保存目标句柄，把目标交给 core。可能在返回之前就答复。
  void start_goal(const std::shared_ptr<RosStationPort::GoalHandle> & goal);

  /// 查询回调。
  void answer_query(
    const QueryOperation::Request & request, QueryOperation::Response & response) const;

  StationSimCore & core_;
  const StationTiming timing_;

  // 声明顺序不能调换：成员按声明的相反顺序析构，动作服务器、查询服务和定时器必须先释放。
  // port_ 持有目标句柄；句柄在动作服务器仍在时析构，rclcpp 会替未结束的目标给客户端补发
  // “已取消”（已实测），而 04 第 4.7 节要求调用方看到的是“已受理没有结果”。
  RosStationPort port_;
  rclcpp_action::Server<StationOperation>::SharedPtr action_server_;
  rclcpp::Service<QueryOperation>::SharedPtr query_service_;
  rclcpp::TimerBase::SharedPtr check_timer_;
};

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__STATION_SIM_NODE_HPP_
