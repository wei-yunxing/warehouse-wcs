// 订单状态转移判断的测试（04 第 3.3 节）。
//
// 表驱动：每个测试写出一行数据（当前状态、事件、条件、期望结果），交给同一个 check 函数比对。
// 测试名带 T 编号，tools/check_transition_coverage.py 靠它比对转移表与测试（07 第 2 节）。
// 不对应 T 编号的测试，名字里不写 T 编号，避免被误算成覆盖。

#include <gtest/gtest.h>

#include <array>
#include <optional>

#include "wcs_core/order_transition.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace
{

// ---- 期望结果的写法 ----

struct Expected
{
  TransitionId id = TransitionId::NONE;
  TransitionKind kind = TransitionKind::ILLEGAL;
  std::optional<OrderState> next_state;
  RejectReason reject_reason = RejectReason::NONE;
};

Expected moves_to(TransitionId id, OrderState next_state)
{
  Expected expected;
  expected.id = id;
  expected.kind = TransitionKind::TRANSITION;
  expected.next_state = next_state;
  return expected;
}

Expected no_change(TransitionId id)
{
  Expected expected;
  expected.id = id;
  expected.kind = TransitionKind::NO_CHANGE;
  return expected;
}

Expected rejected(TransitionId id, RejectReason reason)
{
  Expected expected;
  expected.id = id;
  expected.kind = TransitionKind::REJECTED;
  expected.reject_reason = reason;
  return expected;
}

Expected illegal()
{
  return Expected{};
}

// ---- 条件的写法 ----

TransitionFacts dispatch_facts(bool can_dispatch)
{
  TransitionFacts facts;
  facts.can_dispatch = can_dispatch;
  return facts;
}

TransitionFacts exhausted_facts(bool attempts_exhausted)
{
  TransitionFacts facts;
  facts.attempts_exhausted = attempts_exhausted;
  return facts;
}

TransitionFacts nav_facts(bool has_active_nav)
{
  TransitionFacts facts;
  facts.has_active_nav = has_active_nav;
  return facts;
}

// 核验请求的条件，请求的操作号就是订单当前操作号：T20–T22 和 T26 的其他原因都以它为前提。
TransitionFacts resolve_facts(
  CargoLocation cargo_location, bool device_stopped, bool holds_source_station, bool abort)
{
  TransitionFacts facts;
  facts.resolve_targets_active_op = true;
  facts.cargo_location = cargo_location;
  facts.device_stopped = device_stopped;
  facts.holds_source_station = holds_source_station;
  facts.abort = abort;
  return facts;
}

// 同上，但请求的操作号不是订单当前操作号。不写这一项，同时验证它默认就是 false。
TransitionFacts mismatched_resolve_facts(
  CargoLocation cargo_location, bool device_stopped, bool holds_source_station, bool abort)
{
  TransitionFacts facts;
  facts.cargo_location = cargo_location;
  facts.device_stopped = device_stopped;
  facts.holds_source_station = holds_source_station;
  facts.abort = abort;
  return facts;
}

// ---- 一行数据与检查函数 ----

// 一行数据 = 当前状态、事件、条件、期望结果；所有测试都交给这个函数比对。
// 不用花括号列表传一行数据，因为 ament_cppcheck 使用的 cppcheck 2.7 解析不了它。
void check(
  std::optional<OrderState> state,
  TransitionEvent event,
  const TransitionFacts & facts,
  const Expected & expected)
{
  const TransitionResult result = decide_transition(state, event, facts);
  EXPECT_EQ(result.id, expected.id);
  EXPECT_EQ(result.kind, expected.kind);
  EXPECT_EQ(result.next_state, expected.next_state);
  EXPECT_EQ(result.reject_reason, expected.reject_reason);
}

const std::array<TransitionEvent, 12> ALL_EVENTS = {
  TransitionEvent::SUBMIT_NEW_REQUEST,
  TransitionEvent::SUBMIT_REPEATED_REQUEST,
  TransitionEvent::SCHEDULE_POLL,
  TransitionEvent::CANCEL_REQUESTED,
  TransitionEvent::CANCEL_TIMEOUT,
  TransitionEvent::RESOLVE_REQUESTED,
  TransitionEvent::NAV_SUCCEEDED,
  TransitionEvent::NAV_FAILED,
  TransitionEvent::NAV_CANCELED,
  TransitionEvent::STATION_SUCCEEDED,
  TransitionEvent::STATION_REJECTED_OR_FAILED,
  TransitionEvent::STATION_FAULT
};

const std::array<OrderState, 10> ALL_STATES = {
  OrderState::QUEUED,
  OrderState::TO_SOURCE,
  OrderState::LOADING,
  OrderState::TO_DEST,
  OrderState::UNLOADING,
  OrderState::CANCELING,
  OrderState::NEEDS_RECONCILIATION,
  OrderState::COMPLETED,
  OrderState::FAILED,
  OrderState::CANCELED
};

}  // namespace

