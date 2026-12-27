// 编排节点进程的全过程：启动、执行循环、收尾和清理，给出退出码（03 第 7 节“正常关闭”）。
// 单独成函数，测试才能在同一进程内逐个注入故障，核对退出码。

#ifndef WCS_SERVER__WCS_SERVER_RUN_HPP_
#define WCS_SERVER__WCS_SERVER_RUN_HPP_

#include <functional>
#include <map>
#include <memory>
#include <string>

#include "rclcpp/rclcpp.hpp"

#include "wcs_core/models.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/kernel_gateway.hpp"
#include "wcs_server/orchestrator_lock.hpp"
#include "wcs_server/run_id.hpp"
#include "wcs_server/system_calls.hpp"
#include "wcs_server/wcs_server_node.hpp"

namespace wcs
{
namespace server
{

/// 进程的命令行和环境变量，由 main 读出后传入。
struct ProcessInputs
{
  int argc = 0;
  char ** argv = nullptr;
  const char * home = nullptr;       // 环境变量 HOME，没有设置时为空指针
  const char * domain_id = nullptr;  // 环境变量 ROS_DOMAIN_ID，没有设置时为空指针
};

/// 构造编排节点，参数同 WcsServerNode 的构造函数。
using NodeFactory = std::function<std::shared_ptr<WcsServerNode>(
      const NodeSettings & settings, KernelGateway & kernel,
      const std::map<std::string, core::Station> & stations, CheckRecorder & recorder,
      const std::function<bool ()> & is_shutdown_requested)>;

/// 外部动作。main 用真实的，测试从这里注入故障。
struct ProcessPorts
{
  SystemCalls & system;                         // 核对日志和单调时钟
  RandomSource random_source;                   // 运行编号的随机源
  std::function<bool()> is_shutdown_requested;  // 读关闭标志
  NodeFactory make_node;
  std::function<void(rclcpp::Executor &)> spin_once;  // 至多执行一个回调，最多等 100 ms
};

/// 构造真实的节点。
std::shared_ptr<WcsServerNode> make_server_node(
  const NodeSettings & settings, KernelGateway & kernel,
  const std::map<std::string, core::Station> & stations, CheckRecorder & recorder,
  const std::function<bool()> & is_shutdown_requested);

/// 用执行器执行至多一个回调，最多等 100 ms。
void spin_executor_once(rclcpp::Executor & executor);

/// 依次做完启动、执行循环、收尾和清理，不让异常逃出。
///
/// 使用全局默认的通信上下文：由本函数初始化和关闭，调用时它必须还没有初始化。
/// 不安装信号处理函数，由调用方在调用之前装好。
///
/// @param lock 由 main 持有的锁对象，还没有取得锁
/// @return 0：启动成功，按关闭请求走完关闭流程，核对日志已提交，清理没有意外异常；
///   其他情况为 1。停止受理本身不改变退出码
int run_wcs_server(
  const ProcessInputs & inputs, OrchestratorLock & lock, const ProcessPorts & ports);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__WCS_SERVER_RUN_HPP_
