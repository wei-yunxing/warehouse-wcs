// 核实清单的实现：类别次序、各类的字段和取舍照 06 第 7.4 节。

#include "wcs_server/check_log_verify.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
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
#include "wcs_server/check_log_facts.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/public_codes.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/status_view.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 组装一条 VERIFY_ITEM：先写类别，按调用次序加字段，最后写 unavailable。
class ItemBuilder
{
public:
  explicit ItemBuilder(const std::string & category)
  {
    add("category", category);
  }

  void add(const std::string & name, FieldValue value)
  {
    fields_.push_back({name, std::move(value)});
  }

  /// 取不到或已损坏的字段：写 null，并列入 unavailable。
  void add_unavailable(const std::string & name)
  {
    add(name, nullptr);
    unavailable_.push_back(name);
  }

  /// 有值就写，没有值按取不到处理。
  void add_known(const std::string & name, const std::optional<std::string_view> & value)
  {
    if (!value.has_value()) {
      add_unavailable(name);
      return;
    }
    add(name, std::string(value.value()));
  }

  /// 编号为空说明记录已损坏，按取不到处理，不写空串。
  void add_id(const std::string & name, const std::string & id)
  {
    if (id.empty()) {
      add_unavailable(name);
      return;
    }
    add(name, id);
  }

  /// 接上一组事实内容，其中取不到的字段名一并列入 unavailable。
  void add_facts(const FactFields & facts)
  {
    fields_.insert(fields_.end(), facts.fields.begin(), facts.fields.end());
    unavailable_.insert(unavailable_.end(), facts.unavailable.begin(), facts.unavailable.end());
  }

  CheckLogRecord finish()
  {
    add("unavailable", std::move(unavailable_));
    return {"VERIFY_ITEM", std::move(fields_)};
  }

private:
  std::vector<RecordField> fields_;
  std::vector<std::string> unavailable_;
};

/// 内核中这个操作是否已经有结果。状态不是合法取值时按没有结果处理：宁可多核实一个。
bool is_finished(core::OperationStatus status)
{
  return status == core::OperationStatus::SUCCEEDED ||
         status == core::OperationStatus::FAILED ||
         status == core::OperationStatus::CANCELED;
}

// ---------- KERNEL_OP ----------

void add_kernel_ops(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  for (const auto & [op_id, operation] : sources.state.operations) {
    if (is_finished(operation.status)) {
      continue;
    }
    ItemBuilder item("KERNEL_OP");
    item.add_id("op_id", op_id);
    item.add_id("order_id", operation.order_id);
    item.add_known("op_type", core::op_type_name(operation.op_type));
    item.add_known("status", operation_status_name(operation.status));
    item.add_id("device_id", operation.device_id);
    list.push_back(item.finish());
  }
}

// ---------- SHELL_OP ----------

/// 这个目标是否要列出。ENDED 已经收到结果；待代投的只列代投的失败还没有交内核处理过的：
/// 内核处理过代投，或内核中已经有结果的，不再列。
bool is_shell_op_listed(const OperationRecord & record, const core::CoreStateCopy & state)
{
  if (record.stage == SendStage::ENDED) {
    return false;
  }
  const bool is_pending_substitute = record.stage == SendStage::REJECTED ||
    (record.stage == SendStage::NOT_SENT &&
    record.unsent_reason == UnsentReason::SERVER_UNAVAILABLE);
  if (!is_pending_substitute) {
    return true;
  }
  if (record.is_substitute_handled) {
    return false;
  }
  const auto operation = state.operations.find(record.op_id);
  return operation == state.operations.end() || !is_finished(operation->second.status);
}

/// 没有发出的目标的 send_state；没有记下原因时返回空，不猜测。
std::optional<std::string_view> find_unsent_state(const std::optional<UnsentReason> & reason)
{
  if (!reason.has_value()) {
    return std::nullopt;
  }
  // 不写 default：新增枚举值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (reason.value()) {
    case UnsentReason::SERVER_UNAVAILABLE:
      return "PENDING_SUBSTITUTE";
    case UnsentReason::STOP_BLOCKED:
      return "NOT_SENT_STOPPED";
    case UnsentReason::SHUTDOWN_BLOCKED:
      return "NOT_SENT_SHUTDOWN";
  }
  return std::nullopt;
}

/// 要列出的目标的 send_state；ENDED 不列出，不会传进来。
std::optional<std::string_view> find_send_state(const OperationRecord & record)
{
  switch (record.stage) {
    case SendStage::NOT_SENT:
      return find_unsent_state(record.unsent_reason);
    case SendStage::WAITING_ACCEPT:
      // 发送没有正常返回过，就不能当作只是在等应答。
      return record.is_send_returned ? "WAITING_ACCEPTANCE" : "CALLED_UNKNOWN";
    case SendStage::ACCEPTED:
      return "ACCEPTED_NO_RESULT";
    case SendStage::REJECTED:
      return "PENDING_SUBSTITUTE";
    case SendStage::ENDED:
      break;
  }
  return std::nullopt;
}

