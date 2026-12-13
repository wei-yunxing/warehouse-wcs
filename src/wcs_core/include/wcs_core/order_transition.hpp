// 订单状态转移的判断（04 第 3.3 节转移表）。
//
// 这里只回答一个问题："订单在某个状态，收到某个事件，在某些条件下，下一步是什么"。
// 判断是纯函数：不修改订单或操作，不读时钟，不依赖 ROS（ADR-01）。
// 转移表"动作"列（释放资源、下发命令、尝试次数、定时器、报警等）不在这里做，
// 由 Orchestrator 按返回的 T 编号执行。

#ifndef WCS_CORE__ORDER_TRANSITION_HPP_
#define WCS_CORE__ORDER_TRANSITION_HPP_

#include <optional>

#include "wcs_core/enums.hpp"

namespace wcs
{
namespace core
{

/// 转移表的编号（04 第 3.3 节）。NONE 表示没有对应编号的情形。
/// T27、T28 属于 M4，这里不定义。
enum class TransitionId
{
  NONE,
  T01, T02, T03, T04, T05, T06, T07, T08, T09, T10,
  T11, T12, T13, T14, T15, T16, T17, T18, T19, T20,
  T21, T22, T23, T24, T25, T26, T29, T30, T31
};

/// 触发转移的事件种类。
/// 它是外壳事件（events.hpp）经过 Orchestrator 的受理和有效性检查（A、E 规则）之后的归类。
/// 没有硬超时、"判定无法确定"这类 M4 才有的事件。
enum class TransitionEvent
{
  SUBMIT_NEW_REQUEST,          // 提交订单：满足 A1–A4，且请求号未出现过（T01）
  SUBMIT_REPEATED_REQUEST,     // 提交订单：请求号已存在，且参数完全相同（T02）
  SCHEDULE_POLL,               // 调度轮询（T03）
  CANCEL_REQUESTED,            // 取消订单
  CANCEL_TIMEOUT,              // 取消超时（T24）
  RESOLVE_REQUESTED,           // 人工核验，陈述见 TransitionFacts
  NAV_SUCCEEDED,               // 当前导航操作成功
  NAV_FAILED,                  // 当前导航操作失败
  NAV_CANCELED,                // 当前导航操作已取消
  STATION_SUCCEEDED,           // 当前装卸操作成功
  STATION_REJECTED_OR_FAILED,  // 当前装卸操作被拒或失败（两者在转移表中处理相同）
  STATION_FAULT                // 当前装卸操作返回 FAULT
};

/// 转移表"条件"列中的条件。这些条件由调用方（Orchestrator）根据订单、操作和资源算出来，
/// 这里只负责根据它们做判断。与某一行无关的字段会被忽略。
struct TransitionFacts
{
  bool can_dispatch = false;          // T03：AMR 可用、两个站空闲、且轮到该订单
  bool attempts_exhausted = false;    // 本轮同一操作类型的尝试次数已用尽
  bool has_active_nav = false;        // T08、T25：是否有处于 ISSUED 的导航操作
  bool holds_source_station = false;  // T20、T26：订单是否仍持有取货站
  // T20–T22、T26：核验请求的操作号是否就是订单当前操作号（04 第 3.5 节）。只在 NEEDS_RECONCILIATION
  // 收到 RESOLVE_REQUESTED 时使用，其他状态和事件忽略它（取消仍按 T23）。
  // 默认 false：调用方忘记设置时核验一律被拒绝，出错方向是安全的
  bool resolve_targets_active_op = false;
  // 以下三项是人工核验请求中操作员的陈述（04 第 3.5 节）
  CargoLocation cargo_location = CargoLocation::UNKNOWN;
  bool device_stopped = false;
  bool abort = false;
};

/// 判断结果的种类。
enum class TransitionKind
{
  TRANSITION,  // 按转移表转移，next_state 有值；等待重试时 next_state 等于当前状态
  NO_CHANGE,   // 被接受但状态不变（T02、T29，以及调度时条件不满足）
  REJECTED,    // 被拒绝，状态不变，原因见 reject_reason
  ILLEGAL      // 转移表中没有这一行：返回错误，调用方记录并报警，不得静默丢弃
};

/// 被拒绝的原因。
enum class RejectReason
{
  NONE,
  ORDER_ALREADY_ENDED,          // 终态订单收到取消或核验（04 第 3.3 节表后一句）
  NOT_AWAITING_RECONCILIATION,  // 非终态、非人工核验状态的订单收到核验（04 第 3.5 节）
  CANCEL_NOT_ALLOWED_IN_STATE,  // T23：当前订单状态不允许取消
  DEVICE_NOT_STOPPED,           // T26：未确认设备已停止
  CARGO_LOCATION_UNSPECIFIED,   // T26：未说明货物位置（Q23）
  ABORT_NOT_AT_SOURCE,          // T26：货不在取货站却带 abort（Q23）
  CARGO_CONFLICTS_WITH_RECORD,  // T26：陈述与记录矛盾
  ACTIVE_OP_MISMATCH            // T26：请求的操作号不是订单当前操作号
};

/// 判断结果。
struct TransitionResult
{
  TransitionId id = TransitionId::NONE;
  TransitionKind kind = TransitionKind::ILLEGAL;
  std::optional<OrderState> next_state;  // 仅 TRANSITION 时有值
  RejectReason reject_reason = RejectReason::NONE;
};

/// 根据转移表判断订单的下一步。不修改任何状态。
/// @param current_state 订单当前状态；为空表示"无"订单（T01、T02）
/// @param event         事件种类
/// @param facts         转移条件，见 TransitionFacts
/// @return 判断结果。表中没有对应行时 kind 为 ILLEGAL（包括枚举值非法的情形），不抛异常
TransitionResult decide_transition(
  std::optional<OrderState> current_state,
  TransitionEvent event,
  const TransitionFacts & facts);

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__ORDER_TRANSITION_HPP_
