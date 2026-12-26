// 设备轮询：由动作服务器的可用性推出设备上线、离线（03 第 5 节“设备在线、就绪的产生方式”）。

#ifndef WCS_SERVER__DEVICE_POLL_HPP_
#define WCS_SERVER__DEVICE_POLL_HPP_

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "wcs_server/device_drivers.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/operation_records.hpp"

namespace wcs
{
namespace server
{

/// 一轮一轮地检查全部已登记设备，把有变化的部分写成事实放进待处理队列。
///
/// 本类只和自己保存的上一轮结果比较，不读内核的标志，也不知道系统是否已停止受理：
/// 停止之后的事实由处理路径只做记录（04 第 4.6 节）。
/// 保存的结果与 DeviceObservations 是两份记录，互不读取。
class DevicePoll
{
public:
  /// 驱动和队列由调用方持有，必须比本对象活得更久。上一轮结果的初值全部为离线。
  ///
  /// @param amr_ids     已登记的车辆编号
  /// @param station_ids 已登记的工作站编号
  /// @param is_shutdown_requested 查询关闭标志
  /// @param is_context_valid      查询通信上下文是否有效
  DevicePoll(
    const std::set<std::string> & amr_ids, const std::set<std::string> & station_ids,
    AmrDriver & amr_driver, StationDriver & station_driver, FactQueue & queue,
    const std::function<bool()> & is_shutdown_requested,
    const std::function<bool()> & is_context_valid);

  /// 检查一轮，先车辆后工作站，各按编号排序。
  ///
  /// 放进队列的顺序：全部 DeviceOffline；每台上线设备的 DeviceOnline 和
  /// DeviceReadyChanged(true)；PollRoundEnded。没有变化时只放 PollRoundEnded。
  /// 已提出关闭请求时不检查，什么也不放。
  ///
  /// 调用前应先清空队列（03 第 7 节），由 FactLoop::drain_then_run 完成。
  /// 驱动抛出的异常原样传给调用方。抛出异常时，本轮结果没有保存，队列也没有改动。
  ///
  /// @return 这一轮要写的日志
  /// @throws std::runtime_error 没有关闭请求而通信上下文已经失效，这一轮一台也没有检查
  std::vector<WriteLog> run_round();

private:
  /// 设备编号 → 是否在线。std::map 按编号排序，遍历顺序因此固定。
  using OnlineMap = std::map<std::string, bool>;

  AmrDriver & amr_driver_;
  StationDriver & station_driver_;
  FactQueue & queue_;
  std::function<bool()> is_shutdown_requested_;
  std::function<bool()> is_context_valid_;
  OnlineMap amr_online_;      // 上一轮的车辆结果
  OnlineMap station_online_;  // 上一轮的工作站结果
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__DEVICE_POLL_HPP_
