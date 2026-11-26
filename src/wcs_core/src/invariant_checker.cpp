// 不变量检查器的实现，声明见 invariant_checker.hpp。
//
// 状态副本的复制、逐字段比较、事件的描述，以及各检查项（I1、I2、I3、I4、I9、资源集合、变更集）。
// 检查器只读不写；比较和描述都在这里另写一份，不调用被检查的处理逻辑。

#include "wcs_core/invariant_checker.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"

namespace wcs
{
namespace core
{

namespace
{

// ---------- 把字段的值写成文字（只用于失败信息） ----------

// 字符串加双引号，与“无值”的 null 区分开。只用于失败信息，不需要转义。
std::string quote(const std::string & value)
{
  return "\"" + value + "\"";
}

std::string optional_text(const std::optional<std::string> & value)
{
  return value.has_value() ? quote(*value) : "null";
}

std::string bool_text(bool value)
{
  return value ? "true" : "false";
}

// 枚举值不是合法取值（例如从整数强转而来）时，写出它的整数值，方便定位。
std::string invalid_enum_text(int value)
{
  return "非法取值(" + std::to_string(value) + ")";
}

std::string order_state_text(OrderState state)
{
  // 不写 default：OrderState 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (state) {
    case OrderState::QUEUED:
      return "QUEUED";
    case OrderState::TO_SOURCE:
      return "TO_SOURCE";
    case OrderState::LOADING:
      return "LOADING";
    case OrderState::TO_DEST:
      return "TO_DEST";
    case OrderState::UNLOADING:
      return "UNLOADING";
    case OrderState::CANCELING:
      return "CANCELING";
    case OrderState::NEEDS_RECONCILIATION:
      return "NEEDS_RECONCILIATION";
    case OrderState::COMPLETED:
      return "COMPLETED";
    case OrderState::FAILED:
      return "FAILED";
    case OrderState::CANCELED:
      return "CANCELED";
  }
  return invalid_enum_text(static_cast<int>(state));
}

std::string cargo_location_text(CargoLocation location)
{
  // 不写 default，理由同上。
  switch (location) {
    case CargoLocation::SOURCE:
      return "SOURCE";
    case CargoLocation::AMR:
      return "AMR";
    case CargoLocation::DEST:
      return "DEST";
    case CargoLocation::UNKNOWN:
      return "UNKNOWN";
  }
  return invalid_enum_text(static_cast<int>(location));
}

std::string op_type_text(OpType type)
{
  const std::optional<std::string_view> name = op_type_name(type);
  if (!name.has_value()) {
    return invalid_enum_text(static_cast<int>(type));
  }
  return std::string(*name);
}

std::string operation_status_text(OperationStatus status)
{
  // 不写 default，理由同上。
  switch (status) {
    case OperationStatus::ISSUED:
      return "ISSUED";
    case OperationStatus::SUCCEEDED:
      return "SUCCEEDED";
    case OperationStatus::FAILED:
      return "FAILED";
    case OperationStatus::CANCELED:
      return "CANCELED";
    case OperationStatus::UNDETERMINED:
      return "UNDETERMINED";
    case OperationStatus::ABANDONED:
      return "ABANDONED";
  }
  return invalid_enum_text(static_cast<int>(status));
}

std::string terminal_result_text(const std::optional<TerminalResult> & result)
{
  if (!result.has_value()) {
    return "null";
  }
  // 不写 default，理由同上。
  switch (*result) {
    case TerminalResult::SUCCEEDED:
      return "SUCCEEDED";
    case TerminalResult::FAILED:
      return "FAILED";
    case TerminalResult::REJECTED:
      return "REJECTED";
    case TerminalResult::FAULT:
      return "FAULT";
    case TerminalResult::CANCELED:
      return "CANCELED";
  }
  return invalid_enum_text(static_cast<int>(*result));
}

std::string vehicle_state_text(VehicleState state)
{
  // 不写 default，理由同上。
  switch (state) {
    case VehicleState::AVAILABLE:
      return "AVAILABLE";
    case VehicleState::ASSIGNED:
      return "ASSIGNED";
    case VehicleState::QUARANTINED:
      return "QUARANTINED";
  }
  return invalid_enum_text(static_cast<int>(state));
}

std::string nav_result_text(NavResult result)
{
  // 不写 default，理由同上。
  switch (result) {
    case NavResult::SUCCEEDED:
      return "SUCCEEDED";
    case NavResult::FAILED:
      return "FAILED";
    case NavResult::CANCELED:
      return "CANCELED";
  }
  return invalid_enum_text(static_cast<int>(result));
}

std::string station_result_code_text(StationResultCode code)
{
  // 不写 default，理由同上。
  switch (code) {
    case StationResultCode::SUCCEEDED:
      return "SUCCEEDED";
    case StationResultCode::REJECTED:
      return "REJECTED";
    case StationResultCode::FAILED:
      return "FAILED";
    case StationResultCode::FAULT:
      return "FAULT";
  }
  return invalid_enum_text(static_cast<int>(code));
}

std::string station_list_text(const std::vector<std::string> & station_ids)
{
  std::string text = "[";
  for (std::size_t i = 0; i < station_ids.size(); ++i) {
    if (i > 0) {
      text += ", ";
    }
    text += quote(station_ids[i]);
  }
  return text + "]";
}

std::string held_resources_text(const HeldResources & held)
{
  return "车辆 " + optional_text(held.amr_id) + "，工作站 " + station_list_text(held.station_ids);
}

// 把字段差异连成“字段1、字段2”，写进“完整”核对的失败信息。
std::string field_names_text(const std::vector<FieldDifference> & differences)
{
  std::string text;
  for (const FieldDifference & difference : differences) {
    if (!text.empty()) {
      text += "、";
    }
    text += difference.field;
  }
  return text;
}

// ---------- 事件的类型名与描述 ----------
//
// 每种事件一个同名重载，std::visit 分派。Event 里新增一种事件而这里没有对应的重载时，
// 编译器会报错（09 第 2.3 节）。

std::string type_name_of(const OrderSubmitted &) {return "OrderSubmitted";}
std::string type_name_of(const CancelRequested &) {return "CancelRequested";}
std::string type_name_of(const ResolveRequested &) {return "ResolveRequested";}
std::string type_name_of(const ReleaseAmrRequested &) {return "ReleaseAmrRequested";}
std::string type_name_of(const NavFinished &) {return "NavFinished";}
std::string type_name_of(const StationFinished &) {return "StationFinished";}
std::string type_name_of(const TimerFired &) {return "TimerFired";}
std::string type_name_of(const DeviceOnline &) {return "DeviceOnline";}
std::string type_name_of(const DeviceOffline &) {return "DeviceOffline";}
std::string type_name_of(const DeviceReadyChanged &) {return "DeviceReadyChanged";}

std::string key_fields_of(const OrderSubmitted & event)
{
  return "client_request_id=" + quote(event.client_request_id) +
         " source=" + quote(event.source_station) + " dest=" + quote(event.dest_station) +
         " cargo_id=" + quote(event.cargo_id);
}

std::string key_fields_of(const CancelRequested & event)
{
  return "order_id=" + quote(event.order_id);
}

std::string key_fields_of(const ResolveRequested & event)
{
  return "order_id=" + quote(event.order_id) +
         " cargo_location=" + cargo_location_text(event.cargo_location) +
         " device_stopped=" + bool_text(event.device_stopped) + " abort=" + bool_text(event.abort);
}

std::string key_fields_of(const ReleaseAmrRequested & event)
{
  return "amr_id=" + quote(event.amr_id);
}

std::string key_fields_of(const NavFinished & event)
{
  return "op_id=" + quote(event.op_id) + " result=" + nav_result_text(event.result);
}

std::string key_fields_of(const StationFinished & event)
{
  return "op_id=" + quote(event.op_id) + " code=" + station_result_code_text(event.code);
}

std::string key_fields_of(const TimerFired & event)
{
  return "timer_id=" + quote(event.timer_id) + " generation=" + std::to_string(event.generation);
}

std::string key_fields_of(const DeviceOnline & event)
{
  return "device_id=" + quote(event.device_id);
}

std::string key_fields_of(const DeviceOffline & event)
{
  return "device_id=" + quote(event.device_id);
}

std::string key_fields_of(const DeviceReadyChanged & event)
{
  return "device_id=" + quote(event.device_id) + " ready=" + bool_text(event.ready);
}

// ---------- 检查项共用的小工具 ----------

InvariantViolation make_violation(
  InvariantCheck check, const std::string & subject, const std::string & expected,
  const std::string & actual)
{
  InvariantViolation violation;
  violation.check = check;
  violation.subject = subject;
  violation.expected = expected;
  violation.actual = actual;
  return violation;
}

// 把一份状态中持有资源的订单号加入 order_ids。
void add_holder_order_ids(const CoreStateCopy & state, std::set<std::string> & order_ids)
{
  for (const auto & entry : state.amr_owners) {
    order_ids.insert(entry.second);
  }
  for (const auto & entry : state.station_owners) {
    order_ids.insert(entry.second);
  }
}

// 订单状态是不是活动订单（04 第 1 节：非终态，包括 NEEDS_RECONCILIATION 和 CANCELING）。
// 检查器自己写一份，不用被检查的代码。状态不是合法枚举值时按活动订单处理，
// 与 is_terminal 的取舍相同：宁可多算一个活动订单（I9 多拦），也不漏掉。
bool is_active_order_state(OrderState state)
{
  // 不写 default：OrderState 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (state) {
    case OrderState::QUEUED:
    case OrderState::TO_SOURCE:
    case OrderState::LOADING:
    case OrderState::TO_DEST:
    case OrderState::UNLOADING:
    case OrderState::CANCELING:
    case OrderState::NEEDS_RECONCILIATION:
      return true;
    case OrderState::COMPLETED:
    case OrderState::FAILED:
    case OrderState::CANCELED:
      return false;
  }
  return true;
}

// 资源集合核对中，订单对自己的某一项资源的要求（04 第 2 节“持有的资源”）。
enum class HoldRequirement
{
  MUST_HOLD,      // 必须持有
  MUST_NOT_HOLD,  // 不得持有
  EITHER          // 持有与否都可以
};

// 订单自己的三项资源各自的要求。
struct OwnResourceRequirements
{
  HoldRequirement amr;
  HoldRequirement source;
  HoldRequirement dest;
};

// 按订单状态给出三项资源的要求。终态订单和非法枚举值返回空：前者由 I1、I2 核对，
// 后者无从判断。
std::optional<OwnResourceRequirements> requirements_for_state(OrderState state)
{
  const HoldRequirement must = HoldRequirement::MUST_HOLD;
  const HoldRequirement must_not = HoldRequirement::MUST_NOT_HOLD;
  // 不写 default：OrderState 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (state) {
    case OrderState::QUEUED:
      return OwnResourceRequirements{must_not, must_not, must_not};
    case OrderState::TO_SOURCE:
    case OrderState::LOADING:
    case OrderState::CANCELING:
      return OwnResourceRequirements{must, must, must};
    case OrderState::TO_DEST:
    case OrderState::UNLOADING:
      return OwnResourceRequirements{must, must_not, must};
    case OrderState::NEEDS_RECONCILIATION:
      return OwnResourceRequirements{must, HoldRequirement::EITHER, must};
    case OrderState::COMPLETED:
    case OrderState::FAILED:
    case OrderState::CANCELED:
      return std::nullopt;
  }
  return std::nullopt;
}

