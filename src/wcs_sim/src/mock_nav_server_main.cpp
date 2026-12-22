// mock_nav_server 的进程入口：检查命令行、运行节点、决定退出码。

#include <cstddef>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"

#include "wcs_sim/mock_nav_server.hpp"

namespace
{

constexpr int EXIT_OK = 0;
constexpr int EXIT_ERROR = 1;

/// 运行到收到退出信号或出错为止，返回退出码。参数检查和构造阶段的异常交给 main 处理。
int run_node(int argc, char ** argv)
{
  // 返回值的第一项是程序名，其余是 rclcpp 不认识的参数。
  const std::vector<std::string> arguments = rclcpp::init_and_remove_ros_arguments(argc, argv);
  if (arguments.size() > 1) {
    // 不忽略多余的参数：拼错的参数名被悄悄忽略，实际用的就是默认值（06 第 8.2 节）。
    std::cerr << "mock_nav_server 不接受 ROS 参数以外的参数：";
    for (std::size_t i = 1; i < arguments.size(); ++i) {
      std::cerr << " " << arguments[i];
    }
    std::cerr << std::endl;
    return EXIT_ERROR;
  }

  // 节点声明在 try 之外：spin 抛异常之后仍要读 has_failed()。
  const auto node = std::make_shared<wcs::sim::MockNavServer>(rclcpp::NodeOptions());
  try {
    rclcpp::spin(node);
  } catch (const std::exception & error) {
    // rclcpp 自己也在回调之外发送应答和状态。退出信号恰好在这时到达，发送就会抛异常，
    // 这仍是正常关闭。节点自己出错时也会关闭上下文，所以还要排除 has_failed()。
    if (!rclcpp::ok() && !node->has_failed()) {
      RCLCPP_INFO(node->get_logger(), "正在关闭，通信中断：%s", error.what());
      return EXIT_OK;
    }
    RCLCPP_ERROR(node->get_logger(), "运行中出错，进程退出：%s", error.what());
    return EXIT_ERROR;
  }
  return node->has_failed() ? EXIT_ERROR : EXIT_OK;
}

}  // namespace

int main(int argc, char ** argv)
{
  int exit_code = EXIT_ERROR;
  try {
    exit_code = run_node(argc, argv);
  } catch (const std::exception & error) {
    std::cerr << "mock_nav_server 启动失败：" << error.what() << std::endl;
  } catch (...) {
    std::cerr << "mock_nav_server 因未知异常退出" << std::endl;
  }
  // 到这里节点已经析构。上下文已经关闭时，这次调用没有作用。
  rclcpp::shutdown();
  return exit_code;
}
