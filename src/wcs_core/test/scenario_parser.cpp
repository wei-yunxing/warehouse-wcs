// 场景文件解析的实现，声明与解析规则见 scenario_parser.hpp。
//
// 做法：每个映射先整个读成“键 -> 值”的表（顺便查出未知键和重复键），之后只从这张表取字段。
// yaml-cpp 本身不拒绝重复的键（按名字取值时只拿到第一个），所以必须自己查。

#include "scenario_parser.hpp"

#include <yaml-cpp/yaml.h>

#include <cstddef>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace wcs_test
{

namespace
{

// 映射中的一个字段。line 是键所在的行：值为空时，yaml-cpp 给值的行号指向下一行。
struct Field
{
  YAML::Node value;
  int line = 0;
};

// 一个已经检查过键的映射。
struct MapView
{
  std::string where;  // 在场景中的位置，例如 initial.amrs[0]
  int line = 0;       // 映射开始的行
  std::map<std::string, Field> fields;
};

// yaml-cpp 的行号从 0 起。
int line_of(const YAML::Node & node)
{
  return node.Mark().line + 1;
}

// 写失败信息。总是返回 false，方便调用处写 return fail(...)。
bool fail(const std::string & where, int line, const std::string & what, std::string & error)
{
  error = where + "（第 " + std::to_string(line) + " 行）：" + what;
  return false;
}

bool fail_field(
  const MapView & map, const std::string & key, const std::string & what, std::string & error)
{
  const auto it = map.fields.find(key);
  const int line = it == map.fields.end() ? map.line : it->second.line;
  return fail(map.where + "." + key, line, what, error);
}

bool has_field(const MapView & map, const std::string & key)
{
  return map.fields.count(key) != 0;
}

// 把节点读成映射：必须是映射，键是单个值，没有重复键，没有 allowed 之外的键。
bool read_map(
  const YAML::Node & node, const std::string & where, int line,
  const std::set<std::string> & allowed, MapView & map, std::string & error)
{
  map.where = where;
  map.line = line;
  if (!node.IsMap()) {
    return fail(where, line, "应当是映射（键: 值）", error);
  }
  for (auto it = node.begin(); it != node.end(); ++it) {
    const YAML::Node key_node = it->first;
    if (!key_node.IsScalar()) {
      return fail(where, line_of(key_node), "键应当是单个值", error);
    }
    const std::string key = key_node.Scalar();
    if (allowed.count(key) == 0) {
      return fail(where, line_of(key_node), "未知的键 \"" + key + "\"", error);
    }
    // 用 emplace 构造，不对已有的 YAML::Node 赋值：给节点赋值会改掉它指向的文档内容。
    if (!map.fields.emplace(key, Field{it->second, line_of(key_node)}).second) {
      return fail(where, line_of(key_node), "重复的键 \"" + key + "\"", error);
    }
  }
  return true;
}

// 取必填字段：缺少或为空值时失败。
const Field * require_field(const MapView & map, const std::string & key, std::string & error)
{
  const auto it = map.fields.find(key);
  if (it == map.fields.end()) {
    fail(map.where, map.line, "缺少字段 \"" + key + "\"", error);
    return nullptr;
  }
  if (it->second.value.IsNull()) {
    fail_field(map, key, "不能为空值（空字符串请写 \"\"）", error);
    return nullptr;
  }
  return &it->second;
}

// 字符串字段：取原样文字，不做类型转换（例如写 yes 得到的就是 "yes"）。
bool read_string(
  const MapView & map, const std::string & key, std::string & value, std::string & error)
{
  const Field * field = require_field(map, key, error);
  if (field == nullptr) {
    return false;
  }
  if (!field->value.IsScalar()) {
    return fail_field(map, key, "应当是单个值", error);
  }
  value = field->value.Scalar();
  return true;
}

// 不带引号、没有显式类型标签的单个值。布尔值和整数只接受这种写法。
bool is_plain_scalar(const YAML::Node & node)
{
  return node.IsScalar() && node.Tag() == "?";
}

bool read_bool(const MapView & map, const std::string & key, bool & value, std::string & error)
{
  const Field * field = require_field(map, key, error);
  if (field == nullptr) {
    return false;
  }
  // 不用 as<bool>()：它把 yes、on 等也当作布尔值。
  const bool is_plain = is_plain_scalar(field->value);
  if (is_plain && field->value.Scalar() == "true") {
    value = true;
    return true;
  }
  if (is_plain && field->value.Scalar() == "false") {
    value = false;
    return true;
  }
  return fail_field(map, key, "应当是不带引号的 true 或 false", error);
}

bool read_int(const MapView & map, const std::string & key, int & value, std::string & error)
{
  const Field * field = require_field(map, key, error);
  if (field == nullptr) {
    return false;
  }
  const std::string expected = "应当是不带引号的十进制非负整数";
  if (!is_plain_scalar(field->value)) {
    return fail_field(map, key, expected, error);
  }
  const std::string text = field->value.Scalar();
  // 逐字符检查，不用 as<int>()：它会把 010 按八进制读成 8，把 0x10 读成 16。
  const bool has_only_digits =
    !text.empty() && text.find_first_not_of("0123456789") == std::string::npos;
  const bool has_leading_zero = text.size() > 1 && text[0] == '0';
  if (!has_only_digits || has_leading_zero) {
    return fail_field(map, key, expected, error);
  }
  // int 最多 10 位；先限制长度，下面转成 long long 就不会溢出。
  if (text.size() > 10 || std::stoll(text) > std::numeric_limits<int>::max()) {
    return fail_field(map, key, "超出整数范围", error);
  }
  value = static_cast<int>(std::stoll(text));
  return true;
}

// 按名字取枚举值。from_name 是 scenario_model.hpp 中的对照函数。
template<typename Value>
bool read_enum(
  const MapView & map, const std::string & key,
  std::optional<Value>(*from_name)(const std::string &), Value & value, std::string & error)
{
  std::string name;
  if (!read_string(map, key, name, error)) {
    return false;
  }
  const std::optional<Value> found = from_name(name);
  if (!found.has_value()) {
    return fail_field(map, key, "不认识的取值 \"" + name + "\"", error);
  }
  value = *found;
  return true;
}

// ---------- initial ----------

// online、ready 可省略（默认 true）。
bool read_device_flags(const MapView & map, bool & online, bool & ready, std::string & error)
{
  if (has_field(map, "online") && !read_bool(map, "online", online, error)) {
    return false;
  }
  if (has_field(map, "ready") && !read_bool(map, "ready", ready, error)) {
    return false;
  }
  // 离线设备的就绪标志如何处理还没有定论（04 第 2.1 节 V05），场景不能构造这种初始状态。
  if (!online && ready) {
    return fail(map.where, map.line, "online 为 false 时必须同时写 ready: false", error);
  }
  return true;
}

bool parse_vehicle(
  const YAML::Node & node, const std::string & where, ScenarioVehicle & vehicle,
  std::string & error)
{
  MapView map;
  if (!read_map(node, where, line_of(node), {"id", "online", "ready"}, map, error)) {
    return false;
  }
  return read_string(map, "id", vehicle.id, error) &&
         read_device_flags(map, vehicle.online, vehicle.ready, error);
}

bool parse_station(
  const YAML::Node & node, const std::string & where, ScenarioStation & station,
  std::string & error)
{
  MapView map;
  if (!read_map(node, where, line_of(node), {"id", "role", "online", "ready"}, map, error)) {
    return false;
  }
  return read_string(map, "id", station.id, error) &&
         read_enum(map, "role", &station_role_from_name, station.role, error) &&
         read_device_flags(map, station.online, station.ready, error);
}

// params 的键就是 CoreParams 的五个字段；没写的保持默认值。
// 数值是否合理（例如尝试次数至少为 1）由 Orchestrator::configure 判断。
bool parse_params(const Field & field, CoreParams & params, std::string & error)
{
  MapView map;
  if (!read_map(
      field.value, "initial.params", field.line,
      {"nav_max_attempts", "nav_backoff_sec", "station_max_attempts", "station_backoff_sec",
        "cancel_timeout_sec"},
      map, error))
  {
    return false;
  }
  const std::map<std::string, int *> targets = {
    {"nav_max_attempts", &params.nav_max_attempts},
    {"nav_backoff_sec", &params.nav_backoff_sec},
    {"station_max_attempts", &params.station_max_attempts},
    {"station_backoff_sec", &params.station_backoff_sec},
    {"cancel_timeout_sec", &params.cancel_timeout_sec}};
  for (const auto & [key, target] : targets) {
    if (has_field(map, key) && !read_int(map, key, *target, error)) {
      return false;
    }
  }
  return true;
}

// 取一个必填的列表字段。允许空列表。
const Field * require_list(const MapView & map, const std::string & key, std::string & error)
{
  const Field * field = require_field(map, key, error);
  if (field != nullptr && !field->value.IsSequence()) {
    fail_field(map, key, "应当是列表", error);
    return nullptr;
  }
  return field;
}

bool parse_initial_node(
  const YAML::Node & node, int line, ScenarioInitial & initial, std::string & error)
{
  MapView map;
  if (!read_map(node, "initial", line, {"amrs", "stations", "params"}, map, error)) {
    return false;
  }
  const Field * vehicles = require_list(map, "amrs", error);
  if (vehicles == nullptr) {
    return false;
  }
  for (std::size_t i = 0; i < vehicles->value.size(); ++i) {
    ScenarioVehicle vehicle;
    const std::string where = "initial.amrs[" + std::to_string(i) + "]";
    if (!parse_vehicle(vehicles->value[i], where, vehicle, error)) {
      return false;
    }
    initial.vehicles.push_back(vehicle);
  }
  const Field * stations = require_list(map, "stations", error);
  if (stations == nullptr) {
    return false;
  }
  for (std::size_t i = 0; i < stations->value.size(); ++i) {
    ScenarioStation station;
    const std::string where = "initial.stations[" + std::to_string(i) + "]";
    if (!parse_station(stations->value[i], where, station, error)) {
      return false;
    }
    initial.stations.push_back(station);
  }
  if (has_field(map, "params")) {
    CoreParams params;
    if (!parse_params(map.fields.at("params"), params, error)) {
      return false;
    }
    initial.params = params;
  }
  return true;
}

// ---------- 事件 ----------
// 每种事件一个函数：先限定 args 允许的键，再逐个读取。

bool parse_order_submitted(
  const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  if (!read_map(
      node, "args", line, {"client_request_id", "source_station", "dest_station", "cargo_id"},
      args, error))
  {
    return false;
  }
  OrderSubmitted parsed;
  if (!read_string(args, "client_request_id", parsed.client_request_id, error) ||
    !read_string(args, "source_station", parsed.source_station, error) ||
    !read_string(args, "dest_station", parsed.dest_station, error) ||
    !read_string(args, "cargo_id", parsed.cargo_id, error))
  {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_cancel_requested(
  const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  CancelRequested parsed;
  if (!read_map(node, "args", line, {"order_id"}, args, error) ||
    !read_string(args, "order_id", parsed.order_id, error))
  {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_resolve_requested(
  const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  if (!read_map(
      node, "args", line, {"order_id", "cargo_location", "device_stopped", "abort", "note"},
      args, error))
  {
    return false;
  }
  ResolveRequested parsed;
  if (!read_string(args, "order_id", parsed.order_id, error) ||
    !read_enum(args, "cargo_location", &cargo_location_from_name, parsed.cargo_location, error) ||
    !read_bool(args, "device_stopped", parsed.device_stopped, error) ||
    !read_bool(args, "abort", parsed.abort, error))
  {
    return false;
  }
  if (has_field(args, "note") && !read_string(args, "note", parsed.note, error)) {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_release_amr_requested(
  const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  ReleaseAmrRequested parsed;
  if (!read_map(node, "args", line, {"amr_id", "note"}, args, error) ||
    !read_string(args, "amr_id", parsed.amr_id, error))
  {
    return false;
  }
  if (has_field(args, "note") && !read_string(args, "note", parsed.note, error)) {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_nav_finished(const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  NavFinished parsed;
  if (!read_map(node, "args", line, {"op_id", "result", "reason"}, args, error) ||
    !read_string(args, "op_id", parsed.op_id, error) ||
    !read_enum(args, "result", &nav_result_from_name, parsed.result, error))
  {
    return false;
  }
  if (has_field(args, "reason") && !read_string(args, "reason", parsed.reason, error)) {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_station_finished(
  const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  StationFinished parsed;
  if (!read_map(node, "args", line, {"op_id", "code"}, args, error) ||
    !read_string(args, "op_id", parsed.op_id, error) ||
    !read_enum(args, "code", &station_result_from_name, parsed.code, error))
  {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_timer_fired(const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  TimerFired parsed;
  if (!read_map(node, "args", line, {"timer_id", "generation"}, args, error) ||
    !read_string(args, "timer_id", parsed.timer_id, error) ||
    !read_int(args, "generation", parsed.generation, error))
  {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_device_online(const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  DeviceOnline parsed;
  if (!read_map(node, "args", line, {"device_id"}, args, error) ||
    !read_string(args, "device_id", parsed.device_id, error))
  {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_device_offline(const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  DeviceOffline parsed;
  if (!read_map(node, "args", line, {"device_id"}, args, error) ||
    !read_string(args, "device_id", parsed.device_id, error))
  {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_device_ready_changed(
  const YAML::Node & node, int line, Event & event, std::string & error)
{
  MapView args;
  DeviceReadyChanged parsed;
  if (!read_map(node, "args", line, {"device_id", "ready"}, args, error) ||
    !read_string(args, "device_id", parsed.device_id, error) ||
    !read_bool(args, "ready", parsed.ready, error))
  {
    return false;
  }
  event = parsed;
  return true;
}

bool parse_event_node(
  const std::string & event_name, const YAML::Node & node, int line, Event & event,
  std::string & error)
{
  using EventParser = bool (*)(const YAML::Node &, int, Event &, std::string &);
  const std::map<std::string, EventParser> parsers = {
    {"OrderSubmitted", &parse_order_submitted},
    {"CancelRequested", &parse_cancel_requested},
    {"ResolveRequested", &parse_resolve_requested},
    {"ReleaseAmrRequested", &parse_release_amr_requested},
    {"NavFinished", &parse_nav_finished},
    {"StationFinished", &parse_station_finished},
    {"TimerFired", &parse_timer_fired},
    {"DeviceOnline", &parse_device_online},
    {"DeviceOffline", &parse_device_offline},
    {"DeviceReadyChanged", &parse_device_ready_changed}};
  const auto it = parsers.find(event_name);
  if (it == parsers.end()) {
    return fail("event", line, "不认识的事件类型 \"" + event_name + "\"", error);
  }
  return it->second(node, line, event, error);
}

// ---------- 文本入口 ----------

// 读出唯一的一个 YAML 文档。YAML::Load 遇到多个文档时只取第一个、其余静默丢掉，
// 所以用 LoadAll 查数量。语法错误时抛 YAML::Exception，由调用方捕获。
std::optional<YAML::Node> load_single_document(const std::string & text, std::string & error)
{
  const std::vector<YAML::Node> documents = YAML::LoadAll(text);
  if (documents.size() != 1) {
    error = "应当恰好有一个 YAML 文档，实际有 " + std::to_string(documents.size()) + " 个";
    return std::nullopt;
  }
  return documents.front();
}

}  // namespace

bool parse_initial_text(
  const std::string & yaml_text, ScenarioInitial & initial, std::string & error)
{
  // yaml-cpp 用异常报告语法错误；在这里转成失败信息，不让测试程序崩溃。
  try {
    const std::optional<YAML::Node> node = load_single_document(yaml_text, error);
    if (!node.has_value()) {
      return false;
    }
    ScenarioInitial parsed;
    if (!parse_initial_node(*node, line_of(*node), parsed, error)) {
      return false;
    }
    initial = parsed;
    return true;
  } catch (const YAML::Exception & exception) {
    error = std::string("YAML 错误：") + exception.what();
    return false;
  }
}

bool parse_event_text(
  const std::string & event_name, const std::string & args_yaml_text, Event & event,
  std::string & error)
{
  try {
    const std::optional<YAML::Node> node = load_single_document(args_yaml_text, error);
    if (!node.has_value()) {
      return false;
    }
    return parse_event_node(event_name, *node, line_of(*node), event, error);
  } catch (const YAML::Exception & exception) {
    error = std::string("YAML 错误：") + exception.what();
    return false;
  }
}

}  // namespace wcs_test
