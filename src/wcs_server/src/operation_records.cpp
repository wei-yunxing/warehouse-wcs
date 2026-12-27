// 操作记录的实现。

#include "wcs_server/operation_records.hpp"

#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "wcs_server/device_outcome.hpp"

namespace wcs
{
namespace server
{
namespace
{

WriteLog make_warning(const OperationRecord & record, const std::string & text)
{
  return WriteLog{LogLevel::WARNING, "操作 " + record.op_id + "：" + text};
}

bool is_nav(const OperationRecord & record)
{
  return record.op_type == core::OpType::NAV_SOURCE || record.op_type == core::OpType::NAV_DEST;
}

/// 没有发出的目标不可能收到设备的应答或结果。出现时说明外壳自己的记录错了。
void require_sent(const OperationRecord & record, const std::string & fact_name)
{
  if (record.stage == SendStage::NOT_SENT) {
    throw std::logic_error(
            "操作 " + record.op_id + " 记录为没有发出，却收到了" + fact_name);
  }
}

/// 已拒绝的目标没有句柄，取不到结果。出现时多半是结果对错了操作号（04 第 4.6 节）。
void require_not_rejected(const OperationRecord & record, const std::string & fact_name)
{
  if (record.stage == SendStage::REJECTED) {
    throw std::logic_error(
            "操作 " + record.op_id + " 记录为已拒绝受理，却收到了" + fact_name);
  }
}

/// 代投一次失败。只能用于确认没有执行的两种情况：没有发出，或明确拒绝受理（04 第 4.5 节）。
DeliverEvent make_failure(const OperationRecord & record, const std::string & detail)
{
  if (is_nav(record)) {
    return DeliverEvent{core::NavFinished{record.op_id, core::NavResult::FAILED, detail}};
  }
  return DeliverEvent{
    core::StationFinished{record.op_id, core::StationResultCode::FAILED, detail}};
}

/// 这个操作的这个原因第一次出现时报警，以后不再报。
std::vector<ShellAction> raise_once(
  OperationRecord & record, ShellAlarmKind kind, const std::string & reason)
{
  if (!record.raised_alarms.insert(kind).second) {
    return {};
  }
  return {RaiseShellAlarm{
      kind, record.order_id, record.op_id, "设备 " + record.device_id + "：" + reason}};
}

/// 两种“等不到受理应答”共用一个报警原因，只有仍在等待时才报。
std::vector<ShellAction> raise_if_waiting(OperationRecord & record, const std::string & reason)
{
  if (record.stage != SendStage::WAITING_ACCEPT) {
    return {};
  }
  return raise_once(record, ShellAlarmKind::GOAL_RESPONSE_PENDING, reason);
}

/// 对已受理的目标定向取消，一个目标最多一次。
std::vector<ShellAction> cancel_once(OperationRecord & record)
{
  if (record.is_cancel_attempted) {
    return {make_warning(record, "已经尝试过取消，不再发送")};
  }
  record.is_cancel_attempted = true;
  return {CancelGoal{record.op_id}};
}

/// 只记第一个原因：例如服务器不可用之后又停止受理，没有发出的原因仍是前者。
void keep_first_reason(std::optional<UnsentReason> & saved, UnsentReason reason)
{
  if (!saved.has_value()) {
    saved = reason;
  }
}

WriteLog describe_cancel_reply(const OperationRecord & record, const CancelReplied & reply)
{
  switch (static_cast<CancelReturnCode>(reply.return_code)) {
    case CancelReturnCode::NONE:
      return WriteLog{
        LogLevel::INFO, "操作 " + record.op_id + "：取消请求已被接受，继续等待原导航的结果"};
    case CancelReturnCode::REJECTED:
      return make_warning(record, "取消回包为 ERROR_REJECTED");
    case CancelReturnCode::UNKNOWN_GOAL_ID:
      return make_warning(record, "取消回包为 ERROR_UNKNOWN_GOAL_ID");
    case CancelReturnCode::GOAL_TERMINATED:
      return make_warning(record, "取消回包为 ERROR_GOAL_TERMINATED");
  }
  return make_warning(
    record,
    "取消回包的返回码没有定义，原值 " + std::to_string(static_cast<int>(reply.return_code)));
}

}  // namespace

bool OperationRecords::register_operation(const core::Operation & operation)
{
  OperationRecord record;
  record.op_id = operation.op_id;
  record.order_id = operation.order_id;
  record.device_id = operation.device_id;
  record.op_type = operation.op_type;
  return records_.emplace(operation.op_id, record).second;
}

std::optional<OperationRecord> OperationRecords::find(const std::string & op_id) const
{
  const auto found = records_.find(op_id);
  if (found == records_.end()) {
    return std::nullopt;
  }
  return found->second;
}

const std::map<std::string, OperationRecord> & OperationRecords::all() const
{
  return records_;
}

void OperationRecords::mark_send_called(const std::string & op_id)
{
  OperationRecord & record = get_existing(op_id);
  if (record.stage != SendStage::NOT_SENT) {
    throw std::logic_error("操作 " + op_id + " 已经调用过发送，同一操作号不能再发");
  }
  record.stage = SendStage::WAITING_ACCEPT;
}

void OperationRecords::mark_send_returned(const std::string & op_id)
{
  OperationRecord & record = get_existing(op_id);
  if (record.stage == SendStage::NOT_SENT) {
    throw std::logic_error("操作 " + op_id + " 没有调用过发送，不能记为发送已返回");
  }
  record.is_send_returned = true;
}

void OperationRecords::mark_substitute_handled(const std::string & op_id)
{
  get_existing(op_id).is_substitute_handled = true;
}

std::vector<ShellAction> OperationRecords::report_send_call_failed(const std::string & op_id)
{
  return raise_if_waiting(
    get_existing(op_id), "目标 " + op_id + " 的发送调用报错，不能证明没有发出");
}

std::vector<ShellAction> OperationRecords::report_send_interrupted(const std::string & op_id)
{
  return raise_if_waiting(
    get_existing(op_id),
    "目标 " + op_id + " 发送过程中出现内部错误，不能证明没有发出，也不会再有超时报警");
}

void OperationRecords::record_unsent(const std::string & op_id, UnsentReason reason)
{
  OperationRecord & record = get_existing(op_id);
  if (record.stage != SendStage::NOT_SENT) {
    throw std::logic_error("操作 " + op_id + " 已经调用过发送，不能记为没有发出");
  }
  keep_first_reason(record.unsent_reason, reason);
}

void OperationRecords::record_blocked_cancel(const std::string & op_id, UnsentReason reason)
{
  OperationRecord & record = get_existing(op_id);
  record.has_cancel_intent = true;
  keep_first_reason(record.unsent_cancel_reason, reason);
}

void OperationRecords::withdraw_cancel_attempt(const std::string & op_id, UnsentReason reason)
{
  OperationRecord & record = get_existing(op_id);
  if (!record.is_cancel_attempted || record.cancel_return_code.has_value() ||
    record.is_cancel_call_failed)
  {
    throw std::logic_error("操作 " + op_id + " 没有可以撤掉的取消尝试");
  }
  record.is_cancel_attempted = false;
  keep_first_reason(record.unsent_cancel_reason, reason);
}

std::vector<ShellAction> OperationRecords::check_response_pending(const std::string & op_id)
{
  return raise_if_waiting(
    get_existing(op_id), "目标 " + op_id + " 已发送，超过时限仍没有收到受理应答");
}

std::vector<ShellAction> OperationRecords::request_cancel(const std::string & op_id)
{
  OperationRecord & record = get_existing(op_id);
  record.has_cancel_intent = true;
  switch (record.stage) {
    case SendStage::WAITING_ACCEPT:
      // 还没有目标句柄，没法定向取消。意图留在记录中，收到受理后再补发。
      return {};
    case SendStage::ACCEPTED:
      return cancel_once(record);
    case SendStage::NOT_SENT:
    case SendStage::REJECTED:
    case SendStage::ENDED:
      break;
  }
  return {make_warning(record, "目标没有发出、已被拒绝或已有结果，没有可以取消的导航")};
}

std::vector<ShellAction> OperationRecords::report_cancel_call_failed(const std::string & op_id)
{
  OperationRecord & record = get_existing(op_id);
  if (!record.is_cancel_attempted) {
    throw std::logic_error("操作 " + op_id + " 没有尝试过取消，却报告取消调用报错");
  }
  record.is_cancel_call_failed = true;
  return {make_warning(record, "取消请求的调用报错，继续等待原导航的结果")};
}

std::vector<ShellAction> OperationRecords::handle_accepted(const GoalAccepted & fact)
{
  OperationRecord & record = get_existing(fact.op_id);
  require_sent(record, "受理");
  if (record.stage != SendStage::WAITING_ACCEPT) {
    // 已有结果时不后退，也不补发取消：原目标已经结束，没有可取消的了。
    return {make_warning(record, "收到受理时已不在等待受理，发送阶段不变")};
  }
  record.stage = SendStage::ACCEPTED;
  if (record.has_cancel_intent) {
    return cancel_once(record);
  }
  return {};
}

std::vector<ShellAction> OperationRecords::handle_rejected(const GoalRejected & fact)
{
  OperationRecord & record = get_existing(fact.op_id);
  require_sent(record, "拒绝受理");
  if (record.stage != SendStage::WAITING_ACCEPT) {
    // 受理过或有过结果，就不能再断定没有执行，所以不代投；重复的拒绝已经代投过一次。
    return {make_warning(record, "收到拒绝时已不在等待受理，发送阶段不变，不代投失败")};
  }
  // 超过时限、报过警之后才到的拒绝也走这里：它同样证明没有执行。
  record.stage = SendStage::REJECTED;
  return {make_failure(record, "外壳：服务器拒绝受理目标")};
}

std::vector<ShellAction> OperationRecords::handle_cancel_replied(const CancelReplied & fact)
{
  OperationRecord & record = get_existing(fact.op_id);
  if (!record.is_cancel_attempted) {
    throw std::logic_error("操作 " + fact.op_id + " 没有尝试过取消，却收到了取消回包");
  }
  // 任何返回码都不是原导航的终结结果，所以不改发送阶段，也不产生事件。
  record.cancel_return_code = fact.return_code;
  std::vector<ShellAction> actions = {describe_cancel_reply(record, fact)};
  if (static_cast<CancelReturnCode>(fact.return_code) == CancelReturnCode::NONE &&
    !fact.is_goal_listed)
  {
    // 另记一条，只作诊断（04 第 4.5 节）。
    actions.push_back(make_warning(record, "取消回包为 ERROR_NONE，但返回的列表不含该目标"));
  }
  return actions;
}

std::vector<ShellAction> OperationRecords::handle_nav_result(const NavResultReceived & fact)
{
  OperationRecord & record = get_existing(fact.op_id);
  // 先保存原始结果，再判断：即使随后发现记录矛盾，核实时也要有这份内容。
  record.raw_results.push_back(fact);
  require_sent(record, "导航结果");
  require_not_rejected(record, "导航结果");
  if (!is_nav(record)) {
    throw std::logic_error("操作 " + fact.op_id + " 不是导航，却收到了导航结果");
  }
  record.stage = SendStage::ENDED;
  // 重复和迟到的结果照样交给内核，由内核按 E2、E4、E5 判断。
  return {DeliverEvent{translate_nav_result(fact)}};
}

std::vector<ShellAction> OperationRecords::handle_station_result(
  const StationResultReceived & fact)
{
  OperationRecord & record = get_existing(fact.op_id);
  record.raw_results.push_back(fact);
  require_sent(record, "装卸结果");
  require_not_rejected(record, "装卸结果");
  if (is_nav(record)) {
    throw std::logic_error("操作 " + fact.op_id + " 是导航，却收到了装卸结果");
  }
  record.stage = SendStage::ENDED;
  const std::optional<core::StationFinished> finished = translate_station_result(fact);
  if (!finished.has_value()) {
    return raise_once(
      record, ShellAlarmKind::STATION_RESULT_CONTRACT,
      "目标 " + fact.op_id + " 的" + describe_contract_violation(fact));
  }
  return {DeliverEvent{finished.value()}};
}

std::vector<ShellAction> OperationRecords::handle_substitute_failure(
  const SubstituteFailure & fact)
{
  const OperationRecord & record = get_existing(fact.op_id);
  if (record.stage != SendStage::NOT_SENT) {
    throw std::logic_error("操作 " + fact.op_id + " 已经调用过发送，不能按没有发出代投失败");
  }
  return {make_failure(record, fact.detail)};
}

OperationRecord & OperationRecords::get_existing(const std::string & op_id)
{
  const auto found = records_.find(op_id);
  if (found == records_.end()) {
    throw std::logic_error("外壳没有操作 " + op_id + " 的记录");
  }
  return found->second;
}

}  // namespace server
}  // namespace wcs
