// 工作站驱动的 ROS 实现：把装卸目标转成 StationOperation 动作（03 第 5 节，05 第 1.1、1.3 节）。
// 只转换消息和上报事实，结果算不算业务结果由外壳判断（04 第 4.5 节“工作站结果契约”）。

#ifndef WCS_SERVER__ROS_STATION_DRIVER_HPP_
#define WCS_SERVER__ROS_STATION_DRIVER_HPP_

#include <functional>
#include <map>
#include <string>

#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "wcs_interfaces/action/station_operation.hpp"

#include "wcs_server/device_config.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/operation_records.hpp"

namespace wcs
{
namespace server
{

/// 每个工作站一个动作客户端，动作名为 `/stations/<工作站编号>/operate`。
///
/// 不加锁：全部成员函数和动作回调须在同一个执行器线程中运行。
/// 销毁之前执行器必须已经停止，之后也不再用它收发（09 第 2.6 节）：执行器会暂时持有
/// 已就绪、还没有执行的客户端，这时再收发，回调访问的是已经销毁的对象。
///
/// 不保存目标句柄：装卸不取消，用不到它；等待结果期间，客户端自己持有句柄。
///
/// 已知局限（04 第 4.5 节）：受理之后，客户端请求结果失败时没有通知，
/// 表现为“受理后一直没有结果”。
class RosStationDriver : public StationDriver
{
public:
  /// 引用的对象由调用方持有，必须比本对象活得更久。
  ///
  /// @param node      用来创建动作客户端
  /// @param config    已校验通过的设备配置，工作站编号取自这里
  /// @param sink      动作回调的内容都交给它执行
  /// @param write_log 立即写一条运行日志，只用于通信异常的说明
  RosStationDriver(
    rclcpp::Node & node, const DeviceConfig & config, DeviceFactSink & sink,
    const std::function<void(const WriteLog &)> & write_log);

  // 动作回调捕获了 this，复制之后会指向原来的对象。
  RosStationDriver(const RosStationDriver &) = delete;
  RosStationDriver & operator=(const RosStationDriver &) = delete;

  bool has_device(const std::string & station_id) const override;

  /// @throws std::logic_error 不认识这个工作站
  ServerCheck check_server(const std::string & station_id) override;

  /// @throws std::logic_error 不认识这个工作站，或操作类型不是装货、卸货；这时没有调用通信库
  SendCall send_op(const StationGoal & goal) override;

private:
  using StationOperation = wcs_interfaces::action::StationOperation;
  using StationClient = rclcpp_action::Client<StationOperation>;
  using StationGoalHandle = rclcpp_action::ClientGoalHandle<StationOperation>;

  /// @throws std::logic_error 不认识这个工作站
  StationClient & get_client(const std::string & station_id) const;

  /// 两个动作回调的内容，都在 DeviceFactSink::run_callback 中执行。
  void handle_goal_response(const std::string & op_id, bool is_accepted);
  void handle_result(const std::string & op_id, const StationGoalHandle::WrappedResult & result);

  DeviceFactSink & sink_;
  std::function<void(const WriteLog &)> write_log_;
  rclcpp::Context::SharedPtr context_;  // 与节点共享，只用来查是否有效
  // 声明在最后，先释放：动作回调会用到上面的成员。客户端由本对象和节点的回调组共同使用。
  std::map<std::string, StationClient::SharedPtr> clients_;  // 按工作站编号
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__ROS_STATION_DRIVER_HPP_
