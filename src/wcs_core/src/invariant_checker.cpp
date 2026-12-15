// 不变量检查器的实现，声明见 invariant_checker.hpp。
//
// 状态副本的复制、逐字段比较、事件的描述，以及各检查项（I1、I2、I3、I4、I9、资源集合、货物位置、
// 取值合法、变更集与内存相同、变更集完整、命令与状态一致）。
// 检查器只读不写；比较和描述都在这里另写一份，不调用被检查的处理逻辑。
//
// 非法枚举值的分工：处理后的非法值由“取值合法”报（订单状态由 I3 报）。核对处理前某个操作的
// 某个字段时，只有处理后同一操作不存在（由变更集“完整”报）或同一字段仍是非法值，才跳过；
// 处理后已经合法时，没有别的检查项会报，处理前的非法值按前置条件不成立报告。

#include "wcs_core/invariant_checker.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_core/commands.hpp"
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

// ---------- 枚举值是否合法（例如从整数强转而来的值不合法） ----------
//
// 每个函数列出全部枚举值、不写 default：新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
// 订单状态的合法性由 I3 报告，其他字段由“取值合法”报告；其他检查项读到非法值时跳过，不重复报。

bool is_valid_order_state(OrderState state)
{
  switch (state) {
    case OrderState::QUEUED:
    case OrderState::TO_SOURCE:
    case OrderState::LOADING:
    case OrderState::TO_DEST:
    case OrderState::UNLOADING:
    case OrderState::CANCELING:
    case OrderState::NEEDS_RECONCILIATION:
    case OrderState::COMPLETED:
    case OrderState::FAILED:
    case OrderState::CANCELED:
      return true;
  }
  return false;
}

bool is_valid_cargo_location(CargoLocation location)
{
  switch (location) {
    case CargoLocation::SOURCE:
    case CargoLocation::AMR:
    case CargoLocation::DEST:
    case CargoLocation::UNKNOWN:
      return true;
  }
  return false;
}

bool is_valid_vehicle_state(VehicleState state)
{
  switch (state) {
    case VehicleState::AVAILABLE:
    case VehicleState::ASSIGNED:
    case VehicleState::QUARANTINED:
      return true;
  }
  return false;
}

bool is_valid_op_type(OpType type)
{
  switch (type) {
    case OpType::NAV_SOURCE:
    case OpType::LOAD:
    case OpType::NAV_DEST:
    case OpType::UNLOAD:
      return true;
  }
  return false;
}

bool is_valid_operation_status(OperationStatus status)
{
  switch (status) {
    case OperationStatus::ISSUED:
    case OperationStatus::SUCCEEDED:
    case OperationStatus::FAILED:
    case OperationStatus::CANCELED:
    case OperationStatus::UNDETERMINED:
    case OperationStatus::ABANDONED:
      return true;
  }
  return false;
}

// 终结结果为空（还没有终结结果）是合法的。
bool is_valid_terminal_result(const std::optional<TerminalResult> & result)
{
  if (!result.has_value()) {
    return true;
  }
  switch (*result) {
    case TerminalResult::SUCCEEDED:
    case TerminalResult::FAILED:
    case TerminalResult::REJECTED:
    case TerminalResult::FAULT:
    case TerminalResult::CANCELED:
      return true;
  }
  return false;
}

// 处理前操作的某个字段是非法值、并且已由其他检查项负责时返回 true：处理后同一操作不存在
// （变更集“完整”报它消失），或同一字段仍是非法值（“取值合法”报）。处理前合法时返回 false。
// 返回 false 的非法值没有别的检查项会报，依赖它的前置条件按不成立报告。
bool is_invalid_status_reported_elsewhere(
  const CoreStateCopy & after, const std::string & op_id, OperationStatus before_status)
{
  if (is_valid_operation_status(before_status)) {
    return false;
  }
  const auto op_it = after.operations.find(op_id);
  return op_it == after.operations.end() || !is_valid_operation_status(op_it->second.status);
}

bool is_invalid_op_type_reported_elsewhere(
  const CoreStateCopy & after, const std::string & op_id, OpType before_type)
{
  if (is_valid_op_type(before_type)) {
    return false;
  }
  const auto op_it = after.operations.find(op_id);
  return op_it == after.operations.end() || !is_valid_op_type(op_it->second.op_type);
}

bool is_invalid_terminal_result_reported_elsewhere(
  const CoreStateCopy & after, const std::string & op_id,
  const std::optional<TerminalResult> & before_result)
{
  if (is_valid_terminal_result(before_result)) {
    return false;
  }
  const auto op_it = after.operations.find(op_id);
  return op_it == after.operations.end() ||
         !is_valid_terminal_result(op_it->second.terminal_result);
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
  return "order_id=" + quote(event.order_id) + " active_op_id=" + quote(event.active_op_id) +
         " cargo_location=" + cargo_location_text(event.cargo_location) +
         " device_stopped=" + bool_text(event.device_stopped) + " abort=" + bool_text(event.abort);
}

std::string key_fields_of(const ReleaseAmrRequested & event)
{
  return "amr_id=" + quote(event.amr_id) + " quarantine_op_id=" + quote(event.quarantine_op_id);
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

// 一张订单允许的货物位置。
struct AllowedCargoLocations
{
  std::vector<CargoLocation> locations;
  std::string note;  // 拼在期望文字后面，说明按哪种情况判断；只有人工核验才写，其他状态为空
};

// 人工核验中的订单允许的货物位置，取决于当初由哪条转移进入（04 第 2 节、第 3.3 节，M1 的规则）：
// 去取货站的导航被取消时（T30）还没装货，为 SOURCE；
// 装卸返回 FAULT 时（T13、T19）说不清货在哪，为 UNKNOWN；
// 货已在车上却无法继续时（T16、T31，以及 T19 的被拒、失败用尽）为 AMR。
// 不能三种都放行，否则发现不了写错的位置：例如 T13 没有写 UNKNOWN，订单就一直显示货在取货站。
// 靠当前操作区分，不看记录的原因：进入时当前操作号不变，T26 被拒、重复结果（E2）等也不改它，
// 所以整个核验期间都能判断。M4 新增进入核验的路径（如重启恢复、硬超时）时需要复查这条规则。
// @param operations 处理后的全部操作
AllowedCargoLocations allowed_in_reconciliation(
  const Order & order, const std::map<std::string, Operation> & operations)
{
  const auto op_it =
    order.active_op_id.has_value() ? operations.find(*order.active_op_id) : operations.end();
  // 无从判断由哪条转移进入：退回只按状态检查。操作中的非法值由“取值合法”报，这里不重复报
  if (op_it == operations.end() || !is_valid_op_type(op_it->second.op_type) ||
    !is_valid_terminal_result(op_it->second.terminal_result))
  {
    return {{CargoLocation::SOURCE, CargoLocation::AMR, CargoLocation::UNKNOWN},
      "（当前操作不存在或有非法值，只按状态检查）"};
  }
  const Operation & active_op = op_it->second;
  if (active_op.op_type == OpType::NAV_SOURCE &&
    active_op.terminal_result == TerminalResult::CANCELED)
  {
    return {{CargoLocation::SOURCE}, "（当前操作是已取消的去取货站导航，T30）"};
  }
  return {{CargoLocation::AMR, CargoLocation::UNKNOWN},
    "（当前操作不是已取消的去取货站导航）"};
}

// 按订单状态给出允许的货物位置（04 第 2 节“货物位置”一列）；人工核验再按当前操作细分。
// 终态订单同样核对：04 第 2 节对终态也规定了货物位置。
// @param operations 处理后的全部操作，只有人工核验用到
// @return 订单状态不是合法枚举值时返回空：无从判断，由 I3 报告
std::optional<AllowedCargoLocations> allowed_cargo_locations(
  const Order & order, const std::map<std::string, Operation> & operations)
{
  // 不写 default：OrderState 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (order.state) {
    case OrderState::QUEUED:
    case OrderState::TO_SOURCE:
    case OrderState::LOADING:
    case OrderState::CANCELING:
    case OrderState::FAILED:
    case OrderState::CANCELED:
      return AllowedCargoLocations{{CargoLocation::SOURCE}, ""};
    case OrderState::TO_DEST:
    case OrderState::UNLOADING:
      return AllowedCargoLocations{{CargoLocation::AMR}, ""};
    case OrderState::COMPLETED:
      return AllowedCargoLocations{{CargoLocation::DEST}, ""};
    case OrderState::NEEDS_RECONCILIATION:
      return allowed_in_reconciliation(order, operations);
  }
  return std::nullopt;
}

// I3 的边表：04 第 3.3 节中“阶段”为 M1 的、改变订单状态的行。
// 触发源是事件记录 trigger 的写法：事件类型名，调度轮询写 SchedulePoll（04 第 6 节）。
// 原状态为空表示订单刚创建（T01）。
// 同一对（原状态, 新状态）可能对应不同的行，只能靠触发源区分，所以表里带触发源：
// CANCELING -> CANCELED 由导航结果（T09）或取消超时（T24）触发；T27、T28 的状态对与 T07、T16
// 相同，但由定时器触发，不属于 M1，不在表中。
// T16 和 T31 的三项完全相同，连触发源也分不开：I3 只看有没有这条边，两行查到哪一行都一样；
// I4 再按输入结果区分（expected_transition_id）。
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
  {"T30", OrderState::TO_SOURCE, OrderState::NEEDS_RECONCILIATION, "NavFinished"},
  {"T25", OrderState::TO_SOURCE, OrderState::CANCELED, "CancelRequested"},
  {"T09", OrderState::CANCELING, OrderState::CANCELED, "NavFinished"},
  {"T24", OrderState::CANCELING, OrderState::CANCELED, "TimerFired"},
  {"T10", OrderState::LOADING, OrderState::TO_DEST, "StationFinished"},
  {"T12", OrderState::LOADING, OrderState::FAILED, "StationFinished"},
  {"T13", OrderState::LOADING, OrderState::NEEDS_RECONCILIATION, "StationFinished"},
  {"T14", OrderState::TO_DEST, OrderState::UNLOADING, "NavFinished"},
  {"T16", OrderState::TO_DEST, OrderState::NEEDS_RECONCILIATION, "NavFinished"},
  {"T31", OrderState::TO_DEST, OrderState::NEEDS_RECONCILIATION, "NavFinished"},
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

// I4 的成功推进（04 第 8 节）：边的 T 编号、触发它的操作类型，以及推进之后新建的下一阶段操作的
// 类型（04 第 3.3 节动作列：T05 下发 LOAD，T10 下发 NAV_DEST，T14 下发 UNLOAD）。
// T17 之后不新建操作；它之后的当前操作号 04 没有规定，不核对。
struct SuccessAdvance
{
  const char * transition_id;
  OpType op_type;
  std::optional<OpType> next_op_type;
};

const SuccessAdvance SUCCESS_ADVANCES[] = {
  {"T05", OpType::NAV_SOURCE, OpType::LOAD},
  {"T10", OpType::LOAD, OpType::NAV_DEST},
  {"T14", OpType::NAV_DEST, OpType::UNLOAD},
  {"T17", OpType::UNLOAD, std::nullopt},
};