/// 操作类型对应的发送命令；类型不是合法取值时返回空。
std::optional<std::string_view> find_command_name(core::OpType type)
{
  switch (type) {
    case core::OpType::NAV_SOURCE:
    case core::OpType::NAV_DEST:
      return "SEND_NAV";
    case core::OpType::LOAD:
    case core::OpType::UNLOAD:
      return "SEND_STATION_OP";
  }
  return std::nullopt;
}

void add_shell_ops(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  for (const auto & [op_id, record] : sources.records.all()) {
    if (!is_shell_op_listed(record, sources.state)) {
      continue;
    }
    ItemBuilder item("SHELL_OP");
    item.add_id("op_id", op_id);
    item.add_id("order_id", record.order_id);
    item.add_id("device_id", record.device_id);
    item.add_known("command", find_command_name(record.op_type));
    item.add_known("send_state", find_send_state(record));
    list.push_back(item.finish());
  }
}

// ---------- LATE_RESULT ----------

void add_late_results(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  const std::map<std::string, OperationRecord> & records = sources.records.all();
  for (const LateResult & late : sources.unfinished.late_results) {
    // 结果本身的字段与 RAW_RESULT 记录相同，从那里取，不把规则写第二遍。
    const CheckLogRecord raw = std::visit(
      [](const auto & result) {return make_raw_result_record(result);}, late.result);
    const std::string op_id = std::visit(
      [](const auto & result) {return result.op_id;}, late.result);
    const auto found = records.find(op_id);

    ItemBuilder item("LATE_RESULT");
    item.add_id("op_id", op_id);
    if (found == records.end()) {
      item.add_unavailable("order_id");
      item.add_unavailable("device_id");
    } else {
      item.add_id("order_id", found->second.order_id);
      item.add_id("device_id", found->second.device_id);
    }
    const std::string after = !late.is_after_stop ?
      "SHUTDOWN" : (late.is_after_shutdown ? "STOP_AND_SHUTDOWN" : "STOP");
    item.add("after", after);
    // 记录中除操作号外依次是 action、status、has_result、code、detail，与本类的字段次序相同。
    for (const RecordField & field : raw.fields) {
      if (field.name != "op_id") {
        item.add(field.name, field.value);
      }
    }
    list.push_back(item.finish());
  }
}

// ---------- CANCEL ----------

/// 取消走到了哪一步。实际调用过的情况优先于之后被拦截的记录。
std::string describe_attempt(const OperationRecord & record)
{
  if (record.cancel_return_code.has_value()) {
    return "REPLIED";
  }
  if (record.is_cancel_call_failed) {
    return "CALL_FAILED";
  }
  if (record.is_cancel_attempted) {
    return "CALLED_NO_REPLY";
  }
  if (record.unsent_cancel_reason == UnsentReason::SHUTDOWN_BLOCKED) {
    return "NOT_SENT_SHUTDOWN";
  }
  if (record.unsent_cancel_reason == UnsentReason::STOP_BLOCKED) {
    return "NOT_SENT_STOPPED";
  }
  return "NONE";
}

void add_cancels(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  for (const auto & [op_id, record] : sources.records.all()) {
    if (!record.has_cancel_intent) {
      continue;
    }
    FieldValue return_code = nullptr;  // 没有回包时不适用，不列入 unavailable
    if (record.cancel_return_code.has_value()) {
      return_code = static_cast<std::int64_t>(record.cancel_return_code.value());
    }
    const std::string attempt = describe_attempt(record);

    ItemBuilder item("CANCEL");
    item.add_id("op_id", op_id);
    item.add_id("order_id", record.order_id);
    item.add_id("amr_id", record.device_id);
    item.add("intent", true);
    item.add("attempt", attempt);
    item.add("return_code", return_code);
    list.push_back(item.finish());
  }
}

// ---------- EVENT_NOT_HANDED、QUEUED_FACT ----------

void add_events_not_handed(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  for (const core::Event & event : sources.unfinished.events_not_handed) {
    ItemBuilder item("EVENT_NOT_HANDED");
    item.add_facts(make_event_fields(event));
    list.push_back(item.finish());
  }
}