// 一项资源是否满足要求；不满足时追加一条资源集合的违反记录。
// @param what 资源的说明，例如“自己的车 robot1”“取货站 STATION_A”
void check_requirement(
  HoldRequirement requirement, bool is_held, const std::string & order_id,
  const std::string & state_text, const std::string & what,
  std::vector<InvariantViolation> & violations)
{
  const std::string subject = "订单 " + order_id + "（" + state_text + "）的" + what;
  if (requirement == HoldRequirement::MUST_HOLD && !is_held) {
    violations.push_back(
      make_violation(InvariantCheck::HELD_RESOURCES_BY_STATE, subject, "持有", "没有持有"));
  }
  if (requirement == HoldRequirement::MUST_NOT_HOLD && is_held) {
    violations.push_back(
      make_violation(InvariantCheck::HELD_RESOURCES_BY_STATE, subject, "不持有", "仍持有"));
  }
}

// I3 的边表：04 第 3.3 节中“阶段”为 M1 的、改变订单状态的行。
// 触发源是事件记录 trigger 的写法：事件类型名，调度轮询写 SchedulePoll（04 第 6 节）。
// 原状态为空表示订单刚创建（T01）。
// 同一对（原状态, 新状态）可能对应不同的行，只能靠触发源区分，所以表里带触发源：
// CANCELING -> CANCELED 由导航结果（T09）或取消超时（T24）触发；T27、T28 的状态对与 T07、T16
// 相同，但由定时器触发，不属于 M1，不在表中。
// T02、T06、T11、T15、T18、T23、T26、T29 不改变订单状态，不在表中（自环只核对与回放一致）。
struct TransitionEdge
{
  const char * transition_id;
  std::optional<OrderState> from;
  OrderState to;
  const char * trigger;
};

