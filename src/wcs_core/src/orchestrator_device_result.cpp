// Orchestrator 的实现：导航结果和装卸结果。
//
// 两种结果的入口，共用的过滤与分派（E4 -> E5 -> E2 -> E1，只有一份，不按事件种类拆成两套），
// 以及设备结果引起的转移 T05–T19、T30、T31。类的声明见 orchestrator.hpp。
// E5 的例外（V04 按导航结果解除隔离）的函数在 orchestrator.cpp。

#include "wcs_core/orchestrator.hpp"

#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "orchestrator_internal.hpp"
#include "wcs_core/order_transition.hpp"

namespace wcs
{
namespace core
{

namespace
{

/// 导航结果在转移表中对应的事件种类，以及结果被接受时要记下的终结结果。
struct NavOutcome
{
  TransitionEvent event;
  TerminalResult terminal_result;
};

/// 入口校验（09 第 2.5 节）：把导航结果换成转移事件和终结结果。
/// @return 结果不是合法枚举值（例如从整数强转而来）时返回空
std::optional<NavOutcome> classify_nav_result(NavResult result)
{
  // 不写 default：NavResult 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (result) {
    case NavResult::SUCCEEDED:
      return NavOutcome{TransitionEvent::NAV_SUCCEEDED, TerminalResult::SUCCEEDED};
    case NavResult::FAILED:
      return NavOutcome{TransitionEvent::NAV_FAILED, TerminalResult::FAILED};
    case NavResult::CANCELED:
      return NavOutcome{TransitionEvent::NAV_CANCELED, TerminalResult::CANCELED};
  }
  return std::nullopt;
}

/// 装卸结果在转移表中对应的事件种类，以及结果被接受时要记下的终结结果。
struct StationOutcome
{
  TransitionEvent event;
  TerminalResult terminal_result;
};

/// 把装卸结果码换成转移事件和终结结果。被拒和失败在转移表中处理相同（T11、T12），
/// 终结结果分开记，便于事后区分设备是拒绝执行还是执行失败。
/// @return 结果码不是合法枚举值（例如从整数强转而来）时返回空，
///         由调用方按 FAULT 处理（09 第 2.5 节）
std::optional<StationOutcome> classify_station_result(StationResultCode code)
{
  // 不写 default：StationResultCode 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (code) {
    case StationResultCode::SUCCEEDED:
      return StationOutcome{TransitionEvent::STATION_SUCCEEDED, TerminalResult::SUCCEEDED};
    case StationResultCode::REJECTED:
      return StationOutcome{TransitionEvent::STATION_REJECTED_OR_FAILED, TerminalResult::REJECTED};
    case StationResultCode::FAILED:
      return StationOutcome{TransitionEvent::STATION_REJECTED_OR_FAILED, TerminalResult::FAILED};
    case StationResultCode::FAULT:
      return StationOutcome{TransitionEvent::STATION_FAULT, TerminalResult::FAULT};
  }
  return std::nullopt;
}

/// 转移事件是不是导航结果。导航结果和装卸结果共用 handle_device_result，
/// 而 E5 的例外（V04）只适用于导航终结结果，必须先区分开。
bool is_nav_result_event(TransitionEvent event)
{
  // 不写 default：TransitionEvent 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (event) {
    case TransitionEvent::NAV_SUCCEEDED:
    case TransitionEvent::NAV_FAILED:
    case TransitionEvent::NAV_CANCELED:
      return true;
    case TransitionEvent::STATION_SUCCEEDED:
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
    case TransitionEvent::STATION_FAULT:
    case TransitionEvent::SUBMIT_NEW_REQUEST:
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
    case TransitionEvent::SCHEDULE_POLL:
    case TransitionEvent::CANCEL_REQUESTED:
    case TransitionEvent::CANCEL_TIMEOUT:
    case TransitionEvent::RESOLVE_REQUESTED:
      return false;
  }
  // 走到这里说明 event 是强转出来的非法值，不当作导航结果。
  return false;
}

/// T09：导航终结结果对应的操作状态（04 第 4.2 节）。成功、失败、已取消三种结果各对应同名的状态。
/// @return 导航不会产生的终结结果（REJECTED、FAULT）或非法值时返回空
std::optional<OperationStatus> operation_status_for_nav_result(TerminalResult result)
{
  // 不写 default：TerminalResult 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (result) {
    case TerminalResult::SUCCEEDED:
      return OperationStatus::SUCCEEDED;
    case TerminalResult::FAILED:
      return OperationStatus::FAILED;
    case TerminalResult::CANCELED:
      return OperationStatus::CANCELED;
    case TerminalResult::REJECTED:
    case TerminalResult::FAULT:
      return std::nullopt;
  }
  return std::nullopt;
}

/// 把设备说明变成异常转移原因的后缀（04 第 2 节“最近错误”），导航结果和装卸结果共用。
/// 原文照搬，不截断、不过滤：只含空白、或本身含“；设备说明：”等文字时也原样拼接。
/// @param device_note 设备说明，可为空
/// @return 为空时返回空串，否则返回“；设备说明：”加原文
std::string make_device_note_suffix(const std::string & device_note)
{
  if (device_note.empty()) {
    return "";
  }
  return "；设备说明：" + device_note;
}

}  // namespace

// ---------- 导航结果和装卸结果的入口 ----------