// ==== 提交与排队：T01–T04 ====

TEST(OrderTransition, T01_SubmitNewRequest_Queued)
{
  check(
    std::nullopt, TransitionEvent::SUBMIT_NEW_REQUEST, TransitionFacts{},
    moves_to(TransitionId::T01, OrderState::QUEUED));
}

TEST(OrderTransition, T02_SubmitRepeatedRequest_NoChange)
{
  check(
    std::nullopt, TransitionEvent::SUBMIT_REPEATED_REQUEST, TransitionFacts{},
    no_change(TransitionId::T02));
}

TEST(OrderTransition, T03_PollWhenCanDispatch_ToSource)
{
  check(
    OrderState::QUEUED, TransitionEvent::SCHEDULE_POLL, dispatch_facts(true),
    moves_to(TransitionId::T03, OrderState::TO_SOURCE));
}

TEST(OrderTransition, T03_PollWhenCannotDispatch_StaysQueuedWithoutId)
{
  check(
    OrderState::QUEUED, TransitionEvent::SCHEDULE_POLL, dispatch_facts(false),
    no_change(TransitionId::NONE));
}

TEST(OrderTransition, T04_CancelQueued_Canceled)
{
  check(
    OrderState::QUEUED, TransitionEvent::CANCEL_REQUESTED, TransitionFacts{},
    moves_to(TransitionId::T04, OrderState::CANCELED));
}

// ==== 去取货站：T05–T09、T24、T25、T29 ====

TEST(OrderTransition, T05_ToSourceNavSucceeded_Loading)
{
  check(
    OrderState::TO_SOURCE, TransitionEvent::NAV_SUCCEEDED, TransitionFacts{},
    moves_to(TransitionId::T05, OrderState::LOADING));
}

TEST(OrderTransition, T06_ToSourceNavFailedAttemptsLeft_WaitsToRetry)
{
  check(
    OrderState::TO_SOURCE, TransitionEvent::NAV_FAILED, exhausted_facts(false),
    moves_to(TransitionId::T06, OrderState::TO_SOURCE));
}

TEST(OrderTransition, T07_ToSourceNavFailedAttemptsExhausted_Failed)
{
  check(
    OrderState::TO_SOURCE, TransitionEvent::NAV_FAILED, exhausted_facts(true),
    moves_to(TransitionId::T07, OrderState::FAILED));
}

TEST(OrderTransition, T08_CancelToSourceWithActiveNav_Canceling)
{
  check(
    OrderState::TO_SOURCE, TransitionEvent::CANCEL_REQUESTED, nav_facts(true),
    moves_to(TransitionId::T08, OrderState::CANCELING));
}

TEST(OrderTransition, T09_CancelingNavSucceeded_Canceled)
{
  check(
    OrderState::CANCELING, TransitionEvent::NAV_SUCCEEDED, TransitionFacts{},
    moves_to(TransitionId::T09, OrderState::CANCELED));
}

TEST(OrderTransition, T09_CancelingNavFailed_Canceled)
{
  check(
    OrderState::CANCELING, TransitionEvent::NAV_FAILED, TransitionFacts{},
    moves_to(TransitionId::T09, OrderState::CANCELED));
}

TEST(OrderTransition, T09_CancelingNavCanceled_Canceled)
{
  check(
    OrderState::CANCELING, TransitionEvent::NAV_CANCELED, TransitionFacts{},
    moves_to(TransitionId::T09, OrderState::CANCELED));
}