const TransitionEdge M1_EDGES[] = {
  {"T01", std::nullopt, OrderState::QUEUED, "OrderSubmitted"},
  {"T03", OrderState::QUEUED, OrderState::TO_SOURCE, "SchedulePoll"},
  {"T04", OrderState::QUEUED, OrderState::CANCELED, "CancelRequested"},
  {"T05", OrderState::TO_SOURCE, OrderState::LOADING, "NavFinished"},
  {"T07", OrderState::TO_SOURCE, OrderState::FAILED, "NavFinished"},
  {"T08", OrderState::TO_SOURCE, OrderState::CANCELING, "CancelRequested"},
  {"T25", OrderState::TO_SOURCE, OrderState::CANCELED, "CancelRequested"},
  {"T09", OrderState::CANCELING, OrderState::CANCELED, "NavFinished"},
  {"T24", OrderState::CANCELING, OrderState::CANCELED, "TimerFired"},
  {"T10", OrderState::LOADING, OrderState::TO_DEST, "StationFinished"},
  {"T12", OrderState::LOADING, OrderState::FAILED, "StationFinished"},
  {"T13", OrderState::LOADING, OrderState::NEEDS_RECONCILIATION, "StationFinished"},
  {"T14", OrderState::TO_DEST, OrderState::UNLOADING, "NavFinished"},
  {"T16", OrderState::TO_DEST, OrderState::NEEDS_RECONCILIATION, "NavFinished"},
  {"T17", OrderState::UNLOADING, OrderState::COMPLETED, "StationFinished"},
  {"T19", OrderState::UNLOADING, OrderState::NEEDS_RECONCILIATION, "StationFinished"},
  {"T20", OrderState::NEEDS_RECONCILIATION, OrderState::TO_SOURCE, "ResolveRequested"},
  {"T20", OrderState::NEEDS_RECONCILIATION, OrderState::FAILED, "ResolveRequested"},  // 带 abort
  {"T21", OrderState::NEEDS_RECONCILIATION, OrderState::TO_DEST, "ResolveRequested"},
  {"T22", OrderState::NEEDS_RECONCILIATION, OrderState::COMPLETED, "ResolveRequested"},
};

// 在边表中查找（原状态, 新状态, 触发源）。逐行比较取值，不用状态当下标，
// 所以状态是非法枚举值时也只是查不到。
// @return 找到的行；不在表中返回空指针
const TransitionEdge * find_m1_edge(
  const std::optional<OrderState> & from, OrderState to, const std::string & trigger)
{
  for (const TransitionEdge & edge : M1_EDGES) {
    if (edge.from == from && edge.to == to && trigger == edge.trigger) {
      return &edge;
    }
  }
  return nullptr;
}

// 可能为空的订单状态写成文字：空表示“订单刚创建，没有原状态”。
std::string optional_state_text(const std::optional<OrderState> & state)
{
  return state.has_value() ? order_state_text(*state) : "（无）";
}

// 与某一条事件记录有关的违反。record_index 是 changes.events 的下标。
InvariantViolation make_record_violation(
  InvariantCheck check, const std::string & subject, std::size_t record_index,
  const std::string & expected, const std::string & actual)
{
  InvariantViolation violation = make_violation(check, subject, expected, actual);
  violation.record_number = record_index + 1;
  return violation;
}

// I4 的成功推进（04 第 8 节）：边的 T 编号，以及触发它的操作类型。
struct SuccessAdvance
{
  const char * transition_id;
  OpType op_type;
};

const SuccessAdvance SUCCESS_ADVANCES[] = {
  {"T05", OpType::NAV_SOURCE},
  {"T10", OpType::LOAD},
  {"T14", OpType::NAV_DEST},
  {"T17", OpType::UNLOAD},
};

// 这条边是不是成功推进。
// @return 是则返回触发它的操作类型，不是返回空
std::optional<OpType> success_advance_op_type(const TransitionEdge & edge)
{
  for (const SuccessAdvance & advance : SUCCESS_ADVANCES) {
    if (std::string(edge.transition_id) == advance.transition_id) {
      return advance.op_type;
    }
  }
  return std::nullopt;
}

// 输入事件是设备结果时，它带的操作号和“结果是否为成功”。
struct DeviceResultInput
{
  std::string op_id;
  bool is_succeeded = false;
};

// @return 输入是 NavFinished 或 StationFinished 时有值，其他事件返回空
std::optional<DeviceResultInput> device_result_input(const Event & event)
{
  if (const NavFinished * nav = std::get_if<NavFinished>(&event)) {
    return DeviceResultInput{nav->op_id, nav->result == NavResult::SUCCEEDED};
  }
  if (const StationFinished * station = std::get_if<StationFinished>(&event)) {
    return DeviceResultInput{station->op_id, station->code == StationResultCode::SUCCEEDED};
  }
  return std::nullopt;
}

// I4：成功推进的记录，按处理前的状态核对触发它的操作（04 第 8 节，E1、E2）。
// 发现的问题追加到 violations。
void check_success_advance(
  const CoreStateCopy & before, const Event & event, const EventRecord & record,
  std::size_t record_index, const TransitionEdge & edge, OpType expected_op_type,
  std::vector<InvariantViolation> & violations)
{
  const InvariantCheck check = InvariantCheck::I4;
  const std::string subject = "订单 " + record.order_id.value_or("");
  const std::string advance = std::string(edge.transition_id) + " 成功推进";

  const std::optional<DeviceResultInput> input = device_result_input(event);
  if (!input.has_value()) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "由设备结果（NavFinished 或 StationFinished）触发",
        "输入事件为 " + event_type_name(event)));
  } else if (!input->is_succeeded) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "的输入结果为成功",
        "输入事件为 " + describe_event(event)));
  }

  if (!record.trigger_op_id.has_value()) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "带 trigger_op_id", "trigger_op_id 为 null"));
    return;  // 后面几项都要用操作号
  }
  const std::string & op_id = *record.trigger_op_id;
  if (input.has_value() && op_id != input->op_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        advance + "的 trigger_op_id 等于输入事件的操作号 " + quote(input->op_id),
        "trigger_op_id 为 " + quote(op_id)));
  }

  const auto order_it = before.orders.find(record.order_id.value_or(""));
  const std::optional<std::string> active_op_id = order_it != before.orders.end() ?
    order_it->second.active_op_id : std::nullopt;
  if (active_op_id != op_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        advance + "的 trigger_op_id 等于处理前订单的当前操作号 " + optional_text(active_op_id),
        "trigger_op_id 为 " + quote(op_id)));
  }

  const auto op_it = before.operations.find(op_id);
  if (op_it == before.operations.end()) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "的操作 " + op_id + " 处理前已存在", "处理前没有"));
    return;
  }
  const Operation & operation = op_it->second;
  if (operation.status != OperationStatus::ISSUED) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "的操作 " + op_id + " 处理前为 ISSUED（E1）",
        operation_status_text(operation.status)));
  }
  if (operation.terminal_result.has_value()) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "的操作 " + op_id + " 处理前没有终结结果（E2）",
        "终结结果为 " + terminal_result_text(operation.terminal_result)));
  }
  if (operation.op_type != expected_op_type) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        advance + "的操作 " + op_id + " 类型为 " + op_type_text(expected_op_type),
        op_type_text(operation.op_type)));
  }
}

