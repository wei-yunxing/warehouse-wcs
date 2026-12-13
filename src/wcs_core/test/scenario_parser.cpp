// 场景文件解析的实现，声明与解析规则见 scenario_parser.hpp。
//
// 做法：每个映射先整个读成“键 -> 值”的表（顺便查出未知键和重复键），之后只从这张表取字段。
// yaml-cpp 本身不拒绝重复的键（按名字取值时只拿到第一个），所以必须自己查。

#include "scenario_parser.hpp"

#include <yaml-cpp/eventhandler.h>
#include <yaml-cpp/yaml.h>

#include <cstddef>
#include <fstream>
#include <istream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <variant>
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
  std::string where;  // 字段路径，例如 initial.amrs[0]；步骤本身为空串（步号由外层写在前面）
  int line = 0;       // 映射开始的行
  std::map<std::string, Field> fields;
};

// 04 第 9 节 M1 列中的编号（T13、T19 只有部分分支属于 M1）。
// 场景的 covers 和报警的 cause 只能取这些。
const std::set<std::string> FIRST_STAGE_SPEC_IDS = {
  "T01", "T02", "T03", "T04", "T05", "T06", "T07", "T08", "T09", "T10", "T11", "T12", "T13",
  "T14", "T15", "T16", "T17", "T18", "T19", "T20", "T21", "T22", "T23", "T24", "T25", "T26",
  "T29", "T30", "T31",
  "V01", "V02", "V03", "V04", "V05",
  "E1", "E2", "E3", "E4", "E5", "E6",
  "A1", "A2", "A3", "A4", "A5",
  "I1", "I2", "I3", "I4", "I9"};

// 是否是规格编号的写法：T、V 后接两位数字，E、A、I 后接一位数字。
bool is_spec_id_format(const std::string & text)
{
  if (text.empty()) {
    return false;
  }
  std::size_t digit_count = 0;
  if (text[0] == 'T' || text[0] == 'V') {
    digit_count = 2;
  } else if (text[0] == 'E' || text[0] == 'A' || text[0] == 'I') {
    digit_count = 1;
  }
  return digit_count != 0 && text.size() == digit_count + 1 &&
         text.find_first_not_of("0123456789", 1) == std::string::npos;
}

// yaml-cpp 的行号从 0 起。
int line_of(const YAML::Node & node)
{
  return node.Mark().line + 1;
}

// 字段路径：上层路径加字段名。
std::string join_path(const std::string & where, const std::string & key)
{
  return where.empty() ? key : where + "." + key;
}

// 写失败信息。总是返回 false，方便调用处写 return fail(...)。
bool fail(const std::string & where, int line, const std::string & what, std::string & error)
{
  const std::string line_text = "第 " + std::to_string(line) + " 行";
  error = (where.empty() ? line_text : where + "（" + line_text + "）") + "：" + what;
  return false;
}

bool fail_field(
  const MapView & map, const std::string & key, const std::string & what, std::string & error)
{
  const auto it = map.fields.find(key);
  const int line = it == map.fields.end() ? map.line : it->second.line;
  return fail(join_path(map.where, key), line, what, error);
}

bool has_field(const MapView & map, const std::string & key)
{
  return map.fields.count(key) != 0;
}

// 把节点读成映射：必须是映射，键是单个值，没有重复键。键的取值不限（例如订单号）。
bool read_any_map(
  const YAML::Node & node, const std::string & where, int line, MapView & map,
  std::string & error)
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
    // yaml-cpp 不展开合并键，会把它当作普通的键：在订单号、设备编号的表里就成了一个编号。
    if (key == "<<") {
      return fail(where, line_of(key_node), "不支持合并键 \"<<\"", error);
    }
    // 用 emplace 构造，不对已有的 YAML::Node 赋值：给节点赋值会改掉它指向的文档内容。
    if (!map.fields.emplace(key, Field{it->second, line_of(key_node)}).second) {
      return fail(where, line_of(key_node), "重复的键 \"" + key + "\"", error);
    }
  }
  return true;
}