TEST(OrderTransition, T24_CancelingCancelTimeout_Canceled)
{
  check(
    OrderState::CANCELING, TransitionEvent::CANCEL_TIMEOUT, TransitionFacts{},
    moves_to(TransitionId::T24, OrderState::CANCELED));
}

TEST(OrderTransition, T25_CancelToSourceWaitingRetry_Canceled)
{
  check(
    OrderState::TO_SOURCE, TransitionEvent::CANCEL_REQUESTED, nav_facts(false),
    moves_to(TransitionId::T25, OrderState::CANCELED));
}

TEST(OrderTransition, T29_CancelWhileCanceling_NoChange)
{
  check(
    OrderState::CANCELING, TransitionEvent::CANCEL_REQUESTED, TransitionFacts{},
    no_change(TransitionId::T29));
}

// ==== 装货：T10–T13 ====

TEST(OrderTransition, T10_LoadingStationSucceeded_ToDest)
{
  check(
    OrderState::LOADING, TransitionEvent::STATION_SUCCEEDED, TransitionFacts{},
    moves_to(TransitionId::T10, OrderState::TO_DEST));
}

TEST(OrderTransition, T11_LoadingRejectedOrFailedAttemptsLeft_WaitsToRetry)
{
  check(
    OrderState::LOADING, TransitionEvent::STATION_REJECTED_OR_FAILED, exhausted_facts(false),
    moves_to(TransitionId::T11, OrderState::LOADING));
}

TEST(OrderTransition, T12_LoadingRejectedOrFailedAttemptsExhausted_Failed)
{
  check(
    OrderState::LOADING, TransitionEvent::STATION_REJECTED_OR_FAILED, exhausted_facts(true),
    moves_to(TransitionId::T12, OrderState::FAILED));
}

TEST(OrderTransition, T13_LoadingFault_NeedsReconciliation)
{
  check(
    OrderState::LOADING, TransitionEvent::STATION_FAULT, TransitionFacts{},
    moves_to(TransitionId::T13, OrderState::NEEDS_RECONCILIATION));
}

// ==== 去放货站与卸货：T14–T19 ====

TEST(OrderTransition, T14_ToDestNavSucceeded_Unloading)
{
  check(
    OrderState::TO_DEST, TransitionEvent::NAV_SUCCEEDED, TransitionFacts{},
    moves_to(TransitionId::T14, OrderState::UNLOADING));
}

TEST(OrderTransition, T15_ToDestNavFailedAttemptsLeft_WaitsToRetry)
{
  check(
    OrderState::TO_DEST, TransitionEvent::NAV_FAILED, exhausted_facts(false),
    moves_to(TransitionId::T15, OrderState::TO_DEST));
}

TEST(OrderTransition, T16_ToDestNavFailedAttemptsExhausted_NeedsReconciliation)
{
  check(
    OrderState::TO_DEST, TransitionEvent::NAV_FAILED, exhausted_facts(true),
    moves_to(TransitionId::T16, OrderState::NEEDS_RECONCILIATION));
}

TEST(OrderTransition, T17_UnloadingStationSucceeded_Completed)
{
  check(
    OrderState::UNLOADING, TransitionEvent::STATION_SUCCEEDED, TransitionFacts{},
    moves_to(TransitionId::T17, OrderState::COMPLETED));
}

TEST(OrderTransition, T18_UnloadingRejectedOrFailedAttemptsLeft_WaitsToRetry)
{
  check(
    OrderState::UNLOADING, TransitionEvent::STATION_REJECTED_OR_FAILED, exhausted_facts(false),
    moves_to(TransitionId::T18, OrderState::UNLOADING));
}

TEST(OrderTransition, T19_UnloadingRejectedOrFailedAttemptsExhausted_NeedsReconciliation)
{
  check(
    OrderState::UNLOADING, TransitionEvent::STATION_REJECTED_OR_FAILED, exhausted_facts(true),
    moves_to(TransitionId::T19, OrderState::NEEDS_RECONCILIATION));
}

TEST(OrderTransition, T19_UnloadingFault_NeedsReconciliation)
{
  check(
    OrderState::UNLOADING, TransitionEvent::STATION_FAULT, TransitionFacts{},
    moves_to(TransitionId::T19, OrderState::NEEDS_RECONCILIATION));
}

