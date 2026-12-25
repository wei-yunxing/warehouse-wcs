// 核实清单的实现：类别次序、各类的字段和取舍照 06 第 7.4 节。

#include "wcs_server/check_log_verify.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/public_codes.hpp"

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

/// 这个目标是否要列出。ENDED 已经收到结果；待代投的只在内核还没有结果时列出。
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