void add_queued_facts(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  // 队列只能从队首取出：在副本上取，原队列不变。
  FactQueue queue = sources.queue;
  while (!queue.is_empty()) {
    ItemBuilder item("QUEUED_FACT");
    item.add_facts(make_fact_fields(queue.take_next().value()));
    list.push_back(item.finish());
  }
}

// ---------- ORDER ----------

/// 订单是否在等待重试（04 第 2 节）：处在动作状态，当前操作已经是 FAILED。
/// 动作状态下内核只接受 ISSUED 和 FAILED；其他情况，以及订单状态判断不了时返回空，不猜测。
///
/// @param active_op_id make_order_view 给出的当前操作号，没有或记录损坏时为空
std::optional<bool> find_waiting_retry(
  const core::CoreStateCopy & state, core::OrderState order_state,
  const std::string & active_op_id)
{
  // 不写 default：新增枚举值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (order_state) {
    case core::OrderState::TO_SOURCE:
    case core::OrderState::LOADING:
    case core::OrderState::TO_DEST:
    case core::OrderState::UNLOADING: {
        const auto operation = state.operations.find(active_op_id);
        if (active_op_id.empty() || operation == state.operations.end()) {
          return std::nullopt;
        }
        if (operation->second.status == core::OperationStatus::ISSUED) {
          return false;
        }
        if (operation->second.status == core::OperationStatus::FAILED) {
          return true;
        }
        return std::nullopt;
      }
    case core::OrderState::QUEUED:
    case core::OrderState::CANCELING:
    case core::OrderState::NEEDS_RECONCILIATION:
    case core::OrderState::COMPLETED:
    case core::OrderState::FAILED:
    case core::OrderState::CANCELED:
      return false;
  }
  return std::nullopt;
}

bool has_name(const std::vector<std::string> & names, const std::string & name)
{
  return std::find(names.begin(), names.end(), name) != names.end();
}

void add_orders(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  for (const auto & [order_id, order] : sources.state.orders) {
    // 状态不是合法取值时 is_terminal 返回 false，照样列出。
    if (core::is_terminal(order.state)) {
      continue;
    }
    // 持有车辆、当前操作号和取值是否合法的判断与 GetOrder 相同，不写第二遍。
    const OrderView view = make_order_view(sources.state, order_id);
    const std::optional<bool> waiting_retry =
      find_waiting_retry(sources.state, order.state, view.active_op_id);

    ItemBuilder item("ORDER");
    item.add_id("order_id", order.order_id);
    item.add_id("state", view.state);
    item.add_id("cargo_id", order.cargo_id);
    item.add_id("cargo_location", view.cargo_location);
    item.add_id("source_station", order.source_station);
    item.add_id("dest_station", order.dest_station);
    // 没有持有车辆时空串是合法值，不能用 add_id。
    if (has_name(view.unavailable_fields, "amr_id")) {
      item.add_unavailable("amr_id");
    } else {
      item.add("amr_id", view.amr_id);
    }
    if (waiting_retry.has_value()) {
      item.add("waiting_retry", waiting_retry.value());
    } else {
      item.add_unavailable("waiting_retry");
    }
    if (has_name(view.unavailable_fields, "active_op_id")) {
      item.add_unavailable("active_op_id");
    } else if (view.active_op_id.empty()) {
      item.add("active_op_id", nullptr);  // 没有当前操作：不适用，不列入 unavailable
    } else {
      item.add("active_op_id", view.active_op_id);
    }
    list.push_back(item.finish());
  }
}

// ---------- QUARANTINE ----------

void add_quarantines(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  for (const auto & [amr_id, vehicle] : sources.state.vehicles) {
    if (vehicle.state != core::VehicleState::QUARANTINED) {
      continue;
    }
    const AmrView view = make_amr_view(sources.state, sources.records, amr_id);

    ItemBuilder item("QUARANTINE");
    item.add_id("amr_id", amr_id);
    item.add_id("quarantine_op_id", view.quarantine_op_id);
    // 隔离中的车辆，0 只表示受理状态取不到。
    if (view.quarantine_op_send_state == 0) {
      item.add_unavailable("send_state");
    } else {
      item.add("send_state", static_cast<std::int64_t>(view.quarantine_op_send_state));
    }
    list.push_back(item.finish());
  }
}

// ---------- DEVICE_AFTER_STOP ----------

/// 内核中冻结的在线、就绪标志。车辆和工作站中都没有这台设备时按取不到处理。
void add_kernel_flags(
  const VerifySources & sources, const std::string & device_id, ItemBuilder & item)
{
  const auto vehicle = sources.state.vehicles.find(device_id);
  if (vehicle != sources.state.vehicles.end()) {
    item.add("kernel_online", vehicle->second.online);
    item.add("kernel_ready", vehicle->second.ready);
    return;
  }
  const auto station = sources.stations.find(device_id);
  if (station != sources.stations.end()) {
    item.add("kernel_online", station->second.online);
    item.add("kernel_ready", station->second.ready);
    return;
  }
  item.add_unavailable("kernel_online");
  item.add_unavailable("kernel_ready");
}

