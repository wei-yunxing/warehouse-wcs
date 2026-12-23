// station_sim 的进程入口：接管退出信号，检查命令行，按规定的次序启动和结束，决定退出码。

#include <signal.h>

#include <atomic>
#include <cerrno>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <variant>
#include <vector>

#include "rclcpp/rclcpp.hpp"

#include "wcs_sim/station_sim_args.hpp"
#include "wcs_sim/station_sim_core.hpp"
#include "wcs_sim/station_sim_node.hpp"
#include "wcs_sim/station_sim_run.hpp"
#include "wcs_sim/system_calls.hpp"

namespace
{

constexpr int EXIT_OK = 0;
constexpr int EXIT_ERROR = 1;

// 信号处理函数没有参数可以传入对象，只能用全局变量。
std::atomic<bool> is_stop_requested{false};
// 处理函数可能打断任何一行代码；带锁的原子变量会在这时死锁。
static_assert(std::atomic<bool>::is_always_lock_free);

void handle_stop_signal([[maybe_unused]] int signal_number)
{
  is_stop_requested = true;
}

/// 用自己的处理函数接管中断信号和终止信号。
/// @throws std::system_error 安装失败
void install_signal_handlers()
{
  struct sigaction action = {};
  action.sa_handler = handle_stop_signal;
  sigemptyset(&action.sa_mask);
  // 让被打断的系统调用自动继续，否则信号正好打断 fsync 时，会被当成刷新失败而停写。
  action.sa_flags = SA_RESTART;
  for (const int signal_number : {SIGINT, SIGTERM}) {
    if (::sigaction(signal_number, &action, nullptr) != 0) {
      throw std::system_error(errno, std::generic_category(), "不能安装信号处理函数");
    }
  }
}

/// 运行到收到退出信号或出错为止，返回退出码。启动阶段的异常交给 main 处理。
/// 各步的次序不能调换，原因见每一步的注释。
int run_process(int argc, char ** argv)
{
  // 最先安装：之后任何时刻收到信号，都会走完正常结束的步骤。
  install_signal_handlers();
  // 不用 rclcpp 默认的信号处理：它收到信号就关闭通信上下文，正在执行的操作无法答复。
  // 放在建立核对日志之前：写错的 ROS 选项只有 init 会报错，remove_ros_arguments 会悄悄去掉它。
  rclcpp::init(argc, argv, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);

  std::vector<std::string> arguments = rclcpp::remove_ros_arguments(argc, argv);
  if (!arguments.empty()) {
    arguments.erase(arguments.begin());  // 第一项是程序名
  }
  const auto parsed = wcs::sim::parse_station_sim_args(arguments);
  if (std::holds_alternative<wcs::sim::ArgumentError>(parsed)) {
    std::cerr << "station_sim 启动失败：" << std::get<wcs::sim::ArgumentError>(parsed).reason <<
      std::endl;
    return EXIT_ERROR;
  }
  const auto & args = std::get<wcs::sim::StationSimArgs>(parsed);

  // 声明次序不能调换，析构时次序相反：核心用到系统调用，节点用到核心。
  wcs::sim::PosixSystemCalls system;
  // 用独立的日志器：核心在节点之前启动，那时还没有节点的日志器。
  const rclcpp::Logger logger = rclcpp::get_logger("station_sim");
  wcs::sim::StationSimCore core(
    args.station_id, args.log_dir, system,
    {[logger](const std::string & message) {RCLCPP_ERROR(logger, "%s", message.c_str());},
      [logger](const std::string & message) {RCLCPP_INFO(logger, "%s", message.c_str());}});
  const std::optional<std::string> start_error = core.start();
  if (start_error.has_value()) {
    // 要同时报到标准错误和运行日志（04 第 8 节“运行目录”），日志宏默认两处都写。
    RCLCPP_ERROR(logger, "station_sim 启动失败：%s", start_error.value().c_str());
    return EXIT_ERROR;
  }

  const auto node = std::make_shared<wcs::sim::StationSimNode>(
    core, args.station_id, rclcpp::NodeOptions());
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node);
  const bool is_committed =
    wcs::sim::run_station_sim(executor, core, is_stop_requested, logger);
  return is_committed ? EXIT_OK : EXIT_ERROR;
}

}  // namespace

int main(int argc, char ** argv)
{
  int exit_code = EXIT_ERROR;
  try {
    exit_code = run_process(argc, argv);
  } catch (const std::exception & error) {
    // 这时核对日志可能只有开头的记录。没有提交标记，按不完整处理。
    std::cerr << "station_sim 启动失败：" << error.what() << std::endl;
  } catch (...) {
    std::cerr << "station_sim 因未知异常退出" << std::endl;
  }
  // 到这里节点和执行器都已经析构，才能关闭通信上下文。
  rclcpp::shutdown();
  return exit_code;
}
