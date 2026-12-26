// AMR 驱动的 Nav2 实现：把导航目标转成 NavigateToPose 动作（03 第 5 节，05 第 1.1 节）。
// 只转换消息和上报事实，受理、结果意味着什么由外壳判断（04 第 4.5 节）。

#ifndef WCS_SERVER__NAV2_DRIVER_HPP_
#define WCS_SERVER__NAV2_DRIVER_HPP_

#include <functional>
#include <map>
#include <string>

#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"

#include "wcs_server/device_config.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/operation_records.hpp"

namespace wcs
{
namespace server
{

/// 每辆车一个动作客户端，动作名为 `/<车辆编号>/navigate_to_pose`。
///
/// 不加锁：全部成员函数和动作回调须在同一个执行器线程中运行。
/// 销毁之前执行器必须已经停止，之后也不再用它收发（09 第 2.6 节）：执行器会暂时持有
/// 已就绪、还没有执行的客户端，这时再收发，回调访问的是已经销毁的对象。
///
/// 已知局限（04 第 4.5 节）：受理之后，客户端请求结果失败时没有通知，
/// 表现为“受理后一直没有结果”。
class Nav2Driver : public AmrDriver
{
public:
  /// 引用的对象由调用方持有，必须比本对象活得更久。
  ///
  /// @param node      用来创建动作客户端
  /// @param config    已校验通过的设备配置，车辆编号和工作站位姿取自这里
  /// @param sink      动作回调的内容都交给它执行
  /// @param write_log 立即写一条运行日志，只用于通信异常的说明
  Nav2Driver(
    rclcpp::Node & node, const DeviceConfig & config, DeviceFactSink & sink,
    const std::function<void(const WriteLog &)> & write_log);

  // 动作回调捕获了 this，复制之后会指向原来的对象。
  Nav2Driver(const Nav2Driver &) = delete;
  Nav2Driver & operator=(const Nav2Driver &) = delete;

  bool has_device(const std::string & amr_id) const override;

  /// @throws std::logic_error 不认识这辆车
  ServerCheck check_server(const std::string & amr_id) override;

  /// @throws std::logic_error 不认识这辆车或目标工作站，这时没有调用通信库
  SendCall send_nav(const NavGoal & goal) override;

  /// 目标已有结果时，客户端不再认得它，返回 CALL_FAILED（04 第 4.5 节）。
  /// @throws std::logic_error 这个操作没有被受理过，这时没有调用通信库
  SendCall cancel_nav(const std::string & op_id) override;

private:
  using NavigateToPose = nav2_msgs::action::NavigateToPose;
  using NavClient = rclcpp_action::Client<NavigateToPose>;
  using NavGoalHandle = rclcpp_action::ClientGoalHandle<NavigateToPose>;

  /// 一个已受理的目标。
  struct AcceptedGoal
  {
    std::string amr_id;
    NavGoalHandle::SharedPtr handle;
  };

  /// @throws std::logic_error 不认识这辆车
  NavClient & get_client(const std::string & amr_id) const;

  /// 三个动作回调的内容，都在 DeviceFactSink::run_callback 中执行。
  void handle_goal_response(
    const std::string & op_id, const std::string & amr_id,
    const NavGoalHandle::SharedPtr & handle);
  void handle_result(const std::string & op_id, const NavGoalHandle::WrappedResult & result);
  void handle_cancel_reply(
    const std::string & op_id, const rclcpp_action::GoalUUID & goal_id,
    const NavClient::CancelResponse & response);

  DeviceFactSink & sink_;
  std::function<void(const WriteLog &)> write_log_;
  rclcpp::Context::SharedPtr context_;        // 与节点共享，只用来查是否有效
  std::map<std::string, StationPose> poses_;  // 按工作站编号
  // 已受理的目标，按操作号。取消时要用句柄，而客户端只弱引用它，所以由这里保存。
  // 一次运行内不删除：收到结果之后仍可能来取消，那时要能区分“目标已结束”和“从未受理”。
  std::map<std::string, AcceptedGoal> accepted_goals_;
  // 声明在最后，先释放：动作回调会用到上面的成员。客户端由本对象和节点的回调组共同使用。
  std::map<std::string, NavClient::SharedPtr> clients_;  // 按车辆编号
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__NAV2_DRIVER_HPP_