// ==== 人工核验：T20–T22、T26 ====

TEST(OrderTransition, T20_ResolveCargoAtSourceHoldingSource_ToSource)
{
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::SOURCE, true, true, false),
    moves_to(TransitionId::T20, OrderState::TO_SOURCE));
}

TEST(OrderTransition, T20_ResolveCargoAtSourceWithAbort_Failed)
{
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::SOURCE, true, true, true),
    moves_to(TransitionId::T20, OrderState::FAILED));
}

TEST(OrderTransition, T20_ResolveCargoAtSourceWithAbortNotHoldingSource_Failed)
{
  // 带 abort 时不要求仍持有取货站（T20 条件是"操作号一致，且（持有取货站或带 abort）"）
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::SOURCE, true, false, true),
    moves_to(TransitionId::T20, OrderState::FAILED));
}

TEST(OrderTransition, T21_ResolveCargoOnAmr_ToDest)
{
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::AMR, true, false, false),
    moves_to(TransitionId::T21, OrderState::TO_DEST));
}

TEST(OrderTransition, T22_ResolveCargoAtDest_Completed)
{
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::DEST, true, false, false),
    moves_to(TransitionId::T22, OrderState::COMPLETED));
}

TEST(OrderTransition, T26_ResolveCargoOnAmrWithAbort_Rejected)
{
  // abort 只对货在取货站有效（Q23）。货在 AMR 时带 abort 拒绝，订单保持人工核验
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::AMR, true, false, true),
    rejected(TransitionId::T26, RejectReason::ABORT_NOT_AT_SOURCE));
}

TEST(OrderTransition, T26_ResolveCargoAtDestWithAbort_Rejected)
{
  // 同上（Q23）
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::DEST, true, false, true),
    rejected(TransitionId::T26, RejectReason::ABORT_NOT_AT_SOURCE));
}

TEST(OrderTransition, T26_ResolveUnknownCargoLocation_Rejected)
{
  // 未说明货物位置（Q23）。不带 abort、带 abort 两种都是同一个原因：
  // 位置检查排在 abort 检查之前（04 第 3.5 节的检查顺序）
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::UNKNOWN, true, true, false),
    rejected(TransitionId::T26, RejectReason::CARGO_LOCATION_UNSPECIFIED));
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::UNKNOWN, true, true, true),
    rejected(TransitionId::T26, RejectReason::CARGO_LOCATION_UNSPECIFIED));
}

TEST(OrderTransition, T26_ResolveDeviceNotStopped_RejectedForAnyCargoLocation)
{
  // 操作号一致之后先检查 device_stopped：未确认停止时，不论货物位置是什么（包括 UNKNOWN），
  // 也不论是否带 abort，一律拒绝，原因都是"设备未停止"
  const std::array<CargoLocation, 4> locations = {
    CargoLocation::SOURCE, CargoLocation::AMR, CargoLocation::DEST, CargoLocation::UNKNOWN
  };
  for (const CargoLocation location : locations) {
    for (const bool abort : {false, true}) {
      check(
        OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
        resolve_facts(location, false, true, abort),
        rejected(TransitionId::T26, RejectReason::DEVICE_NOT_STOPPED));
    }
  }
}

TEST(OrderTransition, T26_ResolveCargoAtSourceButSourceReleased_RejectedAsConflict)
{
  // 订单当前已不持有取货站，操作员却说货在取货站且不带 abort
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::SOURCE, true, false, false),
    rejected(TransitionId::T26, RejectReason::CARGO_CONFLICTS_WITH_RECORD));
}

TEST(OrderTransition, T26_ResolveOpMismatchWithUnknownCargo_RejectedAsMismatch)
{
  // UNKNOWN 是合法取值：操作号不一致排在"未说明货物位置"之前（04 第 3.5 节的检查顺序）
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    mismatched_resolve_facts(CargoLocation::UNKNOWN, true, true, false),
    rejected(TransitionId::T26, RejectReason::ACTIVE_OP_MISMATCH));
}

