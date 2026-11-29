// 场景期望与实际结果比对的实现，规则见 scenario_compare.hpp。
//
// 做法：状态、车辆、持有者都先写成“编号 -> 文字”的表，用同一个函数比较；
// 命令先写成“类型 + 字段名和值的文字”，再逐项比较。这样失败信息可以直接拼出来。

#include "scenario_compare.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <set>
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
// 不看事件类型：定时器的记录误写成 E1 时，也要先认出它是“过期”，才不会当成正常处理放过。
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

// ---------- 记录关联的订单 ----------

// 设备结果事件的操作号；其他事件返回空。
std::optional<std::string> device_result_op_id(const Event & event)
{
  if (const NavFinished * nav = std::get_if<NavFinished>(&event)) {
    return nav->op_id;
  }
  if (const StationFinished * station = std::get_if<StationFinished>(&event)) {
    return station->op_id;
  }
  return std::nullopt;
}

// 由定时器编号得到订单号，编号格式见 03 第 4.3 节（backoff-<订单号>、cancel-<订单号>）。
// 这里另写一份，不调用内核的解析：内核解析错了也要能发现。
// M4 增加软超时、硬超时定时器时，前缀要同步增加。
// @return 编号不是这两种格式时返回空
std::optional<std::string> order_id_of_timer(const std::string & timer_id)
{
  for (const std::string prefix : {"backoff-", "cancel-"}) {
    if (has_prefix(timer_id, prefix)) {
      return timer_id.substr(prefix.size());
    }
  }
  return std::nullopt;
}

std::string optional_state_text(const std::optional<OrderState> & state)
{
  return state.has_value() ? order_state_name(*state) : "无";
}

std::string record_order_text(const EventRecord & record)
{
  return "order_id " + quote_optional(record.order_id) + "，状态 " +
         optional_state_text(record.from_state) + " -> " + optional_state_text(record.to_state);
}

// 记录是否关联 order_id 这个订单，且前后状态都是它处理前的状态。
bool is_record_of_order(
  const EventRecord & record, const std::string & order_id, OrderState state)
{
  return record.order_id == order_id && record.from_state == state && record.to_state == state;
}

// 这个只被记录的事件应当关联哪个订单。
// @return 找到了返回订单号；设备结果查不到操作时返回空，表示不关联订单
std::optional<std::string> order_id_of_event(const Event & event, const CoreStateCopy & before)
{
  if (const TimerFired * timer = std::get_if<TimerFired>(&event)) {
    return order_id_of_timer(timer->timer_id);
  }
  const std::optional<std::string> op_id = device_result_op_id(event);
  if (!op_id.has_value()) {
    return std::nullopt;
  }
  const auto it = before.operations.find(*op_id);
  if (it == before.operations.end()) {
    return std::nullopt;
  }
  return it->second.order_id;
}

// “只记录”的记录要关联对的订单，否则订单的事件历史里会丢掉它，或记到别的订单上。
void compare_logged_order(
  const std::string & title, const Event & event, const CoreStateCopy & before,
  const EventRecord & record, Differences & differences)
{
  const std::optional<std::string> order_id = order_id_of_event(event, before);
  // 只有设备结果可以没有订单可关联（E1：找不到对应的操作）。E3 比的是订单的代次，
  // 定时器对应不到订单就谈不上过期。
  if (!order_id.has_value() && device_result_op_id(event).has_value()) {
    if (record.order_id.has_value() || record.from_state.has_value() ||
      record.to_state.has_value())
    {
      differences.push_back(
        title + "查不到这个操作，记录不应关联订单，实际 " + record_order_text(record));
    }
    return;
  }
  const auto order_it =
    order_id.has_value() ? before.orders.find(*order_id) : before.orders.end();
  if (order_it == before.orders.end()) {
    differences.push_back(title + "这个事件对应不到处理前的订单，不应是只记录");
    return;
  }
  if (!is_record_of_order(record, *order_id, order_it->second.state)) {
    differences.push_back(
      title + "记录应关联订单 " + *order_id + "，状态 " +
      order_state_name(order_it->second.state) + "，实际 " + record_order_text(record));
  }
}

// ---------- E5 的唯一例外：导航结果解除隔离（V04） ----------

// 处理前因操作 op_id 隔离的车；没有时返回空。
std::optional<std::string> vehicle_quarantined_by(
  const CoreStateCopy & before, const std::string & op_id)
{
  for (const auto & [amr_id, vehicle] : before.vehicles) {
    if (vehicle.state == VehicleState::QUARANTINED && vehicle.quarantine_op_id == op_id) {
      return amr_id;
    }
  }
  return std::nullopt;
}

