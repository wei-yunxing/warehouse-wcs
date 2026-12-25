// 停止受理之后设备状态记录的实现。

#include "wcs_server/device_observations.hpp"

#include <map>
#include <optional>
#include <string>

namespace wcs
{
namespace server
{

void DeviceObservations::record(const core::DeviceOnline & event)
{
  observations_[event.device_id].is_online = true;
}

void DeviceObservations::record(const core::DeviceOffline & event)
{
  DeviceObservation & observation = observations_[event.device_id];
  observation.is_online = false;
  observation.is_ready = false;
}

void DeviceObservations::record(const core::DeviceReadyChanged & event)
{
  observations_[event.device_id].is_ready = event.ready;
}

std::optional<DeviceObservation> DeviceObservations::find(const std::string & device_id) const
{
  const auto found = observations_.find(device_id);
  if (found == observations_.end()) {
    return std::nullopt;
  }
  return found->second;
}

const std::map<std::string, DeviceObservation> & DeviceObservations::all() const
{
  return observations_;
}

}  // namespace server
}  // namespace wcs
