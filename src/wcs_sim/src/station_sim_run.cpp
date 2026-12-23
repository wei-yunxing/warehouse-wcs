// 仿真工作站进程的执行循环和结束步骤的实现。

#include "wcs_sim/station_sim_run.hpp"

#include <atomic>
#include <chrono>
#include <exception>

namespace wcs
{
namespace sim
{

namespace
{

// 标志只在两次等待之间检查，所以它也是空闲时收到信号后最多多等的时间。
constexpr std::chrono::milliseconds SPIN_TIMEOUT(100);

}  // namespace

bool run_station_sim(
  rclcpp::Executor & executor, StationSimCore & core,
  const std::atomic<bool> & is_stop_requested, const rclcpp::Logger & logger)
{
  // 出错时直接返回，不调用 finish()：回调中途抛出异常，状态已经不可信，
  // 提交了标记，离线核对就会把这份日志当成完整的证据。
  try {
    while (!is_stop_requested) {
      executor.spin_once(SPIN_TIMEOUT);
    }
  } catch (const std::exception & error) {
    RCLCPP_ERROR(logger, "运行中出错，不提交核对日志，进程退出：%s", error.what());
    return false;
  } catch (...) {
    RCLCPP_ERROR(logger, "运行中出现未知异常，不提交核对日志，进程退出");
    return false;
  }

  if (!core.finish()) {
    RCLCPP_ERROR(logger, "核对日志没有提交，本次运行的日志按不完整处理");
    return false;
  }
  return true;
}

}  // namespace sim
}  // namespace wcs