// 第一条记录是不是解除隔离自己的记录：触发源是导航结果，关联该操作所属的终态订单，状态不变。
// @return 是则返回空；否则返回不是的原因
std::optional<std::string> why_not_release_record(
  const EventRecord & record, const std::string & op_id, const CoreStateCopy & before)
{
  if (record.trigger != "NavFinished") {
    return "记录的触发源是 " + record.trigger;
  }
  const auto op_it = before.operations.find(op_id);
  if (op_it == before.operations.end()) {
    return "处理前没有操作 " + op_id;
  }
  const auto order_it = before.orders.find(op_it->second.order_id);
  if (order_it == before.orders.end()) {
    return "处理前没有操作所属的订单 " + op_it->second.order_id;
  }
  if (!is_terminal(order_it->second.state)) {
    return "操作所属的订单不是终态";
  }
  if (!is_record_of_order(record, order_it->first, order_it->second.state)) {
    return "记录没有关联操作所属的订单，实际 " + record_order_text(record);
  }
  return std::nullopt;
}

// 第一条之后的记录是不是都属于同一次处理中的调度（T03），并收集这些订单。
std::optional<std::string> why_not_poll_records(
  const std::vector<EventRecord> & records, std::set<std::string> & scheduled)
{
  for (std::size_t i = 1; i < records.size(); ++i) {
    const EventRecord & record = records[i];
    if (record.trigger != "SchedulePoll" || !record.order_id.has_value() ||
      record.from_state != OrderState::QUEUED || record.to_state != OrderState::TO_SOURCE)
    {
      return "第 " + std::to_string(i + 1) + " 条记录不是调度";
    }
    scheduled.insert(*record.order_id);
  }
  return std::nullopt;
}

// 除了解除隔离的车，变更是不是都属于本次调度的订单。
std::optional<std::string> why_not_release_changes(
  const ChangeSet & changes, const std::string & released_amr_id,
  const std::set<std::string> & scheduled, const CoreStateCopy & after)
{
  for (const auto & [order_id, order] : changes.orders) {
    if (scheduled.count(order_id) == 0) {
      return "无关的订单变更 " + order_id;
    }
  }
  for (const auto & [op_id, operation] : changes.operations) {
    if (scheduled.count(operation.order_id) == 0) {
      return "无关的操作变更 " + op_id;
    }
  }
  for (const auto & [order_id, held] : changes.holdings) {
    if (scheduled.count(order_id) == 0) {
      return "无关的持有关系变更 " + order_id;
    }
  }
  for (const auto & [amr_id, vehicle] : changes.vehicles) {
    const auto owner = after.amr_owners.find(amr_id);
    const bool is_scheduled =
      owner != after.amr_owners.end() && scheduled.count(owner->second) != 0;
    if (amr_id != released_amr_id && !is_scheduled) {
      return "无关的车辆变更 " + amr_id;
    }
  }
  if (changes.next_order_seq.has_value()) {
    return std::string("订单序号有变更");
  }
  return std::nullopt;
}

// E5 记录伴随状态变更，只有一种合法情形：导航结果按 V04 解除隔离（04 第 3.1 节 E5）。
// 全部条件：
// - 输入是导航结果，处理前有一台车因这个操作隔离，处理后这台车不再隔离，且在变更集中；
// - 第一条记录是解除隔离自己的记录；
// - 其余记录和变更只能来自同一次处理中的调度：车一可用，收尾的轮询可能立即分配排队订单。
// @return 合法则返回空；否则返回不成立的条件
std::optional<std::string> why_not_release(
  const Event & event, const CoreStateCopy & before, const HandleResult & result,
  const CoreStateCopy & after)
{
  const NavFinished * nav = std::get_if<NavFinished>(&event);
  if (nav == nullptr) {
    return std::string("输入不是导航结果");
  }
  const std::optional<std::string> amr_id = vehicle_quarantined_by(before, nav->op_id);
  if (!amr_id.has_value()) {
    return "处理前没有车辆因操作 " + nav->op_id + " 隔离";
  }
  const auto vehicle_it = after.vehicles.find(*amr_id);
  if (vehicle_it == after.vehicles.end() ||
    vehicle_it->second.state == VehicleState::QUARANTINED)
  {
    return "车辆 " + *amr_id + " 没有解除隔离";
  }
  if (result.changes.vehicles.count(*amr_id) == 0) {
    return "变更集中没有车辆 " + *amr_id;
  }
  std::optional<std::string> problem =
    why_not_release_record(result.changes.events.front(), nav->op_id, before);
  if (problem.has_value()) {
    return problem;
  }
  std::set<std::string> scheduled;
  problem = why_not_poll_records(result.changes.events, scheduled);
  if (problem.has_value()) {
    return problem;
  }
  return why_not_release_changes(result.changes, *amr_id, scheduled, after);
}

// ---------- expect_logged 的两个方向 ----------