HandleResult Orchestrator::handle_event(const NavFinished & event)
{
  // 第 0 步，入口校验（09 第 2.5 节）：导航没有 FAULT 可以对应，非法结果值不能“按 FAULT 处理”，
  // 只能记录并报警，交给人工核查。这是外部输入异常，不是程序错误。
  // 不再往下判断，所以不查操作、不关联订单，操作号写进原因里。
  const std::optional<NavOutcome> outcome = classify_nav_result(event.result);
  if (!outcome.has_value()) {
    return make_record_only_result(
      "NavFinished", std::nullopt,
      "导航结果不是合法取值，不处理，需要人工核查（操作号：" + event.op_id + "）", true);
  }
  // 设备说明附在异常转移（T06、T07、T15、T16、T30、T31）的原因末尾，
  // 从而一并进入事件记录和 last_error。
  // 是否真的拼进去由 apply_device_transition 按 T 编号决定，被拦截或成功推进时都不用它。
  return handle_device_result(
    "NavFinished", event.op_id, outcome->event, outcome->terminal_result,
    make_device_note_suffix(event.reason));
}

HandleResult Orchestrator::handle_event(const StationFinished & event)
{
  const std::string trigger = "StationFinished";

  // 第 0 步，入口校验（09 第 2.5 节）：与导航结果不同，无法识别的结果码按 FAULT 处理，
  // 继续往下判断。
  // 装卸不是幂等的（04 第 4.1 节），结果说不清时不能当作失败去重试，只能转人工核验（T13）。
  // 这里不另外报警：需要报警的处理（T13、ILLEGAL）自己会报，同一事件不报两次。
  const std::optional<StationOutcome> outcome = classify_station_result(event.code);
  // 设备说明附在异常转移（T11、T12、T13、T18、T19）的原因末尾，是否真的拼进去同样由
  // apply_device_transition 决定。
  const std::string device_note_suffix = make_device_note_suffix(event.detail);
  if (outcome.has_value()) {
    return handle_device_result(
      trigger, event.op_id, outcome->event, outcome->terminal_result, device_note_suffix);
  }
  // 记录和报警里注明设备报的是无法识别的码和它的取值，人工核查时才不会误以为设备报的是 FAULT。
  // 写“按 FAULT 参与判断”而不是“按 FAULT 处理”：这个结果仍可能被 E1、E2、E5 拦下，
  // 并不一定真的按 FAULT 推进了订单。
  const std::string note = "；结果码不是合法取值（取值：" +
    std::to_string(static_cast<int>(event.code)) + "），按 FAULT 参与判断";
  // 实际执行了 T13 或 T19 时，注明和设备说明作为 failure_note 拼进转移的原因，先注明、后说明，
  // last_error 才是完整原因（04 第 2 节“最近错误”）；记录和报警也由同一个原因构成，已经带上两者。
  HandleResult result = handle_device_result(
    trigger, event.op_id, TransitionEvent::STATION_FAULT, TerminalResult::FAULT,
    note + device_note_suffix);

  // 没有执行 T13 或 T19 时（被 E1–E5 拦下、ILLEGAL、程序错误），转移函数没有用到 note，
  // 要在这里补到记录和报警上；执行了的不能再补，否则注明会出现两次。
  // 只补注明，不补设备说明：设备说明只附在异常转移的原因后面（04 第 2 节“最近错误”）。
  // 用“本次结果里有没有这个事件的订单”来判断是否执行了 T13 或 T19：
  // 收尾轮询在 handle_event 返回之后才执行，此时 changes.orders 只来自本事件的处理；
  // 按 FAULT 判断时，转移表只给出 T13、T19（FAULT 分支）或 ILLEGAL，
  // 而只有 T13、T19 执行成功（escalate_after_fault）才写订单，只记录和程序错误的结果都不写订单。
  // 操作号找不到时（E1）没有订单可言，同样要补。
  const std::optional<Operation> operation = find_operation(event.op_id);
  const bool order_changed =
    operation.has_value() && result.changes.orders.count(operation->order_id) > 0;
  if (order_changed) {
    return result;
  }
  // 此时第一条记录、全部报警都是本事件自己的（收尾轮询还没执行）。
  if (!result.changes.events.empty()) {
    result.changes.events.front().reason += note;
  }
  for (Command & command : result.commands) {
    RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&command);
    if (alarm != nullptr) {
      alarm->reason += note;
    }
  }
  return result;
}

// ---------- 共用的过滤与分派 ----------

