// 订单状态转移判断的实现（04 第 3.3 节）。
//
// 结构：先按订单当前状态分派到各自的函数，每个函数再对事件做 switch。
// 所有 switch 都列出全部枚举值、不写 default，新增枚举值时编译器会指出漏处理的地方
// （09 第 2.5 节）。每个 switch 之后的 return 只处理非法枚举值（例如从整数强转而来）。

#include "wcs_core/order_transition.hpp"

namespace wcs
{
namespace core
{

namespace
{

TransitionResult make_transition(TransitionId id, OrderState next_state)
{
  TransitionResult result;
  result.id = id;
  result.kind = TransitionKind::TRANSITION;
  result.next_state = next_state;
  return result;
}

TransitionResult make_no_change(TransitionId id)
{
  TransitionResult result;
  result.id = id;
  result.kind = TransitionKind::NO_CHANGE;
  return result;
}

TransitionResult make_rejected(TransitionId id, RejectReason reason)
{
  TransitionResult result;
  result.id = id;
  result.kind = TransitionKind::REJECTED;
  result.reject_reason = reason;
  return result;
}

TransitionResult make_illegal()
{
  return TransitionResult{};  // 默认值就是 ILLEGAL
}

// 人工核验只对 NEEDS_RECONCILIATION 有效，其他非终态订单一律拒绝（04 第 3.5 节）。
TransitionResult reject_resolve_not_awaiting()
{
  return make_rejected(TransitionId::NONE, RejectReason::NOT_AWAITING_RECONCILIATION);
}

// 订单不存在（T01、T02）。
TransitionResult decide_without_order(TransitionEvent event)
{
  switch (event) {
    case TransitionEvent::SUBMIT_NEW_REQUEST:
      return make_transition(TransitionId::T01, OrderState::QUEUED);
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
      return make_no_change(TransitionId::T02);
    case TransitionEvent::SCHEDULE_POLL:
    case TransitionEvent::CANCEL_REQUESTED:
    case TransitionEvent::CANCEL_TIMEOUT:
    case TransitionEvent::RESOLVE_REQUESTED:
    case TransitionEvent::NAV_SUCCEEDED:
    case TransitionEvent::NAV_FAILED:
    case TransitionEvent::NAV_CANCELED:
    case TransitionEvent::STATION_SUCCEEDED:
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
    case TransitionEvent::STATION_FAULT:
      return make_illegal();
  }
  return make_illegal();
}

// QUEUED（T03、T04）。
TransitionResult decide_queued(TransitionEvent event, const TransitionFacts & facts)
{
  switch (event) {
    case TransitionEvent::SCHEDULE_POLL:
      if (facts.can_dispatch) {
        return make_transition(TransitionId::T03, OrderState::TO_SOURCE);
      }
      // 轮询时资源不够或没轮到是正常情况，订单继续排队，不是错误
      return make_no_change(TransitionId::NONE);
    case TransitionEvent::CANCEL_REQUESTED:
      return make_transition(TransitionId::T04, OrderState::CANCELED);
    case TransitionEvent::RESOLVE_REQUESTED:
      return reject_resolve_not_awaiting();
    case TransitionEvent::SUBMIT_NEW_REQUEST:
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
    case TransitionEvent::CANCEL_TIMEOUT:
    case TransitionEvent::NAV_SUCCEEDED:
    case TransitionEvent::NAV_FAILED:
    case TransitionEvent::NAV_CANCELED:
    case TransitionEvent::STATION_SUCCEEDED:
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
    case TransitionEvent::STATION_FAULT:
      return make_illegal();
  }
  return make_illegal();
}

// TO_SOURCE（T05–T08、T25、T30）。
TransitionResult decide_to_source(TransitionEvent event, const TransitionFacts & facts)
{
  switch (event) {
    case TransitionEvent::NAV_SUCCEEDED:
      return make_transition(TransitionId::T05, OrderState::LOADING);
    case TransitionEvent::NAV_FAILED:
      if (facts.attempts_exhausted) {
        return make_transition(TransitionId::T07, OrderState::FAILED);
      }
      // T06：状态不变，进入"等待重试"，退避定时器由 Orchestrator 启动
      return make_transition(TransitionId::T06, OrderState::TO_SOURCE);
    case TransitionEvent::NAV_CANCELED:
      // T30：内核没有发起取消（M1 中内核只在 T08 发起，那时订单已是 CANCELING），不看剩余尝试次数，
      // 直接转人工核验：取消可能是有人有意介入，自动重发会与之冲突
      return make_transition(TransitionId::T30, OrderState::NEEDS_RECONCILIATION);
    case TransitionEvent::CANCEL_REQUESTED:
      if (facts.has_active_nav) {
        return make_transition(TransitionId::T08, OrderState::CANCELING);
      }
      // 等待重试期间没有进行中的导航，可以直接取消
      return make_transition(TransitionId::T25, OrderState::CANCELED);
    case TransitionEvent::RESOLVE_REQUESTED:
      return reject_resolve_not_awaiting();
    case TransitionEvent::SUBMIT_NEW_REQUEST:
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
    case TransitionEvent::SCHEDULE_POLL:
    case TransitionEvent::CANCEL_TIMEOUT:  // 导航硬超时后的取消超时（T27）从 M4 起支持
    case TransitionEvent::STATION_SUCCEEDED:
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
    case TransitionEvent::STATION_FAULT:
      return make_illegal();
  }
  return make_illegal();
}

// LOADING（T10–T13、T23）。
TransitionResult decide_loading(TransitionEvent event, const TransitionFacts & facts)
{
  switch (event) {
    case TransitionEvent::STATION_SUCCEEDED:
      return make_transition(TransitionId::T10, OrderState::TO_DEST);
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
      if (facts.attempts_exhausted) {
        return make_transition(TransitionId::T12, OrderState::FAILED);
      }
      return make_transition(TransitionId::T11, OrderState::LOADING);
    case TransitionEvent::STATION_FAULT:
      // T13 的 FAULT 分支。"判定无法确定"和"装货硬超时"分支从 M4 起支持
      return make_transition(TransitionId::T13, OrderState::NEEDS_RECONCILIATION);
    case TransitionEvent::CANCEL_REQUESTED:
      return make_rejected(TransitionId::T23, RejectReason::CANCEL_NOT_ALLOWED_IN_STATE);
    case TransitionEvent::RESOLVE_REQUESTED:
      return reject_resolve_not_awaiting();
    case TransitionEvent::SUBMIT_NEW_REQUEST:
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
    case TransitionEvent::SCHEDULE_POLL:
    case TransitionEvent::CANCEL_TIMEOUT:
    case TransitionEvent::NAV_SUCCEEDED:
    case TransitionEvent::NAV_FAILED:
    case TransitionEvent::NAV_CANCELED:
      return make_illegal();
  }
  return make_illegal();
}

// TO_DEST（T14–T16、T23、T31）。
TransitionResult decide_to_dest(TransitionEvent event, const TransitionFacts & facts)
{
  switch (event) {
    case TransitionEvent::NAV_SUCCEEDED:
      return make_transition(TransitionId::T14, OrderState::UNLOADING);
    case TransitionEvent::NAV_FAILED:
      if (facts.attempts_exhausted) {
        // T16：货在车上，不能直接失败，转人工核验
        return make_transition(TransitionId::T16, OrderState::NEEDS_RECONCILIATION);
      }
      return make_transition(TransitionId::T15, OrderState::TO_DEST);
    case TransitionEvent::NAV_CANCELED:
      // T31：内核没有发起取消，理由同 T30；同样不看剩余尝试次数
      return make_transition(TransitionId::T31, OrderState::NEEDS_RECONCILIATION);
    case TransitionEvent::CANCEL_REQUESTED:
      return make_rejected(TransitionId::T23, RejectReason::CANCEL_NOT_ALLOWED_IN_STATE);
    case TransitionEvent::RESOLVE_REQUESTED:
      return reject_resolve_not_awaiting();
    case TransitionEvent::SUBMIT_NEW_REQUEST:
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
    case TransitionEvent::SCHEDULE_POLL:
    case TransitionEvent::CANCEL_TIMEOUT:  // 导航硬超时后的取消超时（T28）从 M4 起支持
    case TransitionEvent::STATION_SUCCEEDED:
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
    case TransitionEvent::STATION_FAULT:
      return make_illegal();
  }
  return make_illegal();
}

// UNLOADING（T17–T19、T23）。
TransitionResult decide_unloading(TransitionEvent event, const TransitionFacts & facts)
{
  switch (event) {
    case TransitionEvent::STATION_SUCCEEDED:
      return make_transition(TransitionId::T17, OrderState::COMPLETED);
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
      if (facts.attempts_exhausted) {
        // T19 的"用尽"分支：货在车上，不能直接失败
        return make_transition(TransitionId::T19, OrderState::NEEDS_RECONCILIATION);
      }
      return make_transition(TransitionId::T18, OrderState::UNLOADING);
    case TransitionEvent::STATION_FAULT:
      // T19 的 FAULT 分支。"判定无法确定"和"卸货硬超时"分支从 M4 起支持
      return make_transition(TransitionId::T19, OrderState::NEEDS_RECONCILIATION);
    case TransitionEvent::CANCEL_REQUESTED:
      return make_rejected(TransitionId::T23, RejectReason::CANCEL_NOT_ALLOWED_IN_STATE);
    case TransitionEvent::RESOLVE_REQUESTED:
      return reject_resolve_not_awaiting();
    case TransitionEvent::SUBMIT_NEW_REQUEST:
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
    case TransitionEvent::SCHEDULE_POLL:
    case TransitionEvent::CANCEL_TIMEOUT:
    case TransitionEvent::NAV_SUCCEEDED:
    case TransitionEvent::NAV_FAILED:
    case TransitionEvent::NAV_CANCELED:
      return make_illegal();
  }
  return make_illegal();
}

// CANCELING（T09、T24、T29）。
TransitionResult decide_canceling(TransitionEvent event)
{
  switch (event) {
    case TransitionEvent::NAV_SUCCEEDED:
    case TransitionEvent::NAV_FAILED:
    case TransitionEvent::NAV_CANCELED:
      // T09：成功、失败、已取消三种结果都说明导航已经结束
      return make_transition(TransitionId::T09, OrderState::CANCELED);
    case TransitionEvent::CANCEL_TIMEOUT:
      return make_transition(TransitionId::T24, OrderState::CANCELED);
    case TransitionEvent::CANCEL_REQUESTED:
      // T29：重复的取消请求不产生新动作
      return make_no_change(TransitionId::T29);
    case TransitionEvent::RESOLVE_REQUESTED:
      return reject_resolve_not_awaiting();
    case TransitionEvent::SUBMIT_NEW_REQUEST:
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
    case TransitionEvent::SCHEDULE_POLL:
    case TransitionEvent::STATION_SUCCEEDED:
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
    case TransitionEvent::STATION_FAULT:
      return make_illegal();
  }
  return make_illegal();
}

// 货物位置是不是已定义的枚举值（UNKNOWN 是）。从整数强转而来的未定义值返回 false。
bool is_defined_cargo_location(CargoLocation location)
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

// 人工核验请求的判断（T20–T22、T26）。检查顺序见 04 第 3.5 节：操作号一致 → 设备已停止 →
// 已说明货物位置 → 按货物位置、abort 和取货站持有情况判断；多项不满足时返回第一个拒绝原因。
TransitionResult decide_resolve(const TransitionFacts & facts)
{
  // 未定义的内核枚举值属于防御性错误，不同于合法的 UNKNOWN。放在业务条件之前：
  // 否则操作号不一致时会被当成一次普通的业务拒绝，掩盖调用方的错误
  if (!is_defined_cargo_location(facts.cargo_location)) {
    return make_illegal();
  }
  // T26：请求针对的不是这一次核验，其中的陈述（设备已停止、货物位置）不能证明当前的现场，
  // 所以排在其他业务条件之前。T20–T22 都以操作号一致为前提
  if (!facts.resolve_targets_active_op) {
    return make_rejected(TransitionId::T26, RejectReason::ACTIVE_OP_MISMATCH);
  }
  // T26：未确认设备已停止时一律拒绝，不论货物位置是什么（包括 UNKNOWN）。
  // 原因：设备可能只是暂时失联，旧动作还在执行，此时凭货物位置恢复订单可能重复装货。
  if (!facts.device_stopped) {
    return make_rejected(TransitionId::T26, RejectReason::DEVICE_NOT_STOPPED);
  }

  switch (facts.cargo_location) {
    case CargoLocation::SOURCE:
      if (facts.abort) {
        return make_transition(TransitionId::T20, OrderState::FAILED);
      }
      if (facts.holds_source_station) {
        return make_transition(TransitionId::T20, OrderState::TO_SOURCE);
      }
      // T26：操作员称货在取货站且不放弃，但本订单当前已不持有取货站（在 T10 或 T21 释放），
      // 不能再回到 TO_SOURCE。这是 04 第 3.5 节规定的唯一一种“陈述与记录矛盾”
      return make_rejected(TransitionId::T26, RejectReason::CARGO_CONFLICTS_WITH_RECORD);
    case CargoLocation::AMR:
      // T26（Q23）：abort 只对货在取货站有效。忽略它会让订单继续导航，与操作员的意图不一致
      if (facts.abort) {
        return make_rejected(TransitionId::T26, RejectReason::ABORT_NOT_AT_SOURCE);
      }
      return make_transition(TransitionId::T21, OrderState::TO_DEST);
    case CargoLocation::DEST:
      // T26（Q23）：同上，忽略 abort 会让订单被完成
      if (facts.abort) {
        return make_rejected(TransitionId::T26, RejectReason::ABORT_NOT_AT_SOURCE);
      }
      return make_transition(TransitionId::T22, OrderState::COMPLETED);
    case CargoLocation::UNKNOWN:
      // T26（Q23）：说不清货在哪就无法选择 T20–T22，订单保持人工核验。
      // 不看 abort：UNKNOWN 加 abort 的原因也是"未说明货物位置"（04 第 3.5 节的检查顺序）
      return make_rejected(TransitionId::T26, RejectReason::CARGO_LOCATION_UNSPECIFIED);
  }
  // 未定义的枚举值已在开头返回，这里只为让函数的每条路径都有返回值
  return make_illegal();
}

// NEEDS_RECONCILIATION（T20–T23、T26）。
TransitionResult decide_needs_reconciliation(TransitionEvent event, const TransitionFacts & facts)
{
  switch (event) {
    case TransitionEvent::RESOLVE_REQUESTED:
      return decide_resolve(facts);
    case TransitionEvent::CANCEL_REQUESTED:
      return make_rejected(TransitionId::T23, RejectReason::CANCEL_NOT_ALLOWED_IN_STATE);
    case TransitionEvent::SUBMIT_NEW_REQUEST:
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
    case TransitionEvent::SCHEDULE_POLL:
    case TransitionEvent::CANCEL_TIMEOUT:
    case TransitionEvent::NAV_SUCCEEDED:
    case TransitionEvent::NAV_FAILED:
    case TransitionEvent::NAV_CANCELED:
    case TransitionEvent::STATION_SUCCEEDED:
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
    case TransitionEvent::STATION_FAULT:
      return make_illegal();
  }
  return make_illegal();
}

// 终态订单（COMPLETED、FAILED、CANCELED）：对取消或核验请求不改变状态，
// 返回"订单已结束"（04 第 3.3 节表后一句）。其他事件按 E5 只记录，由 Orchestrator 在调用前处理，
// 走到这里说明调用方没有过滤，返回 ILLEGAL。
TransitionResult decide_ended(TransitionEvent event)
{
  switch (event) {
    case TransitionEvent::CANCEL_REQUESTED:
    case TransitionEvent::RESOLVE_REQUESTED:
      return make_rejected(TransitionId::NONE, RejectReason::ORDER_ALREADY_ENDED);
    case TransitionEvent::SUBMIT_NEW_REQUEST:
    case TransitionEvent::SUBMIT_REPEATED_REQUEST:
    case TransitionEvent::SCHEDULE_POLL:
    case TransitionEvent::CANCEL_TIMEOUT:
    case TransitionEvent::NAV_SUCCEEDED:
    case TransitionEvent::NAV_FAILED:
    case TransitionEvent::NAV_CANCELED:
    case TransitionEvent::STATION_SUCCEEDED:
    case TransitionEvent::STATION_REJECTED_OR_FAILED:
    case TransitionEvent::STATION_FAULT:
      return make_illegal();
  }
  return make_illegal();
}

}  // namespace

TransitionResult decide_transition(
  std::optional<OrderState> current_state,
  TransitionEvent event,
  const TransitionFacts & facts)
{
  if (!current_state.has_value()) {
    return decide_without_order(event);
  }

  switch (*current_state) {
    case OrderState::QUEUED:
      return decide_queued(event, facts);
    case OrderState::TO_SOURCE:
      return decide_to_source(event, facts);
    case OrderState::LOADING:
      return decide_loading(event, facts);
    case OrderState::TO_DEST:
      return decide_to_dest(event, facts);
    case OrderState::UNLOADING:
      return decide_unloading(event, facts);
    case OrderState::CANCELING:
      return decide_canceling(event);
    case OrderState::NEEDS_RECONCILIATION:
      return decide_needs_reconciliation(event, facts);
    case OrderState::COMPLETED:
    case OrderState::FAILED:
    case OrderState::CANCELED:
      return decide_ended(event);
  }
  return make_illegal();
}

}  // namespace core
}  // namespace wcs