// 处理前或处理后持有过资源的全部订单号：持有关系有变化的订单只可能在这里面。
// 用 set：去重，并且按字符串顺序遍历，输出才是确定的。
std::set<std::string> holder_order_ids(const CoreStateCopy & before, const CoreStateCopy & after)
{
  std::set<std::string> order_ids;
  add_holder_order_ids(before, order_ids);
  add_holder_order_ids(after, order_ids);
  return order_ids;
}

}  // namespace

// ---------- 状态副本 ----------

CoreStateCopy copy_core_state(const Orchestrator & orchestrator)
{
  CoreStateCopy state;
  state.orders = orchestrator.orders();
  state.operations = orchestrator.operations();
  const ResourceManager & resources = orchestrator.resources();
  state.vehicles = resources.vehicles();
  // 持有者表是 ResourceManager 的私有成员，只能逐个资源查询后重新拼出来。
  for (const auto & entry : resources.vehicles()) {
    const std::optional<std::string> owner = resources.owner_of_amr(entry.first);
    if (owner.has_value()) {
      state.amr_owners.insert_or_assign(entry.first, *owner);
    }
  }
  for (const auto & entry : resources.stations()) {
    const std::optional<std::string> owner = resources.owner_of_station(entry.first);
    if (owner.has_value()) {
      state.station_owners.insert_or_assign(entry.first, *owner);
    }
  }
  state.next_order_seq = orchestrator.next_order_seq();
  return state;
}

HeldResources held_resources_of(const CoreStateCopy & state, const std::string & order_id)
{
  HeldResources held;
  if (order_id.empty()) {
    return held;
  }
  // 与 ResourceManager::held_by 相同：遍历按编号排序的表，车辆保留最后一台，工作站依次加入。
  for (const auto & entry : state.amr_owners) {
    if (entry.second == order_id) {
      held.amr_id = entry.first;
    }
  }
  for (const auto & entry : state.station_owners) {
    if (entry.second == order_id) {
      held.station_ids.push_back(entry.first);
    }
  }
  return held;
}

// ---------- 名字与描述 ----------

std::string_view invariant_check_name(InvariantCheck check)
{
  // 不写 default：InvariantCheck 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (check) {
    case InvariantCheck::I1:
      return "I1";
    case InvariantCheck::I2:
      return "I2";
    case InvariantCheck::I3:
      return "I3";
    case InvariantCheck::I4:
      return "I4";
    case InvariantCheck::I9:
      return "I9";
    case InvariantCheck::HELD_RESOURCES_BY_STATE:
      return "资源集合（04 第 2 节）";
    case InvariantCheck::CHANGES_MATCH_MEMORY:
      return "变更集与内存相同";
    case InvariantCheck::CHANGES_COMPLETE:
      return "变更集完整";
  }
  return "未知检查项";
}

std::string describe_violation(const InvariantViolation & violation)
{
  std::string text = "[" + std::string(invariant_check_name(violation.check)) + "] " +
    violation.subject;
  if (violation.record_number.has_value()) {
    text += "（第 " + std::to_string(*violation.record_number) + " 条事件记录）";
  }
  return text + "：期望 " + violation.expected + "；实际 " + violation.actual;
}

std::string event_type_name(const Event & event)
{
  return std::visit([](const auto & concrete_event) {return type_name_of(concrete_event);}, event);
}

std::string describe_event(const Event & event)
{
  const std::string key_fields =
    std::visit([](const auto & concrete_event) {return key_fields_of(concrete_event);}, event);
  return event_type_name(event) + " " + key_fields;
}

// ---------- 逐字段比较 ----------
//
// 每个字段一段 if，按结构体中的声明顺序。比较用值本身（字符串、optional、枚举、整数的 !=），
// 文字只用于失败信息，所以文字写法不影响能否发现差异。

std::vector<FieldDifference> differing_order_fields(const Order & left, const Order & right)
{
  std::vector<FieldDifference> differences;
  if (left.order_id != right.order_id) {
    differences.push_back({"order_id", quote(left.order_id), quote(right.order_id)});
  }
  if (left.client_request_id != right.client_request_id) {
    differences.push_back(
      {"client_request_id", quote(left.client_request_id), quote(right.client_request_id)});
  }
  if (left.source_station != right.source_station) {
    differences.push_back(
      {"source_station", quote(left.source_station), quote(right.source_station)});
  }
  if (left.dest_station != right.dest_station) {
    differences.push_back({"dest_station", quote(left.dest_station), quote(right.dest_station)});
  }
  if (left.cargo_id != right.cargo_id) {
    differences.push_back({"cargo_id", quote(left.cargo_id), quote(right.cargo_id)});
  }
  if (left.state != right.state) {
    differences.push_back({"state", order_state_text(left.state), order_state_text(right.state)});
  }
  if (left.cargo_location != right.cargo_location) {
    differences.push_back(
      {"cargo_location", cargo_location_text(left.cargo_location),
        cargo_location_text(right.cargo_location)});
  }
  if (left.amr_id != right.amr_id) {
    differences.push_back({"amr_id", optional_text(left.amr_id), optional_text(right.amr_id)});
  }
  if (left.active_op_id != right.active_op_id) {
    differences.push_back(
      {"active_op_id", optional_text(left.active_op_id), optional_text(right.active_op_id)});
  }
  if (left.current_round != right.current_round) {
    differences.push_back(
      {"current_round", std::to_string(left.current_round), std::to_string(right.current_round)});
  }
  if (left.next_op_seq != right.next_op_seq) {
    differences.push_back(
      {"next_op_seq", std::to_string(left.next_op_seq), std::to_string(right.next_op_seq)});
  }
  if (left.timer_generation != right.timer_generation) {
    differences.push_back(
      {"timer_generation", std::to_string(left.timer_generation),
        std::to_string(right.timer_generation)});
  }
  if (left.last_error != right.last_error) {
    differences.push_back(
      {"last_error", optional_text(left.last_error), optional_text(right.last_error)});
  }
  return differences;
}