bool check_allowed_keys(
  const MapView & map, const std::set<std::string> & allowed, std::string & error)
{
  for (const auto & [key, field] : map.fields) {
    if (allowed.count(key) == 0) {
      return fail(map.where, field.line, "未知的键 \"" + key + "\"", error);
    }
  }
  return true;
}

// 键固定的映射：在 read_any_map 的基础上，不允许 allowed 之外的键。
bool read_map(
  const YAML::Node & node, const std::string & where, int line,
  const std::set<std::string> & allowed, MapView & map, std::string & error)
{
  return read_any_map(node, where, line, map, error) && check_allowed_keys(map, allowed, error);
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
  // 07 第 3.1 节：初始离线的设备必须写 ready: false。
  // 回放步骤中仍可在离线期间报告就绪（04 第 2.1 节）。
  if (!online && ready) {
    const std::string key = has_field(map, "ready") ? "ready" : "online";
    return fail_field(map, key, "online 为 false 时必须同时写 ready: false", error);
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
      node, "args", line,
      {"order_id", "active_op_id", "cargo_location", "device_stopped", "abort", "note"},
      args, error))
  {
    return false;
  }
  ResolveRequested parsed;
  // active_op_id 必填，但显式的空串可以通过：它由内核按操作号不一致拒绝（T26）
  if (!read_string(args, "order_id", parsed.order_id, error) ||
    !read_string(args, "active_op_id", parsed.active_op_id, error) ||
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
  // quarantine_op_id 必填，但显式的空串可以通过：它由内核按操作号不一致拒绝（04 第 3.4 节）
  if (!read_map(node, "args", line, {"amr_id", "quarantine_op_id", "note"}, args, error) ||
    !read_string(args, "amr_id", parsed.amr_id, error) ||
    !read_string(args, "quarantine_op_id", parsed.quarantine_op_id, error))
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

using EventParser = bool (*)(const YAML::Node &, int, Event &, std::string &);

// 按事件类型名取解析函数；不认识的名字返回空指针。
EventParser find_event_parser(const std::string & event_name)
{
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
  return it == parsers.end() ? nullptr : it->second;
}

std::string unknown_event_text(const std::string & event_name)
{
  return "不认识的事件类型 \"" + event_name + "\"";
}

// ---------- 文本入口 ----------

// 扫描 YAML 的事件流，记下每个文档的起始行，以及不支持的写法（显式 tag、anchor、alias）。
//
// 这些写法要在加载成 YAML::Node 之前查：alias 加载后与原节点是同一个，行号是定义处的；
// 有些显式 tag 加载后的 Tag() 与不写一样（!<?> 得到 "?"，! 和 !<!> 得到 "!"）。
// 事件给出的位置是节点的第一个字符，tag 和 anchor 也算在内，所以看原文那个位置是不是 '!'，
// 就能认出全部显式 tag：不带引号的内容不能以 '!' 开头，带引号的以引号开头。
// 这要求位置与原文逐字节对应，所以先拒绝 BOM 和其他编码（见 load_single_document）。
//
// 说明：tag 写在 anchor 后面时只报 anchor；tag 和 anchor 分写在两行时报第一个的行；
// %YAML、%TAG 指令本身不拒绝，用 %TAG 定义的 tag 照样拒绝；不合法的 UTF-8 字节不检查，
// 原样当作字符串内容。
class StrictScanner : public YAML::EventHandler
{
public:
  explicit StrictScanner(const std::string & text)
  : text_(text)
  {
  }

  const std::vector<int> & document_lines() const
  {
    return document_lines_;
  }

  // 全部问题拼成一句；没有问题时为空串。
  std::string problems() const
  {
    std::string joined;
    for (const std::string & problem : problems_) {
      joined += (joined.empty() ? "" : "；") + problem;
    }
    return joined;
  }

  void OnDocumentStart(const YAML::Mark & mark) override
  {
    document_lines_.push_back(mark.line + 1);
  }

  void OnDocumentEnd() override {}

  void OnNull(const YAML::Mark & mark, YAML::anchor_t anchor) override
  {
    check_node(mark, anchor);
  }

  void OnAlias(const YAML::Mark & mark, YAML::anchor_t) override
  {
    add_problem(mark, "不支持 alias（*）");
  }

  void OnScalar(
    const YAML::Mark & mark, const std::string &, YAML::anchor_t anchor,
    const std::string &) override
  {
    check_node(mark, anchor);
  }

  void OnSequenceStart(
    const YAML::Mark & mark, const std::string &, YAML::anchor_t anchor,
    YAML::EmitterStyle::value) override
  {
    check_node(mark, anchor);
  }

  void OnSequenceEnd() override {}

  void OnMapStart(
    const YAML::Mark & mark, const std::string &, YAML::anchor_t anchor,
    YAML::EmitterStyle::value) override
  {
    check_node(mark, anchor);
  }

  void OnMapEnd() override {}

private:
  void check_node(const YAML::Mark & mark, YAML::anchor_t anchor)
  {
    if (anchor != 0) {
      add_problem(mark, "不支持 anchor（&）");
    }
    // 文件末尾的空值，位置在原文之后
    const bool is_inside = mark.pos >= 0 && static_cast<std::size_t>(mark.pos) < text_.size();
    if (is_inside && text_[static_cast<std::size_t>(mark.pos)] == '!') {
      add_problem(mark, "不支持显式 tag（!）");
    }
  }

  // 映射的第一个键带 tag 时，映射和键的位置相同，会报出两条一样的，只留一条。
  void add_problem(const YAML::Mark & mark, const std::string & what)
  {
    const std::string problem = "第 " + std::to_string(mark.line + 1) + " 行：" + what;
    if (problems_.empty() || problems_.back() != problem) {
      problems_.push_back(problem);
    }
  }

  const std::string & text_;
  std::vector<int> document_lines_;
  std::vector<std::string> problems_;
};

// 是否是不带 BOM 的 UTF-8 的样子：不以 UTF-8 或 UTF-16 的 BOM 开头，没有 NUL 字节
// （yaml-cpp 会自动识别没有 BOM 的 UTF-16、UTF-32，它们的英文字符里一定有 NUL）。
bool has_supported_encoding(const std::string & text)
{
  for (const std::string bom : {"\xEF\xBB\xBF", "\xFE\xFF", "\xFF\xFE"}) {
    if (text.compare(0, bom.size(), bom) == 0) {
      return false;
    }
  }
  return text.find('\0') == std::string::npos;
}

// 读出唯一的一个 YAML 文档。YAML::Load 遇到多个文档时只取第一个、其余静默丢掉，
// 所以先扫描一遍查数量。语法错误时抛 YAML::Exception，由调用方捕获。
std::optional<YAML::Node> load_single_document(const std::string & text, std::string & error)
{
  if (!has_supported_encoding(text)) {
    error = "文件必须是不带 BOM 的 UTF-8，不能有 NUL 字节";
    return std::nullopt;
  }
  std::istringstream input(text);
  YAML::Parser parser(input);
  StrictScanner scanner(text);
  while (parser.HandleNextDocument(scanner)) {
  }
  const std::vector<int> & lines = scanner.document_lines();
  if (lines.size() != 1) {
    error = "应当恰好有一个 YAML 文档，实际有 " + std::to_string(lines.size()) + " 个";
    if (lines.size() > 1) {
      error += "，第二个从第 " + std::to_string(lines[1]) + " 行开始";
    }
    return std::nullopt;
  }
  error = scanner.problems();
  if (!error.empty()) {
    return std::nullopt;
  }
  return YAML::Load(text);
}

// ---------- 期望的命令 ----------
// 与事件一样，每种命令一个函数；除 type 外的字段全部必填。

bool parse_send_nav(const MapView & map, ExpectedCommand & command, std::string & error)
{
  SendNav parsed;
  if (!check_allowed_keys(map, {"type", "op_id", "amr_id", "target"}, error) ||
    !read_string(map, "op_id", parsed.op_id, error) ||
    !read_string(map, "amr_id", parsed.amr_id, error) ||
    !read_string(map, "target", parsed.target, error))
  {
    return false;
  }
  command = parsed;
  return true;
}

bool parse_cancel_nav(const MapView & map, ExpectedCommand & command, std::string & error)
{
  CancelNav parsed;
  if (!check_allowed_keys(map, {"type", "op_id"}, error) ||
    !read_string(map, "op_id", parsed.op_id, error))
  {
    return false;
  }
  command = parsed;
  return true;
}

bool parse_send_station_op(const MapView & map, ExpectedCommand & command, std::string & error)
{
  SendStationOp parsed;
  if (!check_allowed_keys(
      map, {"type", "op_id", "station_id", "amr_id", "op_type", "cargo_id"}, error) ||
    !read_string(map, "op_id", parsed.op_id, error) ||
    !read_string(map, "station_id", parsed.station_id, error) ||
    !read_string(map, "amr_id", parsed.amr_id, error) ||
    !read_enum(map, "op_type", &station_op_type_from_name, parsed.op_type, error) ||
    !read_string(map, "cargo_id", parsed.cargo_id, error))
  {
    return false;
  }
  command = parsed;
  return true;
}

bool parse_start_timer(const MapView & map, ExpectedCommand & command, std::string & error)
{
  StartTimer parsed;
  if (!check_allowed_keys(map, {"type", "timer_id", "duration_sec", "generation"}, error) ||
    !read_string(map, "timer_id", parsed.timer_id, error) ||
    !read_int(map, "duration_sec", parsed.duration_sec, error) ||
    !read_int(map, "generation", parsed.generation, error))
  {
    return false;
  }
  command = parsed;
  return true;
}

bool parse_cancel_timer(const MapView & map, ExpectedCommand & command, std::string & error)
{
  CancelTimer parsed;
  if (!check_allowed_keys(map, {"type", "timer_id"}, error) ||
    !read_string(map, "timer_id", parsed.timer_id, error))
  {
    return false;
  }
  command = parsed;
  return true;
}

// 报警的原因是长段中文，场景里只写它依据的规格编号 cause。
bool parse_raise_alarm(const MapView & map, ExpectedCommand & command, std::string & error)
{
  ExpectedAlarm parsed;
  if (!check_allowed_keys(map, {"type", "order_id", "cause"}, error) ||
    !read_string(map, "order_id", parsed.order_id, error) ||
    !read_string(map, "cause", parsed.cause, error))
  {
    return false;
  }
  if (!is_spec_id_format(parsed.cause)) {
    return fail_field(map, "cause", "应当是规格编号，例如 E4、T24", error);
  }
  if (FIRST_STAGE_SPEC_IDS.count(parsed.cause) == 0) {
    return fail_field(map, "cause", parsed.cause + " 不在 04 第 9 节 M1 列中", error);
  }
  command = parsed;
  return true;
}

bool parse_command(
  const YAML::Node & node, const std::string & where, ExpectedCommand & command,
  std::string & error)
{
  MapView map;
  std::string type;
  if (!read_any_map(node, where, line_of(node), map, error) ||
    !read_string(map, "type", type, error))
  {
    return false;
  }
  using CommandParser = bool (*)(const MapView &, ExpectedCommand &, std::string &);
  const std::map<std::string, CommandParser> parsers = {
    {"SendNav", &parse_send_nav},
    {"CancelNav", &parse_cancel_nav},
    {"SendStationOp", &parse_send_station_op},
    {"StartTimer", &parse_start_timer},
    {"CancelTimer", &parse_cancel_timer},
    {"RaiseAlarm", &parse_raise_alarm}};
  const auto it = parsers.find(type);
  if (it == parsers.end()) {
    return fail_field(map, "type", "不认识的命令类型 \"" + type + "\"", error);
  }
  return it->second(map, command, error);
}

bool read_commands(
  const MapView & map, std::vector<ExpectedCommand> & commands, std::string & error)
{
  const Field * list = require_list(map, "expect_commands", error);
  if (list == nullptr) {
    return false;
  }
  for (std::size_t i = 0; i < list->value.size(); ++i) {
    ExpectedCommand command;
    const std::string where = join_path(map.where, "expect_commands[" + std::to_string(i) + "]");
    if (!parse_command(list->value[i], where, command, error)) {
      return false;
    }
    commands.push_back(command);
  }
  return true;
}

// ---------- 应答与状态表 ----------

// 取一个必填的、值本身又是映射的字段。
bool read_child_map(
  const MapView & parent, const std::string & key, MapView & child, std::string & error)
{
  const Field * field = require_field(parent, key, error);
  return field != nullptr &&
         read_any_map(field->value, join_path(parent.where, key), field->line, child, error);
}

bool read_reply(const MapView & step, ExpectedReply & reply, std::string & error)
{
  MapView map;
  if (!read_child_map(step, "expect_reply", map, error) ||
    !check_allowed_keys(map, {"accepted", "reason", "order_id"}, error) ||
    !read_bool(map, "accepted", reply.accepted, error) ||
    !read_enum(map, "reason", &reply_reason_from_name, reply.reason, error))
  {
    return false;
  }
  if (has_field(map, "order_id")) {
    std::string order_id;
    if (!read_string(map, "order_id", order_id, error)) {
      return false;
    }
    reply.order_id = order_id;
  }
  return true;
}

// “编号 -> 状态名”的表，例如订单号 -> 订单状态、车辆编号 -> 车辆状态。
template<typename Value>
bool read_state_table(
  const MapView & parent, const std::string & key,
  std::optional<Value>(*from_name)(const std::string &),
  std::map<std::string, Value> & table, std::string & error)
{
  MapView map;
  if (!read_child_map(parent, key, map, error)) {
    return false;
  }
  for (const auto & entry : map.fields) {
    Value value{};
    if (!read_enum(map, entry.first, from_name, value, error)) {
      return false;
    }
    table.emplace(entry.first, value);
  }
  return true;
}

// “资源编号 -> 持有它的订单号”的表。
bool read_held_table(
  const MapView & parent, const std::string & key,
  std::map<std::string, std::string> & table, std::string & error)
{
  MapView map;
  if (!read_child_map(parent, key, map, error)) {
    return false;
  }
  for (const auto & entry : map.fields) {
    std::string order_id;
    if (!read_string(map, entry.first, order_id, error)) {
      return false;
    }
    table.emplace(entry.first, order_id);
  }
  return true;
}

// ---------- 步骤 ----------

// 只有这四种事件是服务请求，内核对它们给出应答。
bool is_service_request(const Event & event)
{
  return std::holds_alternative<OrderSubmitted>(event) ||
         std::holds_alternative<CancelRequested>(event) ||
         std::holds_alternative<ResolveRequested>(event) ||
         std::holds_alternative<ReleaseAmrRequested>(event);
}

// “只记录”的几种情形各自只会出现在特定事件上（04 第 3.1 节）：
// 重复、过期、已放弃、已结束用于设备结果；定时器只有过期。
bool is_logged_kind_allowed(const Event & event, LoggedKind kind)
{
  if (std::holds_alternative<NavFinished>(event) ||
    std::holds_alternative<StationFinished>(event))
  {
    return true;
  }
  return std::holds_alternative<TimerFired>(event) && kind == LoggedKind::STALE;
}

// 服务请求必须写 expect_reply，其他事件不能写。
bool read_step_reply(const MapView & map, ScenarioStep & step, std::string & error)
{
  if (!is_service_request(step.event)) {
    if (has_field(map, "expect_reply")) {
      return fail_field(map, "expect_reply", "只有服务请求才有应答", error);
    }
    return true;
  }
  if (!has_field(map, "expect_reply")) {
    return fail(map.where, map.line, "服务请求必须写 expect_reply", error);
  }
  ExpectedReply reply;
  if (!read_reply(map, reply, error)) {
    return false;
  }
  step.reply = reply;
  return true;
}

// expect_logged、expect_vehicles、expect_held 都可以不写。
bool read_step_optional_parts(const MapView & map, ScenarioStep & step, std::string & error)
{
  if (has_field(map, "expect_logged")) {
    LoggedKind kind = LoggedKind::STALE;
    if (!read_enum(map, "expect_logged", &logged_kind_from_name, kind, error)) {
      return false;
    }
    if (!is_logged_kind_allowed(step.event, kind)) {
      return fail_field(map, "expect_logged", "这种事件不能写 " + logged_kind_name(kind), error);
    }
    step.logged = kind;
  }
  if (has_field(map, "expect_vehicles")) {
    std::map<std::string, VehicleState> vehicle_states;
    if (!read_state_table(
        map, "expect_vehicles", &vehicle_state_from_name, vehicle_states, error))
    {
      return false;
    }
    step.vehicle_states = vehicle_states;
  }
  if (has_field(map, "expect_held")) {
    std::map<std::string, std::string> held;
    if (!read_held_table(map, "expect_held", held, error)) {
      return false;
    }
    step.held = held;
  }
  return true;
}

bool parse_step(const YAML::Node & node, ScenarioStep & step, std::string & error)
{
  MapView map;
  if (!read_map(
      node, "", line_of(node),
      {"event", "args", "expect_reply", "expect_state", "expect_commands", "expect_logged",
        "expect_vehicles", "expect_held"},
      map, error))
  {
    return false;
  }
  step.line = map.line;
  std::string event_name;
  if (!read_string(map, "event", event_name, error)) {
    return false;
  }
  // 先查事件名再取 args：名字写错时报 event 自己的行，不被 args 的问题掩盖。
  const EventParser parse_event = find_event_parser(event_name);
  if (parse_event == nullptr) {
    return fail_field(map, "event", unknown_event_text(event_name), error);
  }
  const Field * args = require_field(map, "args", error);
  if (args == nullptr || !parse_event(args->value, args->line, step.event, error)) {
    return false;
  }
  if (!read_step_reply(map, step, error)) {
    return false;
  }
  if (!read_state_table(map, "expect_state", &order_state_from_name, step.order_states, error)) {
    return false;
  }
  if (!read_commands(map, step.commands, error)) {
    return false;
  }
  return read_step_optional_parts(map, step, error);
}

// ---------- covers、最终状态、整个场景 ----------

bool read_covers(const MapView & map, std::vector<std::string> & covers, std::string & error)
{
  const Field * list = require_list(map, "covers", error);
  if (list == nullptr) {
    return false;
  }
  if (list->value.size() == 0) {
    return fail_field(map, "covers", "不能是空列表", error);
  }
  std::set<std::string> seen;
  for (std::size_t i = 0; i < list->value.size(); ++i) {
    const YAML::Node item = list->value[i];
    const std::string where = "covers[" + std::to_string(i) + "]";
    if (!item.IsScalar()) {
      return fail(where, line_of(item), "应当是单个值", error);
    }
    const std::string id = item.Scalar();
    if (!is_spec_id_format(id)) {
      return fail(where, line_of(item), "不是规格编号的写法：\"" + id + "\"", error);
    }
    if (FIRST_STAGE_SPEC_IDS.count(id) == 0) {
      return fail(where, line_of(item), id + " 不在 04 第 9 节 M1 列中", error);
    }
    if (!seen.insert(id).second) {
      return fail(where, line_of(item), "重复的编号 " + id, error);
    }
    covers.push_back(id);
  }
  return true;
}

bool read_final_order(
  const MapView & orders, const std::string & order_id, ExpectedFinalOrder & order,
  std::string & error)
{
  MapView map;
  if (!read_child_map(orders, order_id, map, error) ||
    !check_allowed_keys(map, {"state", "cargo_location"}, error))
  {
    return false;
  }
  if (!read_enum(map, "state", &order_state_from_name, order.state, error)) {
    return false;
  }
  return read_enum(map, "cargo_location", &cargo_location_from_name, order.cargo_location, error);
}

bool read_final(const MapView & root, ExpectedFinal & final_state, std::string & error)
{
  MapView map;
  MapView orders;
  if (!read_child_map(root, "expect_final", map, error) ||
    !check_allowed_keys(map, {"orders", "vehicles", "held"}, error) ||
    !read_child_map(map, "orders", orders, error))
  {
    return false;
  }
  for (const auto & entry : orders.fields) {
    ExpectedFinalOrder order;
    if (!read_final_order(orders, entry.first, order, error)) {
      return false;
    }
    final_state.orders.emplace(entry.first, order);
  }
  if (!read_state_table(
      map, "vehicles", &vehicle_state_from_name, final_state.vehicle_states, error))
  {
    return false;
  }
  return read_held_table(map, "held", final_state.held, error);
}

bool read_steps(const MapView & root, std::vector<ScenarioStep> & steps, std::string & error)
{
  const Field * list = require_list(root, "steps", error);
  if (list == nullptr) {
    return false;
  }
  if (list->value.size() == 0) {
    return fail_field(root, "steps", "不能是空列表", error);
  }
  for (std::size_t i = 0; i < list->value.size(); ++i) {
    ScenarioStep step;
    if (!parse_step(list->value[i], step, error)) {
      error = "第 " + std::to_string(i + 1) + " 步：" + error;
      return false;
    }
    steps.push_back(step);
  }
  return true;
}

bool parse_scenario_node(const YAML::Node & node, Scenario & scenario, std::string & error)
{
  MapView map;
  if (!read_map(
      node, "顶层", line_of(node), {"name", "covers", "initial", "steps", "expect_final"}, map,
      error) ||
    !read_string(map, "name", scenario.name, error))
  {
    return false;
  }
  if (scenario.name.empty()) {
    return fail_field(map, "name", "不能为空字符串", error);
  }
  // 只认 ASCII 空白和全角空格（最后一个），不认零宽空格等。
  // 按字节找也不会误伤：只由全角空格的三个字节组成的 UTF-8 文字只能是全角空格。
  if (scenario.name.find_first_not_of(" \t\r\n\v\f\u3000") == std::string::npos) {
    return fail_field(map, "name", "不能全是空白字符", error);
  }
  if (!read_covers(map, scenario.covers, error)) {
    return false;
  }
  const Field * initial = require_field(map, "initial", error);
  if (initial == nullptr ||
    !parse_initial_node(initial->value, initial->line, scenario.initial, error))
  {
    return false;
  }
  if (!read_steps(map, scenario.steps, error)) {
    return false;
  }
  return read_final(map, scenario.final_state, error);
}

// 解析整个文件的内容；yaml-cpp 的异常在这里转成失败信息。
bool parse_scenario_document(
  const std::string & yaml_text, Scenario & scenario, std::string & error)
{
  try {
    const std::optional<YAML::Node> node = load_single_document(yaml_text, error);
    return node.has_value() && parse_scenario_node(*node, scenario, error);
  } catch (const YAML::Exception & exception) {
    error = std::string("YAML 错误：") + exception.what();
    return false;
  }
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
    const EventParser parse_event = find_event_parser(event_name);
    if (parse_event == nullptr) {
      return fail("event", line_of(*node), unknown_event_text(event_name), error);
    }
    return parse_event(*node, line_of(*node), event, error);
  } catch (const YAML::Exception & exception) {
    error = std::string("YAML 错误：") + exception.what();
    return false;
  }
}