TEST(OrderTransition, T20T26_SameStatement_OnlyOpMatchDecides)
{
  // 同一组陈述（货在取货站、设备已停止、已不持有取货站、带 abort），只有操作号是否一致不同
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(CargoLocation::SOURCE, true, false, true),
    moves_to(TransitionId::T20, OrderState::FAILED));
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    mismatched_resolve_facts(CargoLocation::SOURCE, true, false, true),
    rejected(TransitionId::T26, RejectReason::ACTIVE_OP_MISMATCH));
}

TEST(OrderTransition, T26_ResolveOpMismatchWithOtherFailures_RejectedAsMismatch)
{
  // 操作号不一致是第一项业务条件：与其他拒绝原因同时出现时，返回的都是它
  const std::array<TransitionFacts, 4> cases = {
    mismatched_resolve_facts(CargoLocation::SOURCE, false, true, false),   // 设备未停止
    mismatched_resolve_facts(CargoLocation::UNKNOWN, true, true, false),   // 位置未说明
    mismatched_resolve_facts(CargoLocation::AMR, true, true, true),        // abort 不合法
    mismatched_resolve_facts(CargoLocation::UNKNOWN, false, false, true)   // 三项都不满足
  };
  for (const TransitionFacts & facts : cases) {
    check(
      OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED, facts,
      rejected(TransitionId::T26, RejectReason::ACTIVE_OP_MISMATCH));
  }
}

// ==== 非内核发起的导航取消：T30、T31 ====

TEST(OrderTransition, T30_ToSourceNavCanceled_NeedsReconciliation)
{
  // 与导航失败（T06、T07）不同，不看剩余尝试次数：还有次数、已用尽，结果相同
  for (const bool is_exhausted : {false, true}) {
    check(
      OrderState::TO_SOURCE, TransitionEvent::NAV_CANCELED, exhausted_facts(is_exhausted),
      moves_to(TransitionId::T30, OrderState::NEEDS_RECONCILIATION));
  }
}

TEST(OrderTransition, T31_ToDestNavCanceled_NeedsReconciliation)
{
  // 与导航失败（T15、T16）不同，不看剩余尝试次数
  for (const bool is_exhausted : {false, true}) {
    check(
      OrderState::TO_DEST, TransitionEvent::NAV_CANCELED, exhausted_facts(is_exhausted),
      moves_to(TransitionId::T31, OrderState::NEEDS_RECONCILIATION));
  }
}

// ==== 取消被拒：T23 ====

TEST(OrderTransition, T23_CancelLoading_Rejected)
{
  check(
    OrderState::LOADING, TransitionEvent::CANCEL_REQUESTED, TransitionFacts{},
    rejected(TransitionId::T23, RejectReason::CANCEL_NOT_ALLOWED_IN_STATE));
}

TEST(OrderTransition, T23_CancelToDest_Rejected)
{
  check(
    OrderState::TO_DEST, TransitionEvent::CANCEL_REQUESTED, TransitionFacts{},
    rejected(TransitionId::T23, RejectReason::CANCEL_NOT_ALLOWED_IN_STATE));
}

TEST(OrderTransition, T23_CancelUnloading_Rejected)
{
  check(
    OrderState::UNLOADING, TransitionEvent::CANCEL_REQUESTED, TransitionFacts{},
    rejected(TransitionId::T23, RejectReason::CANCEL_NOT_ALLOWED_IN_STATE));
}

TEST(OrderTransition, T23_CancelNeedsReconciliation_Rejected)
{
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::CANCEL_REQUESTED, TransitionFacts{},
    rejected(TransitionId::T23, RejectReason::CANCEL_NOT_ALLOWED_IN_STATE));
}

TEST(OrderTransition, T23_CancelNeedsReconciliationOpMismatch_RejectedAsT23)
{
  // 操作号只约束核验请求：取消不带操作号，仍按 T23 拒绝，不会变成 T26
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::CANCEL_REQUESTED,
    mismatched_resolve_facts(CargoLocation::SOURCE, true, true, false),
    rejected(TransitionId::T23, RejectReason::CANCEL_NOT_ALLOWED_IN_STATE));
}

// ==== 没有 T 编号的拒绝与非法组合 ====