HandleResult Orchestrator::handle_device_result(
  const std::string & trigger, const std::string & op_id, TransitionEvent event,
  TerminalResult terminal_result, const std::string & failure_note)
{
  // 第 1 步：操作号为空或找不到对应操作，按 E1 记为“过期”（04 第 3.1 节）。
  // 找不到操作就无从判断 E4、E5、E2，所以这一步必须最先做；也没有订单可关联。
  // 空操作号在 operations_ 里同样找不到，不用单独判断。
  const auto op_it = operations_.find(op_id);
  if (op_it == operations_.end()) {
    return make_record_only_result(
      trigger, std::nullopt, "E1：过期，找不到对应的操作（操作号：" + op_id + "）", false);
  }
  // 复制一份：后面的写入会覆盖表里的内容，判断和事件记录要用处理前的内容。
  const Operation operation = op_it->second;

  // 第 2 步：操作关联的订单不存在。两张表都只由内核写，这是内核自身不一致。
  const auto order_it = orders_.find(operation.order_id);
  if (order_it == orders_.end()) {
    return make_program_error_result(
      trigger, std::nullopt,
      "操作 " + operation.op_id + " 关联的订单不存在：" + operation.order_id);
  }
  const Order order = order_it->second;

  // 第 3 步：订单状态不是合法枚举值。订单表只由内核写，这是内核自身不一致。
  // 必须排在 E4、E5、E2、E1 之前：这些判断都建立在订单状态上，状态已损坏时不能再往下判断
  // （例如 is_terminal 会把非法值当作活动订单，E2 会把损坏藏成“重复”）。
  // 合法状态不受影响，后面的判断顺序不变。
  if (!is_valid_order_state(order.state)) {
    return make_program_error_result(
      trigger, order.order_id,
      "订单状态不是合法取值（取值：" + std::to_string(static_cast<int>(order.state)) +
      "，操作号：" + operation.op_id + "）");
  }

  // E4：操作已被人工核验放弃（ABANDONED，04 第 3.5 节），之后它又收到结果：记录并报警，
  // 不改变订单状态。旧操作可能仍在设备上执行，需要人工核查。
  // 排在 E5 之前：T20 带 abort、T22 之后订单已是终态，迟到结果不能只当作终态订单的事件记录；
  // 排在 E2 之前：被放弃的操作保留了第一个终结结果（例如 FAULT），不能因此记为“重复”而不报警。
  // 04 第 3.1 节规定的顺序是 E4 -> E5 -> E2 -> E1。
  if (operation.status == OperationStatus::ABANDONED) {
    return make_record_only_result(
      trigger, order,
      "E4：操作已放弃，又收到结果，不处理，需要核查设备是否仍在执行旧操作（操作号：" +
      operation.op_id + "）", true);
  }

  // E5：订单已是终态，只记录，不改变订单状态。
  if (is_terminal(order.state)) {
    // E5 的例外（V04）：只对导航终结结果，车辆当前为 QUARANTINED，且本操作号就是这次隔离
    // 记下的那个，才解除隔离。只凭“订单是终态”不够：装卸结果也走这里，不能解除隔离。
    // 车辆取操作自己的执行设备，不取订单的 amr_id；车辆已改派给别的订单（ASSIGNED）、
    // 或因另一个操作再次隔离（操作号不同）时，旧结果不能改它（Q18）。
    // 先在这里查完全部条件，再调用写入的函数（09 第 2.5 节）。
    if (is_nav_result_event(event)) {
      const std::optional<Vehicle> vehicle = resources_.find_vehicle(operation.device_id);
      if (vehicle.has_value() && vehicle->state == VehicleState::QUARANTINED &&
        vehicle->quarantine_op_id == operation.op_id)
      {
        return release_quarantine_after_nav_result(trigger, order, operation);
      }
    }
    return make_record_only_result(
      trigger, order, "E5：订单已是终态，只记录（操作号：" + operation.op_id + "）", false);
  }

  // E2：已经接受过这个操作的第一个终结结果，之后的结果记为“重复”。
  // 判断依据是 terminal_result，不看操作状态（Q18）。
  if (operation.terminal_result.has_value()) {
    return make_record_only_result(
      trigger, order, "E2：重复，该操作已有终结结果（操作号：" + operation.op_id + "）", false);
  }

  // E1：不是订单的当前操作，或不处于 ISSUED，记为“过期”。
  if (order.active_op_id != operation.op_id || operation.status != OperationStatus::ISSUED) {
    return make_record_only_result(
      trigger, order, "E1：过期，不是订单当前处于 ISSUED 的操作（操作号：" + operation.op_id + "）",
      false);
  }

  // 第 8 步：算出“本轮尝试是否用尽”，交给转移表判断（T06/T07 等成对的转移靠它区分）。
  // 尝试次数按操作类型分别计算：导航和装卸各有自己的上限（04 第 4.3 节）。
  const bool is_nav =
    operation.op_type == OpType::NAV_SOURCE || operation.op_type == OpType::NAV_DEST;
  const int max_attempts = is_nav ? params_.nav_max_attempts : params_.station_max_attempts;
  TransitionFacts facts;
  facts.attempts_exhausted = operation.attempt >= max_attempts;
  const TransitionResult decision = decide_transition(order.state, event, facts);

  if (decision.kind == TransitionKind::ILLEGAL) {
    // 转移表中没有这一行（例如当前操作是导航，却收到装卸结果）：记录并报警。
    // 这是外部输入与订单状态不符，不是程序错误。
    // ILLEGAL 等于“不处理”，不算接受了终结结果：不写 terminal_result，操作保持 ISSUED，
    // 之后同一操作真正的结果到达时，仍能按 E2 之前的流程被接受。
    return make_record_only_result(
      trigger, order,
      "转移表中没有这一行，不处理，需要人工核查（操作号：" + operation.op_id + "）", true);
  }
  if (decision.kind == TransitionKind::TRANSITION && decision.next_state.has_value()) {
    return apply_device_transition(
      trigger, order, operation, decision, terminal_result, failure_note);
  }
  // 转移表对设备结果只会给出 TRANSITION 或 ILLEGAL。走到这里说明判断结果与这里的理解不一致，
  // 是内核自身的错误。
  return make_program_error_result(
    trigger, order.order_id, "设备结果得到预期以外的转移判断（操作号：" + operation.op_id + "）");
}

