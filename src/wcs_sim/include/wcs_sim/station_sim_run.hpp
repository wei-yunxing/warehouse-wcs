// 仿真工作站进程的执行循环和结束步骤（03 第 5 节，04 第 8 节“结束与完整”）。
// 单独成函数，才能在测试进程内验证回调抛异常和提交失败时的处理。

#ifndef WCS_SIM__STATION_SIM_RUN_HPP_
#define WCS_SIM__STATION_SIM_RUN_HPP_

#include <atomic>

#include "rclcpp/rclcpp.hpp"

#include "wcs_sim/station_sim_core.hpp"

namespace wcs
{
namespace sim
{

/// 处理回调直到要求退出，然后提交核对日志。正在执行的回调总是做完。
///
/// @param executor 已加入工作站节点；只在调用它的线程中运行回调
/// @param core 已由工作站节点调用过 begin()；返回之后不能再使用
/// @param is_stop_requested 要求退出的标志，可以由信号处理函数置位；开始时已置位就不处理任何回调
/// @param logger 运行日志的出口
/// @return 正常结束并且核对日志已提交时为 true；回调抛出异常，或日志没有提交时为 false
bool run_station_sim(
  rclcpp::Executor & executor, StationSimCore & core,
  const std::atomic<bool> & is_stop_requested, const rclcpp::Logger & logger);

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__STATION_SIM_RUN_HPP_