TEST(OrderTransitionBoundary, ResolveOnNonReconciliationOrder_Rejected)
{
  // 人工核验只对 NEEDS_RECONCILIATION 有效，其他非终态订单一律拒绝（04 第 3.5 节）
  const std::array<OrderState, 6> states = {
    OrderState::QUEUED, OrderState::TO_SOURCE, OrderState::LOADING,
    OrderState::TO_DEST, OrderState::UNLOADING, OrderState::CANCELING
  };
  for (const OrderState state : states) {
    check(
      state, TransitionEvent::RESOLVE_REQUESTED,
      resolve_facts(CargoLocation::AMR, true, true, false),
      rejected(TransitionId::NONE, RejectReason::NOT_AWAITING_RECONCILIATION));
  }
}

TEST(OrderTransitionBoundary, CancelOrResolveOnEndedOrder_RejectedAsEnded)
{
  const std::array<OrderState, 3> ended_states = {
    OrderState::COMPLETED, OrderState::FAILED, OrderState::CANCELED
  };
  for (const OrderState state : ended_states) {
    check(
      state, TransitionEvent::CANCEL_REQUESTED, TransitionFacts{},
      rejected(TransitionId::NONE, RejectReason::ORDER_ALREADY_ENDED));
    check(
      state, TransitionEvent::RESOLVE_REQUESTED,
      resolve_facts(CargoLocation::DEST, true, false, false),
      rejected(TransitionId::NONE, RejectReason::ORDER_ALREADY_ENDED));
  }
}

TEST(OrderTransitionBoundary, OtherEventsOnEndedOrder_Illegal)
{
  const std::array<OrderState, 3> ended_states = {
    OrderState::COMPLETED, OrderState::FAILED, OrderState::CANCELED
  };
  for (const OrderState state : ended_states) {
    for (const TransitionEvent event : ALL_EVENTS) {
      if (event == TransitionEvent::CANCEL_REQUESTED ||
        event == TransitionEvent::RESOLVE_REQUESTED)
      {
        continue;
      }
      check(state, event, TransitionFacts{}, illegal());
    }
  }
}

TEST(OrderTransitionBoundary, NoOrderWithEventsOtherThanSubmit_Illegal)
{
  for (const TransitionEvent event : ALL_EVENTS) {
    if (event == TransitionEvent::SUBMIT_NEW_REQUEST ||
      event == TransitionEvent::SUBMIT_REPEATED_REQUEST)
    {
      continue;
    }
    check(std::nullopt, event, TransitionFacts{}, illegal());
  }
}

TEST(OrderTransitionBoundary, SubmitOnExistingOrder_Illegal)
{
  for (const OrderState state : ALL_STATES) {
    check(state, TransitionEvent::SUBMIT_NEW_REQUEST, TransitionFacts{}, illegal());
    check(state, TransitionEvent::SUBMIT_REPEATED_REQUEST, TransitionFacts{}, illegal());
  }
}

TEST(OrderTransitionBoundary, NavResultInLoading_Illegal)
{
  check(OrderState::LOADING, TransitionEvent::NAV_SUCCEEDED, TransitionFacts{}, illegal());
}

TEST(OrderTransitionBoundary, StationResultInToSource_Illegal)
{
  check(OrderState::TO_SOURCE, TransitionEvent::STATION_SUCCEEDED, TransitionFacts{}, illegal());
}

TEST(OrderTransitionBoundary, PollOnNonQueuedOrder_Illegal)
{
  check(OrderState::TO_SOURCE, TransitionEvent::SCHEDULE_POLL, dispatch_facts(true), illegal());
}

TEST(OrderTransitionBoundary, NavCanceledWithoutNavInProgress_Illegal)
{
  // "已取消"只在正在导航的三种状态（TO_SOURCE、TO_DEST、CANCELING）有对应的行，
  // 其他状态的当前操作不是导航：按 ILLEGAL，调用方记录并报警
  const std::array<OrderState, 4> states = {
    OrderState::QUEUED, OrderState::LOADING, OrderState::UNLOADING,
    OrderState::NEEDS_RECONCILIATION
  };
  for (const OrderState state : states) {
    check(state, TransitionEvent::NAV_CANCELED, TransitionFacts{}, illegal());
  }
}

