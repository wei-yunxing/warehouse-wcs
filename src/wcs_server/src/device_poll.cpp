// 设备轮询的实现。

#include "wcs_server/device_poll.hpp"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 把一次检查的返回值换成是否在线。检查报错按离线处理，并记一条警告（03 第 5 节）。
bool to_online(ServerCheck check, const std::string & device_id, std::vector<WriteLog> & logs)
{
  if (check == ServerCheck::CHECK_FAILED) {
    logs.push_back(
      WriteLog{LogLevel::WARNING, "设备 " + device_id + "：可用性检查报错，本轮按离线处理"});
  }
  return check == ServerCheck::READY;
}

/// 比较两轮结果，把变化的编号按顺序追加到两个列表。两个表的键相同。
void collect_changes(
  const std::map<std::string, bool> & last, const std::map<std::string, bool> & now,
  std::vector<std::string> & went_offline, std::vector<std::string> & came_online)
{
  for (const auto & entry : now) {
    const std::string & device_id = entry.first;
    const bool is_online = entry.second;
    if (is_online == last.at(device_id)) {
      continue;
    }
    if (is_online) {
      came_online.push_back(device_id);
    } else {
      went_offline.push_back(device_id);
    }
  }
}

}  // namespace

DevicePoll::DevicePoll(
  const std::set<std::string> & amr_ids, const std::set<std::string> & station_ids,
  AmrDriver & amr_driver, StationDriver & station_driver, FactQueue & queue,
  const std::function<bool()> & is_shutdown_requested)
: amr_driver_(amr_driver),
  station_driver_(station_driver),
  queue_(queue),
  is_shutdown_requested_(is_shutdown_requested)
{
  for (const std::string & amr_id : amr_ids) {
    amr_online_[amr_id] = false;
  }
  for (const std::string & station_id : station_ids) {
    station_online_[station_id] = false;
  }
}

std::vector<WriteLog> DevicePoll::run_round()
{
  std::vector<WriteLog> logs;
  // 关闭请求提出后不再开始新的一轮（05 第 1.3 节）。
  if (is_shutdown_requested_()) {
    return logs;
  }

  // 先查完所有设备，结果写在副本里：中途抛出异常时上一轮结果保持原样。
  OnlineMap amr_now = amr_online_;
  for (auto & entry : amr_now) {
    entry.second = to_online(amr_driver_.check_server(entry.first), entry.first, logs);
  }
  OnlineMap station_now = station_online_;
  for (auto & entry : station_now) {
    entry.second = to_online(station_driver_.check_server(entry.first), entry.first, logs);
  }

  std::vector<std::string> went_offline;
  std::vector<std::string> came_online;
  collect_changes(amr_online_, amr_now, went_offline, came_online);
  collect_changes(station_online_, station_now, went_offline, came_online);
  amr_online_ = amr_now;
  station_online_ = station_now;

  // 先投离线，再投上线：不把本轮已经看到离线的设备分配出去（03 第 5 节）。
  for (const std::string & device_id : went_offline) {
    queue_.push(core::DeviceOffline{device_id});  // V05、E6
  }
  for (const std::string & device_id : came_online) {
    queue_.push(core::DeviceOnline{device_id});  // E6
    queue_.push(core::DeviceReadyChanged{device_id, true});  // 在线即就绪
  }
  // 没有变化也放：处理到它时发布设备状态（05 第 1.3 节）。
  queue_.push(PollRoundEnded{});
  return logs;
}

}  // namespace server
}  // namespace wcs