HandleResult Orchestrator::apply_device_transition(
  const std::string & trigger, const Order & order, const Operation & operation,
  const TransitionResult & decision, TerminalResult terminal_result,
  const std::string & failure_note)
{
  const OrderState next_state = *decision.next_state;  // 调用方已确认有值

  // failure_note 只拼在异常转移（T06、T07、T11、T12、T13、T15、T16、T18、T19、T30、T31）的
  // 原因后面（04 第 2 节“最近错误”）。
  // 成功推进（T05、T10、T14、T17）和取消（T09，导航结果为失败也一样）
  // 不是异常转移，不拼：设备说明和非法结果码的注明都只说明这一次失败。

  if (decision.id == TransitionId::T05) {
    return start_loading(trigger, order, operation, terminal_result, next_state);
  }
  if (decision.id == TransitionId::T06) {
    return wait_for_retry(
      trigger, order, operation, terminal_result, params_.nav_backoff_sec,
      std::string("T06：去取货站的导航失败，等待重试") + failure_note);
  }
  if (decision.id == TransitionId::T07) {
    return fail_and_release_all(
      trigger, order, operation, terminal_result, next_state,
      std::string("T07：去取货站的导航本轮尝试用尽，订单失败") + failure_note);
  }
  if (decision.id == TransitionId::T09) {
    return cancel_after_nav_result(
      trigger, order, operation, terminal_result, next_state,
      "T09：取消中的导航已结束，订单取消，释放全部资源");
  }
  if (decision.id == TransitionId::T14) {
    return start_unloading(trigger, order, operation, terminal_result, next_state);
  }
  if (decision.id == TransitionId::T15) {
    // 去放货站的导航属于导航，用导航的退避时长，不用装卸的（04 第 4.3 节）
    return wait_for_retry(
      trigger, order, operation, terminal_result, params_.nav_backoff_sec,
      std::string("T15：去放货站的导航失败，等待重试") + failure_note);
  }
  if (decision.id == TransitionId::T16) {
    return escalate_with_known_result(
      trigger, order, operation, OperationStatus::FAILED, terminal_result, next_state,
      std::string("T16：去放货站的导航本轮尝试用尽，货在车上，转人工核验") + failure_note);
  }
  if (decision.id == TransitionId::T30) {
    return escalate_with_known_result(
      trigger, order, operation, OperationStatus::CANCELED, terminal_result, next_state,
      std::string("T30：去取货站的导航被取消（非内核发起），转人工核验") + failure_note);
  }
  if (decision.id == TransitionId::T31) {
    return escalate_with_known_result(
      trigger, order, operation, OperationStatus::CANCELED, terminal_result, next_state,
      std::string("T31：去放货站的导航被取消（非内核发起），货在车上，转人工核验") + failure_note);
  }
  if (decision.id == TransitionId::T13) {
    return escalate_after_fault(
      trigger, order, operation, terminal_result, next_state,
      std::string("T13：装货返回 FAULT，结果无法判定，转人工核验") + failure_note);
  }
  if (decision.id == TransitionId::T11) {
    // 装卸用自己的退避时长，不用导航的（04 第 4.3 节）
    return wait_for_retry(
      trigger, order, operation, terminal_result, params_.station_backoff_sec,
      std::string("T11：装货被拒或失败，等待重试") + failure_note);
  }
  if (decision.id == TransitionId::T12) {
    return fail_and_release_all(
      trigger, order, operation, terminal_result, next_state,
      std::string("T12：装货本轮尝试用尽，订单失败") + failure_note);
  }
  if (decision.id == TransitionId::T10) {
    return start_nav_to_dest(trigger, order, operation, terminal_result, next_state);
  }
  if (decision.id == TransitionId::T17) {
    return complete_after_unload(trigger, order, operation, terminal_result, next_state);
  }
  if (decision.id == TransitionId::T18) {
    // 装卸用自己的退避时长，不用导航的（04 第 4.3 节）
    return wait_for_retry(
      trigger, order, operation, terminal_result, params_.station_backoff_sec,
      std::string("T18：卸货被拒或失败，等待重试") + failure_note);
  }
  if (decision.id == TransitionId::T19) {
    // 转移表对 T19 的两个分支给的编号相同，只能按终结结果区分：
    // FAULT 是结果无法判定；被拒或失败是设备明确报告了失败，只是本轮尝试已用尽。
    if (terminal_result == TerminalResult::FAULT) {
      return escalate_after_fault(
        trigger, order, operation, terminal_result, next_state,
        std::string("T19：卸货返回 FAULT，结果无法判定，转人工核验") + failure_note);
    }
    if (terminal_result == TerminalResult::REJECTED || terminal_result == TerminalResult::FAILED) {
      return escalate_with_known_result(
        trigger, order, operation, OperationStatus::FAILED, terminal_result, next_state,
        std::string("T19：卸货本轮尝试用尽，货仍在车上，转人工核验") + failure_note);
    }
    // 卸货只会得到被拒、失败、FAULT 三种结果走到 T19；其他终结结果说明判断与这里的理解不一致，
    // 是内核自身的错误，什么都不写。
    return make_program_error_result(
      trigger, order.order_id, "T19 得到预期以外的终结结果（操作号：" + operation.op_id + "）");
  }
  // 设备结果只会得到上面几种 T 编号；其他编号说明转移表与这里的理解不一致，是内核自身的错误。
  return make_program_error_result(
    trigger, order.order_id, "设备结果得到预期以外的 T 编号（操作号：" + operation.op_id + "）");
}