// 这条边是不是成功推进。
// @return 是则返回它的规则，不是返回空指针
const SuccessAdvance * find_success_advance(const TransitionEdge & edge)
{
  for (const SuccessAdvance & advance : SUCCESS_ADVANCES) {
    if (std::string(edge.transition_id) == advance.transition_id) {
      return &advance;
    }
  }
  return nullptr;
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

// I4：成功推进的记录，按处理前的状态核对触发它的操作（04 第 8 节，E1、E2），
// 再按处理后的状态核对推进的结果。发现的问题追加到 violations。
void check_success_advance(
  const CoreStateCopy & before, const Event & event, const EventRecord & record,
  std::size_t record_index, const SuccessAdvance & advance_rule, const CoreStateCopy & after,
  std::vector<InvariantViolation> & violations)
{
  const InvariantCheck check = InvariantCheck::I4;
  const OpType expected_op_type = advance_rule.op_type;
  const std::string order_id = record.order_id.value_or("");
  const std::string subject = "订单 " + order_id;
  const std::string advance = std::string(advance_rule.transition_id) + " 成功推进";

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
  // 处理前的非法值：已由其他检查项负责时跳过，否则按不成立报（实际值写成“非法取值(n)”）
  if (operation.status != OperationStatus::ISSUED &&
    !is_invalid_status_reported_elsewhere(after, op_id, operation.status))
  {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "的操作 " + op_id + " 处理前为 ISSUED（E1）",
        operation_status_text(operation.status)));
  }
  if (operation.terminal_result.has_value() &&
    !is_invalid_terminal_result_reported_elsewhere(after, op_id, operation.terminal_result))
  {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "的操作 " + op_id + " 处理前没有终结结果（E2）",
        "终结结果为 " + terminal_result_text(operation.terminal_result)));
  }
  if (operation.op_type != expected_op_type &&
    !is_invalid_op_type_reported_elsewhere(after, op_id, operation.op_type))
  {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        advance + "的操作 " + op_id + " 类型为 " + op_type_text(expected_op_type),
        op_type_text(operation.op_type)));
  }
  if (operation.order_id != order_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "的操作 " + op_id + " 属于记录的订单 " + order_id,
        "操作属于 " + quote(operation.order_id)));
  }

  // 处理后：旧操作离开 ISSUED，记为 SUCCEEDED，并记下第一个终结结果 SUCCEEDED（E2）。
  // 处理后找不到这个操作：变更集“完整”核对报告“处理后消失”，这里不重复报。
  const auto after_op_it = after.operations.find(op_id);
  if (after_op_it != after.operations.end()) {
    const Operation & finished = after_op_it->second;
    if (is_valid_operation_status(finished.status) &&
      finished.status != OperationStatus::SUCCEEDED)
    {
      violations.push_back(
        make_record_violation(
          check, subject, record_index, advance + "的操作 " + op_id + " 处理后为 SUCCEEDED",
          operation_status_text(finished.status)));
    }
    if (is_valid_terminal_result(finished.terminal_result) &&
      finished.terminal_result != TerminalResult::SUCCEEDED)
    {
      violations.push_back(
        make_record_violation(
          check, subject, record_index,
          advance + "的操作 " + op_id + " 处理后的终结结果为 SUCCEEDED",
          "终结结果为 " + terminal_result_text(finished.terminal_result)));
    }
    if (finished.order_id != order_id) {
      violations.push_back(
        make_record_violation(
          check, subject, record_index,
          advance + "的操作 " + op_id + " 处理后仍属于记录的订单 " + order_id,
          "操作属于 " + quote(finished.order_id)));
    }
  }

  // T05、T10、T14：当前操作换成新建的下一阶段操作（04 第 3.3 节动作列“下发 ...”）。
  if (!advance_rule.next_op_type.has_value()) {
    return;  // T17：不新建操作
  }
  const std::string next_type = op_type_text(*advance_rule.next_op_type);
  const auto after_order_it = after.orders.find(order_id);
  if (after_order_it == after.orders.end()) {
    return;  // 订单消失由变更集“完整”核对报告
  }
  const std::optional<std::string> & new_op_id = after_order_it->second.active_op_id;
  const std::string expected_new = advance + "后当前操作是新建的 " + next_type + " 操作";
  if (!new_op_id.has_value()) {
    violations.push_back(
      make_record_violation(check, subject, record_index, expected_new, "当前操作号为 null"));
    return;
  }
  if (before.operations.find(*new_op_id) != before.operations.end()) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, expected_new, "当前操作 " + *new_op_id + " 处理前已存在"));
    return;
  }
  const auto new_op_it = after.operations.find(*new_op_id);
  if (new_op_it == after.operations.end()) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, expected_new,
        "当前操作号为 " + quote(*new_op_id) + "，处理后没有这个操作"));
    return;
  }
  const Operation & new_op = new_op_it->second;
  if (is_valid_operation_status(new_op.status) && new_op.status != OperationStatus::ISSUED) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, advance + "后新建的操作 " + new_op.op_id + " 为 ISSUED",
        operation_status_text(new_op.status)));
  }
  if (is_valid_op_type(new_op.op_type) && new_op.op_type != *advance_rule.next_op_type) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        advance + "后新建的操作 " + new_op.op_id + " 类型为 " + next_type,
        op_type_text(new_op.op_type)));
  }
  if (new_op.order_id != order_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        advance + "后新建的操作 " + new_op.op_id + " 属于记录的订单 " + order_id,
        "操作属于 " + quote(new_op.order_id)));
  }
  // 终结结果是非法值时由“取值合法”报，这里不重复报
  if (new_op.terminal_result.has_value() && is_valid_terminal_result(new_op.terminal_result)) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        advance + "后新建的操作 " + new_op.op_id + " 没有终结结果",
        "终结结果为 " + terminal_result_text(new_op.terminal_result)));
  }
}

// ---------- I4：非成功推进的事件内容（04 第 3.3 节“事件”列） ----------
//
// 边表只记（原状态, 新状态, 触发源类型），同一类型的事件可能推动表中好几条边（例如装货结果
// 推动 T10、T12、T13），所以还要看事件的内容。这里只核对事件本身和它指向的对象；
// “条件”列中依赖计数和调度的部分（尝试是否用尽、先进先出、资源是否空闲）不核对。
// 判断都在这里另写，不调用 decide_transition，原则上也不解析 reason：原因是写给人看的文字，
// 措辞改动不应当算作违反。例外是 T16、T30、T31，只读原因开头的编号，理由见 NavEscalation。

// 导航结果的类别。只有前三种是终结结果；非法取值不是（生产代码在入口只记录并报警）。
enum class NavResultKind
{
  SUCCEEDED,
  FAILED,
  CANCELED,
  INVALID
};

NavResultKind nav_result_kind(NavResult result)
{
  // 不写 default：NavResult 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (result) {
    case NavResult::SUCCEEDED:
      return NavResultKind::SUCCEEDED;
    case NavResult::FAILED:
      return NavResultKind::FAILED;
    case NavResult::CANCELED:
      return NavResultKind::CANCELED;
  }
  return NavResultKind::INVALID;
}

// 装卸结果的类别。被拒和失败在转移表中处理相同（T11、T12、T18、T19），归为一类；
// 无法识别的结果码按 FAULT 处理（09 第 2.5 节），与 FAULT 归为一类。
enum class StationResultKind
{
  SUCCEEDED,
  REJECTED_OR_FAILED,
  FAULT_OR_UNRECOGNIZED
};

StationResultKind station_result_kind(StationResultCode code)
{
  // 不写 default，理由同上。
  switch (code) {
    case StationResultCode::SUCCEEDED:
      return StationResultKind::SUCCEEDED;
    case StationResultCode::REJECTED:
    case StationResultCode::FAILED:
      return StationResultKind::REJECTED_OR_FAILED;
    case StationResultCode::FAULT:
      return StationResultKind::FAULT_OR_UNRECOGNIZED;
  }
  return StationResultKind::FAULT_OR_UNRECOGNIZED;
}

// 操作类型是不是导航。非法取值不算导航。
bool is_nav_op_type(OpType type)
{
  // 不写 default，理由同上。
  switch (type) {
    case OpType::NAV_SOURCE:
    case OpType::NAV_DEST:
      return true;
    case OpType::LOAD:
    case OpType::UNLOAD:
      return false;
  }
  return false;
}

// 非成功推进的设备结果边，以及触发它的操作类型。
// T09 是“当前导航操作的终结结果”，去取货站或去放货站的导航都可以，操作类型记为空。
struct DeviceResultEdge
{
  const char * transition_id;
  std::optional<OpType> op_type;
};

const DeviceResultEdge DEVICE_RESULT_EDGES[] = {
  {"T07", OpType::NAV_SOURCE},
  {"T09", std::nullopt},
  {"T12", OpType::LOAD},
  {"T13", OpType::LOAD},
  {"T16", OpType::NAV_DEST},
  {"T19", OpType::UNLOAD},
  {"T30", OpType::NAV_SOURCE},
  {"T31", OpType::NAV_DEST},
};

// 这条记录应当执行的 T 编号。多数边的编号由边表直接给出；T16 和 T31 在边表中的三项完全相同，
// 只能从输入结果推导：已取消应当执行 T31，否则按 T16 核对（不是失败时，由结果类别一项报出）。
// 从输入推导，而不是从记录的原因反推：否则执行错了转移，检查器会跟着错误的记录走，发现不了。
std::string expected_transition_id(const TransitionEdge & edge, const Event & event)
{
  const std::string id(edge.transition_id);
  if (id != "T16" && id != "T31") {
    return id;
  }
  const NavFinished * nav = std::get_if<NavFinished>(&event);
  const bool is_canceled =
    nav != nullptr && nav_result_kind(nav->result) == NavResultKind::CANCELED;
  return is_canceled ? "T31" : "T16";
}

// @return 这个编号是非成功推进的设备结果边时返回它的规则，否则返回空指针
const DeviceResultEdge * find_device_result_edge(const std::string & transition_id)
{
  for (const DeviceResultEdge & device_edge : DEVICE_RESULT_EDGES) {
    if (transition_id == device_edge.transition_id) {
      return &device_edge;
    }
  }
  return nullptr;
}

// 设备结果的类别是否与边相符，以及期望的说明（接在“输入结果为”之后：以英文开头的说明前加空格）。
struct ResultCategoryCheck
{
  bool is_matching = false;
  std::string expected;
};

// 按 04 第 3.3 节“事件”列判断设备结果的类别。调用方已确认输入事件的类型与边的触发源相同。
ResultCategoryCheck check_result_category(const std::string & transition_id, const Event & event)
{
  if (const NavFinished * nav = std::get_if<NavFinished>(&event)) {
    const NavResultKind kind = nav_result_kind(nav->result);
    if (transition_id == "T09") {
      // T09：成功、失败或已取消都说明导航已经结束
      return {kind != NavResultKind::INVALID, "导航的终结结果（SUCCEEDED、FAILED、CANCELED）"};
    }
    if (transition_id == "T30" || transition_id == "T31") {
      return {kind == NavResultKind::CANCELED, "导航已取消（CANCELED）"};
    }
    // T07、T16：只能是导航失败，“已取消”不算：TO_SOURCE、TO_DEST 收到“已取消”执行 T30、T31
    return {kind == NavResultKind::FAILED, "导航失败（FAILED）"};
  }
  if (const StationFinished * station = std::get_if<StationFinished>(&event)) {
    const StationResultKind kind = station_result_kind(station->code);
    if (transition_id == "T12") {
      return {kind == StationResultKind::REJECTED_OR_FAILED, "被拒或失败（REJECTED、FAILED）"};
    }
    if (transition_id == "T13") {
      // T13 在 M1 只有 FAULT 分支
      return {kind == StationResultKind::FAULT_OR_UNRECOGNIZED,
        " FAULT（无法识别的结果码按 FAULT 处理）"};
    }
    // T19：被拒或失败且本轮已用尽（用尽与否不核对），或 FAULT
    return {kind != StationResultKind::SUCCEEDED,
      "被拒、失败或 FAULT（无法识别的结果码按 FAULT 处理）"};
  }
  return {false, "设备结果（NavFinished 或 StationFinished）"};
}

// 导航结果引起的三条转人工核验的边，以及处理后操作应有的状态和终结结果（04 第 3.3 节动作列）。
// 只对这三条另外核对处理的结果，包括原因开头的编号：T16 和 T31 的边、触发源、操作类型都相同，
// 执行错了一条，前面各项都查不出来，只有操作的记录和原因不同；T30 与 T31 的动作相同，一并核对。
// 原因写错也要查：它同时写入 last_error 和报警，操作员靠它判断是导航失败还是被人取消。
struct NavEscalation
{
  const char * transition_id;
  OperationStatus status;
  TerminalResult terminal_result;
};

const NavEscalation NAV_ESCALATIONS[] = {
  {"T16", OperationStatus::FAILED, TerminalResult::FAILED},
  {"T30", OperationStatus::CANCELED, TerminalResult::CANCELED},
  {"T31", OperationStatus::CANCELED, TerminalResult::CANCELED},
};