TEST(OrderTransitionBoundary, CancelTimeoutAfterNavHardTimeout_IllegalInM1)
{
  // 导航硬超时后的取消超时（04 第 3.3 节中 M4 才实现的两行）从 M4 起支持，M1 按 ILLEGAL
  check(OrderState::TO_SOURCE, TransitionEvent::CANCEL_TIMEOUT, TransitionFacts{}, illegal());
  check(OrderState::TO_DEST, TransitionEvent::CANCEL_TIMEOUT, TransitionFacts{}, illegal());
}

TEST(
  OrderTransitionBoundary,
  ResolveUnspecifiedOrAbortOnNonReconciliationOrEnded_KeepsOriginalReason)
{
  // Q23 新增的位置检查和 abort 检查只在 NEEDS_RECONCILIATION 内生效，
  // 不得覆盖"不在人工核验状态""订单已结束"这两个已有的拒绝原因（04 第 3.5 节检查顺序）
  const std::array<OrderState, 6> not_awaiting_states = {
    OrderState::QUEUED, OrderState::TO_SOURCE, OrderState::LOADING,
    OrderState::TO_DEST, OrderState::UNLOADING, OrderState::CANCELING
  };
  const std::array<OrderState, 3> ended_states = {
    OrderState::COMPLETED, OrderState::FAILED, OrderState::CANCELED
  };
  const std::array<CargoLocation, 3> locations = {
    CargoLocation::UNKNOWN, CargoLocation::AMR, CargoLocation::DEST
  };
  for (const CargoLocation location : locations) {
    for (const OrderState state : not_awaiting_states) {
      check(
        state, TransitionEvent::RESOLVE_REQUESTED, resolve_facts(location, true, true, true),
        rejected(TransitionId::NONE, RejectReason::NOT_AWAITING_RECONCILIATION));
    }
    for (const OrderState state : ended_states) {
      check(
        state, TransitionEvent::RESOLVE_REQUESTED, resolve_facts(location, true, true, true),
        rejected(TransitionId::NONE, RejectReason::ORDER_ALREADY_ENDED));
    }
  }
}

TEST(OrderTransitionBoundary, InvalidEnumValues_Illegal)
{
  // 非法枚举值（例如从整数强转而来）不崩溃，返回 ILLEGAL
  const OrderState bad_state = static_cast<OrderState>(99);
  const TransitionEvent bad_event = static_cast<TransitionEvent>(99);
  check(bad_state, TransitionEvent::NAV_SUCCEEDED, TransitionFacts{}, illegal());
  for (const OrderState state : ALL_STATES) {
    check(state, bad_event, TransitionFacts{}, illegal());
  }
  check(std::nullopt, bad_event, TransitionFacts{}, illegal());
  check(
    OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
    resolve_facts(static_cast<CargoLocation>(99), true, true, false), illegal());
}

TEST(OrderTransitionBoundary, InvalidCargoLocationBeforeOpMismatch_Illegal)
{
  // 货物位置是未定义的枚举值，操作号又不一致：先判为 ILLEGAL，不当成一次普通的业务拒绝；
  // 设备是否停止不影响这个结果
  for (const bool device_stopped : {false, true}) {
    check(
      OrderState::NEEDS_RECONCILIATION, TransitionEvent::RESOLVE_REQUESTED,
      mismatched_resolve_facts(static_cast<CargoLocation>(99), device_stopped, true, false),
      illegal());
  }
}

TEST(OrderTransitionBoundary, SameInputTwice_SameResult)
{
  // 纯函数：同样的输入，结果必然相同，调用不留下任何痕迹
  const TransitionFacts facts = exhausted_facts(true);
  const TransitionResult first =
    decide_transition(OrderState::LOADING, TransitionEvent::STATION_REJECTED_OR_FAILED, facts);
  const TransitionResult second =
    decide_transition(OrderState::LOADING, TransitionEvent::STATION_REJECTED_OR_FAILED, facts);
  EXPECT_EQ(first.id, second.id);
  EXPECT_EQ(first.kind, second.kind);
  EXPECT_EQ(first.next_state, second.next_state);
  EXPECT_EQ(first.reject_reason, second.reject_reason);
}