// ---------- 设备结果引起的转移（T05–T19、T30、T31） ----------

HandleResult Orchestrator::start_loading(
  const std::string & trigger, const Order & order, const Operation & nav_op,
  TerminalResult terminal_result, OrderState next_state)
{
  // 先检查：下面任何一项不满足都是内核自身不一致，什么都不写。
  // 装货命令要带车辆编号；T03 一定会写入 amr_id。
  if (!order.amr_id.has_value()) {
    return make_program_error_result(trigger, order.order_id, "订单没有分配车辆");
  }
  // 取货站在 T03 时锁定，到 T10 才释放；此时不归本订单，说明资源与订单状态不一致。
  if (resources_.owner_of_station(order.source_station) != order.order_id) {
    return make_program_error_result(
      trigger, order.order_id, "取货站不归本订单：" + order.source_station);
  }
  // 新一类操作，本轮第 1 次尝试（04 第 1.2 节）。操作号生成失败说明 next_op_seq 不合法。
  const std::optional<Operation> load_op =
    make_next_operation(order, OpType::LOAD, order.source_station, 1);
  if (!load_op.has_value()) {
    return make_program_error_result(trigger, order.order_id, "无法生成装货操作号");
  }
  const std::optional<Command> load_command = make_operation_command(order, *load_op);
  if (!load_command.has_value()) {
    return make_program_error_result(trigger, order.order_id, "无法生成装货命令");
  }

  // 下面只有写入，不会再失败。顺序：操作表，再订单表。
  Operation finished_nav = nav_op;
  finished_nav.status = OperationStatus::SUCCEEDED;
  finished_nav.terminal_result = terminal_result;  // E2：记下第一个被接受的终结结果
  operations_.insert_or_assign(finished_nav.op_id, finished_nav);
  operations_.insert_or_assign(load_op->op_id, *load_op);

  Order updated = order;
  updated.state = next_state;  // T05：LOADING
  updated.active_op_id = load_op->op_id;
  updated.next_op_seq += 1;
  // E3（Q29）：状态和当前操作号同时变化，同一次 handle 中只加一
  updated.timer_generation += 1;
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  // I4：成功推进类转移要引用触发它的操作号
  record.trigger_op_id = nav_op.op_id;
  record.reason = "T05：到达取货站，下发装货";

  // 资源不变（取货站到 T10 才释放），不进 holdings、vehicles。
  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(finished_nav.op_id, finished_nav);
  result.changes.operations.insert_or_assign(load_op->op_id, *load_op);
  result.changes.events.push_back(record);
  result.commands.push_back(*load_command);
  return result;
}

HandleResult Orchestrator::start_unloading(
  const std::string & trigger, const Order & order, const Operation & nav_op,
  TerminalResult terminal_result, OrderState next_state)
{
  // 先检查：下面四项全部在任何写入之前算好，任何一项不满足都是内核自身不一致，什么都不写。
  // 放货站在 T03 时锁定，到 T17 才释放；此时不归本订单，说明资源与订单状态不一致。
  if (resources_.owner_of_station(order.dest_station) != order.order_id) {
    return make_program_error_result(
      trigger, order.order_id, "放货站不归本订单：" + order.dest_station);
  }
  // 卸货命令要带车辆编号；T03 一定会写入 amr_id。
  if (!order.amr_id.has_value()) {
    return make_program_error_result(trigger, order.order_id, "订单没有分配车辆");
  }
  // 新一类操作，本轮第 1 次尝试（04 第 1.2 节）。操作号生成失败说明 next_op_seq 不合法。
  // 卸货由放货站执行，所以设备编号是放货站。
  const std::optional<Operation> unload_op =
    make_next_operation(order, OpType::UNLOAD, order.dest_station, 1);
  if (!unload_op.has_value()) {
    return make_program_error_result(trigger, order.order_id, "无法生成卸货操作号");
  }
  // 命令也在写入之前算好：改完操作表和订单表之后才发现生成不了命令，就留下改了一半的状态。
  const std::optional<Command> unload_command = make_operation_command(order, *unload_op);
  if (!unload_command.has_value()) {
    return make_program_error_result(trigger, order.order_id, "无法生成卸货命令");
  }

  // 下面只有写入，不会再失败。顺序：操作表，再订单表。
  Operation finished_nav = nav_op;
  finished_nav.status = OperationStatus::SUCCEEDED;
  finished_nav.terminal_result = terminal_result;  // E2：记下第一个被接受的终结结果
  operations_.insert_or_assign(finished_nav.op_id, finished_nav);
  operations_.insert_or_assign(unload_op->op_id, *unload_op);

  Order updated = order;
  updated.state = next_state;  // T14：UNLOADING
  updated.active_op_id = unload_op->op_id;
  updated.next_op_seq += 1;
  // E3（Q29）：状态和当前操作号同时变化，同一次 handle 中只加一
  updated.timer_generation += 1;
  // 货物位置不变：T10 已记为 AMR，卸货成功前货仍在车上（04 第 2 节）。
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  // I4：成功推进类转移要引用触发它的操作号
  record.trigger_op_id = nav_op.op_id;
  record.reason = "T14：到达放货站，下发卸货";

  // T14 不释放任何资源（车和放货站到 T17 才释放），不进 holdings、vehicles。
  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(finished_nav.op_id, finished_nav);
  result.changes.operations.insert_or_assign(unload_op->op_id, *unload_op);
  result.changes.events.push_back(record);
  result.commands.push_back(*unload_command);
  return result;
}

