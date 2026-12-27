// 编排节点进程全过程的实现。各步的次序不能调换，原因见每一步的注释。

#include "wcs_server/wcs_server_run.hpp"

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "rclcpp/rclcpp.hpp"

#include "wcs_server/server_loop.hpp"
#include "wcs_server/server_startup.hpp"
#include "wcs_server/startup_params.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 每次等待回调的上限，也是空闲时收到信号后最多多等的时间（03 第 7 节：不超过 100 ms）。
constexpr std::chrono::milliseconds SPIN_TIMEOUT(100);

/// 与节点同名的日志器：启动准备和清理时没有节点，也要能写运行日志。
rclcpp::Logger server_logger()
{
  return rclcpp::get_logger("wcs_server");
}

/// 日志宏默认同时写标准错误和运行日志，启动失败要求两处都报（04 第 8 节“运行目录”）。
void report_error(const std::string & text)
{
  RCLCPP_ERROR(server_logger(), "%s", text.c_str());
}

/// 执行循环和收尾用的日志出口。
void write_loop_log(const WriteLog & log)
{
  write_run_log(server_logger(), log);
}

/// 创建轮询定时器。@return 是否成功；失败时已经报告参数名和原因（04 第 4.5 节）
bool start_polling(WcsServerNode & node, const std::string & params_path)
{
  try {
    node.start_polling();
    return true;
  } catch (const std::exception & error) {
    report_error(
      "wcs_server 启动失败：" +
      describe_params_error(make_timer_creation_error(params_path, error.what())));
    return false;
  }
}

/// 执行循环。它自己接住每一轮的异常，这里只防备处理异常期间第一次看到关闭请求、
/// 记录时间又出错的情形：那时也要接着写核实清单，不能因异常跳过（03 第 7 节）。
void run_loop(WcsServerNode & node, const LoopPorts & loop_ports)
{
  try {
    run_server_loop(node.shell(), loop_ports);
  } catch (const std::exception & error) {
    report_error(std::string("执行循环因异常结束：") + error.what());
  } catch (...) {
    report_error("执行循环因未知异常结束");
  }
}

/// 从启动准备做到核对日志提交。返回时执行器和节点已经销毁，通信上下文还没有关闭。
/// 启动阶段的意外异常原样抛出，由 run_wcs_server 报告。
/// @return 是否按关闭请求走完关闭流程，并提交了核对日志
bool serve(const ProcessInputs & inputs, OrchestratorLock & lock, const ProcessPorts & ports)
{
  std::vector<std::string> arguments = rclcpp::remove_ros_arguments(inputs.argc, inputs.argv);
  if (!arguments.empty()) {
    arguments.erase(arguments.begin());  // 第一项是程序名
  }

  auto result = prepare_server(
    StartupInputs{arguments, inputs.home, inputs.domain_id}, lock, ports.random_source,
    ports.system, report_error);
  if (const StartupFailure * failure = std::get_if<StartupFailure>(&result)) {
    for (const std::string & reason : failure->reasons) {
      report_error("wcs_server 启动失败：" + reason);
    }
    return false;
  }

  // 声明的次序不能改：后面的用到前面的，析构时次序相反，执行器先于节点销毁（09 第 2.6 节）。
  const auto prepared = std::get<std::unique_ptr<PreparedServer>>(std::move(result));
  OrchestratorGateway kernel(prepared->orchestrator);
  // 与核对日志用同一个时钟：核实清单中的时间要能与各条记录比较先后（04 第 8 节）。
  const std::function<std::int64_t()> read_clock =
    [&ports]() {return ports.system.read_monotonic_ns();};
  ShutdownWatch watch(ports.is_shutdown_requested, read_clock);
  const std::function<bool()> is_shutdown_requested = [&watch]() {return watch.check();};

  const std::shared_ptr<WcsServerNode> node = ports.make_node(
    NodeSettings{
          prepared->run_id, prepared->devices,
          std::chrono::seconds(prepared->params.goal_response_timeout_sec),
          std::chrono::seconds(prepared->params.device_poll_period_sec)},
    kernel, prepared->orchestrator.resources().stations(), prepared->recorder,
    is_shutdown_requested);
  if (!start_polling(*node, prepared->arguments.params_path)) {
    return false;
  }
  // 先接好执行器，再发布初始状态：状态一发布，对外就表示可以受理（03 第 7 节“启动参数”）。
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node);
  node->publish_initial_status();
  write_loop_log(WriteLog{LogLevel::INFO, "编排节点已启动，运行编号 " + prepared->run_id});

  // 从这里起算运行期间：不论循环怎样结束，都要做收尾。
  run_loop(
    *node, LoopPorts{
          [&ports, &executor]() {ports.spin_once(executor);},
          is_shutdown_requested,
          [](std::chrono::nanoseconds duration) {std::this_thread::sleep_for(duration);},
          write_loop_log});
  const bool is_committed = finish_check_log(
    node->shell(), prepared->log, prepared->recorder, watch.first_seen_ns(), write_loop_log);
  if (!is_committed) {
    report_error("核对日志没有提交，本次运行的日志按不完整处理");
  }
  // 没有看到关闭请求就结束的，不算按关闭请求走完（03 第 7 节“退出码”）。
  return is_committed && watch.first_seen_ns().has_value();
}

/// 执行 work，把异常报告出来。@return work 的返回值；出现异常时为 false
bool run_reporting(const char * failure_prefix, const std::function<bool()> & work)
{
  try {
    return work();
  } catch (const std::exception & error) {
    report_error(std::string(failure_prefix) + error.what());
  } catch (...) {
    report_error(std::string(failure_prefix) + "抛出的不是标准异常");
  }
  return false;
}

}  // namespace

std::shared_ptr<WcsServerNode> make_server_node(
  const NodeSettings & settings, KernelGateway & kernel,
  const std::map<std::string, core::Station> & stations, CheckRecorder & recorder,
  const std::function<bool()> & is_shutdown_requested)
{
  return std::make_shared<WcsServerNode>(
    settings, kernel, stations, recorder, is_shutdown_requested);
}

void spin_executor_once(rclcpp::Executor & executor)
{
  executor.spin_once(SPIN_TIMEOUT);
}

int run_wcs_server(
  const ProcessInputs & inputs, OrchestratorLock & lock, const ProcessPorts & ports)
{
  const bool is_served = run_reporting(
    "wcs_server 因异常退出：", [&]() {
      // 不用 rclcpp 默认的信号处理：它收到信号就关闭通信上下文，之后的通信异常
      // 无法与程序自身错误区分（03 第 7 节）。放在建立核对日志之前：写错的 ROS 选项
      // 只有 init 会报错，remove_ros_arguments 会悄悄去掉它。
      rclcpp::init(
        inputs.argc, inputs.argv, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);
      return serve(inputs, lock, ports);
    });
  // 到这里执行器和节点都已经销毁，才能关闭通信上下文。启动失败时也要关闭；
  // 初始化就失败的，shutdown 什么也不做。
  const bool is_cleaned = run_reporting(
    "wcs_server 关闭通信时出错：", []() {
      rclcpp::shutdown();
      return true;
    });
  return is_served && is_cleaned ? 0 : 1;
}

}  // namespace server
}  // namespace wcs
