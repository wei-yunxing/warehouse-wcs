// 不变量检查器的实现，声明见 invariant_checker.hpp。
//
// 状态副本的复制、逐字段比较、事件的描述，以及各检查项。
// 检查器只读不写；比较和描述都在这里另写一份，不调用被检查的处理逻辑。

#include "wcs_core/invariant_checker.hpp"

#include <cstddef>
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
  const CoreStateCopy & before, const HandleResult & result, const CoreStateCopy & after)
{
  std::vector<InvariantViolation> violations = check_changes_match_memory(result, after);
  const std::vector<InvariantViolation> complete = check_changes_complete(before, result, after);
  violations.insert(violations.end(), complete.begin(), complete.end());
  return violations;
}

}  // namespace core
}  // namespace wcs