HandleResult Orchestrator::complete_after_unload(
  const std::string & trigger, const Order & order, const Operation & unload_op,
  TerminalResult terminal_result, OrderState next_state)
{
  // 先检查：订单名下应恰好是自己的车和放货站（取货站已在 T10 或 T21 释放，
  // T14 不释放任何资源）。
  // 不能复用 holds_all_three_resources：那里要求两个工作站，这里只剩放货站。
  // 不是的话说明资源与订单状态不一致，什么都不写；否则释放后会留下不明归属的资源。
  if (!holds_amr_and_dest_station(order)) {
    return make_program_error_result(
      trigger, order.order_id, "订单名下不是恰好车和放货站两项资源");
  }

  // 下面是写入。顺序：资源管理器，再操作表，再订单表。
  // 资源写入放在最前：它是唯一可能失败的写入，失败时其他表还没动。
  const HeldResources released = resources_.release_all(order.order_id);  // V02：车辆回到 AVAILABLE
  const std::vector<std::string> expected_stations = {order.dest_station};
  if (!released.amr_id.has_value() || released.amr_id != order.amr_id ||
    released.station_ids != expected_stations)
  {
    // 检查和释放用的是同一份持有者表，正常走不到这里
    return make_program_error_result(trigger, order.order_id, "资源释放结果与检查不一致");
  }

  Operation finished = unload_op;
  finished.status = OperationStatus::SUCCEEDED;
  finished.terminal_result = terminal_result;  // E2：记下第一个被接受的终结结果
  operations_.insert_or_assign(finished.op_id, finished);

  Order updated = order;
  updated.state = next_state;  // T17：COMPLETED
  updated.cargo_location = CargoLocation::DEST;  // 货已卸到放货站
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一
  // amr_id 和 active_op_id 保留，不清空：订单已是终态，资源归属以持有者表为准，
  // 与 T07 等结束订单的转移相同。
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  // I4：成功推进类转移要引用触发它的操作号
  record.trigger_op_id = unload_op.op_id;
  record.reason = "T17：卸货成功，订单完成，释放车辆和放货站";

  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(finished.op_id, finished);
  // 订单释放了全部资源，holdings 的值是空结构（ChangeSet 的约定）
  result.changes.holdings.insert_or_assign(updated.order_id, HeldResources{});
  const std::optional<Vehicle> vehicle = resources_.find_vehicle(*released.amr_id);
  if (vehicle.has_value()) {
    result.changes.vehicles.insert_or_assign(vehicle->amr_id, *vehicle);
  }
  result.changes.events.push_back(record);
  // 车和放货站释放后，等它们的排队订单由 handle 收尾的轮询分配（04 第 6 节），这里不调用。
  return result;
}

HandleResult Orchestrator::wait_for_retry(
  const std::string & trigger, const Order & order, const Operation & operation,
  TerminalResult terminal_result, int backoff_sec, const std::string & reason)
{
  // 没有会失败的步骤，不需要预先检查。
  // “等待重试”由“当前操作号仍指向这个失败的操作、它不处于 ISSUED”表示（任务 1.2 的决定），
  // 所以当前操作号不变；退避到期后的重发见 reissue_after_backoff。
  Operation failed = operation;
  failed.status = OperationStatus::FAILED;  // 被拒和失败都记为 FAILED，区别在 terminal_result
  failed.terminal_result = terminal_result;  // E2：之后同一操作的结果记为“重复”
  operations_.insert_or_assign(failed.op_id, failed);

  // 订单只改最近错误（04 第 2 节“最近错误”）：状态、当前操作号都不变，所以代次也不变
  // （E3、Q29），退避定时器带当前代次。
  Order updated = order;
  updated.last_error = reason;
  orders_.insert_or_assign(updated.order_id, updated);

  StartTimer backoff_timer;
  backoff_timer.timer_id = make_timer_id(BACKOFF_TIMER_PREFIX, updated.order_id);
  backoff_timer.duration_sec = backoff_sec;
  backoff_timer.generation = updated.timer_generation;

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  record.reason = reason;

  // 订单每次进入等待重试都放进 changes.orders，即使新原因与原值相同
  // （例如连续两次相同的 T06，04 第 2 节“最近错误”）；资源不变。
  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(failed.op_id, failed);
  result.changes.events.push_back(record);
  result.commands.push_back(backoff_timer);
  return result;
}