std::vector<FieldDifference> differing_operation_fields(
  const Operation & left, const Operation & right)
{
  std::vector<FieldDifference> differences;
  if (left.op_id != right.op_id) {
    differences.push_back({"op_id", quote(left.op_id), quote(right.op_id)});
  }
  if (left.order_id != right.order_id) {
    differences.push_back({"order_id", quote(left.order_id), quote(right.order_id)});
  }
  if (left.device_id != right.device_id) {
    differences.push_back({"device_id", quote(left.device_id), quote(right.device_id)});
  }
  if (left.op_type != right.op_type) {
    differences.push_back({"op_type", op_type_text(left.op_type), op_type_text(right.op_type)});
  }
  if (left.round != right.round) {
    differences.push_back({"round", std::to_string(left.round), std::to_string(right.round)});
  }
  if (left.attempt != right.attempt) {
    differences.push_back({"attempt", std::to_string(left.attempt), std::to_string(right.attempt)});
  }
  if (left.status != right.status) {
    differences.push_back(
      {"status", operation_status_text(left.status), operation_status_text(right.status)});
  }
  if (left.terminal_result != right.terminal_result) {
    differences.push_back(
      {"terminal_result", terminal_result_text(left.terminal_result),
        terminal_result_text(right.terminal_result)});
  }
  return differences;
}

std::vector<FieldDifference> differing_vehicle_fields(const Vehicle & left, const Vehicle & right)
{
  std::vector<FieldDifference> differences;
  if (left.amr_id != right.amr_id) {
    differences.push_back({"amr_id", quote(left.amr_id), quote(right.amr_id)});
  }
  if (left.state != right.state) {
    differences.push_back(
      {"state", vehicle_state_text(left.state), vehicle_state_text(right.state)});
  }
  if (left.online != right.online) {
    differences.push_back({"online", bool_text(left.online), bool_text(right.online)});
  }
  if (left.ready != right.ready) {
    differences.push_back({"ready", bool_text(left.ready), bool_text(right.ready)});
  }
  if (left.quarantine_op_id != right.quarantine_op_id) {
    differences.push_back(
      {"quarantine_op_id", optional_text(left.quarantine_op_id),
        optional_text(right.quarantine_op_id)});
  }
  return differences;
}

std::vector<FieldDifference> differing_held_resources_fields(
  const HeldResources & left, const HeldResources & right)
{
  std::vector<FieldDifference> differences;
  if (left.amr_id != right.amr_id) {
    differences.push_back({"amr_id", optional_text(left.amr_id), optional_text(right.amr_id)});
  }
  if (left.station_ids != right.station_ids) {
    differences.push_back(
      {"station_ids", station_list_text(left.station_ids), station_list_text(right.station_ids)});
  }
  return differences;
}

// ---------- 检查项：I1 ----------

std::vector<InvariantViolation> check_i1(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after)
{
  const InvariantCheck check = InvariantCheck::I1;
  std::vector<InvariantViolation> violations;

  // 持有者表中的每台车。直接遍历表，不按订单汇总：汇总时一个订单只能留下一台车，
  // “一个订单持有两台车”会被掩盖；逐项核对时，第二台车与订单的 amr_id 对不上，就能发现。
  for (const auto & [amr_id, owner_id] : after.amr_owners) {
    const std::string subject = "车辆 " + amr_id;
    const auto vehicle_it = after.vehicles.find(amr_id);
    if (vehicle_it == after.vehicles.end()) {
      violations.push_back(
        make_violation(check, subject, "持有者表中的车已登记", "车辆表中没有这台车"));
    } else if (vehicle_it->second.state != VehicleState::ASSIGNED) {
      violations.push_back(
        make_violation(
          check, subject, "有持有者（" + owner_id + "）时状态为 ASSIGNED",
          vehicle_state_text(vehicle_it->second.state)));
    }
    const auto order_it = after.orders.find(owner_id);
    if (order_it == after.orders.end()) {
      violations.push_back(
        make_violation(check, subject, "持有者订单 " + owner_id + " 存在", "订单表中没有"));
      continue;
    }
    const Order & owner = order_it->second;
    if (!is_active_order_state(owner.state)) {
      violations.push_back(
        make_violation(
          check, subject, "持有者订单 " + owner_id + " 是活动订单",
          "订单已是 " + order_state_text(owner.state)));
    }
    if (owner.amr_id != amr_id) {
      violations.push_back(
        make_violation(
          check, subject, "持有者订单 " + owner_id + " 的 amr_id 是这台车",
          "amr_id 为 " + optional_text(owner.amr_id)));
    }
  }

  // 每台车的状态与持有者、隔离操作号一致。
  for (const auto & [amr_id, vehicle] : after.vehicles) {
    const std::string subject = "车辆 " + amr_id;
    const bool has_owner = after.amr_owners.find(amr_id) != after.amr_owners.end();
    if (vehicle.state == VehicleState::ASSIGNED && !has_owner) {
      violations.push_back(
        make_violation(check, subject, "ASSIGNED 时在持有者表中", "没有持有者"));
    }
    const bool is_quarantined = vehicle.state == VehicleState::QUARANTINED;
    if (is_quarantined && !vehicle.quarantine_op_id.has_value()) {
      violations.push_back(
        make_violation(check, subject, "QUARANTINED 时记有隔离操作号", "quarantine_op_id 为 null"));
    }
    if (!is_quarantined && vehicle.quarantine_op_id.has_value()) {
      violations.push_back(
        make_violation(
          check, subject, vehicle_state_text(vehicle.state) + " 时没有隔离操作号",
          "quarantine_op_id 为 " + optional_text(vehicle.quarantine_op_id)));
    }
  }

  // V04：处理前隔离、处理后不再隔离的车，必须有解除隔离的来源。
  const ReleaseAmrRequested * release = std::get_if<ReleaseAmrRequested>(&event);
  const NavFinished * nav_result = std::get_if<NavFinished>(&event);
  for (const auto & [amr_id, old_vehicle] : before.vehicles) {
    if (old_vehicle.state != VehicleState::QUARANTINED) {
      continue;
    }
    const auto new_it = after.vehicles.find(amr_id);
    if (new_it == after.vehicles.end() || new_it->second.state == VehicleState::QUARANTINED) {
      continue;  // 车辆消失由变更集“完整”核对报告；仍在隔离则无须来源
    }
    const bool is_released_by_operator = release != nullptr && release->amr_id == amr_id &&
      result.reply.has_value() && result.reply->accepted;
    const bool is_released_by_nav_result = nav_result != nullptr &&
      old_vehicle.quarantine_op_id.has_value() &&
      nav_result->op_id == *old_vehicle.quarantine_op_id;
    if (!is_released_by_operator && !is_released_by_nav_result) {
      violations.push_back(
        make_violation(
          check, "车辆 " + amr_id,
          "解除隔离来自对它被接受的 ReleaseAmrRequested，或操作号为 " +
          optional_text(old_vehicle.quarantine_op_id) + " 的 NavFinished（V04）",
          "处理后变为 " + vehicle_state_text(new_it->second.state) + "，本次输入为 " +
          describe_event(event)));
    }
  }
  return violations;
}

