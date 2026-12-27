// 编排节点：六个服务、三个话题、两个驱动和全部定时器的接线（03 第 7 节，05 第 1.1 节）。
// 只转换消息和接线，不新增业务规则：请求怎样处理、按什么次序输出，由 ServerShell 决定。

#ifndef WCS_SERVER__WCS_SERVER_NODE_HPP_
#define WCS_SERVER__WCS_SERVER_NODE_HPP_

#include <chrono>
#include <functional>
#include <map>
#include <string>

#include "rclcpp/rclcpp.hpp"
#include "wcs_interfaces/srv/cancel_order.hpp"
#include "wcs_interfaces/srv/get_amr.hpp"
#include "wcs_interfaces/srv/get_order.hpp"
#include "wcs_interfaces/srv/release_amr.hpp"
#include "wcs_interfaces/srv/resolve_order.hpp"
#include "wcs_interfaces/srv/submit_order.hpp"

#include "wcs_core/models.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/device_config.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/kernel_gateway.hpp"
#include "wcs_server/nav2_driver.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/ros_response_timer_port.hpp"
#include "wcs_server/ros_station_driver.hpp"
#include "wcs_server/ros_timer_port.hpp"
#include "wcs_server/ros_topic_port.hpp"
#include "wcs_server/server_shell.hpp"

namespace wcs
{
namespace server
{

/// 节点的设置，启动参数和设备配置校验通过之后填写。
/// 两个时长没有默认值，必须由调用方填写：漏填时不得悄悄改用别的值（04 第 4.5 节）。
struct NodeSettings
{
  std::string run_id;
  DeviceConfig devices;
  std::chrono::seconds goal_response_timeout;  // 04 第 4.5 节 goal_response_timeout_sec
  std::chrono::seconds device_poll_period;     // 04 第 4.5 节 device_poll_period_sec
};

/// 按级别写一条运行日志。
void write_run_log(const rclcpp::Logger & logger, const WriteLog & log);

/// 编排节点，节点名为 wcs_server。
///
/// 使用次序：构造 → start_polling → publish_initial_status → 执行循环。执行循环每一轮
/// 先调用 run_between_callbacks，再让执行器执行一个回调（03 第 7 节）。
///
/// 不加锁：全部成员函数和回调须在同一个执行器线程中运行。
///
/// 服务和定时器的回调不接异常：ServerShell 没有接住的异常（例如清队列时内存分配失败）
/// 会从 spin_once 传出，由执行循环外层接住，进入停止受理（03 第 7 节“正常关闭”）。
///
/// 销毁之前执行器必须已经停止，之后也不再用它收发（09 第 2.6 节）：回调捕获了 this，
/// 释放服务和定时器不会让已经开始执行的回调退出。
class WcsServerNode : public rclcpp::Node
{
public:
  /// 引用的对象由调用方持有，必须比本节点活得更久。内核中的设备须已经登记好。
  ///
  /// @param settings              运行编号、设备配置和两个时长
  /// @param kernel                内核的调用入口
  /// @param stations              内核自己的工作站表（orchestrator.resources().stations()），
  ///   不能是副本：内核改了在线、就绪标志，这里要能看到
  /// @param recorder              核对日志的记录器
  /// @param is_shutdown_requested 是否已经提出关闭请求
  /// @param options               节点选项
  WcsServerNode(
    const NodeSettings & settings, KernelGateway & kernel,
    const std::map<std::string, core::Station> & stations, CheckRecorder & recorder,
    const std::function<bool()> & is_shutdown_requested,
    const rclcpp::NodeOptions & options = rclcpp::NodeOptions());

  // 回调捕获了 this，复制之后会指向原来的对象。
  WcsServerNode(const WcsServerNode &) = delete;
  WcsServerNode & operator=(const WcsServerNode &) = delete;

  /// 创建设备轮询定时器，只调用一次。
  /// @throws 创建失败时异常原样抛出，由调用方按启动失败处理（04 第 4.5 节）
  void start_polling();

  /// 发布第一份 SystemStatus，见 ServerShell::publish_initial_status。
  void publish_initial_status();

  /// 执行循环每一轮、取下一个回调之前调用，见 ServerShell::run_between_callbacks。
  /// @return 是否继续执行循环
  bool run_between_callbacks();

  /// 外壳，供执行循环和收尾使用，与本节点同时销毁。
  ServerShell & shell() {return shell_;}

private:
  /// 创建四个修改类服务。
  void create_command_services();

  /// 创建两个查询服务。
  void create_query_services();

  /// 按级别写一条运行日志。
  void write_log(const WriteLog & log) const;

  // 声明的次序不能改：后面的成员引用前面的，析构时按相反的次序释放。
  std::chrono::seconds device_poll_period_;
  std::function<bool()> is_shutdown_requested_;
  rclcpp::Context::SharedPtr context_;  // 与 rclcpp::Node 共享，只用来查是否有效

  FactQueue queue_;
  DeviceFactSink sink_;

  RosTopicPort topics_;
  Nav2Driver amr_driver_;
  RosStationDriver station_driver_;

  // 两个计时器到期时调用 shell_，却必须声明在它之前：构造 shell_ 时要把它们转换成
  // 基类引用，对象还没有开始构造时这样转换是未定义行为。它们在 shell_ 之后析构是安全的：
  // 定时器只由 shell_ 启动，销毁时执行器已经停止，不会再到期。
  RosTimerPort timer_port_;
  RosResponseTimerPort response_timer_port_;

  ServerShell shell_;

  // 声明在最后，先释放：回调会用到上面的全部成员。节点只弱引用它们，由这里持有。
  rclcpp::Service<wcs_interfaces::srv::SubmitOrder>::SharedPtr submit_order_;
  rclcpp::Service<wcs_interfaces::srv::CancelOrder>::SharedPtr cancel_order_;
  rclcpp::Service<wcs_interfaces::srv::ResolveOrder>::SharedPtr resolve_order_;
  rclcpp::Service<wcs_interfaces::srv::ReleaseAmr>::SharedPtr release_amr_;
  rclcpp::Service<wcs_interfaces::srv::GetOrder>::SharedPtr get_order_;
  rclcpp::Service<wcs_interfaces::srv::GetAmr>::SharedPtr get_amr_;
  rclcpp::TimerBase::SharedPtr poll_timer_;  // start_polling 之前为空
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__WCS_SERVER_NODE_HPP_