HandleResult Orchestrator::fail_and_release_all(
  const std::string & trigger, const Order & order, const Operation & operation,
  TerminalResult terminal_result, OrderState next_state, const std::string & reason)
{
  // 先检查：订单名下应恰好是自己的车、取货站、放货站（T03 一次性锁定，T10 之前不释放）。
  // 不是的话说明资源与订单状态不一致，什么都不写；否则释放后会留下不明归属的资源。
  if (!holds_all_three_resources(order)) {
    return make_program_error_result(
      trigger, order.order_id, "订单名下不是恰好车、取货站、放货站三项资源");
  }

  // 下面是写入。顺序：资源管理器，再操作表，再订单表。
  // 资源写入放在最前：它是唯一可能失败的写入，失败时其他表还没动。
  HandleResult result;
  if (!release_all_resources(order, result)) {
    // 检查和释放用的是同一份持有者表，正常走不到这里
    return make_program_error_result(trigger, order.order_id, "资源释放结果与检查不一致");
  }

  Operation failed = operation;
  failed.status = OperationStatus::FAILED;
  failed.terminal_result = terminal_result;
  operations_.insert_or_assign(failed.op_id, failed);

  Order updated = order;
  updated.state = next_state;  // T07、T12：FAILED
  // 货没离开取货站，两条转移的理由不同（04 第 4.2 节）：
  // T07：导航不执行装卸，失败时车辆位置可能已经改变，但货仍在取货站；
  // T12：装货被拒或失败没有物理效果。
  // 之前本来就是 SOURCE，这里写明是为了让结束时的记录一目了然
  updated.cargo_location = CargoLocation::SOURCE;
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一
  updated.last_error = reason;    // 与事件记录的原因相同（04 第 2 节“最近错误”）
  // amr_id 和 active_op_id 保留，不清空：订单已是终态，资源归属以持有者表为准，
  // 保留它们便于追溯这一单用的是哪台车、最后是哪个操作。之后的迟到结果由 E5 先拦下，
  // 不会再用到这两个字段。T09、T12、T25 等结束订单的转移照此处理。
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  record.reason = reason;

  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(failed.op_id, failed);
  result.changes.events.push_back(record);
  // 资源释放后的重新调度由 handle 收尾的轮询完成（04 第 6 节），这里不调用。
  return result;
}

HandleResult Orchestrator::cancel_after_nav_result(
  const std::string & trigger, const Order & order, const Operation & operation,
  TerminalResult terminal_result, OrderState next_state, const std::string & reason)
{
  // 先检查：下面任何一项不满足都是内核自身不一致，什么都不写。
  // 导航的终结结果要能对应到操作状态；导航只会产生成功、失败、已取消三种。
  const std::optional<OperationStatus> operation_status =
    operation_status_for_nav_result(terminal_result);
  if (!operation_status.has_value()) {
    return make_program_error_result(
      trigger, order.order_id, "导航的终结结果无法对应操作状态（操作号：" + operation.op_id + "）");
  }
  // 订单名下应恰好是自己的车、取货站、放货站：CANCELING 由 T08 进入，T08 不释放任何资源。
  if (!holds_all_three_resources(order)) {
    return make_program_error_result(
      trigger, order.order_id, "订单名下不是恰好车、取货站、放货站三项资源");
  }

  // 下面是写入。顺序：资源管理器，再操作表，再订单表。
  HandleResult result;
  if (!release_all_resources(order, result)) {
    // 检查和释放用的是同一份持有者表，正常走不到这里
    return make_program_error_result(trigger, order.order_id, "资源释放结果与检查不一致");
  }

  // 操作状态按收到的结果写入，终结结果也记下（E2 的依据）。T09 之后订单已是终态，
  // 同一操作再收到结果时，先由 E5 只记录，到不了 E2。
  Operation finished = operation;
  finished.status = *operation_status;
  finished.terminal_result = terminal_result;
  operations_.insert_or_assign(finished.op_id, finished);

  Order updated = order;
  updated.state = next_state;     // T09：CANCELED
  // E3：订单状态变了，代次加一；取消超时定时器因此作废，不发 CancelTimer
  updated.timer_generation += 1;
  // 货物位置不变：取消前货一直在取货站，导航结果不改变它。
  // amr_id 和 active_op_id 保留（与 T07 相同）。
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  record.reason = reason;

  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(finished.op_id, finished);
  result.changes.events.push_back(record);
  // 资源释放后的重新调度由 handle 收尾的轮询完成（04 第 6 节），这里不调用。
  return result;
}

HandleResult Orchestrator::start_nav_to_dest(
  const std::string & trigger, const Order & order, const Operation & load_op,
  TerminalResult terminal_result, OrderState next_state)
{
  // 先检查：下面四项全部在任何写入之前算好，任何一项不满足都是内核自身不一致，什么都不写。
  // 取货站在 T03 时锁定，到这里才释放；此时不归本订单，说明资源与订单状态不一致。
  if (resources_.owner_of_station(order.source_station) != order.order_id) {
    return make_program_error_result(
      trigger, order.order_id, "取货站不归本订单：" + order.source_station);
  }
  // 导航命令要带车辆编号；T03 一定会写入 amr_id。
  if (!order.amr_id.has_value()) {
    return make_program_error_result(trigger, order.order_id, "订单没有分配车辆");
  }
  // 新一类操作，本轮第 1 次尝试（04 第 1.2 节）。操作号生成失败说明 next_op_seq 不合法。
  const std::optional<Operation> nav_op =
    make_next_operation(order, OpType::NAV_DEST, *order.amr_id, 1);
  if (!nav_op.has_value()) {
    return make_program_error_result(trigger, order.order_id, "无法生成去放货站的导航操作号");
  }
  // 命令也在写入之前算好：释放取货站之后才发现生成不了命令，就留下改了一半的状态。
  const std::optional<Command> nav_command = make_operation_command(order, *nav_op);
  if (!nav_command.has_value()) {
    return make_program_error_result(trigger, order.order_id, "无法生成去放货站的导航命令");
  }

  // 下面是写入。资源写入放在最前：它失败时其他表还没动。
  if (resources_.release_station(order.order_id, order.source_station) != ResourceResult::OK) {
    // 上面刚确认过取货站归本订单，正常走不到这里；失败时它不改任何状态
    return make_program_error_result(trigger, order.order_id, "释放取货站在检查后仍失败");
  }

  Operation finished_load = load_op;
  finished_load.status = OperationStatus::SUCCEEDED;
  finished_load.terminal_result = terminal_result;  // E2：记下第一个被接受的终结结果
  operations_.insert_or_assign(finished_load.op_id, finished_load);
  operations_.insert_or_assign(nav_op->op_id, *nav_op);

  Order updated = order;
  updated.state = next_state;  // T10：TO_DEST
  updated.cargo_location = CargoLocation::AMR;  // 装货成功，货已在车上
  updated.active_op_id = nav_op->op_id;
  updated.next_op_seq += 1;
  // E3（Q29）：状态和当前操作号同时变化，同一次 handle 中只加一
  updated.timer_generation += 1;
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  // I4：成功推进类转移要引用触发它的操作号
  record.trigger_op_id = load_op.op_id;
  record.reason = "T10：装货成功，释放取货站，下发去放货站的导航";

  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(finished_load.op_id, finished_load);
  result.changes.operations.insert_or_assign(nav_op->op_id, *nav_op);
  // 订单还持有车和放货站：写释放之后实际查到的结果，不手工拼。
  // 车辆没变（仍为 ASSIGNED），不进 vehicles。
  result.changes.holdings.insert_or_assign(updated.order_id, resources_.held_by(updated.order_id));
  result.changes.events.push_back(record);
  result.commands.push_back(*nav_command);
  // 取货站释放后，等它的排队订单由 handle 收尾的轮询分配（04 第 6 节），这里不调用。
  return result;
}