// 按 NAV_ESCALATIONS 核对一条记录：原因以应当执行的编号开头，处理后操作的状态和终结结果相符。
// 调用方已确认：transition_id 由输入推导得出，输入结果的类别相符，op_id 是处理前订单的当前操作。
// 编号不在 NAV_ESCALATIONS 中时什么也不核对。
void check_nav_escalation_outcome(
  const std::string & transition_id, const EventRecord & record, std::size_t record_index,
  const std::string & op_id, const CoreStateCopy & after,
  std::vector<InvariantViolation> & violations)
{
  const InvariantCheck check = InvariantCheck::I4;
  const std::string subject = "订单 " + *record.order_id;  // 调用方已确认有值
  for (const NavEscalation & escalation : NAV_ESCALATIONS) {
    if (transition_id != escalation.transition_id) {
      continue;
    }
    const std::string prefix = transition_id + "：";
    if (record.reason.compare(0, prefix.size(), prefix) != 0) {
      violations.push_back(
        make_record_violation(
          check, subject, record_index, "按输入结果应执行 " + transition_id + "，原因以“" +
          prefix + "”开头", "原因为 " + quote(record.reason)));
    }
    const auto op_it = after.operations.find(op_id);
    if (op_it == after.operations.end()) {
      return;  // 操作消失由变更集“完整”核对报告
    }
    const Operation & operation = op_it->second;
    // 处理后的非法值由“取值合法”报，这里不重复报
    if (operation.status != escalation.status && is_valid_operation_status(operation.status)) {
      violations.push_back(
        make_record_violation(
          check, subject, record_index,
          transition_id + " 处理后操作 " + op_id + " 为 " +
          operation_status_text(escalation.status),
          operation_status_text(operation.status)));
    }
    if (operation.terminal_result != escalation.terminal_result &&
      is_valid_terminal_result(operation.terminal_result))
    {
      violations.push_back(
        make_record_violation(
          check, subject, record_index,
          transition_id + " 处理后操作 " + op_id + " 的终结结果为 " +
          terminal_result_text(escalation.terminal_result),
          terminal_result_text(operation.terminal_result)));
    }
  }
}

// 设备结果推动的非成功推进（T07、T09、T12、T13、T16、T19、T30、T31）：结果类别与边相符；
// 输入的操作号是处理前订单的当前操作号，该操作处理前存在、为 ISSUED、没有终结结果（E1、E2），
// 类型与边对应，属于记录的订单；T16、T30、T31 再核对处理的结果。
// 处理前的非法值按文件头的分工处理（用到处理后的状态）。
void check_device_result_content(
  const CoreStateCopy & before, const Event & event, const EventRecord & record,
  std::size_t record_index, const DeviceResultEdge & device_edge, const CoreStateCopy & after,
  std::vector<InvariantViolation> & violations)
{
  const InvariantCheck check = InvariantCheck::I4;
  const std::string id(device_edge.transition_id);
  const std::string & order_id = *record.order_id;  // 调用方已确认有值
  const std::string subject = "订单 " + order_id;

  const ResultCategoryCheck category = check_result_category(id, event);
  if (!category.is_matching) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, id + " 的输入结果为" + category.expected,
        "输入事件为 " + describe_event(event)));
  }

  const std::optional<DeviceResultInput> input = device_result_input(event);
  const auto order_it = before.orders.find(order_id);
  if (!input.has_value() || order_it == before.orders.end()) {
    return;  // 处理前没有这个订单：回放起点对不上，由 I3 报
  }
  const std::optional<std::string> & active_op_id = order_it->second.active_op_id;
  if (active_op_id != input->op_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        id + " 的输入操作号等于处理前订单的当前操作号 " + optional_text(active_op_id),
        "输入操作号为 " + quote(input->op_id)));
    return;  // 不是当前操作，后面几项没有意义
  }
  const auto op_it = before.operations.find(input->op_id);
  if (op_it == before.operations.end()) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, id + " 的操作 " + input->op_id + " 处理前已存在",
        "处理前没有"));
    return;
  }
  const Operation & operation = op_it->second;
  // 处理前的非法值：已由其他检查项负责时跳过，否则按不成立报
  if (operation.status != OperationStatus::ISSUED &&
    !is_invalid_status_reported_elsewhere(after, input->op_id, operation.status))
  {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, id + " 的操作 " + operation.op_id + " 处理前为 ISSUED（E1）",
        operation_status_text(operation.status)));
  }
  if (operation.terminal_result.has_value() &&
    !is_invalid_terminal_result_reported_elsewhere(after, input->op_id, operation.terminal_result))
  {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        id + " 的操作 " + operation.op_id + " 处理前没有终结结果（E2）",
        "终结结果为 " + terminal_result_text(operation.terminal_result)));
  }
  const bool is_type_matching = device_edge.op_type.has_value() ?
    operation.op_type == *device_edge.op_type : is_nav_op_type(operation.op_type);
  if (!is_type_matching &&
    !is_invalid_op_type_reported_elsewhere(after, input->op_id, operation.op_type))
  {
    const std::string expected_type = device_edge.op_type.has_value() ?
      " " + op_type_text(*device_edge.op_type) : "导航（NAV_SOURCE 或 NAV_DEST）";
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        id + " 的操作 " + operation.op_id + " 类型为" + expected_type,
        op_type_text(operation.op_type)));
  }
  if (operation.order_id != order_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        id + " 的操作 " + operation.op_id + " 属于记录的订单 " + order_id,
        "操作属于 " + quote(operation.order_id)));
  }
  // 结果类别已经不符时，无从判断处理后应当是什么样，不再核对
  if (category.is_matching) {
    check_nav_escalation_outcome(id, record, record_index, input->op_id, after, violations);
  }
}

// 处理前订单的当前操作写成文字，用于 T08、T25 的失败信息。
std::string active_op_text(const CoreStateCopy & before, const Order & order)
{
  if (!order.active_op_id.has_value()) {
    return "当前操作号为 null";
  }
  const auto op_it = before.operations.find(*order.active_op_id);
  if (op_it == before.operations.end()) {
    return "当前操作 " + *order.active_op_id + " 处理前不存在";
  }
  return "当前操作 " + *order.active_op_id + " 为 " + operation_status_text(op_it->second.status) +
         " 的 " + op_type_text(op_it->second.op_type);
}

// 处理前订单有没有进行中的导航：当前操作存在、为 ISSUED、类型是导航（T08、T25 的“当前状态”列）。
bool has_active_nav_before(const CoreStateCopy & before, const Order & order)
{
  if (!order.active_op_id.has_value()) {
    return false;
  }
  const auto op_it = before.operations.find(*order.active_op_id);
  return op_it != before.operations.end() && op_it->second.status == OperationStatus::ISSUED &&
         is_nav_op_type(op_it->second.op_type);
}

// 取消（T04、T08、T25）：请求的订单号是记录的订单；T08 要求处理前有进行中的导航，T25 要求没有。
// 处理前当前操作的状态或类型是非法值、且没有别的检查项负责时，有没有进行中的导航无从证明，
// T08、T25 都按不成立报。
void check_cancel_content(
  const CoreStateCopy & before, const CancelRequested & cancel, const EventRecord & record,
  std::size_t record_index, const TransitionEdge & edge, const CoreStateCopy & after,
  std::vector<InvariantViolation> & violations)
{
  const InvariantCheck check = InvariantCheck::I4;
  const std::string id(edge.transition_id);
  const std::string & order_id = *record.order_id;  // 调用方已确认有值
  const std::string subject = "订单 " + order_id;
  if (cancel.order_id != order_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, id + " 的取消请求指向记录的订单 " + order_id,
        "请求的订单号为 " + quote(cancel.order_id)));
    return;
  }
  const auto order_it = before.orders.find(order_id);
  if (order_it == before.orders.end()) {
    return;  // 由 I3 报
  }
  if (id != "T08" && id != "T25") {
    return;  // T04 只核对订单号
  }
  const Order & order = order_it->second;
  const std::string expected = id == "T08" ?
    "T08 的处理前当前操作是进行中（ISSUED）的导航" : "T25 的处理前没有进行中（ISSUED）的导航";
  if (order.active_op_id.has_value()) {
    const std::string & op_id = *order.active_op_id;
    const auto op_it = before.operations.find(op_id);
    if (op_it != before.operations.end()) {
      const Operation & operation = op_it->second;
      const bool has_invalid_status = !is_valid_operation_status(operation.status);
      const bool has_invalid_type = !is_valid_op_type(operation.op_type);
      // 有一个非法值没有别的检查项负责：无从证明，按本边不成立报
      const bool has_unreported_invalid =
        (has_invalid_status &&
        !is_invalid_status_reported_elsewhere(after, op_id, operation.status)) ||
        (has_invalid_type &&
        !is_invalid_op_type_reported_elsewhere(after, op_id, operation.op_type));
      if (has_unreported_invalid) {
        violations.push_back(
          make_record_violation(
            check, subject, record_index, expected, active_op_text(before, order)));
        return;
      }
      if (has_invalid_status || has_invalid_type) {
        return;  // 非法值都已由其他检查项负责
      }
    }
  }
  // T08 要求有进行中的导航，T25 要求没有
  const bool has_active_nav = has_active_nav_before(before, order);
  const bool is_edge_matching = id == "T08" ? has_active_nav : !has_active_nav;
  if (!is_edge_matching) {
    violations.push_back(
      make_record_violation(check, subject, record_index, expected, active_op_text(before, order)));
  }
}

// 取消超时（T24）：定时器是该订单的取消超时定时器（编号格式见 03 第 4.3 节），
// 代次等于处理前订单的代次（E3）。
void check_cancel_timeout_content(
  const CoreStateCopy & before, const TimerFired & timer, const EventRecord & record,
  std::size_t record_index, std::vector<InvariantViolation> & violations)
{
  const InvariantCheck check = InvariantCheck::I4;
  const std::string & order_id = *record.order_id;  // 调用方已确认有值
  const std::string subject = "订单 " + order_id;
  // 检查器自己写编号格式，不取生产代码里的前缀常量
  const std::string expected_timer_id = "cancel-" + order_id;
  if (timer.timer_id != expected_timer_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, "T24 的定时器是订单的取消超时定时器 " +
        quote(expected_timer_id), "timer_id 为 " + quote(timer.timer_id)));
  }
  const auto order_it = before.orders.find(order_id);
  if (order_it == before.orders.end()) {
    return;  // 由 I3 报
  }
  const int generation = order_it->second.timer_generation;
  if (timer.generation != generation) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        "T24 的定时器代次等于处理前订单的代次 " + std::to_string(generation) + "（E3）",
        "代次为 " + std::to_string(timer.generation)));
  }
}

// 人工核验被接受的四条边：进入的状态、操作员陈述的货物位置、是否带 abort（04 T20–T22）。
struct ResolveEdge
{
  const char * transition_id;
  OrderState to;
  CargoLocation cargo_location;
  bool is_abort;
};

const ResolveEdge RESOLVE_EDGES[] = {
  {"T20", OrderState::TO_SOURCE, CargoLocation::SOURCE, false},
  {"T20", OrderState::FAILED, CargoLocation::SOURCE, true},
  {"T21", OrderState::TO_DEST, CargoLocation::AMR, false},
  {"T22", OrderState::COMPLETED, CargoLocation::DEST, false},
};

