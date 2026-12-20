// DeviceStatus 的内容（05 第 1.3 节）。只生成内容，不发布。
//
// 只读取内核状态，不判断系统是否已停止受理，也不读 DeviceObservations：
// 停止期间在线、就绪取的是冻结的内核标志（04 第 4.6 节）。
// 发现的损坏写在 damages 中，由调用方交给 EventProcessor::report_problems。

#ifndef WCS_SERVER__DEVICE_STATUS_VIEW_HPP_
#define WCS_SERVER__DEVICE_STATUS_VIEW_HPP_

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"

namespace wcs
{
namespace server
{

/// 设备对外的状态，数值与 05 DeviceStatus 的常量相同。
enum class DeviceState : std::uint8_t
{
  NONE = 0,  // 没有可用的值：state 已列入 unavailable_fields
  READY = 1,
  BUSY = 2,
  ERROR = 3,
  OFFLINE = 4
};

/// 一台设备的状态，字段与 05 DeviceStatus 相同；damages 不对外。
struct DeviceStatusView
{
  std::string device_id;
  std::string protocol;
  DeviceState state = DeviceState::NONE;
  bool is_online = false;
  bool is_ready = false;
  std::string current_op_id;  // 这台设备正在执行的操作，没有为空
  std::vector<std::string> unavailable_fields;  // 对外的字段名，按消息定义中的顺序
  std::vector<std::string> damages;             // 每处损坏的说明，带原始值
};

/// 生成一轮的全部设备状态，先车辆后工作站，各按编号排序。
///
/// 状态副本中没有工作站的在线、就绪标志，所以另外传入。两个参数须在同一次回调内取得，
/// 中间不处理其他事件，才是同一时刻的内容。
///
/// @param state    内核状态的副本
/// @param stations 内核中的全部工作站（ResourceManager::stations()）
std::vector<DeviceStatusView> make_device_status_views(
  const core::CoreStateCopy & state, const std::map<std::string, core::Station> & stations);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__DEVICE_STATUS_VIEW_HPP_
