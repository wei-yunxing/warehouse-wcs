// 场景期望与实际结果比对的实现，规则见 scenario_compare.hpp。
//
// 做法：状态、车辆、持有者都先写成“编号 -> 文字”的表，用同一个函数比较；
// 命令先写成“类型 + 字段名和值的文字”，再逐项比较。这样失败信息可以直接拼出来。

#include "scenario_compare.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace wcs_test
{

namespace
{

using Differences = std::vector<std::string>;
using TextTable = std::map<std::string, std::string>;  // 编号 -> 值的文字

std::string quote(const std::string & value)
{
  return "\"" + value + "\"";
}

std::string quote_optional(const std::optional<std::string> & value)
{
  return value.has_value() ? quote(*value) : "无";
}

// 比较两张表：期望有而实际没有、值不同、实际多出，三种都列出。
void compare_tables(
  const std::string & title, const TextTable & expected, const TextTable & actual,
  Differences & differences)
{
  for (const auto & [key, value] : expected) {
    const auto it = actual.find(key);
    if (it == actual.end()) {
      differences.push_back(title + " " + key + "：期望 " + value + "，实际没有");
    } else if (it->second != value) {
      differences.push_back(title + " " + key + "：期望 " + value + "，实际 " + it->second);
    }
  }
  for (const auto & [key, value] : actual) {
    if (expected.count(key) == 0) {
      differences.push_back(title + " " + key + "：实际有（" + value + "），期望中没有列出");
    }
  }
}

// ---------- 状态写成表 ----------

TextTable order_state_table(const std::map<std::string, OrderState> & states)
{
  TextTable table;
  for (const auto & [order_id, state] : states) {
    table.emplace(order_id, order_state_name(state));
  }
  return table;
}

TextTable vehicle_state_table(const std::map<std::string, VehicleState> & states)
{
  TextTable table;
  for (const auto & [amr_id, state] : states) {
    table.emplace(amr_id, vehicle_state_name(state));
  }
  return table;
}

TextTable actual_order_states(const CoreStateCopy & state)
{
  std::map<std::string, OrderState> states;
  for (const auto & [order_id, order] : state.orders) {
    states.emplace(order_id, order.state);
  }
  return order_state_table(states);
}

TextTable actual_vehicle_states(const CoreStateCopy & state)
{
  std::map<std::string, VehicleState> states;
  for (const auto & [amr_id, vehicle] : state.vehicles) {
    states.emplace(amr_id, vehicle.state);
  }
  return vehicle_state_table(states);
}

// 比较持有者。场景中把两张持有者表写成一张“资源编号 -> 订单号”，因为设备编号在车辆和
// 工作站之间本不应重复。万一某个编号两张表里都有，直接合并会悄悄丢掉一条，所以单独报出，
// 并把这个编号从两边的比较中去掉。expected 按值传入，删改不影响调用方。
void compare_held(
  const std::string & title, TextTable expected, const CoreStateCopy & state,
  Differences & differences)
{
  TextTable actual = state.amr_owners;
  for (const auto & [station_id, order_id] : state.station_owners) {
    const auto it = actual.find(station_id);
    if (it == actual.end()) {
      actual.emplace(station_id, order_id);
      continue;
    }
    differences.push_back(
      title + " " + station_id + "：车辆和工作站的持有者表中都有这个编号，订单号分别是 " +
      it->second + "、" + order_id);
    actual.erase(it);
    expected.erase(station_id);
  }
  compare_tables(title, expected, actual, differences);
}

std::string final_order_text(OrderState state, CargoLocation location)
{
  return "state=" + order_state_name(state) + " cargo_location=" + cargo_location_name(location);
}

// ---------- 应答 ----------

std::string reply_order_text(const std::optional<std::string> & order_id)
{
  return "order_id " + quote_optional(order_id);
}

void compare_reply(
  const std::optional<ExpectedReply> & expected, const std::optional<Reply> & actual,
  Differences & differences)
{
  if (!expected.has_value()) {
    if (actual.has_value()) {
      differences.push_back("应答：期望没有，实际有");
    }
    return;
  }
  if (!actual.has_value()) {
    differences.push_back("应答：期望有，实际没有");
    return;
  }
  if (actual->accepted != expected->accepted) {
    differences.push_back(
      std::string("应答的 accepted：期望 ") + (expected->accepted ? "true" : "false") +
      "，实际 " + (actual->accepted ? "true" : "false"));
  }
  if (actual->reason != expected->reason) {
    differences.push_back(
      "应答的 reason：期望 " + reply_reason_name(expected->reason) + "，实际 " +
      reply_reason_name(actual->reason));
  }
  if (actual->order_id != expected->order_id) {
    differences.push_back(
      "应答：期望 " + reply_order_text(expected->order_id) + "，实际 " +
      reply_order_text(actual->order_id));
  }
}

// ---------- 命令 ----------

// 命令的类型名和“字段名、值”列表。同一类型的两条命令，字段顺序相同。
struct CommandText
{
  std::string type;
  std::vector<std::pair<std::string, std::string>> fields;
};

CommandText text_of(const SendNav & command)
{
  return {"SendNav", {{"op_id", quote(command.op_id)}, {"amr_id", quote(command.amr_id)},
      {"target", quote(command.target)}}};
}

CommandText text_of(const CancelNav & command)
{
  return {"CancelNav", {{"op_id", quote(command.op_id)}}};
}

CommandText text_of(const SendStationOp & command)
{
  const std::optional<std::string_view> type = op_type_name(command.op_type);
  return {"SendStationOp", {{"op_id", quote(command.op_id)},
      {"station_id", quote(command.station_id)}, {"amr_id", quote(command.amr_id)},
      {"op_type", type.has_value() ? std::string(*type) : "非法取值"},
      {"cargo_id", quote(command.cargo_id)}}};
}

CommandText text_of(const StartTimer & command)
{
  return {"StartTimer", {{"timer_id", quote(command.timer_id)},
      {"duration_sec", std::to_string(command.duration_sec)},
      {"generation", std::to_string(command.generation)}}};
}

CommandText text_of(const CancelTimer & command)
{
  return {"CancelTimer", {{"timer_id", quote(command.timer_id)}}};
}

CommandText text_of(const RaiseAlarm & command)
{
  return {"RaiseAlarm",
    {{"order_id", quote(command.order_id)}, {"reason", quote(command.reason)}}};
}

CommandText text_of(const ExpectedAlarm & command)
{
  return {"RaiseAlarm",
    {{"order_id", quote(command.order_id)}, {"cause", command.cause}}};
}

// std::visit 按 variant 里实际存放的类型调用上面对应的 text_of；
// 少写一种类型时编译不通过（09 第 2.3 节）。
CommandText command_text(const ExpectedCommand & command)
{
  return std::visit([](const auto & value) {return text_of(value);}, command);
}

CommandText command_text(const Command & command)
{
  return std::visit([](const auto & value) {return text_of(value);}, command);
}

// 一行写出整条命令，用于“多出”“缺少”。
std::string command_line(const CommandText & command)
{
  std::string line = command.type;
  for (const auto & [name, value] : command.fields) {
    line += " " + name + "=" + value;
  }
  return line;
}

// 报警：订单号要相等，原因要以“事件类型名：cause：”开头。
void compare_alarm(
  const std::string & title, const ExpectedAlarm & expected, const RaiseAlarm & actual,
  const std::string & event_name, Differences & differences)
{
  if (actual.order_id != expected.order_id) {
    differences.push_back(
      title + " 的 order_id：期望 " + quote(expected.order_id) + "，实际 " +
      quote(actual.order_id));
  }
  const std::string prefix = event_name + "：" + expected.cause + "：";
  if (actual.reason.compare(0, prefix.size(), prefix) != 0) {
    differences.push_back(
      title + " 的 cause：期望原因以 " + quote(prefix) + " 开头，实际原因 " +
      quote(actual.reason));
  }
}

void compare_command(
  std::size_t number, const ExpectedCommand & expected, const Command & actual,
  const std::string & event_name, Differences & differences)
{
  const CommandText expected_text = command_text(expected);
  const CommandText actual_text = command_text(actual);
  const std::string title = "第 " + std::to_string(number) + " 条命令 " + expected_text.type;
  if (expected_text.type != actual_text.type) {
    differences.push_back(title + "：实际是 " + command_line(actual_text));
    return;
  }
  const ExpectedAlarm * alarm = std::get_if<ExpectedAlarm>(&expected);
  if (alarm != nullptr) {
    // 类型名相同，所以实际命令一定是 RaiseAlarm
    compare_alarm(title, *alarm, std::get<RaiseAlarm>(actual), event_name, differences);
    return;
  }
  for (std::size_t i = 0; i < expected_text.fields.size(); ++i) {
    const auto & [name, value] = expected_text.fields[i];
    const std::string & actual_value = actual_text.fields.at(i).second;
    if (value != actual_value) {
      differences.push_back(title + " 的 " + name + "：期望 " + value + "，实际 " + actual_value);
    }
  }
}

void compare_commands(
  const std::vector<ExpectedCommand> & expected, const std::vector<Command> & actual,
  const std::string & event_name, Differences & differences)
{
  if (expected.size() != actual.size()) {
    differences.push_back(
      "命令条数：期望 " + std::to_string(expected.size()) + " 条，实际 " +
      std::to_string(actual.size()) + " 条");
  }
  // 条数不同时仍比较两边都有的部分，再列出多出和缺少的命令。
  for (std::size_t i = 0; i < expected.size() && i < actual.size(); ++i) {
    compare_command(i + 1, expected[i], actual[i], event_name, differences);
  }
  for (std::size_t i = actual.size(); i < expected.size(); ++i) {
    differences.push_back(
      "缺少第 " + std::to_string(i + 1) + " 条命令：" + command_line(command_text(expected[i])));
  }
  for (std::size_t i = expected.size(); i < actual.size(); ++i) {
    differences.push_back(
      "多出第 " + std::to_string(i + 1) + " 条命令：" + command_line(command_text(actual[i])));
  }
}

// ---------- expect_logged ----------

bool has_prefix(const std::string & text, const std::string & prefix)
{
  return text.compare(0, prefix.size(), prefix) == 0;
}

// 事件记录的原因属于哪一种“只记录”（04 第 3.1 节 E1–E5）；都不是时返回空。
std::optional<LoggedKind> logged_kind_of_reason(const std::string & reason)
{
  if (has_prefix(reason, "E2：重复")) {
    return LoggedKind::DUPLICATE;
  }
  if (has_prefix(reason, "E1：过期") || has_prefix(reason, "E3：过期")) {
    return LoggedKind::STALE;
  }
  if (has_prefix(reason, "E4：")) {
    return LoggedKind::ABANDONED;
  }
  if (has_prefix(reason, "E5：")) {
    return LoggedKind::ENDED;
  }
  return std::nullopt;
}

// 这次处理是否“只记录”：恰好一条本事件的记录，订单状态没变，没有任何状态变更。
// 命令不看，由命令比对负责（例如 E4 另有报警）。
// @return 是则返回空；否则返回不是的原因
std::optional<std::string> why_not_record_only(
  const HandleResult & result, const std::string & event_name)
{
  const ChangeSet & changes = result.changes;
  if (changes.events.size() != 1) {
    return "事件记录有 " + std::to_string(changes.events.size()) + " 条";
  }
  const EventRecord & record = changes.events.front();
  if (record.trigger != event_name) {
    return "记录的触发源是 " + record.trigger;
  }
  if (record.from_state != record.to_state) {
    return std::string("记录的订单状态有变化");
  }
  if (!changes.orders.empty() || !changes.operations.empty() || !changes.holdings.empty() ||
    !changes.vehicles.empty() || changes.next_order_seq.has_value())
  {
    return std::string("变更集中有状态变更");
  }
  return std::nullopt;
}

// 全部事件记录的原因，写进失败信息。
std::string all_reasons(const HandleResult & result)
{
  if (result.changes.events.empty()) {
    return "实际没有事件记录";
  }
  std::string text = "实际的记录原因：";
  for (const EventRecord & record : result.changes.events) {
    text += quote(record.reason);
  }
  return text;
}

// 没写 expect_logged 时的检查：过期、重复等事件不能被当成正常处理而通过。
// @param actual  这一步是“只记录”时它属于哪一种
// @param why_not 这一步不是“只记录”时的原因
void compare_not_logged(
  const std::optional<LoggedKind> & actual, const std::optional<std::string> & why_not,
  const HandleResult & result, Differences & differences)
{
  if (actual.has_value()) {
    differences.push_back(
      "这一步只被记录（" + logged_kind_name(*actual) + "），但期望中没写 expect_logged；" +
      all_reasons(result));
    return;
  }
  if (!why_not.has_value() || result.changes.events.empty()) {
    return;
  }
  // 重复、过期、已放弃的事件按 04 第 3.1 节不处理、不改变订单状态，却又不是“只记录”，
  // 一定是错的。已结束（E5）除外：按 V04 解除隔离时车辆会变，之后还可能分配新订单。
  const std::optional<LoggedKind> first =
    logged_kind_of_reason(result.changes.events.front().reason);
  if (first.has_value() && *first != LoggedKind::ENDED) {
    differences.push_back(
      "第一条记录属于“" + logged_kind_name(*first) + "”，这一步却不是只记录：" + *why_not +
      "；" + all_reasons(result));
  }
}

void compare_logged(
  const std::optional<LoggedKind> & expected, const HandleResult & result,
  const std::string & event_name, Differences & differences)
{
  const std::optional<std::string> why_not = why_not_record_only(result, event_name);
  std::optional<LoggedKind> actual;
  if (!why_not.has_value()) {
    actual = logged_kind_of_reason(result.changes.events.front().reason);
  }
  if (!expected.has_value()) {
    compare_not_logged(actual, why_not, result, differences);
    return;
  }
  const std::string title = "expect_logged " + logged_kind_name(*expected) + "：";
  if (why_not.has_value()) {
    differences.push_back(title + "这一步不是只记录，" + *why_not + "；" + all_reasons(result));
  } else if (actual != expected) {
    differences.push_back(title + "原因不相符；" + all_reasons(result));
  }
}

}  // namespace

std::vector<std::string> compare_step(
  const ScenarioStep & step, const HandleResult & result, const CoreStateCopy & after)
{
  const std::string event_name = event_type_name(step.event);
  Differences differences;
  compare_reply(step.reply, result.reply, differences);
  compare_tables(
    "订单状态", order_state_table(step.order_states), actual_order_states(after), differences);
  compare_commands(step.commands, result.commands, event_name, differences);
  compare_logged(step.logged, result, event_name, differences);
  if (step.vehicle_states.has_value()) {
    compare_tables(
      "车辆状态", vehicle_state_table(*step.vehicle_states), actual_vehicle_states(after),
      differences);
  }
  if (step.held.has_value()) {
    compare_held("持有者", *step.held, after, differences);
  }
  return differences;
}

std::vector<std::string> compare_final(const ExpectedFinal & expected, const CoreStateCopy & after)
{
  TextTable expected_orders;
  for (const auto & [order_id, order] : expected.orders) {
    expected_orders.emplace(order_id, final_order_text(order.state, order.cargo_location));
  }
  TextTable actual_orders;
  for (const auto & [order_id, order] : after.orders) {
    actual_orders.emplace(order_id, final_order_text(order.state, order.cargo_location));
  }
  Differences differences;
  compare_tables("最终订单", expected_orders, actual_orders, differences);
  compare_tables(
    "最终车辆状态", vehicle_state_table(expected.vehicle_states), actual_vehicle_states(after),
    differences);
  compare_held("最终持有者", expected.held, after, differences);
  return differences;
}

}  // namespace wcs_test
