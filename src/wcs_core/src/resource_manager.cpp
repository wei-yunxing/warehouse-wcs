// 资源与车辆管理的实现，见 resource_manager.hpp。

#include "wcs_core/resource_manager.hpp"

#include <map>
#include <optional>
#include <string>

#include "wcs_core/models.hpp"

namespace wcs
{
namespace core
{

bool ResourceManager::has_device(const std::string & device_id) const
{
  return vehicles_.find(device_id) != vehicles_.end() ||
         stations_.find(device_id) != stations_.end();
}

ResourceResult ResourceManager::add_vehicle(const std::string & amr_id)
{
  if (amr_id.empty()) {
    return ResourceResult::INVALID_ARGUMENT;
  }
  // 重复登记不能覆盖：覆盖会把已有的在线、就绪标志悄悄重置。
  if (has_device(amr_id)) {
    return ResourceResult::DUPLICATE_DEVICE;
  }
  Vehicle vehicle;
  vehicle.amr_id = amr_id;
  vehicles_.emplace(amr_id, vehicle);
  return ResourceResult::OK;
}

ResourceResult ResourceManager::add_station(const std::string & station_id)
{
  if (station_id.empty()) {
    return ResourceResult::INVALID_ARGUMENT;
  }
  if (has_device(station_id)) {
    return ResourceResult::DUPLICATE_DEVICE;
  }
  Station station;
  station.station_id = station_id;
  stations_.emplace(station_id, station);
  return ResourceResult::OK;
}

ResourceResult ResourceManager::set_device_online(const std::string & device_id, bool online)
{
  if (device_id.empty()) {
    return ResourceResult::INVALID_ARGUMENT;
  }
  // V05、E6：这里只改标志，不碰车辆状态和持有者表。
  const auto vehicle_it = vehicles_.find(device_id);
  if (vehicle_it != vehicles_.end()) {
    vehicle_it->second.online = online;
    return ResourceResult::OK;
  }
  const auto station_it = stations_.find(device_id);
  if (station_it != stations_.end()) {
    station_it->second.online = online;
    return ResourceResult::OK;
  }
  return ResourceResult::UNKNOWN_DEVICE;
}

ResourceResult ResourceManager::set_device_ready(const std::string & device_id, bool ready)
{
  if (device_id.empty()) {
    return ResourceResult::INVALID_ARGUMENT;
  }
  const auto vehicle_it = vehicles_.find(device_id);
  if (vehicle_it != vehicles_.end()) {
    vehicle_it->second.ready = ready;
    return ResourceResult::OK;
  }
  const auto station_it = stations_.find(device_id);
  if (station_it != stations_.end()) {
    station_it->second.ready = ready;
    return ResourceResult::OK;
  }
  return ResourceResult::UNKNOWN_DEVICE;
}

bool ResourceManager::is_amr_available(const std::string & amr_id) const
{
  const auto it = vehicles_.find(amr_id);
  if (it == vehicles_.end()) {
    return false;
  }
  const Vehicle & vehicle = it->second;
  return vehicle.state == VehicleState::AVAILABLE && vehicle.online && vehicle.ready;
}

bool ResourceManager::is_station_idle(const std::string & station_id) const
{
  const auto it = stations_.find(station_id);
  if (it == stations_.end()) {
    return false;
  }
  const Station & station = it->second;
  const bool has_owner = station_owners_.find(station_id) != station_owners_.end();
  return !has_owner && station.online && station.ready;
}

std::optional<Vehicle> ResourceManager::find_vehicle(const std::string & amr_id) const
{
  const auto it = vehicles_.find(amr_id);
  if (it == vehicles_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<Station> ResourceManager::find_station(const std::string & station_id) const
{
  const auto it = stations_.find(station_id);
  if (it == stations_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<std::string> ResourceManager::owner_of_amr(const std::string & amr_id) const
{
  const auto it = amr_owners_.find(amr_id);
  if (it == amr_owners_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<std::string> ResourceManager::owner_of_station(const std::string & station_id) const
{
  const auto it = station_owners_.find(station_id);
  if (it == station_owners_.end()) {
    return std::nullopt;
  }
  return it->second;
}

}  // namespace core
}  // namespace wcs
