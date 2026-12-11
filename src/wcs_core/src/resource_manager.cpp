// 资源与车辆管理的实现，见 resource_manager.hpp。

#include "wcs_core/resource_manager.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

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

ResourceResult ResourceManager::check_station_free(const std::string & station_id) const
{
  const auto it = stations_.find(station_id);
  if (it == stations_.end()) {
    return ResourceResult::UNKNOWN_STATION;
  }
  // I2：持有者表里已经有这个工作站，就不能再给别的订单
  if (station_owners_.find(station_id) != station_owners_.end()) {
    return ResourceResult::STATION_HELD;
  }
  if (!it->second.online) {
    return ResourceResult::STATION_OFFLINE;
  }
  if (!it->second.ready) {
    return ResourceResult::STATION_NOT_READY;
  }
  return ResourceResult::OK;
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
  // 离线时就绪标志同时清零（04 第 2.1 节），不看原来是否在线。上线时不改就绪标志：
  // 离线期间收到的就绪报告会保留，没收到的话，要等设备报告就绪后才能分配。
  const auto vehicle_it = vehicles_.find(device_id);
  if (vehicle_it != vehicles_.end()) {
    vehicle_it->second.online = online;
    if (!online) {
      vehicle_it->second.ready = false;
    }
    return ResourceResult::OK;
  }
  const auto station_it = stations_.find(device_id);
  if (station_it != stations_.end()) {
    station_it->second.online = online;
    if (!online) {
      station_it->second.ready = false;
    }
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
  return check_station_free(station_id) == ResourceResult::OK;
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

ResourceResult ResourceManager::try_acquire_all(
  const std::string & order_id, const std::string & amr_id,
  const std::string & source_station, const std::string & dest_station)
{
  if (order_id.empty() || amr_id.empty() || source_station.empty() || dest_station.empty() ||
    source_station == dest_station)
  {
    return ResourceResult::INVALID_ARGUMENT;
  }

  // 一个订单只申请一次。重复申请说明调用方的逻辑出错了，不能默默再拿一份。
  const HeldResources already_held = held_by(order_id);
  if (already_held.amr_id.has_value() || !already_held.station_ids.empty()) {
    return ResourceResult::ORDER_ALREADY_HOLDS;
  }

  // ADR-05：下面只检查，不修改任何东西；三项全部通过后才一次性写入。
  const auto vehicle_it = vehicles_.find(amr_id);
  if (vehicle_it == vehicles_.end()) {
    return ResourceResult::UNKNOWN_AMR;
  }
  const Vehicle & vehicle = vehicle_it->second;
  // 不写 default：新增状态后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (vehicle.state) {
    case VehicleState::AVAILABLE:
      break;
    case VehicleState::ASSIGNED:
      return ResourceResult::AMR_ASSIGNED;  // I1
    case VehicleState::QUARANTINED:
      return ResourceResult::AMR_QUARANTINED;  // I1
  }
  if (vehicle.state != VehicleState::AVAILABLE) {
    return ResourceResult::AMR_ASSIGNED;  // 状态是强转出来的非法值，按不可分配处理
  }
  if (!vehicle.online) {
    return ResourceResult::AMR_OFFLINE;
  }
  if (!vehicle.ready) {
    return ResourceResult::AMR_NOT_READY;
  }

  const ResourceResult source_check = check_station_free(source_station);
  if (source_check != ResourceResult::OK) {
    return source_check;
  }
  const ResourceResult dest_check = check_station_free(dest_station);
  if (dest_check != ResourceResult::OK) {
    return dest_check;
  }

  // 检查全部通过，下面只有写入，不会再失败。
  // 车辆状态和持有者表必须同时修改（见头文件中的一致性规则）。
  amr_owners_[amr_id] = order_id;
  vehicles_.at(amr_id).state = VehicleState::ASSIGNED;  // V01
  station_owners_[source_station] = order_id;
  station_owners_[dest_station] = order_id;
  return ResourceResult::OK;
}

ResourceResult ResourceManager::release_station(
  const std::string & order_id, const std::string & station_id)
{
  if (order_id.empty() || station_id.empty()) {
    return ResourceResult::INVALID_ARGUMENT;
  }
  if (stations_.find(station_id) == stations_.end()) {
    return ResourceResult::UNKNOWN_STATION;
  }
  const auto owner_it = station_owners_.find(station_id);
  if (owner_it == station_owners_.end()) {
    return ResourceResult::NOT_HELD;
  }
  // 只有持有者能释放：否则一个订单的迟到处理可能放掉别的订单的资源（I2）
  if (owner_it->second != order_id) {
    return ResourceResult::NOT_OWNER;
  }
  station_owners_.erase(owner_it);
  return ResourceResult::OK;
}

ResourceResult ResourceManager::release_amr(
  const std::string & order_id, const std::string & amr_id)
{
  if (order_id.empty() || amr_id.empty()) {
    return ResourceResult::INVALID_ARGUMENT;
  }
  const auto vehicle_it = vehicles_.find(amr_id);
  if (vehicle_it == vehicles_.end()) {
    return ResourceResult::UNKNOWN_AMR;
  }
  const auto owner_it = amr_owners_.find(amr_id);
  if (owner_it == amr_owners_.end()) {
    return ResourceResult::NOT_HELD;
  }
  if (owner_it->second != order_id) {
    return ResourceResult::NOT_OWNER;
  }
  // 车辆状态和持有者表同时修改
  amr_owners_.erase(owner_it);
  vehicle_it->second.state = VehicleState::AVAILABLE;  // V02
  return ResourceResult::OK;
}

ResourceResult ResourceManager::quarantine_amr(
  const std::string & order_id, const std::string & amr_id, const std::string & nav_op_id)
{
  if (order_id.empty() || amr_id.empty() || nav_op_id.empty()) {
    return ResourceResult::INVALID_ARGUMENT;
  }
  const auto vehicle_it = vehicles_.find(amr_id);
  if (vehicle_it == vehicles_.end()) {
    return ResourceResult::UNKNOWN_AMR;
  }
  // 要先判断是否已在隔离：隔离中的车没有持有者，否则会被误报成 NOT_HELD，
  // 而且不能让第二次隔离覆盖第一次记下的操作号。
  if (vehicle_it->second.state == VehicleState::QUARANTINED) {
    return ResourceResult::ALREADY_QUARANTINED;
  }
  const auto owner_it = amr_owners_.find(amr_id);
  if (owner_it == amr_owners_.end()) {
    return ResourceResult::NOT_HELD;
  }
  if (owner_it->second != order_id) {
    return ResourceResult::NOT_OWNER;
  }

  // V03、I1：检查全部通过，下面三件事一起完成。
  amr_owners_.erase(owner_it);
  vehicle_it->second.state = VehicleState::QUARANTINED;
  vehicle_it->second.quarantine_op_id = nav_op_id;
  return ResourceResult::OK;
}

ResourceResult ResourceManager::release_quarantine_by_nav_result(
  const std::string & amr_id, const std::string & op_id)
{
  if (amr_id.empty() || op_id.empty()) {
    return ResourceResult::INVALID_ARGUMENT;
  }
  const auto vehicle_it = vehicles_.find(amr_id);
  if (vehicle_it == vehicles_.end()) {
    return ResourceResult::UNKNOWN_AMR;
  }
  Vehicle & vehicle = vehicle_it->second;
  // E5：车辆必须“当前仍处于隔离”。已经解除过隔离的车，再来的第二个结果不能再改它。
  if (vehicle.state != VehicleState::QUARANTINED) {
    return ResourceResult::NOT_QUARANTINED;
  }
  // 操作号必须是本次隔离记录的那个。optional 为空时比较结果也是“不相等”。
  if (vehicle.quarantine_op_id != op_id) {
    return ResourceResult::QUARANTINE_OP_MISMATCH;
  }
  vehicle.state = VehicleState::AVAILABLE;  // V04
  vehicle.quarantine_op_id.reset();
  return ResourceResult::OK;
}

ResourceResult ResourceManager::release_quarantine_by_operator(const std::string & amr_id)
{
  if (amr_id.empty()) {
    return ResourceResult::INVALID_ARGUMENT;
  }
  const auto vehicle_it = vehicles_.find(amr_id);
  if (vehicle_it == vehicles_.end()) {
    return ResourceResult::UNKNOWN_AMR;
  }
  Vehicle & vehicle = vehicle_it->second;
  // 05 ReleaseAmr：只对隔离中的车辆有效，其他状态一律拒绝
  if (vehicle.state != VehicleState::QUARANTINED) {
    return ResourceResult::NOT_QUARANTINED;
  }
  vehicle.state = VehicleState::AVAILABLE;  // V04
  vehicle.quarantine_op_id.reset();
  return ResourceResult::OK;
}

HeldResources ResourceManager::release_all(const std::string & order_id)
{
  // 先复制订单号，之后只用副本。参数是引用，调用方可能传入的正是持有者表里某一项的订单号
  // （例如取自 amr_owners()）；下面的 erase 删掉那一项后，引用就失效了，
  // 下一轮再拿它比较是未定义行为。
  const std::string owner = order_id;

  HeldResources released;
  if (owner.empty()) {
    return released;
  }

  // 一个订单最多持有一台 AMR（try_acquire_all 保证），这里用循环只是为了不依赖这个前提。
  for (auto it = amr_owners_.begin(); it != amr_owners_.end(); ) {
    if (it->second != owner) {
      ++it;
      continue;
    }
    const auto vehicle_it = vehicles_.find(it->first);
    if (vehicle_it != vehicles_.end()) {
      vehicle_it->second.state = VehicleState::AVAILABLE;  // V02
    }
    released.amr_id = it->first;
    it = amr_owners_.erase(it);  // erase 返回下一个元素，边遍历边删除要用它
  }

  for (auto it = station_owners_.begin(); it != station_owners_.end(); ) {
    if (it->second != owner) {
      ++it;
      continue;
    }
    released.station_ids.push_back(it->first);
    it = station_owners_.erase(it);
  }
  return released;
}

HeldResources ResourceManager::held_by(const std::string & order_id) const
{
  HeldResources held;
  if (order_id.empty()) {
    return held;
  }
  for (const auto & entry : amr_owners_) {
    if (entry.second == order_id) {
      held.amr_id = entry.first;
    }
  }
  for (const auto & entry : station_owners_) {
    if (entry.second == order_id) {
      held.station_ids.push_back(entry.first);
    }
  }
  return held;
}

}  // namespace core
}  // namespace wcs