// 没写 expect_logged、这一步又不是“只记录”时：重复、过期、已放弃、已结束的事件按 04 第 3.1 节
// 不处理，伴随状态变更或其他记录一定是错的，例外只有 why_not_release 说明的那一种。
// 每条记录都看，不只看第一条：否则多写一条别的记录就能绕过。
// @param why_not 这一步不是“只记录”的原因
void compare_not_record_only(
  const Event & event, const CoreStateCopy & before, const HandleResult & result,
  const CoreStateCopy & after, const std::string & why_not, Differences & differences)
{
  const std::vector<EventRecord> & records = result.changes.events;
  for (std::size_t i = 0; i < records.size(); ++i) {
    const std::optional<LoggedKind> kind = logged_kind_of_reason(records[i].reason);
    if (!kind.has_value()) {
      continue;
    }
    std::string detail = why_not;
    if (*kind == LoggedKind::ENDED && i == 0) {
      const std::optional<std::string> problem = why_not_release(event, before, result, after);
      if (!problem.has_value()) {
        continue;
      }
      detail += "，也不是导航结果解除隔离：" + *problem;
    }
    differences.push_back(
      "第 " + std::to_string(i + 1) + " 条记录属于“" + logged_kind_name(*kind) +
      "”，这一步却不是只记录：" + detail + "；" + all_reasons(result));
    return;
  }
}

// “过期”的记录原因应当以什么开头：设备结果是 E1，定时器是 E3（04 第 3.1 节）。
std::string expected_stale_prefix(const Event & event)
{
  return std::holds_alternative<TimerFired>(event) ? "E3：过期" : "E1：过期";
}

// 期望“已结束”的导航结果是否本应解除隔离：车辆因这个操作隔离时，E5 要求按 V04 解除，
// 内核只记录、场景又写了“已结束”，两边一起错也要报出来。
void compare_ended_without_release(
  const std::string & title, const Event & event, const CoreStateCopy & before,
  Differences & differences)
{
  const NavFinished * nav = std::get_if<NavFinished>(&event);
  if (nav == nullptr) {
    return;  // 装卸结果不解除隔离
  }
  const std::optional<std::string> amr_id = vehicle_quarantined_by(before, nav->op_id);
  if (amr_id.has_value()) {
    differences.push_back(
      title + "车辆 " + *amr_id + " 因操作 " + nav->op_id +
      " 隔离，应当按 V04 解除隔离，不应只记录");
  }
}

// 写了 expect_logged，且这一步确实“只记录”：核对种类和关联的订单。
void compare_record_only(
  const std::string & title, LoggedKind expected, const Event & event,
  const CoreStateCopy & before, const HandleResult & result, Differences & differences)
{
  const EventRecord & record = result.changes.events.front();
  const bool is_wrong_stale =
    expected == LoggedKind::STALE && !has_prefix(record.reason, expected_stale_prefix(event));
  if (logged_kind_of_reason(record.reason) != expected || is_wrong_stale) {
    differences.push_back(title + "原因不相符；" + all_reasons(result));
  }
  if (expected == LoggedKind::ENDED) {
    compare_ended_without_release(title, event, before, differences);
  }
  compare_logged_order(title, event, before, record, differences);
}

void compare_logged(
  const ScenarioStep & step, const CoreStateCopy & before, const HandleResult & result,
  const CoreStateCopy & after, Differences & differences)
{
  const std::optional<std::string> why_not =
    why_not_record_only(result, event_type_name(step.event));
  if (step.logged.has_value()) {
    const std::string title = "expect_logged " + logged_kind_name(*step.logged) + "：";
    if (why_not.has_value()) {
      differences.push_back(title + "这一步不是只记录，" + *why_not + "；" + all_reasons(result));
    } else {
      compare_record_only(title, *step.logged, step.event, before, result, differences);
    }
    return;
  }
  if (why_not.has_value()) {
    compare_not_record_only(step.event, before, result, after, *why_not, differences);
    return;
  }
  const std::optional<LoggedKind> actual =
    logged_kind_of_reason(result.changes.events.front().reason);
  if (actual.has_value()) {
    differences.push_back(
      "这一步只被记录（" + logged_kind_name(*actual) + "），但期望中没写 expect_logged；" +
      all_reasons(result));
  }
}

}  // namespace

std::vector<std::string> compare_step(
  const ScenarioStep & step, const CoreStateCopy & before, const HandleResult & result,
  const CoreStateCopy & after)
{
  const std::string event_name = event_type_name(step.event);
  Differences differences;
  compare_reply(step.reply, result.reply, differences);
  compare_tables(
    "订单状态", order_state_table(step.order_states), actual_order_states(after), differences);
  compare_commands(step.commands, result.commands, event_name, differences);
  compare_logged(step, before, result, after, differences);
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