// 人工核验（T20–T22）：请求的订单号是记录的订单，确认设备已停止，货物位置和 abort 与边相符；
// T20 回到取货站时处理前订单持有取货站（条件列“订单仍持有取货站”）。
void check_resolve_content(
  const CoreStateCopy & before, const ResolveRequested & resolve, const EventRecord & record,
  std::size_t record_index, const TransitionEdge & edge,
  std::vector<InvariantViolation> & violations)
{
  const InvariantCheck check = InvariantCheck::I4;
  const ResolveEdge * rule = nullptr;
  for (const ResolveEdge & resolve_edge : RESOLVE_EDGES) {
    if (std::string(edge.transition_id) == resolve_edge.transition_id &&
      edge.to == resolve_edge.to)
    {
      rule = &resolve_edge;
    }
  }
  if (rule == nullptr) {
    return;  // 边表中由核验触发的边只有上面四条
  }
  const std::string & order_id = *record.order_id;  // 调用方已确认有值
  const std::string subject = "订单 " + order_id;
  const std::string name =
    std::string(rule->transition_id) + "（进入 " + order_state_text(rule->to) + "）";
  if (resolve.order_id != order_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, name + " 的核验请求指向记录的订单 " + order_id,
        "请求的订单号为 " + quote(resolve.order_id)));
    return;
  }
  if (!resolve.device_stopped) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, name + " 的核验确认设备已停止", "device_stopped 为 false"));
  }
  if (resolve.cargo_location != rule->cargo_location) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        name + " 的货物位置为 " + cargo_location_text(rule->cargo_location),
        "cargo_location 为 " + cargo_location_text(resolve.cargo_location)));
  }
  if (resolve.abort != rule->is_abort) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, name + " 的 abort 为 " + bool_text(rule->is_abort),
        "abort 为 " + bool_text(resolve.abort)));
  }
  const auto order_it = before.orders.find(order_id);
  if (order_it == before.orders.end()) {
    return;  // 由 I3 报
  }
  // 四条边的共同条件：请求针对订单的当前操作（04 第 3.3 节 T20–T22、第 3.5 节）。
  // 不看应答：只要记录中出现了这四条边之一就核对，应答被改成拒绝也不能掩盖。
  // 请求中的操作号为空串也算不一致，所以要求处理前的当前操作号有值且非空
  const std::optional<std::string> & before_op_id = order_it->second.active_op_id;
  if (!before_op_id.has_value() || before_op_id->empty() || *before_op_id != resolve.active_op_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index,
        name + " 的请求操作号等于处理前订单的非空当前操作号（04 第 3.5 节）",
        "请求中的操作号为 " + quote(resolve.active_op_id) + "，处理前订单的当前操作号为 " +
        optional_text(before_op_id)));
  }
  if (rule->to != OrderState::TO_SOURCE) {
    return;
  }
  const std::string & source = order_it->second.source_station;
  const auto owner_it = before.station_owners.find(source);
  if (owner_it == before.station_owners.end() || owner_it->second != order_id) {
    violations.push_back(
      make_record_violation(
        check, subject, record_index, name + " 要求处理前订单持有取货站 " + source,
        "处理前取货站的持有者为 " +
        (owner_it == before.station_owners.end() ? std::string("null") :
        quote(owner_it->second))));
  }
}

// T01 核对的一个字段：字段名、订单中的值、输入中的值。
struct SubmitField
{
  const char * name;
  std::string order_value;
  std::string input_value;
};

// 受理（T01）：处理后订单的请求号、取货站、放货站、货物号与输入相同。
// 这四个字段创建后不再改变，所以用处理后的状态即可（同一次处理中 T03 不改它们）。
void check_submit_content(
  const OrderSubmitted & submit, const EventRecord & record, std::size_t record_index,
  const CoreStateCopy & after, std::vector<InvariantViolation> & violations)
{
  const std::string & order_id = *record.order_id;  // 调用方已确认有值
  const auto order_it = after.orders.find(order_id);
  if (order_it == after.orders.end()) {
    return;  // 订单消失由变更集“完整”核对报告
  }
  const Order & order = order_it->second;
  const std::vector<SubmitField> fields = {
    {"client_request_id", order.client_request_id, submit.client_request_id},
    {"source_station", order.source_station, submit.source_station},
    {"dest_station", order.dest_station, submit.dest_station},
    {"cargo_id", order.cargo_id, submit.cargo_id},
  };
  for (const SubmitField & field : fields) {
    if (field.order_value != field.input_value) {
      violations.push_back(
        make_record_violation(
          InvariantCheck::I4, "订单 " + order_id, record_index,
          "T01 的订单字段 " + std::string(field.name) + " 与输入相同",
          "订单为 " + quote(field.order_value) + "，输入为 " + quote(field.input_value)));
    }
  }
}

// 非成功推进的边按输入事件的种类核对内容。调用方已确认：记录关联订单，边在 M1 边表中，
// 记录的触发源等于输入事件的类型（不等时触发源核对已经报过；T03 的触发源是 SchedulePoll，不核对）。
void check_event_content(
  const CoreStateCopy & before, const Event & event, const EventRecord & record,
  std::size_t record_index, const TransitionEdge & edge, const CoreStateCopy & after,
  std::vector<InvariantViolation> & violations)
{
  if (const OrderSubmitted * submit = std::get_if<OrderSubmitted>(&event)) {
    check_submit_content(*submit, record, record_index, after, violations);
    return;
  }
  if (const CancelRequested * cancel = std::get_if<CancelRequested>(&event)) {
    check_cancel_content(before, *cancel, record, record_index, edge, after, violations);
    return;
  }
  if (const TimerFired * timer = std::get_if<TimerFired>(&event)) {
    check_cancel_timeout_content(before, *timer, record, record_index, violations);  // T24
    return;
  }
  if (const ResolveRequested * resolve = std::get_if<ResolveRequested>(&event)) {
    check_resolve_content(before, *resolve, record, record_index, edge, violations);
    return;
  }
  const DeviceResultEdge * device_edge =
    find_device_result_edge(expected_transition_id(edge, event));
  if (device_edge != nullptr) {
    check_device_result_content(
      before, event, record, record_index, *device_edge, after, violations);
  }
}

// ---------- I1：隔离操作号与隔离的来源 ----------

// V04 的导航结果路径：结果的操作号等于这台车处理前的隔离操作号之外，还要满足：
// 结果是合法的导航终结结果；隔离操作处理前存在，是这台车的导航操作；它不是 ABANDONED
// （E4：已放弃的操作再收到结果只报警）；它所属的订单处理前已是终态（E5 的例外只对终态订单）。
// 隔离操作处理前的非法值按文件头的分工处理，所以要用到处理后的状态。
// @return 都满足时返回空；不满足时返回第一个不满足的原因
std::optional<std::string> nav_release_problem(
  const CoreStateCopy & before, const NavFinished & nav_result, const std::string & amr_id,
  const CoreStateCopy & after)
{
  if (nav_result_kind(nav_result.result) == NavResultKind::INVALID) {
    return "导航结果 " + nav_result_text(nav_result.result) + " 不是合法的导航终结结果";
  }
  const auto op_it = before.operations.find(nav_result.op_id);
  if (op_it == before.operations.end()) {
    return "隔离操作 " + nav_result.op_id + " 处理前不存在";
  }
  const Operation & operation = op_it->second;
  // 订单状态是非法值时由 I3 报（处理前非法、处理后合法时，回放出的边不在表中）
  const bool is_type_mismatch = !is_nav_op_type(operation.op_type) &&
    !is_invalid_op_type_reported_elsewhere(after, operation.op_id, operation.op_type);
  if (operation.device_id != amr_id || is_type_mismatch) {
    return "隔离操作 " + operation.op_id + " 不是这台车的导航操作（设备 " +
           quote(operation.device_id) + "，类型 " + op_type_text(operation.op_type) + "）";
  }
  if (operation.status == OperationStatus::ABANDONED) {
    return "隔离操作 " + operation.op_id + " 已放弃（E4）";
  }
  if (!is_valid_operation_status(operation.status) &&
    !is_invalid_status_reported_elsewhere(after, operation.op_id, operation.status))
  {
    return "隔离操作 " + operation.op_id + " 处理前状态为 " +
           operation_status_text(operation.status) + "，无从确认不是 ABANDONED（E4）";
  }
  const auto order_it = before.orders.find(operation.order_id);
  if (order_it != before.orders.end() && !is_valid_order_state(order_it->second.state)) {
    return std::nullopt;
  }
  if (order_it == before.orders.end() || is_active_order_state(order_it->second.state)) {
    const std::string state_text = order_it == before.orders.end() ?
      std::string("不存在") : order_state_text(order_it->second.state);
    return "隔离操作所属订单 " + operation.order_id + " 处理前不是终态（E5），为 " + state_text;
  }
  return std::nullopt;
}