/// 停止之后没有看到过变化的那一项写 null，是合法的空值。
FieldValue to_value(const std::optional<bool> & seen)
{
  if (!seen.has_value()) {
    return nullptr;
  }
  return seen.value();
}

void add_devices_after_stop(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  for (const auto & [device_id, observation] : sources.observations.all()) {
    ItemBuilder item("DEVICE_AFTER_STOP");
    item.add_id("device_id", device_id);
    add_kernel_flags(sources, device_id, item);
    item.add("online", to_value(observation.is_online));
    item.add("ready", to_value(observation.is_ready));
    list.push_back(item.finish());
  }
}

// ---------- BLOCKED_RECORD、BLOCKED_ALARM ----------

// 这两类的字段逐个复制，空串是 06 规定的合法值，所以不用 add_id。

void add_blocked_records(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  if (!sources.unfinished.blocked_result.has_value()) {
    return;
  }
  // 订单状态不合法时会追加警告，这里丢弃：状态已写成 INVALID_<原值>，清单中看得出来。
  std::vector<WriteLog> discarded_logs;
  for (const core::EventRecord & record : sources.unfinished.blocked_result->changes.events) {
    const OrderEvent event = make_record_event(record, discarded_logs);

    ItemBuilder item("BLOCKED_RECORD");
    item.add("order_id", event.order_id);
    item.add("from_state", event.from_state);
    item.add("to_state", event.to_state);
    item.add("trigger", event.trigger);
    item.add("trigger_op_id", event.trigger_op_id);
    item.add("reason", event.reason);
    list.push_back(item.finish());
  }
}

void add_blocked_alarms(const VerifySources & sources, std::vector<CheckLogRecord> & list)
{
  if (!sources.unfinished.blocked_result.has_value()) {
    return;
  }
  for (const core::Command & command : sources.unfinished.blocked_result->commands) {
    const core::RaiseAlarm * const alarm = std::get_if<core::RaiseAlarm>(&command);
    if (alarm == nullptr) {
      continue;
    }
    ItemBuilder item("BLOCKED_ALARM");
    item.add("order_id", alarm->order_id);
    item.add("reason", alarm->reason);
    list.push_back(item.finish());
  }
}

// ---------- 开头和结尾 ----------

CheckLogRecord make_begin_record(const VerifySources & sources)
{
  FieldValue shutdown_mono_ns = nullptr;
  if (sources.shutdown_mono_ns.has_value()) {
    shutdown_mono_ns = sources.shutdown_mono_ns.value();
  }
  FieldValue first_reason = nullptr;
  if (sources.stop_state.first_cause().has_value()) {
    first_reason = describe_cause(sources.stop_state.first_cause().value());
  }
  CheckLogRecord begin{"VERIFY_BEGIN", {}};
  begin.fields.push_back({"shutdown_mono_ns", std::move(shutdown_mono_ns)});
  begin.fields.push_back({"stopped", sources.stop_state.is_stopped()});
  begin.fields.push_back({"first_reason", std::move(first_reason)});
  return begin;
}

CheckLogRecord make_end_record(std::size_t item_count)
{
  CheckLogRecord end{"VERIFY_END", {}};
  end.fields.push_back({"items", static_cast<std::int64_t>(item_count)});
  return end;
}

}  // namespace

std::vector<CheckLogRecord> make_verify_records(const VerifySources & sources)
{
  std::vector<CheckLogRecord> list;
  list.push_back(make_begin_record(sources));
  // 按 06 类别表的次序。
  add_kernel_ops(sources, list);
  add_shell_ops(sources, list);
  add_late_results(sources, list);
  add_cancels(sources, list);
  add_events_not_handed(sources, list);
  add_queued_facts(sources, list);
  add_orders(sources, list);
  add_quarantines(sources, list);
  add_devices_after_stop(sources, list);
  add_blocked_records(sources, list);
  add_blocked_alarms(sources, list);
  const std::size_t item_count = list.size() - 1;  // 减去开头
  list.push_back(make_end_record(item_count));
  return list;
}

bool write_verify_list(const std::vector<CheckLogRecord> & list, CheckRecorder & recorder)
{
  for (const CheckLogRecord & record : list) {
    // 清单不属于某个操作，失败现场的操作号留空。
    if (!recorder.write(record, "")) {
      return false;
    }
  }
  return true;
}

}  // namespace server
}  // namespace wcs