// ---------- 检查项：I2 ----------

std::vector<InvariantViolation> check_i2(const CoreStateCopy & after)
{
  const InvariantCheck check = InvariantCheck::I2;
  std::vector<InvariantViolation> violations;
  for (const auto & [station_id, owner_id] : after.station_owners) {
    const std::string subject = "工作站 " + station_id;
    const auto order_it = after.orders.find(owner_id);
    if (order_it == after.orders.end()) {
      violations.push_back(
        make_violation(check, subject, "持有者订单 " + owner_id + " 存在", "订单表中没有"));
      continue;
    }
    const Order & owner = order_it->second;
    if (!is_active_order_state(owner.state)) {
      violations.push_back(
        make_violation(
          check, subject, "持有者订单 " + owner_id + " 是活动订单",
          "订单已是 " + order_state_text(owner.state)));
    }
    if (owner.source_station != station_id && owner.dest_station != station_id) {
      violations.push_back(
        make_violation(
          check, subject, "是持有者订单 " + owner_id + " 的取货站或放货站",
          "订单的取货站为 " + quote(owner.source_station) + "，放货站为 " +
          quote(owner.dest_station)));
    }
  }
  return violations;
}

// ---------- 检查项：I3 ----------

std::vector<InvariantViolation> check_i3(
  const CoreStateCopy & before, const HandleResult & result, const CoreStateCopy & after)
{
  const InvariantCheck check = InvariantCheck::I3;
  std::vector<InvariantViolation> violations;
  // 订单号 -> 回放到的状态。第一次遇到某个订单的记录时，起点取处理前的状态（新订单为空）。
  std::map<std::string, std::optional<OrderState>> replayed;

  const std::vector<EventRecord> & records = result.changes.events;
  for (std::size_t i = 0; i < records.size(); ++i) {
    const EventRecord & record = records[i];
    if (!record.order_id.has_value()) {
      // 与订单无关的记录（设备事件、找不到操作的结果等）不能带状态，否则这次状态变化无从回放
      if (record.from_state.has_value() || record.to_state.has_value()) {
        violations.push_back(
          make_record_violation(
            check, "不关联订单的记录", i, "不带订单状态",
            "from_state 为 " + optional_state_text(record.from_state) + "，to_state 为 " +
            optional_state_text(record.to_state)));
      }
      continue;
    }

    const std::string & order_id = *record.order_id;
    const std::string subject = "订单 " + order_id;
    const auto old_it = before.orders.find(order_id);
    const bool has_existed_before = old_it != before.orders.end();
    if (!has_existed_before && after.orders.find(order_id) == after.orders.end()) {
      violations.push_back(
        make_record_violation(
          check, subject, i, "记录指向的订单存在", "处理前后都没有这个订单"));
      continue;
    }
    if (!record.to_state.has_value()) {
      violations.push_back(
        make_record_violation(check, subject, i, "关联订单的记录带 to_state", "to_state 为空"));
      continue;
    }

    auto replay_it = replayed.find(order_id);
    if (replay_it == replayed.end()) {
      std::optional<OrderState> start;
      if (has_existed_before) {
        start = old_it->second.state;
      }
      replay_it = replayed.insert_or_assign(order_id, start).first;
    }
    if (record.from_state != replay_it->second) {
      violations.push_back(
        make_record_violation(
          check, subject, i, "from_state 为 " + optional_state_text(replay_it->second),
          optional_state_text(record.from_state)));
    }
    // 状态改变的记录必须是边表中的一条边；状态不变的记录只要求与回放一致（上一项）
    if (record.from_state != record.to_state &&
      find_m1_edge(record.from_state, *record.to_state, record.trigger) == nullptr)
    {
      violations.push_back(
        make_record_violation(
          check, subject, i, "（原状态, 新状态, 触发源）在 M1 边表中",
          "（" + optional_state_text(record.from_state) + ", " +
          order_state_text(*record.to_state) + ", " + record.trigger + "）不在表中"));
    }
    replay_it->second = record.to_state;
  }

  // 回放终点与处理后的状态。处理后消失的订单不在 after.orders 里，由变更集“完整”核对报告。
  for (const auto & [order_id, order] : after.orders) {
    const std::string subject = "订单 " + order_id;
    const auto replay_it = replayed.find(order_id);
    if (replay_it != replayed.end()) {
      if (replay_it->second != order.state) {
        violations.push_back(
          make_violation(
            check, subject, "处理后的状态等于回放终点 " + optional_state_text(replay_it->second),
            order_state_text(order.state)));
      }
      continue;
    }
    const auto old_it = before.orders.find(order_id);
    if (old_it == before.orders.end()) {
      violations.push_back(
        make_violation(check, subject, "新增的订单有事件记录", "没有任何记录"));
    } else if (old_it->second.state != order.state) {
      violations.push_back(
        make_violation(
          check, subject, "状态变化有事件记录",
          "从 " + order_state_text(old_it->second.state) + " 变为 " +
          order_state_text(order.state) + "，却没有记录"));
    }
  }
  return violations;
}

// ---------- 检查项：I4 ----------