// 处理后为 QUARANTINED 的车，隔离操作号要指向处理后存在的、这台车的导航操作：
// V04 靠这个操作的终结结果解除隔离。
// @return 满足时返回空；不满足时返回期望和实际两段说明
std::optional<std::pair<std::string, std::string>> quarantine_op_problem(
  const CoreStateCopy & after, const std::string & amr_id, const std::string & op_id)
{
  const auto op_it = after.operations.find(op_id);
  if (op_it == after.operations.end()) {
    return std::make_pair(
      std::string("隔离操作号指向处理后存在的操作"),
      "隔离操作号为 " + quote(op_id) + "，处理后没有这个操作");
  }
  const Operation & operation = op_it->second;
  if (!is_valid_op_type(operation.op_type)) {
    return std::nullopt;  // 操作类型是非法值：由“取值合法”报
  }
  if (operation.device_id != amr_id || !is_nav_op_type(operation.op_type)) {
    return std::make_pair(
      std::string("隔离操作号指向这台车的导航操作"),
      "操作 " + op_id + " 的设备为 " + quote(operation.device_id) + "，类型为 " +
      op_type_text(operation.op_type));
  }
  return std::nullopt;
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

// ---------- 命令与状态一致（04 第 3.3 节“动作”列） ----------
//
// 四条规则（03 第 4.4 节）：
// 规则 1：每条 SendNav、SendStationOp、CancelNav、StartTimer、CancelTimer 都对应本次处理中
//   同一订单的一条会产生这种命令的事件记录；一条记录不产生多余的命令。
// 规则 2：SendNav、SendStationOp 指向处理前不存在、处理后为 ISSUED 的订单当前操作，
//   车辆、站点、操作类型、货物与操作和订单一致。
// 规则 3：CancelNav 指向处理后为 CANCELING 的订单当前的 ISSUED 导航操作。
// 规则 4：StartTimer 的编号和代次与所属订单一致，不核对时长。
// RaiseAlarm 不核对。应有的命令按记录的状态和触发源、输入事件、处理前后的订单和操作推导，
// 不解析原因文字。

// 定时器编号的前缀（03 第 4.3 节）。检查器自己写，不取生产代码里的常量
constexpr char BACKOFF_TIMER_PREFIX[] = "backoff-";
constexpr char CANCEL_TIMER_PREFIX[] = "cancel-";

// 规则 1：有退避重发的状态，以及到期后重发的操作类型（T06、T11、T15、T18）。
// 等待重试时订单停在原状态，当前操作是失败的那个，所以按状态就能知道重发哪种操作。
// @return 其他状态（包括非法枚举值）返回空
std::optional<OpType> retry_op_type_of(OrderState state)
{
  // 不写 default：新增状态时编译器会提示这里要补
  switch (state) {
    case OrderState::TO_SOURCE:
      return OpType::NAV_SOURCE;
    case OrderState::LOADING:
      return OpType::LOAD;
    case OrderState::TO_DEST:
      return OpType::NAV_DEST;
    case OrderState::UNLOADING:
      return OpType::UNLOAD;
    case OrderState::QUEUED:
    case OrderState::CANCELING:
    case OrderState::NEEDS_RECONCILIATION:
    case OrderState::COMPLETED:
    case OrderState::FAILED:
    case OrderState::CANCELED:
      return std::nullopt;
  }
  return std::nullopt;
}

// 规则 2：操作类型对应的站点。去取货站的导航和装货在取货站，去放货站的导航和卸货在放货站。
// @return 操作类型是非法枚举值时返回空
std::optional<std::string> station_of_op_type(const Order & order, OpType type)
{
  // 不写 default，理由同上
  switch (type) {
    case OpType::NAV_SOURCE:
    case OpType::LOAD:
      return order.source_station;
    case OpType::NAV_DEST:
    case OpType::UNLOAD:
      return order.dest_station;
  }
  return std::nullopt;
}

// 规则 1：一条事件记录允许产生的命令，每种至多一条。
struct ExpectedCommands
{
  std::optional<OpType> issue_op_type;  // 新建并下发的操作的类型；为空表示不下发
  bool has_cancel_nav = false;          // 下发 CancelNav（只有 T08）
  std::optional<std::string> timer_id;  // 启动的定时器编号；为空表示不启动
};

// 规则 1：状态改变的记录按边推导（04 第 3.3 节“动作”列）。
// T20 有两行：回到取货站的下发 NAV_SOURCE，带 abort 进入 FAILED 的没有动作。
// 其余的边（T01、T04、T07、T09、T12、T13、T16、T17、T19、T22、T24、T25、T30、T31）
// 不产生检查范围内的命令（只报警的不算）。
ExpectedCommands expected_commands_of_edge(
  const TransitionEdge & edge, const std::string & order_id)
{
  ExpectedCommands expected;
  const std::string id(edge.transition_id);
  if (id == "T03") {
    expected.issue_op_type = OpType::NAV_SOURCE;
  } else if (id == "T05") {
    expected.issue_op_type = OpType::LOAD;
  } else if (id == "T10") {
    expected.issue_op_type = OpType::NAV_DEST;
  } else if (id == "T14") {
    expected.issue_op_type = OpType::UNLOAD;
  } else if (id == "T20" && edge.to == OrderState::TO_SOURCE) {
    expected.issue_op_type = OpType::NAV_SOURCE;
  } else if (id == "T21") {
    expected.issue_op_type = OpType::NAV_DEST;
  } else if (id == "T08") {
    expected.has_cancel_nav = true;
    expected.timer_id = CANCEL_TIMER_PREFIX + order_id;
  }
  return expected;
}

// 规则 1：这条自环记录是不是进入等待重试（T06、T11、T15、T18），会启动退避定时器。
// 只看输入和处理前后的操作，不看原因：输入是设备结果，操作号是处理前订单的当前操作号，
// 该操作处理前为 ISSUED、处理后为 FAILED，自环状态是有退避重发的四种状态之一。
// 调用方已确认记录关联订单、带 to_state。
bool is_entering_retry_wait(
  const CoreStateCopy & before, const Event & event, const EventRecord & record,
  const CoreStateCopy & after)
{
  const std::optional<DeviceResultInput> input = device_result_input(event);
  if (!input.has_value() || !retry_op_type_of(*record.to_state).has_value()) {
    return false;
  }
  const auto order_it = before.orders.find(*record.order_id);
  if (order_it == before.orders.end() || order_it->second.active_op_id != input->op_id) {
    return false;
  }
  const auto old_op_it = before.operations.find(input->op_id);
  const auto new_op_it = after.operations.find(input->op_id);
  return old_op_it != before.operations.end() && new_op_it != after.operations.end() &&
         old_op_it->second.status == OperationStatus::ISSUED &&
         new_op_it->second.status == OperationStatus::FAILED;
}

// 规则 1：这条自环记录是不是退避定时器的有效到期，会用新操作号重发。
// 条件见 04 第 3.3 节表后说明：编号是这个订单的退避定时器，代次等于处理前订单的代次（E3），
// 自环状态是四种等待重试状态之一，处理前当前操作存在且不为 ISSUED。
// 代次不同的是重复或过期的到期，不产生命令。调用方已确认记录关联订单、带 to_state。
bool is_valid_backoff_fire(
  const CoreStateCopy & before, const Event & event, const EventRecord & record)
{
  const std::string & order_id = *record.order_id;
  const TimerFired * timer = std::get_if<TimerFired>(&event);
  if (timer == nullptr || timer->timer_id != BACKOFF_TIMER_PREFIX + order_id) {
    return false;
  }
  const auto order_it = before.orders.find(order_id);
  if (order_it == before.orders.end()) {
    return false;
  }
  const Order & order = order_it->second;
  if (timer->generation != order.timer_generation ||
    !retry_op_type_of(*record.to_state).has_value() || !order.active_op_id.has_value())
  {
    return false;
  }
  const auto op_it = before.operations.find(*order.active_op_id);
  return op_it != before.operations.end() && op_it->second.status != OperationStatus::ISSUED;
}

// 规则 1：状态不变的记录。只有进入等待重试和退避有效到期两种会产生命令；
// 其他自环（T02、T23、T26、T29、E1–E5 拦截的事件等）都不产生。
ExpectedCommands expected_commands_of_self_loop(
  const CoreStateCopy & before, const Event & event, const EventRecord & record,
  const CoreStateCopy & after)
{
  ExpectedCommands expected;
  if (is_entering_retry_wait(before, event, record, after)) {
    expected.timer_id = BACKOFF_TIMER_PREFIX + *record.order_id;
  } else if (is_valid_backoff_fire(before, event, record)) {
    expected.issue_op_type = retry_op_type_of(*record.to_state);
  }
  return expected;
}

// 规则 1：一条记录的应有命令，以及哪几种已经对应了命令（一条记录不产生多余的命令）。
struct CommandSlot
{
  std::size_t record_index = 0;  // changes.events 的下标
  std::string order_id;
  ExpectedCommands expected;
  bool is_issue_used = false;
  bool is_cancel_nav_used = false;
  bool is_timer_used = false;
};

// 规则 1：给每条关联订单、带 to_state 的记录推导应有的命令。
// 状态改变却不在边表中的记录推导不了（由 I3 报），不建立。
std::vector<CommandSlot> build_command_slots(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after)
{
  std::vector<CommandSlot> slots;
  const std::vector<EventRecord> & records = result.changes.events;
  for (std::size_t i = 0; i < records.size(); ++i) {
    const EventRecord & record = records[i];
    if (!record.order_id.has_value() || !record.to_state.has_value()) {
      continue;
    }
    CommandSlot slot;
    slot.record_index = i;
    slot.order_id = *record.order_id;
    if (record.from_state != record.to_state) {
      const TransitionEdge * edge =
        find_m1_edge(record.from_state, *record.to_state, record.trigger);
      if (edge == nullptr) {
        continue;
      }
      slot.expected = expected_commands_of_edge(*edge, slot.order_id);
    } else {
      slot.expected = expected_commands_of_self_loop(before, event, record, after);
    }
    slots.push_back(slot);
  }
  return slots;
}

// 无从判断的订单（一）：本次的记录按 I3 的方式回放不通过。条件与 I3 相同：
// 记录指向的订单处理后不存在、缺 to_state、from_state 与回放不一致、自环状态是非法值、
// 状态改变的记录不在边表中、回放终点与处理后的状态不同；或者订单没有记录，
// 却是新增的、或状态有变化。这些订单的状态变化不可信，应有的命令也就推不出来，
// 它们的命令不再核对，由 I3（订单消失时由变更集“完整”）报告。
std::set<std::string> orders_failing_replay(
  const CoreStateCopy & before, const HandleResult & result, const CoreStateCopy & after)
{
  std::set<std::string> failing;
  std::map<std::string, std::optional<OrderState>> replayed;
  for (const EventRecord & record : result.changes.events) {
    if (!record.order_id.has_value()) {
      continue;
    }
    const std::string & order_id = *record.order_id;
    const auto old_it = before.orders.find(order_id);
    if (after.orders.find(order_id) == after.orders.end() || !record.to_state.has_value()) {
      failing.insert(order_id);
      continue;
    }
    auto replay_it = replayed.find(order_id);
    if (replay_it == replayed.end()) {
      std::optional<OrderState> start;
      if (old_it != before.orders.end()) {
        start = old_it->second.state;
      }
      replay_it = replayed.insert_or_assign(order_id, start).first;
    }
    const bool is_self_loop = record.from_state == record.to_state;
    const bool is_unreplayable = record.from_state != replay_it->second ||
      (is_self_loop && !is_valid_order_state(*record.to_state)) ||
      (!is_self_loop &&
      find_m1_edge(record.from_state, *record.to_state, record.trigger) == nullptr);
    if (is_unreplayable) {
      failing.insert(order_id);
    }
    replay_it->second = record.to_state;
  }
  for (const auto & [order_id, order] : after.orders) {
    const auto replay_it = replayed.find(order_id);
    if (replay_it != replayed.end()) {
      if (replay_it->second != order.state) {
        failing.insert(order_id);
      }
      continue;
    }
    const auto old_it = before.orders.find(order_id);
    if (old_it == before.orders.end() || old_it->second.state != order.state) {
      failing.insert(order_id);
    }
  }
  return failing;
}

// 成功推进 T05、T10、T14 的后置条件，与 I4 核对的处理后部分相同：处理后订单的当前操作
// 处理前不存在、处理后存在、为 ISSUED、类型为下一阶段、属于这个订单、没有终结结果。
// 字段是非法枚举值时同样不成立。
bool is_success_advance_result_valid(
  const CoreStateCopy & before, const std::string & order_id, OpType next_op_type,
  const CoreStateCopy & after)
{
  const auto order_it = after.orders.find(order_id);
  if (order_it == after.orders.end() || !order_it->second.active_op_id.has_value()) {
    return false;
  }
  const std::string & op_id = *order_it->second.active_op_id;
  const auto op_it = after.operations.find(op_id);
  if (before.operations.find(op_id) != before.operations.end() ||
    op_it == after.operations.end())
  {
    return false;
  }
  const Operation & operation = op_it->second;
  return operation.status == OperationStatus::ISSUED && operation.op_type == next_op_type &&
         operation.order_id == order_id && !operation.terminal_result.has_value();
}

// 无从判断的订单（二）：本次有成功推进记录（T05、T10、T14）、后置条件却不成立。
// 这时 I4 已经报了（非法值由“取值合法”报），新操作可能不存在或不对，命令无从核对；
// 这个订单本次的命令不再核对，同一个错误只由一个检查项报告。
std::set<std::string> orders_with_invalid_success_advance(
  const CoreStateCopy & before, const HandleResult & result, const CoreStateCopy & after)
{
  std::set<std::string> invalid;
  for (const EventRecord & record : result.changes.events) {
    if (!record.order_id.has_value() || !record.to_state.has_value()) {
      continue;
    }
    const TransitionEdge * edge =
      find_m1_edge(record.from_state, *record.to_state, record.trigger);
    const SuccessAdvance * advance = edge != nullptr ? find_success_advance(*edge) : nullptr;
    if (advance == nullptr || !advance->next_op_type.has_value()) {
      continue;  // 不是成功推进，或是不新建操作的 T17
    }
    if (!is_success_advance_result_valid(
        before, *record.order_id, *advance->next_op_type, after))
    {
      invalid.insert(*record.order_id);
    }
  }
  return invalid;
}

// 设备命令所属的订单：按操作号查处理后的操作表，查不到再查处理前的。
// @return 两边都查不到时返回空
std::optional<std::string> order_of_operation(
  const CoreStateCopy & before, const CoreStateCopy & after, const std::string & op_id)
{
  const auto after_it = after.operations.find(op_id);
  if (after_it != after.operations.end()) {
    return after_it->second.order_id;
  }
  const auto before_it = before.operations.find(op_id);
  if (before_it != before.operations.end()) {
    return before_it->second.order_id;
  }
  return std::nullopt;
}

// 定时器命令所属的订单：编号去掉 backoff- 或 cancel- 前缀（编号格式见 03 第 4.3 节，
// 这是编号的格式，不是原因文字）。
// @return 编号不是这两种格式、或前缀后面为空时返回空
std::optional<std::string> order_of_timer(const std::string & timer_id)
{
  for (const char * prefix_text : {BACKOFF_TIMER_PREFIX, CANCEL_TIMER_PREFIX}) {
    const std::string prefix(prefix_text);
    if (timer_id.size() > prefix.size() && timer_id.compare(0, prefix.size(), prefix) == 0) {
      return timer_id.substr(prefix.size());
    }
  }
  return std::nullopt;
}

// 规则 1 对应时区分的命令种类。SendNav 和 SendStationOp 合为一种：记录只规定下发哪种类型的
// 新操作，命令种类写错时先对应上，再由规则 2 报出，比报“没有对应的记录”更容易定位。
enum class SlotKind
{
  ISSUE_OP,    // SendNav、SendStationOp
  CANCEL_NAV,  // CancelNav
  START_TIMER  // StartTimer
};

// 规则 1：这条记录还能不能对应一条 kind 种类的命令（应产生、且还没有对应）。
bool has_unused_slot(const CommandSlot & slot, SlotKind kind)
{
  // 不写 default，理由同上
  switch (kind) {
    case SlotKind::ISSUE_OP:
      return slot.expected.issue_op_type.has_value() && !slot.is_issue_used;
    case SlotKind::CANCEL_NAV:
      return slot.expected.has_cancel_nav && !slot.is_cancel_nav_used;
    case SlotKind::START_TIMER:
      return slot.expected.timer_id.has_value() && !slot.is_timer_used;
  }
  return false;
}

// 规则 1：记下这条记录的 kind 种类已经对应了命令，同种的第二条命令就对应不上它了。
void mark_slot_used(CommandSlot & slot, SlotKind kind)
{
  // 不写 default，理由同上
  switch (kind) {
    case SlotKind::ISSUE_OP:
      slot.is_issue_used = true;
      return;
    case SlotKind::CANCEL_NAV:
      slot.is_cancel_nav_used = true;
      return;
    case SlotKind::START_TIMER:
      slot.is_timer_used = true;
      return;
  }
}

// 一条命令的对应结果：对应上的记录，或者属于无从判断的订单（不再核对）；两者都没有表示对应不上。
struct CommandMatch
{
  CommandSlot * slot = nullptr;
  bool is_skipped = false;
};

// 规则 1：找第一条满足条件、还能对应 kind 种类命令的记录，找到就记为已用。
// @param order_id 有值时只找这个订单的记录
// @param target_op_id 有值时只找处理后订单当前操作号等于它的记录
CommandSlot * take_slot(
  std::vector<CommandSlot> & slots, SlotKind kind, const std::set<std::string> & skipped,
  bool is_from_skipped, const std::optional<std::string> & order_id,
  const std::optional<std::string> & target_op_id, const CoreStateCopy & after)
{
  for (CommandSlot & slot : slots) {
    const bool is_slot_skipped = skipped.count(slot.order_id) != 0;
    if (is_slot_skipped != is_from_skipped || !has_unused_slot(slot, kind)) {
      continue;
    }
    if (order_id.has_value() && slot.order_id != *order_id) {
      continue;
    }
    if (target_op_id.has_value()) {
      const auto order_it = after.orders.find(slot.order_id);
      if (order_it == after.orders.end() || order_it->second.active_op_id != target_op_id) {
        continue;
      }
    }
    mark_slot_used(slot, kind);
    return &slot;
  }
  return nullptr;
}

// 规则 1：设备命令（SendNav、SendStationOp、CancelNav）对应到记录。依次：
// 1. 操作号是某个无从判断的订单处理后的当前操作，或按操作表查到的所属订单无从判断：不再核对；
// 2. 操作号等于某条记录的目标（处理后该订单的当前操作号）：对应这条记录；
// 3. 按操作表查到所属订单：对应这个订单还能对应同种命令的记录；
// 4. 查不到所属订单，而某个无从判断的订单还有同种记录没有对应：归给它，不再核对
//    （成功推进的后置条件不成立时，新操作可能根本不存在，命令只能按记录归属）。
// 都不成立时对应不上。
CommandMatch match_device_command(
  const std::string & op_id, SlotKind kind, std::vector<CommandSlot> & slots,
  const std::set<std::string> & skipped, const CoreStateCopy & before,
  const CoreStateCopy & after)
{
  CommandMatch match;
  const std::optional<std::string> owner = order_of_operation(before, after, op_id);
  for (const std::string & order_id : skipped) {
    const auto order_it = after.orders.find(order_id);
    const bool is_skipped_target =
      order_it != after.orders.end() && order_it->second.active_op_id == op_id;
    if (is_skipped_target || owner == order_id) {
      match.is_skipped = true;
      return match;
    }
  }
  match.slot = take_slot(slots, kind, skipped, false, std::nullopt, op_id, after);
  if (match.slot == nullptr && owner.has_value()) {
    match.slot = take_slot(slots, kind, skipped, false, owner, std::nullopt, after);
  }
  if (match.slot == nullptr && !owner.has_value()) {
    match.is_skipped =
      take_slot(slots, kind, skipped, true, std::nullopt, std::nullopt, after) != nullptr;
  }
  return match;
}

// 规则 1：StartTimer 对应到记录。依次：
// 1. 编号所属的订单无从判断：不再核对；
// 2. 编号等于某条记录的应有编号：对应这条记录；
// 3. 编号所属的订单还有能对应 StartTimer 的记录：对应它（编号写错，由规则 4 报出）；
// 4. 编号查不到所属订单，而某个无从判断的订单还有 StartTimer 记录没有对应：归给它，不再核对。
// 都不成立时对应不上。
CommandMatch match_start_timer(
  const std::string & timer_id, std::vector<CommandSlot> & slots,
  const std::set<std::string> & skipped, const CoreStateCopy & after)
{
  CommandMatch match;
  const std::optional<std::string> owner = order_of_timer(timer_id);
  if (owner.has_value() && skipped.count(*owner) != 0) {
    match.is_skipped = true;
    return match;
  }
  for (CommandSlot & slot : slots) {
    if (skipped.count(slot.order_id) == 0 && has_unused_slot(slot, SlotKind::START_TIMER) &&
      slot.expected.timer_id == timer_id)
    {
      mark_slot_used(slot, SlotKind::START_TIMER);
      match.slot = &slot;
      return match;
    }
  }
  if (owner.has_value()) {
    match.slot =
      take_slot(slots, SlotKind::START_TIMER, skipped, false, owner, std::nullopt, after);
  } else {
    match.is_skipped = take_slot(
      slots, SlotKind::START_TIMER, skipped, true, std::nullopt, std::nullopt, after) != nullptr;
  }
  return match;
}

// 命令写成文字，用作违反记录的对象，例如 commands[2] CancelNav op_id="ORD-000001-01-NAV_SOURCE"。
std::string command_text(const SendNav & command)
{
  return "SendNav op_id=" + quote(command.op_id);
}

std::string command_text(const CancelNav & command)
{
  return "CancelNav op_id=" + quote(command.op_id);
}

std::string command_text(const SendStationOp & command)
{
  return "SendStationOp op_id=" + quote(command.op_id);
}

std::string command_text(const StartTimer & command)
{
  return "StartTimer timer_id=" + quote(command.timer_id);
}

std::string command_text(const CancelTimer & command)
{
  return "CancelTimer timer_id=" + quote(command.timer_id);
}

std::string command_text(const RaiseAlarm & command)
{
  return "RaiseAlarm order_id=" + quote(command.order_id);
}

std::string command_subject(const std::vector<Command> & commands, std::size_t index)
{
  const std::string text = std::visit(
    [](const auto & concrete_command) {return command_text(concrete_command);}, commands[index]);
  return "commands[" + std::to_string(index) + "] " + text;
}

// 规则 1：命令对应不上任何记录（没有会产生它的记录，或者同种命令多了一条）。
InvariantViolation make_unmatched_violation(
  const std::string & subject, const std::string & kind_name,
  const std::optional<std::string> & owner)
{
  const std::string owner_text =
    owner.has_value() ? "所属订单 " + *owner : std::string("找不到所属订单");
  return make_violation(
    InvariantCheck::COMMANDS_MATCH_STATE, subject,
    "本次处理中所属订单有一条应产生 " + kind_name + "、且尚未对应同种命令的事件记录" +
    "（04 第 3.3 节“动作”列）",
    "没有可对应的事件记录（" + owner_text + "）");
}

// 核对内容时共用的输入：命令写成的对象、对应上的记录、处理前后的状态。
struct CommandContext
{
  std::string subject;
  const CommandSlot & slot;
  const CoreStateCopy & before;
  const CoreStateCopy & after;
};

// 与对应上的记录有关的违反：带上记录的序号。
InvariantViolation make_command_violation(
  const CommandContext & context, const std::string & expected, const std::string & actual)
{
  return make_record_violation(
    InvariantCheck::COMMANDS_MATCH_STATE, context.subject, context.slot.record_index, expected,
    actual);
}

// 规则 2：下发操作的命令指向的操作。命令的操作号是订单处理后的当前操作号；
// 该操作处理前不存在（每次下发都用新操作号）、处理后存在、为 ISSUED、类型是记录应下发的类型、
// 属于这个订单。处理后的非法值由“取值合法”报，这里跳过。
// @return 处理后的操作；处理后没有这个操作时返回空指针（已报违反）
const Operation * check_issued_operation(
  const CommandContext & context, const std::string & op_id, OpType expected_type,
  std::vector<InvariantViolation> & violations)
{
  const std::string & order_id = context.slot.order_id;
  const Order & order = context.after.orders.at(order_id);  // 调用方已确认存在
  if (order.active_op_id != op_id) {
    violations.push_back(
      make_command_violation(
        context, "命令的操作是订单 " + order_id + " 处理后的当前操作 " +
        optional_text(order.active_op_id), "op_id 为 " + quote(op_id)));
  }
  if (context.before.operations.find(op_id) != context.before.operations.end()) {
    violations.push_back(
      make_command_violation(
        context, "操作 " + op_id + " 处理前不存在（每次下发都用新操作号）", "处理前已存在"));
  }
  const auto op_it = context.after.operations.find(op_id);
  if (op_it == context.after.operations.end()) {
    violations.push_back(
      make_command_violation(context, "操作 " + op_id + " 处理后存在", "处理后没有这个操作"));
    return nullptr;
  }
  const Operation & operation = op_it->second;
  if (is_valid_operation_status(operation.status) &&
    operation.status != OperationStatus::ISSUED)
  {
    violations.push_back(
      make_command_violation(
        context, "操作 " + op_id + " 处理后为 ISSUED", operation_status_text(operation.status)));
  }
  if (is_valid_op_type(operation.op_type) && operation.op_type != expected_type) {
    violations.push_back(
      make_command_violation(
        context, "操作 " + op_id + " 的类型为 " + op_type_text(expected_type),
        op_type_text(operation.op_type)));
  }
  if (operation.order_id != order_id) {
    violations.push_back(
      make_command_violation(
        context, "操作 " + op_id + " 属于订单 " + order_id,
        "操作属于 " + quote(operation.order_id)));
  }
  return &operation;
}

// 规则 2：命令中车辆编号与订单分配的车辆一致（订单没有车辆时也违反）。
void check_command_amr(
  const CommandContext & context, const std::string & amr_id,
  std::vector<InvariantViolation> & violations)
{
  const Order & order = context.after.orders.at(context.slot.order_id);
  if (order.amr_id != amr_id) {
    violations.push_back(
      make_command_violation(
        context, "amr_id 等于订单分配的车辆 " + optional_text(order.amr_id),
        "amr_id 为 " + quote(amr_id)));
  }
}

// 规则 2：SendNav 的车辆是订单的车、也是操作的执行设备，目标是操作类型对应的站点。
void check_send_nav(
  const CommandContext & context, const SendNav & command, OpType expected_type,
  std::vector<InvariantViolation> & violations)
{
  if (expected_type != OpType::NAV_SOURCE && expected_type != OpType::NAV_DEST) {
    violations.push_back(
      make_command_violation(
        context, "下发 " + op_type_text(expected_type) + " 操作的命令为 SendStationOp",
        "命令为 SendNav"));
    return;
  }
  const Operation * operation =
    check_issued_operation(context, command.op_id, expected_type, violations);
  check_command_amr(context, command.amr_id, violations);
  if (operation != nullptr && operation->device_id != command.amr_id) {
    violations.push_back(
      make_command_violation(
        context, "amr_id 等于操作的执行设备 " + quote(operation->device_id),
        "amr_id 为 " + quote(command.amr_id)));
  }
  const Order & order = context.after.orders.at(context.slot.order_id);
  const std::optional<std::string> station = station_of_op_type(order, expected_type);
  if (station != command.target) {
    violations.push_back(
      make_command_violation(
        context, "target 为 " + op_type_text(expected_type) + " 对应的站点 " +
        optional_text(station), "target 为 " + quote(command.target)));
  }
}

// 规则 2：SendStationOp 的站点是操作类型对应的站点、也是操作的执行设备，
// 车辆是订单的车，操作类型是记录应下发的类型，货物是订单的货物。
void check_send_station_op(
  const CommandContext & context, const SendStationOp & command, OpType expected_type,
  std::vector<InvariantViolation> & violations)
{
  if (expected_type != OpType::LOAD && expected_type != OpType::UNLOAD) {
    violations.push_back(
      make_command_violation(
        context, "下发 " + op_type_text(expected_type) + " 操作的命令为 SendNav",
        "命令为 SendStationOp"));
    return;
  }
  const Operation * operation =
    check_issued_operation(context, command.op_id, expected_type, violations);
  const Order & order = context.after.orders.at(context.slot.order_id);
  const std::optional<std::string> station = station_of_op_type(order, expected_type);
  if (station != command.station_id) {
    violations.push_back(
      make_command_violation(
        context, "station_id 为 " + op_type_text(expected_type) + " 对应的站点 " +
        optional_text(station), "station_id 为 " + quote(command.station_id)));
  }
  if (operation != nullptr && operation->device_id != command.station_id) {
    violations.push_back(
      make_command_violation(
        context, "station_id 等于操作的执行设备 " + quote(operation->device_id),
        "station_id 为 " + quote(command.station_id)));
  }
  check_command_amr(context, command.amr_id, violations);
  if (command.op_type != expected_type) {
    violations.push_back(
      make_command_violation(
        context, "op_type 为 " + op_type_text(expected_type), op_type_text(command.op_type)));
  }
  if (command.cargo_id != order.cargo_id) {
    violations.push_back(
      make_command_violation(
        context, "cargo_id 等于订单的货物 " + quote(order.cargo_id),
        "cargo_id 为 " + quote(command.cargo_id)));
  }
}

// 规则 3：CancelNav 指向订单处理后的当前操作，该操作处理后存在、为 ISSUED、是导航、
// 属于这个订单，订单处理后为 CANCELING。处理前订单没有进行中的导航时，T08 本身不成立，
// 由 I4 报（非法值由“取值合法”报），这里不再核对内容；处理后的非法值同样跳过。
void check_cancel_nav(
  const CommandContext & context, const CancelNav & command,
  std::vector<InvariantViolation> & violations)
{
  const std::string & order_id = context.slot.order_id;
  const auto before_it = context.before.orders.find(order_id);
  if (before_it == context.before.orders.end() ||
    !has_active_nav_before(context.before, before_it->second))
  {
    return;
  }
  const Order & order = context.after.orders.at(order_id);  // 调用方已确认存在
  if (is_valid_order_state(order.state) && order.state != OrderState::CANCELING) {
    violations.push_back(
      make_command_violation(
        context, "订单 " + order_id + " 处理后为 CANCELING", order_state_text(order.state)));
  }
  if (order.active_op_id != command.op_id) {
    violations.push_back(
      make_command_violation(
        context, "命令的操作是订单 " + order_id + " 处理后的当前操作 " +
        optional_text(order.active_op_id), "op_id 为 " + quote(command.op_id)));
  }
  const auto op_it = context.after.operations.find(command.op_id);
  if (op_it == context.after.operations.end()) {
    violations.push_back(
      make_command_violation(
        context, "操作 " + command.op_id + " 处理后存在", "处理后没有这个操作"));
    return;
  }
  const Operation & operation = op_it->second;
  if (is_valid_operation_status(operation.status) &&
    operation.status != OperationStatus::ISSUED)
  {
    violations.push_back(
      make_command_violation(
        context, "操作 " + command.op_id + " 处理后为 ISSUED",
        operation_status_text(operation.status)));
  }
  if (is_valid_op_type(operation.op_type) && !is_nav_op_type(operation.op_type)) {
    violations.push_back(
      make_command_violation(
        context, "操作 " + command.op_id + " 是导航", op_type_text(operation.op_type)));
  }
  if (operation.order_id != order_id) {
    violations.push_back(
      make_command_violation(
        context, "操作 " + command.op_id + " 属于订单 " + order_id,
        "操作属于 " + quote(operation.order_id)));
  }
}

// 规则 4：StartTimer 的编号是记录应启动的定时器，代次等于订单处理后的代次
// （T06、T11、T15、T18 不改代次，T08 带加一后的代次，E3）。时长不核对。
void check_start_timer(
  const CommandContext & context, const StartTimer & command,
  std::vector<InvariantViolation> & violations)
{
  const std::optional<std::string> & expected_id = context.slot.expected.timer_id;
  if (expected_id != command.timer_id) {
    violations.push_back(
      make_command_violation(
        context, "timer_id 为 " + optional_text(expected_id),
        "timer_id 为 " + quote(command.timer_id)));
  }
  const Order & order = context.after.orders.at(context.slot.order_id);  // 调用方已确认存在
  if (command.generation != order.timer_generation) {
    violations.push_back(
      make_command_violation(
        context, "代次等于订单处理后的代次 " + std::to_string(order.timer_generation) + "（E3）",
        "代次为 " + std::to_string(command.generation)));
  }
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
  // 两张持有者表原样复制，不按登记表逐个查询：表里有、登记表里没有的条目也要交给 I1、I2 核对。
  state.amr_owners = resources.amr_owners();
  state.station_owners = resources.station_owners();
  // 只取登记表的键：I2 只需要知道站是否登记过，在线、就绪标志不核对（Q25）
  for (const auto & entry : resources.stations()) {
    state.registered_stations.insert(entry.first);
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
    case InvariantCheck::CARGO_LOCATION_BY_STATE:
      return "货物位置（04 第 2 节）";
    case InvariantCheck::VALUES_VALID:
      return "取值合法";
    case InvariantCheck::CHANGES_MATCH_MEMORY:
      return "变更集与内存相同";
    case InvariantCheck::CHANGES_COMPLETE:
      return "变更集完整";
    case InvariantCheck::COMMANDS_MATCH_STATE:
      return "命令与状态一致";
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
    // 状态是非法值时由“取值合法”报，这里不重复报“不是 ASSIGNED”
    const bool is_owned_but_not_assigned = vehicle_it != after.vehicles.end() &&
      is_valid_vehicle_state(vehicle_it->second.state) &&
      vehicle_it->second.state != VehicleState::ASSIGNED;
    if (vehicle_it == after.vehicles.end()) {
      violations.push_back(
        make_violation(check, subject, "持有者表中的车已登记", "车辆表中没有这台车"));
    } else if (is_owned_but_not_assigned) {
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
    if (!is_valid_vehicle_state(vehicle.state)) {
      continue;  // 状态是非法值：由“取值合法”报，这辆车的其他核对无从谈起
    }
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
    if (is_quarantined && vehicle.quarantine_op_id.has_value()) {
      const std::optional<std::pair<std::string, std::string>> problem =
        quarantine_op_problem(after, amr_id, *vehicle.quarantine_op_id);
      if (problem.has_value()) {
        violations.push_back(make_violation(check, subject, problem->first, problem->second));
      }
    }
  }

  // V03：处理前不是 QUARANTINED、处理后是的车，只能来自取消超时：本次输入是 TimerFired，
  // 且处理前持有这台车的订单本次有一条状态改变的记录。这条记录是否是合法的边由 I3 判断，
  // 定时器的种类和代次由 I4 判断，这里不重复核对。
  // 来源成立、隔离操作号有值且本身合法时，再核对它等于处理前持有者订单的当前操作号
  // （04 V04“隔离前那个导航操作”、E5“本次隔离记录的导航操作号”）。前面的任何一项已报时
  // 不再核对，一个根因只报一次。
  const bool is_timer_input = std::holds_alternative<TimerFired>(event);
  for (const auto & [amr_id, vehicle] : after.vehicles) {
    if (vehicle.state != VehicleState::QUARANTINED) {
      continue;
    }
    const auto old_it = before.vehicles.find(amr_id);
    if (old_it != before.vehicles.end() && old_it->second.state == VehicleState::QUARANTINED) {
      continue;  // 原来就在隔离中
    }
    const auto owner_it = before.amr_owners.find(amr_id);
    bool has_owner_state_change = false;
    if (owner_it != before.amr_owners.end()) {
      for (const EventRecord & record : result.changes.events) {
        has_owner_state_change = has_owner_state_change ||
          (record.order_id == owner_it->second && record.to_state.has_value() &&
          record.from_state != record.to_state);
      }
    }
    if (!is_timer_input || !has_owner_state_change) {
      const std::string owner_text = owner_it == before.amr_owners.end() ?
        std::string("没有持有者") : "持有者为 " + owner_it->second;
      violations.push_back(
        make_violation(
          check, "车辆 " + amr_id,
          "进入隔离（V03）来自取消超时：输入为 TimerFired，且处理前持有这台车的订单本次状态改变",
          "处理前" + owner_text + (has_owner_state_change ? "" : "（本次没有它的状态改变）") +
          "，本次输入为 " + describe_event(event)));
      continue;
    }
    if (!vehicle.quarantine_op_id.has_value() ||
      quarantine_op_problem(after, amr_id, *vehicle.quarantine_op_id).has_value())
    {
      continue;  // 上面逐车核对隔离操作号时已经报过
    }
    // 来源成立说明处理前有持有者（owner_it 有效）。持有者订单处理前不存在时跳过：
    // 处理前的状态就是上一次处理后的状态，上一次的 I1 已报“持有者订单存在”
    const std::string & owner_id = owner_it->second;
    const auto owner_order_it = before.orders.find(owner_id);
    if (owner_order_it == before.orders.end()) {
      continue;
    }
    const std::optional<std::string> & owner_op_id = owner_order_it->second.active_op_id;
    if (owner_op_id != vehicle.quarantine_op_id) {
      const std::string actual = owner_op_id.has_value() ?
        "隔离操作号为 " + quote(*vehicle.quarantine_op_id) + "，持有者订单 " + owner_id +
        " 的当前操作号为 " + quote(*owner_op_id) :
        "持有者订单 " + owner_id + " 的当前操作号为 null";
      violations.push_back(
        make_violation(
          check, "车辆 " + amr_id,
          "进入隔离（V03）时隔离操作号等于处理前持有者订单 " + owner_id + " 的当前操作号",
          actual));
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
    if (new_it == after.vehicles.end() || !is_valid_vehicle_state(new_it->second.state)) {
      continue;  // 车辆消失由变更集“完整”核对报告；状态是非法值由“取值合法”报
    }
    if (new_it->second.state == VehicleState::QUARANTINED) {
      // 仍在隔离：无须来源，但隔离操作号不得改变。改了的话，另一个操作的结果会把
      // 尚未确认停下的车放出来（E5 要求核对本次隔离的操作号）
      if (new_it->second.quarantine_op_id != old_vehicle.quarantine_op_id) {
        violations.push_back(
          make_violation(
            check, "车辆 " + amr_id,
            "隔离期间隔离操作号不变，仍为 " + optional_text(old_vehicle.quarantine_op_id),
            "处理后为 " + optional_text(new_it->second.quarantine_op_id)));
      }
      continue;
    }
    // 操作员解除：请求中的隔离操作号还必须等于处理前这台车记录的隔离操作号，且非空
    // （04 第 2.1 节 V04、第 3.4 节）。处理后车辆是 AVAILABLE，或已在同一次处理中被分配，
    // 都按处理前的记录核对
    const bool is_release_request_accepted = release != nullptr && release->amr_id == amr_id &&
      result.reply.has_value() && result.reply->accepted;
    // 先判断请求被接受，再读 release：&& 的短路保证 release 为空指针时不会被解引用
    const bool is_released_by_operator = is_release_request_accepted &&
      old_vehicle.quarantine_op_id.has_value() && !old_vehicle.quarantine_op_id->empty() &&
      *old_vehicle.quarantine_op_id == release->quarantine_op_id;
    const bool is_nav_op_matching = nav_result != nullptr &&
      old_vehicle.quarantine_op_id.has_value() &&
      nav_result->op_id == *old_vehicle.quarantine_op_id;
    // 操作号对得上，还要满足合法终结结果、E4、E5 等条件，才算 V04 的来源
    const std::optional<std::string> nav_problem = is_nav_op_matching ?
      nav_release_problem(before, *nav_result, amr_id, after) : std::nullopt;
    const bool is_released_by_nav_result = is_nav_op_matching && !nav_problem.has_value();
    if (!is_released_by_operator && !is_released_by_nav_result) {
      violations.push_back(
        make_violation(
          check, "车辆 " + amr_id,
          "解除隔离来自对它被接受的 ReleaseAmrRequested，或操作号为 " +
          optional_text(old_vehicle.quarantine_op_id) + " 的合法导航终结结果（V04、E4、E5）",
          "处理后变为 " + vehicle_state_text(new_it->second.state) + "，本次输入为 " +
          describe_event(event) + (nav_problem.has_value() ? "；" + *nav_problem : "") +
          (is_release_request_accepted && !is_released_by_operator ?
          "；请求中的隔离操作号为 " + quote(release->quarantine_op_id) +
          "，处理前记录的隔离操作号为 " + optional_text(old_vehicle.quarantine_op_id) : "")));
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
    // 未登记的站出现在持有者表里，说明资源管理与登记表不一致。不 continue：持有者订单的问题
    // 是另一回事，站名恰好等于订单的取货站时，下面几项都满足，只有这一项能发现
    if (after.registered_stations.count(station_id) == 0u) {
      violations.push_back(
        make_violation(check, subject, "持有者表中的工作站已登记", "工作站登记表中没有这个站"));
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
    // 状态不变的记录（自环）不查边，状态是非法值时在这里单独报；
    // 状态改变的记录查边，非法值查不到边，由下一项报
    if (record.from_state == record.to_state && !is_valid_order_state(*record.to_state)) {
      violations.push_back(
        make_record_violation(
          check, subject, i, "记录中的订单状态是合法的枚举值",
          "from_state、to_state 为 " + order_state_text(*record.to_state)));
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
    } else if (!is_valid_order_state(order.state)) {
      // 没有记录、前后都是同一个非法值：查边和回放都发现不了，在这里单独报
      violations.push_back(
        make_violation(
          check, subject, "订单状态是合法的枚举值", order_state_text(order.state)));
    }
  }
  return violations;
}

// ---------- 检查项：I4 ----------

std::vector<InvariantViolation> check_i4(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after)
{
  const InvariantCheck check = InvariantCheck::I4;
  const std::string poll_trigger = "SchedulePoll";
  const std::string input_type = event_type_name(event);
  std::vector<InvariantViolation> violations;

  // 04 第 6 节：调度轮询在输入事件自身的全部状态修改完成后统一执行，它的记录都在最后。
  // 记下是否已经遇到过 SchedulePoll 记录，之后再出现其他记录就是顺序错了。
  bool has_seen_poll_record = false;

  const std::vector<EventRecord> & records = result.changes.events;
  for (std::size_t i = 0; i < records.size(); ++i) {
    const EventRecord & record = records[i];
    const std::string subject = record.order_id.has_value() ?
      "订单 " + *record.order_id : "不关联订单的记录";

    if (record.trigger == poll_trigger) {
      has_seen_poll_record = true;
    } else if (has_seen_poll_record) {
      violations.push_back(
        make_record_violation(
          check, subject, i, "SchedulePoll 记录之后只有 SchedulePoll 记录（04 第 6 节）",
          "这条记录的 trigger 为 " + record.trigger + "，排在 SchedulePoll 记录之后"));
    }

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
    const std::string id = expected_transition_id(*edge, event);
    // 在边表中的记录：T03 的触发源由表规定为 SchedulePoll；其余的触发源必须是本次输入事件
    if (record.trigger != poll_trigger && record.trigger != input_type) {
      violations.push_back(
        make_record_violation(
          check, subject, i, id + " 的 trigger 等于本次输入事件的类型名 " + input_type,
          "trigger 为 " + record.trigger));
    }
    const SuccessAdvance * advance_rule = find_success_advance(*edge);
    if (advance_rule != nullptr) {
      check_success_advance(before, event, record, i, *advance_rule, after, violations);
      continue;
    }
    if (record.trigger_op_id.has_value()) {
      violations.push_back(
        make_record_violation(
          check, subject, i, "非成功推进的记录（" + id + "）不带 trigger_op_id",
          "trigger_op_id 为 " + optional_text(record.trigger_op_id)));
    }
    // 事件内容：只在触发源等于输入事件的类型时核对。不等时上面已经报过；
    // T03 的触发源是 SchedulePoll，调度条件不核对
    if (record.trigger == input_type) {
      check_event_content(before, event, record, i, *edge, after, violations);
    }
  }

  // 进入和停留在人工核验时，订单的当前操作号不变（04 第 3.3 节、第 3.5 节）：
  // 进入的边（T13、T16、T19、T30、T31）和停留期间的任何处理都不改它，操作员才能凭它
  // 区分每一次核验。按订单号比较处理前后，不看本次有没有该订单的事件记录。
  // 处理前订单不存在时跳过（由 I3 报），两侧状态是非法值时跳过（由 I3 报）。
  for (const auto & [order_id, new_order] : after.orders) {
    if (new_order.state != OrderState::NEEDS_RECONCILIATION) {
      continue;
    }
    const auto old_it = before.orders.find(order_id);
    if (old_it == before.orders.end() || !is_valid_order_state(old_it->second.state)) {
      continue;
    }
    const Order & old_order = old_it->second;
    if (old_order.active_op_id != new_order.active_op_id) {
      violations.push_back(
        make_violation(
          check, "订单 " + order_id,
          "进入和停留在 NEEDS_RECONCILIATION 时当前操作号不变，仍为 " +
          optional_text(old_order.active_op_id),
          "处理前状态为 " + order_state_text(old_order.state) + "，处理后当前操作号为 " +
          optional_text(new_order.active_op_id)));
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
    const std::string subject = "订单 " + order_id + "（" + state_text + "）";

    // A2：取货站和放货站不同。相同时“持有取货站”和“持有放货站”查的是同一个站，
    // 三项资源会被误判为齐全
    if (order.source_station == order.dest_station) {
      violations.push_back(
        make_violation(
          InvariantCheck::HELD_RESOURCES_BY_STATE, subject, "取货站不等于放货站（A2）",
          "取货站和放货站都是 " + quote(order.source_station)));
    }
    // QUEUED 订单还没有被调度：T03 才写 amr_id 和当前操作号。持有者表里没有它时，
    // 下面按持有者表的核对发现不了这两个字段
    if (order.state == OrderState::QUEUED && order.amr_id.has_value()) {
      violations.push_back(
        make_violation(
          InvariantCheck::HELD_RESOURCES_BY_STATE, subject, "QUEUED 时没有 amr_id",
          "amr_id 为 " + optional_text(order.amr_id)));
    }
    if (order.state == OrderState::QUEUED && order.active_op_id.has_value()) {
      violations.push_back(
        make_violation(
          InvariantCheck::HELD_RESOURCES_BY_STATE, subject, "QUEUED 时没有当前操作号",
          "active_op_id 为 " + optional_text(order.active_op_id)));
    }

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

// ---------- 检查项：货物位置（04 第 2 节） ----------

std::vector<InvariantViolation> check_cargo_location_by_state(const CoreStateCopy & after)
{
  std::vector<InvariantViolation> violations;
  for (const auto & [order_id, order] : after.orders) {
    const std::optional<AllowedCargoLocations> allowed =
      allowed_cargo_locations(order, after.operations);
    // 同一个非法值只由一个检查项报告：订单状态非法归 I3，货物位置非法归“取值合法”
    if (!allowed.has_value() || !is_valid_cargo_location(order.cargo_location)) {
      continue;
    }
    bool is_allowed = false;
    std::string expected = "货物位置为 ";
    for (std::size_t i = 0; i < allowed->locations.size(); ++i) {
      const CargoLocation location = allowed->locations[i];
      if (location == order.cargo_location) {
        is_allowed = true;
      }
      if (i > 0) {
        expected += " 或 ";
      }
      expected += cargo_location_text(location);
    }
    expected += allowed->note;
    if (!is_allowed) {
      violations.push_back(
        make_violation(
          InvariantCheck::CARGO_LOCATION_BY_STATE,
          "订单 " + order_id + "（" + order_state_text(order.state) + "）", expected,
          "货物位置为 " + cargo_location_text(order.cargo_location)));
    }
  }
  return violations;
}

// ---------- 检查项：取值合法 ----------

std::vector<InvariantViolation> check_values_valid(const CoreStateCopy & after)
{
  const InvariantCheck check = InvariantCheck::VALUES_VALID;
  const std::string expected = "合法的枚举值";
  std::vector<InvariantViolation> violations;
  for (const auto & [order_id, order] : after.orders) {
    if (!is_valid_cargo_location(order.cargo_location)) {
      violations.push_back(
        make_violation(
          check, "订单 " + order_id + " 的 cargo_location", expected,
          cargo_location_text(order.cargo_location)));
    }
  }
  for (const auto & [amr_id, vehicle] : after.vehicles) {
    if (!is_valid_vehicle_state(vehicle.state)) {
      violations.push_back(
        make_violation(
          check, "车辆 " + amr_id + " 的 state", expected, vehicle_state_text(vehicle.state)));
    }
  }
  for (const auto & [op_id, operation] : after.operations) {
    const std::string subject = "操作 " + op_id;
    if (!is_valid_op_type(operation.op_type)) {
      violations.push_back(
        make_violation(check, subject + " 的 op_type", expected, op_type_text(operation.op_type)));
    }
    if (!is_valid_operation_status(operation.status)) {
      violations.push_back(
        make_violation(
          check, subject + " 的 status", expected, operation_status_text(operation.status)));
    }
    if (!is_valid_terminal_result(operation.terminal_result)) {
      violations.push_back(
        make_violation(
          check, subject + " 的 terminal_result", expected,
          terminal_result_text(operation.terminal_result)));
    }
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

// ---------- 检查项：命令与状态一致 ----------

std::vector<InvariantViolation> check_commands_match_state(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after)
{
  const InvariantCheck check = InvariantCheck::COMMANDS_MATCH_STATE;
  std::vector<InvariantViolation> violations;
  // 无从判断的订单：回放不通过（I3 报），或成功推进的后置条件不成立（I4 报）
  std::set<std::string> skipped = orders_failing_replay(before, result, after);
  const std::set<std::string> invalid_advance =
    orders_with_invalid_success_advance(before, result, after);
  skipped.insert(invalid_advance.begin(), invalid_advance.end());
  std::vector<CommandSlot> slots = build_command_slots(before, event, result, after);

  const std::vector<Command> & commands = result.commands;
  for (std::size_t i = 0; i < commands.size(); ++i) {
    const Command & command = commands[i];
    const std::string subject = command_subject(commands, i);
    if (std::holds_alternative<RaiseAlarm>(command)) {
      continue;  // 报警不在检查范围内：可以没有关联订单，也可以没有对应的转移行
    }
    if (const CancelTimer * cancel_timer = std::get_if<CancelTimer>(&command)) {
      // M1 作废定时器靠代次加一（03 第 4.3 节），没有一行产生 CancelTimer；
      // 误发会取消仍在计时的取消超时，T24 就不会发生
      violations.push_back(
        make_violation(
          check, subject, "M1 不产生 CancelTimer（作废定时器靠代次加一，03 第 4.3 节）",
          "出现 CancelTimer timer_id=" + quote(cancel_timer->timer_id)));
      continue;
    }
    if (const StartTimer * timer = std::get_if<StartTimer>(&command)) {
      const CommandMatch match = match_start_timer(timer->timer_id, slots, skipped, after);
      if (match.slot != nullptr) {
        check_start_timer(CommandContext{subject, *match.slot, before, after}, *timer, violations);
      } else if (!match.is_skipped) {
        violations.push_back(
          make_unmatched_violation(subject, "StartTimer", order_of_timer(timer->timer_id)));
      }
      continue;
    }
    // 设备命令：SendNav、SendStationOp 合为“下发操作”一种，CancelNav 单独一种
    std::string op_id;
    std::string kind_name;
    SlotKind kind = SlotKind::ISSUE_OP;
    if (const SendNav * nav = std::get_if<SendNav>(&command)) {
      op_id = nav->op_id;
      kind_name = "SendNav 或 SendStationOp";
    } else if (const SendStationOp * station = std::get_if<SendStationOp>(&command)) {
      op_id = station->op_id;
      kind_name = "SendNav 或 SendStationOp";
    } else if (const CancelNav * cancel = std::get_if<CancelNav>(&command)) {
      op_id = cancel->op_id;
      kind_name = "CancelNav";
      kind = SlotKind::CANCEL_NAV;
    } else {
      // 新增的命令种类（如 M4 的 QueryOp）还没有核对规则，先报出来，不静默放过（Q49）
      violations.push_back(
        make_violation(check, subject, "命令种类有核对规则", "检查器不认识这种命令"));
      continue;
    }
    const CommandMatch match = match_device_command(op_id, kind, slots, skipped, before, after);
    if (match.slot == nullptr) {
      if (!match.is_skipped) {
        violations.push_back(
          make_unmatched_violation(subject, kind_name, order_of_operation(before, after, op_id)));
      }
      continue;
    }
    const CommandContext context{subject, *match.slot, before, after};
    if (const SendNav * nav = std::get_if<SendNav>(&command)) {
      check_send_nav(context, *nav, *match.slot->expected.issue_op_type, violations);
    } else if (const SendStationOp * station = std::get_if<SendStationOp>(&command)) {
      check_send_station_op(context, *station, *match.slot->expected.issue_op_type, violations);
    } else if (const CancelNav * cancel = std::get_if<CancelNav>(&command)) {
      check_cancel_nav(context, *cancel, violations);
    }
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
    check_i4(before, event, result, after),
    check_i9(after),
    check_held_resources_by_state(after),
    check_cargo_location_by_state(after),
    check_values_valid(after),
    check_changes_match_memory(result, after),
    check_changes_complete(before, result, after),
    check_commands_match_state(before, event, result, after),
  };
  for (const std::vector<InvariantViolation> & part : parts) {
    violations.insert(violations.end(), part.begin(), part.end());
  }
  return violations;
}

}  // namespace core
}  // namespace wcs
