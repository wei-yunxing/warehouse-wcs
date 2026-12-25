// 停止受理之后，外壳看到的设备在线、就绪状态（04 第 4.6 节，03 第 7 节）。
//
// 停止之后内核状态已冻结，这些变化不交给内核，单独记在这里，与冻结的内核标志分开显示。
// 不是设备轮询保存的上一轮结果，也不改变它。

#ifndef WCS_SERVER__DEVICE_OBSERVATIONS_HPP_
#define WCS_SERVER__DEVICE_OBSERVATIONS_HPP_

#include <map>
#include <optional>
#include <string>

#include "wcs_core/events.hpp"

namespace wcs
{
namespace server
{

/// 一台设备最后看到的状态。停止之后没有看到过的那一项为空。
struct DeviceObservation
{
  std::optional<bool> is_online;
  std::optional<bool> is_ready;
};

class DeviceObservations
{
public:
  void record(const core::DeviceOnline & event);

  /// 离线同时清除就绪，与内核的规则相同（V05）。
  void record(const core::DeviceOffline & event);

  void record(const core::DeviceReadyChanged & event);

  /// @return 停止之后没有看到过这台设备的变化时返回 std::nullopt
  std::optional<DeviceObservation> find(const std::string & device_id) const;

  /// 全部记录，按设备编号排序。引用在本对象存续期间有效，内容随之后的记录而变。
  const std::map<std::string, DeviceObservation> & all() const;

private:
  std::map<std::string, DeviceObservation> observations_;  // 设备编号 → 最后看到的状态
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__DEVICE_OBSERVATIONS_HPP_