std::vector<InvariantViolation> check_i4(
  const CoreStateCopy & before, const Event & event, const HandleResult & result)
{
  const InvariantCheck check = InvariantCheck::I4;
  const std::string poll_trigger = "SchedulePoll";
  const std::string input_type = event_type_name(event);
  std::vector<InvariantViolation> violations;

  const std::vector<EventRecord> & records = result.changes.events;
  for (std::size_t i = 0; i < records.size(); ++i) {
    const EventRecord & record = records[i];
    const std::string subject = record.order_id.has_value() ?
      "订单 " + *record.order_id : "不关联订单的记录";

    // 关联订单却没有 to_state：由 I3 报，这里无从判断是不是状态改变，跳过
    if (record.order_id.has_value() && !record.to_state.has_value()) {
      continue;
    }
    const bool has_state_changed =
      record.order_id.has_value() && record.from_state != record.to_state;

    if (!has_state_changed) {
      // 状态不变的记录、不关联订单的记录：来自本次输入事件的处理，不可能来自调度
      if (record.trigger == poll_trigger) {
        violations.push_back(
          make_record_violation(
            check, subject, i, "SchedulePoll 只用于 T03 的记录",
            "状态不变或不关联订单的记录，trigger 为 SchedulePoll"));
      } else if (record.trigger != input_type) {
        violations.push_back(
          make_record_violation(
            check, subject, i, "trigger 等于本次输入事件的类型名 " + input_type,
            "trigger 为 " + record.trigger));
      }
      if (record.trigger_op_id.has_value()) {
        violations.push_back(
          make_record_violation(
            check, subject, i, "非成功推进的记录不带 trigger_op_id",
            "trigger_op_id 为 " + optional_text(record.trigger_op_id)));
      }
      continue;
    }

    const TransitionEdge * edge =
      find_m1_edge(record.from_state, *record.to_state, record.trigger);
    if (edge == nullptr) {
      continue;  // 不在边表中：只由 I3 报
    }
    // 在边表中的记录：T03 的触发源由表规定为 SchedulePoll；其余的触发源必须是本次输入事件
    if (record.trigger != poll_trigger && record.trigger != input_type) {
      violations.push_back(
        make_record_violation(
          check, subject, i,
          std::string(edge->transition_id) + " 的 trigger 等于本次输入事件的类型名 " + input_type,
          "trigger 为 " + record.trigger));
    }
    const std::optional<OpType> advance_op_type = success_advance_op_type(*edge);
    if (advance_op_type.has_value()) {
      check_success_advance(before, event, record, i, *edge, *advance_op_type, violations);
    } else if (record.trigger_op_id.has_value()) {
      violations.push_back(
        make_record_violation(
          check, subject, i,
          "非成功推进的记录（" + std::string(edge->transition_id) + "）不带 trigger_op_id",
          "trigger_op_id 为 " + optional_text(record.trigger_op_id)));
    }
  }
  return violations;
}

// ---------- 检查项：I9 ----------

std::vector<InvariantViolation> check_i9(const CoreStateCopy & after)
{
  std::vector<InvariantViolation> violations;
  // 货物号 -> 第一个持有它的活动订单。orders 按订单号排序，报告的总是较早的那一单。
  std::map<std::string, std::string> first_order_of_cargo;
  for (const auto & [order_id, order] : after.orders) {
    if (!is_active_order_state(order.state)) {
      continue;
    }
    const auto it = first_order_of_cargo.find(order.cargo_id);
    if (it == first_order_of_cargo.end()) {
      first_order_of_cargo.insert_or_assign(order.cargo_id, order_id);
      continue;
    }
    violations.push_back(
      make_violation(
        InvariantCheck::I9, "货物 " + quote(order.cargo_id), "最多属于一个活动订单",
        "同时属于活动订单 " + it->second + " 和 " + order_id + "（" +
        order_state_text(order.state) + "）"));
  }
  return violations;
}

// ---------- 检查项：资源集合（04 第 2 节） ----------

std::vector<InvariantViolation> check_held_resources_by_state(const CoreStateCopy & after)
{
  std::vector<InvariantViolation> violations;
  for (const auto & [order_id, order] : after.orders) {
    const std::optional<OwnResourceRequirements> requirements =
      requirements_for_state(order.state);
    if (!requirements.has_value()) {
      continue;  // 终态订单由 I1、I2 核对；非法枚举值无从判断
    }
    const std::string state_text = order_state_text(order.state);

    // 自己的车：订单没有 amr_id 时谈不上持有自己的车，按“没有持有”处理。
    bool is_amr_held = false;
    if (order.amr_id.has_value()) {
      const auto it = after.amr_owners.find(*order.amr_id);
      is_amr_held = it != after.amr_owners.end() && it->second == order_id;
    }
    check_requirement(
      requirements->amr, is_amr_held, order_id, state_text,
      "自己的车 " + optional_text(order.amr_id), violations);

    const auto source_it = after.station_owners.find(order.source_station);
    const bool is_source_held =
      source_it != after.station_owners.end() && source_it->second == order_id;
    check_requirement(
      requirements->source, is_source_held, order_id, state_text,
      "取货站 " + quote(order.source_station), violations);

    const auto dest_it = after.station_owners.find(order.dest_station);
    const bool is_dest_held = dest_it != after.station_owners.end() && dest_it->second == order_id;
    check_requirement(
      requirements->dest, is_dest_held, order_id, state_text,
      "放货站 " + quote(order.dest_station), violations);
  }
  return violations;
}

// ---------- 检查项：变更集与内存相同 ----------

std::vector<InvariantViolation> check_changes_match_memory(
  const HandleResult & result, const CoreStateCopy & after)
{
  const InvariantCheck check = InvariantCheck::CHANGES_MATCH_MEMORY;
  const ChangeSet & changes = result.changes;
  std::vector<InvariantViolation> violations;

  // 每一处不同的字段各报一条：期望是内存中的值（外壳写库后应得到的），实际是变更集中的值。
  for (const auto & [order_id, order] : changes.orders) {
    const std::string subject = "changes.orders[" + order_id + "]";
    const auto it = after.orders.find(order_id);
    if (it == after.orders.end()) {
      violations.push_back(make_violation(check, subject, "内存中有这个订单", "内存中没有"));
      continue;
    }
    for (const FieldDifference & difference : differing_order_fields(order, it->second)) {
      violations.push_back(
        make_violation(
          check, subject + " 的字段 " + difference.field, difference.right, difference.left));
    }
  }

  for (const auto & [op_id, operation] : changes.operations) {
    const std::string subject = "changes.operations[" + op_id + "]";
    const auto it = after.operations.find(op_id);
    if (it == after.operations.end()) {
      violations.push_back(make_violation(check, subject, "内存中有这个操作", "内存中没有"));
      continue;
    }
    for (const FieldDifference & difference : differing_operation_fields(operation, it->second)) {
      violations.push_back(
        make_violation(
          check, subject + " 的字段 " + difference.field, difference.right, difference.left));
    }
  }

  for (const auto & [amr_id, vehicle] : changes.vehicles) {
    const std::string subject = "changes.vehicles[" + amr_id + "]";
    const auto it = after.vehicles.find(amr_id);
    if (it == after.vehicles.end()) {
      violations.push_back(make_violation(check, subject, "内存中有这辆车", "内存中没有"));
      continue;
    }
    for (const FieldDifference & difference : differing_vehicle_fields(vehicle, it->second)) {
      violations.push_back(
        make_violation(
          check, subject + " 的字段 " + difference.field, difference.right, difference.left));
    }
  }

  // 持有关系的键是订单号。订单不存在时外壳写库会留下指向不存在订单的占用行，同样算违反。
  for (const auto & [order_id, held] : changes.holdings) {
    const std::string subject = "changes.holdings[" + order_id + "]";
    if (after.orders.find(order_id) == after.orders.end()) {
      violations.push_back(make_violation(check, subject, "内存中有这个订单", "内存中没有"));
      continue;
    }
    const HeldResources actual_held = held_resources_of(after, order_id);
    for (const FieldDifference & difference : differing_held_resources_fields(held, actual_held)) {
      violations.push_back(
        make_violation(
          check, subject + " 的字段 " + difference.field, difference.right, difference.left));
    }
  }

  if (changes.next_order_seq.has_value() && *changes.next_order_seq != after.next_order_seq) {
    violations.push_back(
      make_violation(
        check, "changes.next_order_seq", std::to_string(after.next_order_seq),
        std::to_string(*changes.next_order_seq)));
  }
  return violations;
}