HandleResult Orchestrator::escalate_after_fault(
  const std::string & trigger, const Order & order, const Operation & operation,
  TerminalResult terminal_result, OrderState next_state, const std::string & reason)
{
  // 没有会失败的步骤，不需要预先检查：不动资源，不生成新操作，不发设备命令。
  // 顺序：操作表，再订单表。
  Operation undetermined = operation;
  undetermined.status = OperationStatus::UNDETERMINED;
  // E2：FAULT 是终结结果，要记下；之后同一操作的结果记为“重复”，而不是“过期”（Q18）
  undetermined.terminal_result = terminal_result;
  operations_.insert_or_assign(undetermined.op_id, undetermined);

  Order updated = order;
  updated.state = next_state;  // T13、T19：NEEDS_RECONCILIATION
  // 装卸做到哪一步说不清，只能等操作员确认：装货时货可能还在取货站，也可能已经上车；
  // 卸货时货可能还在车上，也可能已经放到放货站
  updated.cargo_location = CargoLocation::UNKNOWN;
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一
  // 与事件记录的原因相同；结果码非法时 reason 已带注明（04 第 2 节“最近错误”）
  updated.last_error = reason;
  // 当前操作号不变：核验被接受时要把它记为 ABANDONED（04 第 3.5 节）。
  // 资源保持：订单名下的资源都不释放（T13 时是车、取货站、放货站，T19 时是车、放货站），
  // 核验之前不能分给别的订单（04 第 2 节），所以不进 holdings、vehicles。
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  // 不是成功推进，不带 trigger_op_id（I4）
  record.reason = reason;

  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(undetermined.op_id, undetermined);
  result.changes.events.push_back(record);
  // 只报警，交给操作员核验；不发任何设备命令（不重试，装卸不是幂等的）
  result.commands.push_back(RaiseAlarm{updated.order_id, trigger + "：" + reason});
  return result;
}

HandleResult Orchestrator::escalate_with_known_result(
  const std::string & trigger, const Order & order, const Operation & operation,
  OperationStatus operation_status, TerminalResult terminal_result, OrderState next_state,
  const std::string & reason)
{
  // 没有会失败的步骤，不需要预先检查：不动资源，不生成新操作，不发设备命令。
  // 顺序：操作表，再订单表。
  Operation finished = operation;
  // 设备明确报告了失败、拒绝或已取消（04 第 4.2 节），所以记为 FAILED 或 CANCELED，
  // 不是 UNDETERMINED：结果并不是说不清。
  finished.status = operation_status;
  finished.terminal_result = terminal_result;  // E2：之后同一操作的结果记为“重复”
  operations_.insert_or_assign(finished.op_id, finished);

  Order updated = order;
  updated.state = next_state;     // NEEDS_RECONCILIATION
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一
  updated.last_error = reason;    // 与事件记录的原因相同（04 第 2 节“最近错误”）
  // 货物位置不改：导航不执行装卸，卸货被拒或失败没有物理效果，货还在原处
  // （T30 在取货站，T16、T19、T31 在车上，04 第 4.2 节）。
  // 当前操作号不变：核验被接受时要把它记为 ABANDONED（04 第 3.5 节）。
  // 资源保持：订单名下的资源都不释放（T30 时是车、取货站、放货站，其余是车、放货站），
  // 核验之前不能分给别的订单，所以不进 holdings、vehicles。
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  // 不是成功推进，不带 trigger_op_id（I4）
  record.reason = reason;

  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(finished.op_id, finished);
  result.changes.events.push_back(record);
  // 只报警，交给操作员核验；不发任何设备命令，也不启动退避定时器
  result.commands.push_back(RaiseAlarm{updated.order_id, trigger + "：" + reason});
  return result;
}

}  // namespace core
}  // namespace wcs