bool parse_scenario_text(
  const std::string & yaml_text, const std::string & file_name, Scenario & scenario,
  std::string & error)
{
  Scenario parsed;
  if (!parse_scenario_document(yaml_text, parsed, error)) {
    error = file_name + "：" + error;
    return false;
  }
  scenario = parsed;
  return true;
}

bool read_all(std::istream & input, std::string & text)
{
  std::string content;
  char buffer[4096];
  // 最后一块通常读不满，read 返回失败，但读到的部分仍要取走，所以另看 gcount。
  while (input.read(buffer, sizeof(buffer)) || input.gcount() > 0) {
    content.append(buffer, static_cast<std::size_t>(input.gcount()));
  }
  // 正常结束是读到末尾；读取出错时 bad 为真，内容不完整。
  if (input.bad() || !input.eof()) {
    return false;
  }
  text = content;
  return true;
}

bool load_scenario_file(const std::string & path, Scenario & scenario, std::string & error)
{
  // 失败信息只写文件名，不写整个路径。
  const std::size_t slash = path.find_last_of('/');
  const std::string file_name = slash == std::string::npos ? path : path.substr(slash + 1);
  std::ifstream file(path);
  if (!file.is_open()) {
    error = file_name + "：无法打开文件";
    return false;
  }
  // 目录也能“打开”，要读才会发现读不出内容。
  std::string content;
  if (!read_all(file, content)) {
    error = file_name + "：无法读取文件";
    return false;
  }
  return parse_scenario_text(content, file_name, scenario, error);
}

}  // namespace wcs_test