// ---------- 检查项：变更集完整 ----------

std::vector<InvariantViolation> check_changes_complete(
  const CoreStateCopy & before, const HandleResult & result, const CoreStateCopy & after)
{
  const InvariantCheck check = InvariantCheck::CHANGES_COMPLETE;
  const ChangeSet & changes = result.changes;
  std::vector<InvariantViolation> violations;

  // 订单：消失的无法写进变更集；新增的、内容变了的必须在 changes.orders 里。
  // 先看处理前的每一项是否还在，再看处理后的每一项，合起来覆盖两边的全部订单号。
  for (const auto & entry : before.orders) {
    if (after.orders.find(entry.first) == after.orders.end()) {
      violations.push_back(
        make_violation(check, "订单 " + entry.first, "处理后仍在内存中", "处理后消失"));
    }
  }
  for (const auto & [order_id, new_order] : after.orders) {
    const std::string subject = "订单 " + order_id;
    if (changes.orders.find(order_id) != changes.orders.end()) {
      continue;
    }
    const auto old_it = before.orders.find(order_id);
    if (old_it == before.orders.end()) {
      violations.push_back(
        make_violation(check, subject, "新增的订单出现在 changes.orders", "不在变更集中"));
      continue;
    }
    const std::vector<FieldDifference> differences =
      differing_order_fields(old_it->second, new_order);
    if (!differences.empty()) {
      violations.push_back(
        make_violation(
          check, subject, "有变化的订单出现在 changes.orders",
          "字段 " + field_names_text(differences) + " 有变化，却不在变更集中"));
    }
  }

  // 操作：规则同订单。
  for (const auto & entry : before.operations) {
    if (after.operations.find(entry.first) == after.operations.end()) {
      violations.push_back(
        make_violation(check, "操作 " + entry.first, "处理后仍在内存中", "处理后消失"));
    }
  }
  for (const auto & [op_id, new_operation] : after.operations) {
    const std::string subject = "操作 " + op_id;
    if (changes.operations.find(op_id) != changes.operations.end()) {
      continue;
    }
    const auto old_it = before.operations.find(op_id);
    if (old_it == before.operations.end()) {
      violations.push_back(
        make_violation(check, subject, "新增的操作出现在 changes.operations", "不在变更集中"));
      continue;
    }
    const std::vector<FieldDifference> differences =
      differing_operation_fields(old_it->second, new_operation);
    if (!differences.empty()) {
      violations.push_back(
        make_violation(
          check, subject, "有变化的操作出现在 changes.operations",
          "字段 " + field_names_text(differences) + " 有变化，却不在变更集中"));
    }
  }

  // 车辆：规则同订单。车辆只在登记时新增，登记不经过 handle，所以处理中新增也算变化。
  for (const auto & entry : before.vehicles) {
    if (after.vehicles.find(entry.first) == after.vehicles.end()) {
      violations.push_back(
        make_violation(check, "车辆 " + entry.first, "处理后仍在内存中", "处理后消失"));
    }
  }
  for (const auto & [amr_id, new_vehicle] : after.vehicles) {
    const std::string subject = "车辆 " + amr_id;
    if (changes.vehicles.find(amr_id) != changes.vehicles.end()) {
      continue;
    }
    const auto old_it = before.vehicles.find(amr_id);
    if (old_it == before.vehicles.end()) {
      violations.push_back(
        make_violation(check, subject, "新增的车辆出现在 changes.vehicles", "不在变更集中"));
      continue;
    }
    const std::vector<FieldDifference> differences =
      differing_vehicle_fields(old_it->second, new_vehicle);
    if (!differences.empty()) {
      violations.push_back(
        make_violation(
          check, subject, "有变化的车辆出现在 changes.vehicles",
          "字段 " + field_names_text(differences) + " 有变化，却不在变更集中"));
    }
  }

  // 持有关系：按订单比较处理前后持有的资源。
  for (const std::string & order_id : holder_order_ids(before, after)) {
    if (changes.holdings.find(order_id) != changes.holdings.end()) {
      continue;
    }
    const HeldResources old_held = held_resources_of(before, order_id);
    const HeldResources new_held = held_resources_of(after, order_id);
    if (!differing_held_resources_fields(old_held, new_held).empty()) {
      violations.push_back(
        make_violation(
          check, "订单 " + order_id + " 持有的资源", "有变化时出现在 changes.holdings",
          "从 " + held_resources_text(old_held) + " 变为 " + held_resources_text(new_held) +
          "，却不在变更集中"));
    }
  }

  if (before.next_order_seq != after.next_order_seq && !changes.next_order_seq.has_value()) {
    violations.push_back(
      make_violation(
        check, "next_order_seq", "有变化时出现在 changes.next_order_seq",
        "从 " + std::to_string(before.next_order_seq) + " 变为 " +
        std::to_string(after.next_order_seq) + "，却不在变更集中"));
  }
  return violations;
}

// ---------- 全部检查项 ----------

std::vector<InvariantViolation> check_after_handle(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after)
{
  std::vector<InvariantViolation> violations;
  const std::vector<std::vector<InvariantViolation>> parts = {
    check_i1(before, event, result, after),
    check_i2(after),
    check_i3(before, result, after),
    check_i4(before, event, result),
    check_i9(after),
    check_held_resources_by_state(after),
    check_changes_match_memory(result, after),
    check_changes_complete(before, result, after),
  };
  for (const std::vector<InvariantViolation> & part : parts) {
    violations.insert(violations.end(), part.begin(), part.end());
  }
  return violations;
}

}  // namespace core
}  // namespace wcs
