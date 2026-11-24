// Orchestrator 的实现，见 orchestrator.hpp。
//
// 登记、查询、事件分派。
// 提交订单的受理（A3 -> A5 -> A1 -> A2 -> A4）、T01、T02。
// 设备上线、离线、就绪事件（V05、E6）。
// 调度轮询与 T03（严格先进先出）。
// 取消请求（T04、T08、T23、T25、T29、订单已结束、订单不存在）。
// 导航结果和装卸结果：过滤（E4 -> E5 -> E2 -> E1）与转移（T05–T19）。
// 定时器：编号解析、E3、退避到期后重发、取消超时（T24）。
// 解除车辆隔离（V04）。
// 核验请求：入口校验、订单不存在、订单已结束、不在人工核验状态、T26 的四种拒绝，
// 以及核验被接受（T20–T22）。
// Q26：调度轮询由 handle 在分派之后统一收尾，各事件处理函数不得单独调用。

#include "wcs_core/orchestrator.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/ids.hpp"
#include "wcs_core/order_transition.hpp"

namespace wcs
{
namespace core
{

namespace
{

/// 请求被拒绝、又没有订单可关联时：只回应答。用于提交被受理规则拒绝，取消时订单号为空或不存在，
/// 以及解除隔离时车辆编号为空或未登记。
/// 不建订单、不登记请求号、不写事件记录、不发命令（没有订单可关联，拒绝原因已在应答里）。
HandleResult make_rejected_result(ReplyReason reason)
{
  Reply reply;
  reply.accepted = false;
  reply.reason = reason;

  HandleResult result;
  result.reply = reply;
  return result;
}

/// A5 的“参数完全相同”：取货站、放货站、货物号逐字相等（请求号已经相同）。
/// 不去空格、不忽略大小写：客户端原样重发的请求一定逐字相同。
bool has_same_parameters(const Order & original, const OrderSubmitted & event)
{
  return original.source_station == event.source_station &&
         original.dest_station == event.dest_station &&
         original.cargo_id == event.cargo_id;
}

/// 订单存在、请求不改变订单时的应答（T29 被接受、订单已结束被拒绝）。
/// 写一条前后状态相同的记录，与 T02 一样留下“有人请求过”的痕迹；不发命令、不报警：
/// 这是正常的业务应答，不是异常。订单本身没变，不进 changes.orders。
/// @param accepted      应答是否接受
/// @param reason        应答原因：拒绝原因，或被接受时的说明
/// @param record_reason 写进事件记录的原因
HandleResult make_unchanged_order_result(
  const Order & order, const std::string & trigger, bool accepted, ReplyReason reason,
  const std::string & record_reason)
{
  EventRecord record;
  record.order_id = order.order_id;
  record.from_state = order.state;
  record.to_state = order.state;
  record.trigger = trigger;
  record.reason = record_reason;

  Reply reply;
  reply.accepted = accepted;
  reply.reason = reason;

  HandleResult result;
  result.changes.events.push_back(record);
  result.reply = reply;
  return result;
}

// 定时器编号的前缀（03 第 4.3 节）。
constexpr char CANCEL_TIMER_PREFIX[] = "cancel-";
constexpr char BACKOFF_TIMER_PREFIX[] = "backoff-";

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

/// 设备事件只记录、不改任何状态时的结果（E1、E2、E5、ILLEGAL、非法结果值）。
/// 能确定订单时，记录关联它，前后状态都写订单的当前状态（与 T02 的记录写法一致）；
/// 不能确定时（操作号为空或找不到、结果值非法）不关联订单。
/// @param order       关联的订单；不能确定时为空
/// @param raise_alarm 需要人工核查时为 true（ILLEGAL、非法结果值），过期和重复是正常现象，不报警
HandleResult make_record_only_result(
  const std::string & trigger, const std::optional<Order> & order, const std::string & reason,
  bool raise_alarm)
{
  EventRecord record;
  if (order.has_value()) {
    record.order_id = order->order_id;
    record.from_state = order->state;
    record.to_state = order->state;
  }
  record.trigger = trigger;
  record.reason = reason;

  HandleResult result;
  result.changes.events.push_back(record);
  if (raise_alarm) {
    result.commands.push_back(RaiseAlarm{record.order_id.value_or(""), trigger + "：" + reason});
  }
  return result;
}

/// 定时器编号：种类前缀加订单号，例如 "cancel-ORD-000001"（03 第 4.3 节）。
/// 编号里带订单号，定时器到期时才能找到订单。同一订单同一种类的定时器编号相同，
/// 新旧定时器靠代次区分（E3）。
std::string make_timer_id(const char * prefix, const std::string & order_id)
{
  return prefix + order_id;
}

/// 定时器的种类，由编号的前缀决定（03 第 4.3 节）。
enum class TimerKind
{
  BACKOFF,        // 退避定时器：backoff-<订单号>
  CANCEL_TIMEOUT  // 取消超时定时器：cancel-<订单号>
};

/// 编号解析的结果：种类和订单号。
struct ParsedTimerId
{
  TimerKind kind;
  std::string order_id;
};

/// text 是否以 prefix 开头。C++17 的 std::string 没有 starts_with，这里自己写。
bool has_prefix(const std::string & text, const std::string & prefix)
{
  return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

/// 解析定时器编号（03 第 4.3 节，make_timer_id 的逆过程）。
/// 只认两个前缀；前缀后面剩下的部分原样作为订单号，不检查格式，由调用方去订单表里查：
/// 查不到就是“订单不存在”，格式不对的订单号同样查不到，不用重复判断。
/// @return 前缀不是两者之一（包括空串）时返回空
std::optional<ParsedTimerId> parse_timer_id(const std::string & timer_id)
{
  const std::string backoff_prefix(BACKOFF_TIMER_PREFIX);
  if (has_prefix(timer_id, backoff_prefix)) {
    return ParsedTimerId{TimerKind::BACKOFF, timer_id.substr(backoff_prefix.size())};
  }
  const std::string cancel_prefix(CANCEL_TIMER_PREFIX);
  if (has_prefix(timer_id, cancel_prefix)) {
    return ParsedTimerId{TimerKind::CANCEL_TIMEOUT, timer_id.substr(cancel_prefix.size())};
  }
  return std::nullopt;
}

/// 等待重试的订单状态，对应退避到期后要重发的操作类型（T06、T11、T15、T18）。
/// @return 其他状态（包括非法枚举值）返回空：这些状态没有退避重发
std::optional<OpType> retry_op_type_for_state(OrderState state)
{
  // 不写 default：OrderState 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (state) {
    case OrderState::TO_SOURCE:
      return OpType::NAV_SOURCE;  // T06
    case OrderState::LOADING:
      return OpType::LOAD;        // T11
    case OrderState::TO_DEST:
      return OpType::NAV_DEST;    // T15
    case OrderState::UNLOADING:
      return OpType::UNLOAD;      // T18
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

/// 内存中的订单状态是不是合法枚举值。
/// 订单状态只由内核写入，出现未定义的值（例如从整数强转而来）说明内核自身出错，
/// 不是外部输入异常（09 第 2.5 节，Q26）。
bool is_valid_order_state(OrderState state)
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
    case OrderState::COMPLETED:
    case OrderState::FAILED:
    case OrderState::CANCELED:
      return true;
  }
  return false;
}

/// 核验请求的入口校验（09 第 2.5 节）：货物位置是不是合法枚举值。
/// UNKNOWN 是合法值（操作员未说明货物位置，由转移表按 T26 拒绝）；
/// 只有未定义的值（例如从整数强转而来）返回 false。
bool is_valid_cargo_location(CargoLocation location)
{
  // 不写 default：CargoLocation 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (location) {
    case CargoLocation::SOURCE:
    case CargoLocation::AMR:
    case CargoLocation::DEST:
    case CargoLocation::UNKNOWN:
      return true;
  }
  return false;
}

/// 核验请求被转移表拒绝时，把拒绝原因换成应答原因
/// （04 第 3.3 节表后一句、第 3.5 节）。
/// @return 对应的应答原因。转移表对核验不会给出的原因（NONE、LOAD_ALREADY_ISSUED）
///         和非法值返回空，由调用方按程序错误处理
std::optional<ReplyReason> reply_reason_for_resolve_rejection(RejectReason reason)
{
  // 不写 default：RejectReason 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (reason) {
    case RejectReason::ORDER_ALREADY_ENDED:
      return ReplyReason::ORDER_ALREADY_ENDED;
    case RejectReason::NOT_AWAITING_RECONCILIATION:
      return ReplyReason::NOT_AWAITING_RECONCILIATION;
    case RejectReason::DEVICE_NOT_STOPPED:
      return ReplyReason::T26_DEVICE_NOT_STOPPED;
    case RejectReason::CARGO_LOCATION_UNSPECIFIED:
      return ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED;
    case RejectReason::ABORT_NOT_AT_SOURCE:
      return ReplyReason::T26_ABORT_NOT_AT_SOURCE;
    case RejectReason::CARGO_CONFLICTS_WITH_RECORD:
      return ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD;
    case RejectReason::NONE:
    case RejectReason::LOAD_ALREADY_ISSUED:
      return std::nullopt;
  }
  return std::nullopt;
}

/// 调度轮询中程序自身出错：追加一条事件记录和一条报警，置 program_error，不动已有的应答和变更。
/// 与 make_internal_error_result 的区别：轮询由 handle 在任何事件之后统一执行（Q26），
/// 原事件的处理结果（包括被拒绝的应答）已经确定，要原样保留（例如提交仍是 accepted）。
void add_poll_error(HandleResult & result, const std::string & detail)
{
  const std::string reason = std::string(reply_reason_text(ReplyReason::INTERNAL_ERROR)) + "：" +
    detail;

  EventRecord record;
  record.trigger = "SchedulePoll";
  record.reason = reason;
  result.changes.events.push_back(record);
  result.commands.push_back(RaiseAlarm{"", "SchedulePoll：" + reason});
  result.program_error = true;
}

}  // namespace

ResourceResult Orchestrator::add_vehicle(const std::string & amr_id)
{
  return resources_.add_vehicle(amr_id);
}

ResourceResult Orchestrator::add_station(const std::string & station_id, StationRole role)
{
  // 先检查参数：一个既不能装货也不能卸货的站点，永远通不过 A1，登记它没有意义。
  if (station_id.empty() || (!role.can_load && !role.can_unload)) {
    return ResourceResult::INVALID_ARGUMENT;
  }

  // 编号重复由资源管理器判断（车辆和工作站的编号全局唯一）。
  const ResourceResult result = resources_.add_station(station_id);
  if (result != ResourceResult::OK) {
    return result;  // 失败时角色表没动，已有站点的角色保持不变
  }

  // 最后一步才写角色：前面任何一步失败，都不会留下“有站点没角色”的状态。
  station_roles_[station_id] = role;
  return ResourceResult::OK;
}

bool Orchestrator::configure(const CoreParams & params)
{
  // 先判断，全部通过才写入：返回 false 时 params_ 保持原样。
  if (has_handled_event_) {
    return false;
  }
  // 尝试次数至少为 1：为 0 则第一次尝试之前就已“用尽”。
  // 时长允许为 0（立即重试、立即超时），不允许为负。
  if (params.nav_max_attempts < 1 || params.station_max_attempts < 1) {
    return false;
  }
  if (params.nav_backoff_sec < 0 || params.station_backoff_sec < 0 ||
    params.cancel_timeout_sec < 0)
  {
    return false;
  }
  params_ = params;
  return true;
}

HandleResult Orchestrator::handle(const Event & event)
{
  // 一开始就置位：即使下面的处理拒绝或忽略了这个事件，参数也不能再改（configure）。
  has_handled_event_ = true;

  // 通用 lambda 只负责把具体事件交给上面声明的同名处理函数。
  // 没有对应重载的事件类型在编译期报错，这就是不写 default 的效果。
  HandleResult result = std::visit(
    [this](const auto & concrete_event) {return this->handle_event(concrete_event);}, event);

  finish_handle(result);
  return result;
}

void Orchestrator::finish_handle(HandleResult & result)
{
  // 04 第 6 节（Q26）：事件自身的处理全部完成后，统一执行一次调度轮询；
  // 业务拒绝、过期或重复事件也要执行，不再依赖每个触发点各自记得调用。
  // 轮询只往 result 末尾追加，不动原应答，所以原事件的记录在前、T03 记录在后。
  // 程序自身出错时不追加轮询，按错误出口处理（Q15）。
  if (!result.program_error) {
    schedule_poll(result);
  }
}

HandleResult Orchestrator::make_internal_error_result(
  const std::string & trigger, const std::string & detail)
{
  // 错误不能藏起来，也不能在出错的状态下继续往下做（09 第 2.5 节）。
  // 置 program_error，finish_handle 据此不做收尾轮询（Q26）。
  const std::string reason = std::string(reply_reason_text(ReplyReason::INTERNAL_ERROR)) + "：" +
    detail;

  EventRecord record;
  record.trigger = trigger;
  record.reason = reason;

  Reply reply;
  reply.accepted = false;
  reply.reason = ReplyReason::INTERNAL_ERROR;

  HandleResult result;
  result.changes.events.push_back(record);
  result.commands.push_back(RaiseAlarm{"", trigger + "：" + reason});
  result.reply = reply;
  result.program_error = true;
  return result;
}

HandleResult Orchestrator::make_program_error_result(
  const std::string & trigger, const std::optional<std::string> & order_id,
  const std::string & detail)
{
  // 与 make_internal_error_result 相同，只是没有应答（设备事件、定时器没有调用方在等）。
  const std::string reason = std::string(reply_reason_text(ReplyReason::INTERNAL_ERROR)) + "：" +
    detail;

  EventRecord record;
  record.order_id = order_id;
  record.trigger = trigger;
  record.reason = reason;

  HandleResult result;
  result.changes.events.push_back(record);
  result.commands.push_back(RaiseAlarm{order_id.value_or(""), trigger + "：" + reason});
  result.program_error = true;
  return result;
}

std::optional<Order> Orchestrator::find_order(const std::string & order_id) const
{
  const auto it = orders_.find(order_id);
  if (it == orders_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<Operation> Orchestrator::find_operation(const std::string & op_id) const
{
  const auto it = operations_.find(op_id);
  if (it == operations_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<StationRole> Orchestrator::find_station_role(const std::string & station_id) const
{
  const auto it = station_roles_.find(station_id);
  if (it == station_roles_.end()) {
    return std::nullopt;
  }
  return it->second;
}

// ---------- 提交订单 ----------

HandleResult Orchestrator::handle_event(const OrderSubmitted & event)
{
  // 检查顺序按 04 第 3.2 节：A3 -> A5 -> A1 -> A2 -> A4（A6 属于 M4）。
  // 任何一步不满足就拒绝，后面的检查不再做。

  // A3：请求号、货物号不能为空。排在最前，因为 A5 要拿请求号去查，空请求号没法查。
  if (event.client_request_id.empty() || event.cargo_id.empty()) {
    return make_rejected_result(ReplyReason::A3_EMPTY_FIELD);
  }

  // A5：请求号已存在。必须排在 A4 前面，否则订单还在执行时原样重发的请求
  // 会被 A4 以“货物已有活动订单”拒掉，永远到不了 T02（Q17）。
  const std::optional<std::string> original_id = find_order_id_by_request(event.client_request_id);
  if (original_id.has_value()) {
    const Order & original = orders_.at(*original_id);
    if (!has_same_parameters(original, event)) {
      return make_rejected_result(ReplyReason::A5_REQUEST_ID_CONFLICT);  // A5：参数不同
    }
    return accept_repeated_request(original);  // T02：参数完全相同，不再做后面的检查
  }

  // A1、A2：站点已配置且角色正确，两站不同。
  const ReplyReason station_check = check_stations(event.source_station, event.dest_station);
  if (station_check != ReplyReason::NONE) {
    return make_rejected_result(station_check);
  }

  // A4：同一件货物同一时刻最多一个活动订单（I9）。
  if (has_active_order_for_cargo(event.cargo_id)) {
    return make_rejected_result(ReplyReason::A4_CARGO_HAS_ACTIVE_ORDER);
  }

  return accept_new_request(event);  // T01
}

std::optional<std::string> Orchestrator::find_order_id_by_request(
  const std::string & client_request_id) const
{
  // 直接遍历订单，不另建“请求号 -> 订单号”的索引：索引是同一信息的第二份，
  // 多一份就多一处可能不一致。M1 的订单数量很少，遍历的开销可以忽略。
  for (const auto & [order_id, order] : orders_) {
    if (order.client_request_id == client_request_id) {
      return order_id;
    }
  }
  return std::nullopt;
}

ReplyReason Orchestrator::check_stations(
  const std::string & source_station, const std::string & dest_station) const
{
  // A1：先确认站点存在，再看角色。空编号查不到角色，归为“未配置”。
  const std::optional<StationRole> source_role = find_station_role(source_station);
  if (!source_role.has_value()) {
    return ReplyReason::A1_SOURCE_NOT_CONFIGURED;
  }
  if (!source_role->can_load) {
    return ReplyReason::A1_SOURCE_CANNOT_LOAD;
  }
  const std::optional<StationRole> dest_role = find_station_role(dest_station);
  if (!dest_role.has_value()) {
    return ReplyReason::A1_DEST_NOT_CONFIGURED;
  }
  if (!dest_role->can_unload) {
    return ReplyReason::A1_DEST_CANNOT_UNLOAD;
  }

  // A2：排在 A1 后面。两个都填了不存在的同名站点时，“未配置”比“相同”更准确。
  if (source_station == dest_station) {
    return ReplyReason::A2_SAME_STATION;
  }
  return ReplyReason::NONE;
}

bool Orchestrator::has_active_order_for_cargo(const std::string & cargo_id) const
{
  // 遍历而不建“货物 -> 订单”索引：订单进入终态时索引必须同步删除，容易漏。
  for (const auto & [order_id, order] : orders_) {
    if (order.cargo_id == cargo_id && !is_terminal(order.state)) {
      return true;
    }
  }
  return false;
}

HandleResult Orchestrator::accept_new_request(const OrderSubmitted & event)
{
  // 先做所有可能失败的事（转移判断、生成订单号），全部成功后才修改状态，
  // 失败时不会留下改了一半的状态。

  // T01：状态由转移表判断，不在这里自己写 QUEUED。
  const TransitionResult decision =
    decide_transition(std::nullopt, TransitionEvent::SUBMIT_NEW_REQUEST, TransitionFacts{});
  if (decision.kind != TransitionKind::TRANSITION || decision.id != TransitionId::T01 ||
    !decision.next_state.has_value())
  {
    return make_internal_error_result("OrderSubmitted", "提交新请求未得到 T01");
  }

  // 订单号只有 6 位（04 第 1.1 节），序号超出时 make_order_id 返回空，此时拒绝。
  const std::optional<std::string> order_id = make_order_id(next_order_seq_);
  if (!order_id.has_value()) {
    return make_rejected_result(ReplyReason::ORDER_SEQ_EXHAUSTED);
  }

  // 下面只有写入，不会再失败。轮次、操作序号、代次、货物位置用 Order 的初值。
  Order order;
  order.order_id = *order_id;
  order.client_request_id = event.client_request_id;
  order.source_station = event.source_station;
  order.dest_station = event.dest_station;
  order.cargo_id = event.cargo_id;
  order.state = *decision.next_state;  // T01：QUEUED
  orders_.insert_or_assign(order.order_id, order);
  next_order_seq_ += 1;

  EventRecord record;
  record.order_id = order.order_id;
  record.to_state = order.state;  // 订单刚创建，没有原状态
  record.trigger = "OrderSubmitted";
  record.reason = "T01：受理新订单";

  Reply reply;
  reply.accepted = true;
  reply.order_id = order.order_id;

  HandleResult result;
  result.changes.orders.insert_or_assign(order.order_id, order);
  result.changes.events.push_back(record);
  result.changes.next_order_seq = next_order_seq_;
  result.reply = reply;
  return result;
}

HandleResult Orchestrator::accept_repeated_request(const Order & original)
{
  // T02：只返回原订单号。不建订单、不重新入队、不重新执行原订单。
  const TransitionResult decision =
    decide_transition(std::nullopt, TransitionEvent::SUBMIT_REPEATED_REQUEST, TransitionFacts{});
  if (decision.kind != TransitionKind::NO_CHANGE || decision.id != TransitionId::T02) {
    return make_internal_error_result("OrderSubmitted", "重复提交未得到 T02");
  }

  // 写一条前后状态相同的记录，留下“有人重发过”的审计痕迹；订单本身不变，不进 changes.orders。
  EventRecord record;
  record.order_id = original.order_id;
  record.from_state = original.state;
  record.to_state = original.state;
  record.trigger = "OrderSubmitted";
  record.reason = "T02：重复提交，返回原订单号";

  Reply reply;
  reply.accepted = true;
  reply.order_id = original.order_id;

  HandleResult result;
  result.changes.events.push_back(record);
  result.reply = reply;
  return result;
}

// ---------- 取消订单 ----------

HandleResult Orchestrator::handle_event(const CancelRequested & event)
{
  // 订单号为空或不存在：没有订单可关联，只回应答（09 第 2.5 节）。
  // 空订单号在 orders_ 里同样找不到，不用单独判断。
  const auto order_it = orders_.find(event.order_id);
  if (order_it == orders_.end()) {
    return make_rejected_result(ReplyReason::ORDER_NOT_FOUND);
  }
  // 复制一份：后面的写入会覆盖 orders_ 里的订单，判断和事件记录要用处理前的内容。
  const Order order = order_it->second;

  // T08、T25 的条件“有进行中的导航”：当前操作存在、处于 ISSUED、类型是导航。
  std::optional<std::string> active_nav_op_id;
  if (order.active_op_id.has_value()) {
    const auto op_it = operations_.find(*order.active_op_id);
    if (op_it == operations_.end()) {
      // 订单表和操作表都只由内核写，当前操作号指向不存在的操作，说明内核自身不一致。
      return make_internal_error_result(
        "CancelRequested", "当前操作号找不到对应的操作：" + *order.active_op_id);
    }
    const Operation & operation = op_it->second;
    const bool is_nav =
      operation.op_type == OpType::NAV_SOURCE || operation.op_type == OpType::NAV_DEST;
    if (operation.status == OperationStatus::ISSUED && is_nav) {
      active_nav_op_id = operation.op_id;
    }
  }

  TransitionFacts facts;
  facts.has_active_nav = active_nav_op_id.has_value();
  const TransitionResult decision =
    decide_transition(order.state, TransitionEvent::CANCEL_REQUESTED, facts);

  // 按转移表分派。不属于下面任何一种预期情形的结果，在 switch 之后按程序错误处理。
  switch (decision.kind) {
    case TransitionKind::TRANSITION:
      if (decision.id == TransitionId::T04 && decision.next_state.has_value()) {
        return cancel_queued_order(order, *decision.next_state);
      }
      if (decision.id == TransitionId::T08 && decision.next_state.has_value() &&
        active_nav_op_id.has_value())
      {
        return cancel_order_with_active_nav(order, *active_nav_op_id, *decision.next_state);
      }
      if (decision.id == TransitionId::T25 && decision.next_state.has_value()) {
        return cancel_waiting_order(order, *decision.next_state);
      }
      break;
    case TransitionKind::NO_CHANGE:
      if (decision.id == TransitionId::T29) {
        // T29（Q29）：重复取消被接受，原因“正在取消”。不重发 CancelNav，不重新启动或延长
        // 取消超时；订单的状态、当前操作号、代次和资源都不变。
        return make_unchanged_order_result(
          order, "CancelRequested", true, ReplyReason::T29_CANCEL_IN_PROGRESS, "T29：正在取消");
      }
      break;
    case TransitionKind::REJECTED:
      if (decision.reject_reason == RejectReason::ORDER_ALREADY_ENDED) {
        // 04 第 3.3 节表后一句：终态订单不改变状态，返回“订单已结束”。
        return make_unchanged_order_result(
          order, "CancelRequested", false, ReplyReason::ORDER_ALREADY_ENDED, "订单已结束");
      }
      if (decision.id == TransitionId::T23) {
        // T23：装货已下发，不能取消。订单不变，只回应答并留一条记录；不发命令、不报警。
        return make_unchanged_order_result(
          order, "CancelRequested", false, ReplyReason::T23_LOAD_ALREADY_ISSUED,
          "T23：装货已下发，拒绝取消");
      }
      break;
    case TransitionKind::ILLEGAL:
      break;
  }
  // 订单存在时，转移表对取消只会给出上面几种结果。走到这里说明内存中的订单状态不是合法枚举值，
  // 或判断结果与上面算出的条件对不上，都是内核自身的错误。
  return make_internal_error_result(
    "CancelRequested", "取消请求得到预期以外的转移判断：" + order.order_id);
}

HandleResult Orchestrator::cancel_queued_order(const Order & order, OrderState next_state)
{
  // 先检查：资源只在 T03 时锁定，排队中的订单名下不应有任何资源。有就说明内核自身不一致，
  // 此时什么都不写；否则订单结束后，这些资源会一直挂在它名下，再也没有人释放。
  const HeldResources held = resources_.held_by(order.order_id);
  if (held.amr_id.has_value() || !held.station_ids.empty()) {
    return make_internal_error_result("CancelRequested", "排队中的订单持有资源：" + order.order_id);
  }

  // 下面只有写入，不会再失败。
  Order updated = order;
  updated.state = next_state;     // T04：CANCELED
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = "CancelRequested";
  record.reason = "T04：取消排队中的订单";

  Reply reply;
  reply.accepted = true;

  // 没有资源要释放，也没有命令。排队订单退出后，后面的订单可能成为队头，
  // 由 handle 收尾的调度轮询处理（04 第 6 节），这里不调用。
  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.events.push_back(record);
  result.reply = reply;
  return result;
}

HandleResult Orchestrator::cancel_order_with_active_nav(
  const Order & order, const std::string & nav_op_id, OrderState next_state)
{
  // T08 不释放资源、不改操作：导航仍为 ISSUED，等它的终结结果（T09）或取消超时（T24）。
  // 没有会失败的步骤，所以不需要预先检查。

  // E3（Q29）：先确定本次的新代次，再用它启动取消超时。
  Order updated = order;
  updated.state = next_state;     // T08：CANCELING
  updated.timer_generation += 1;  // 订单状态变了，代次加一
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = "CancelRequested";
  record.reason = "T08：取消进行中的导航，等待导航结束";

  StartTimer cancel_timer;
  cancel_timer.timer_id = make_timer_id(CANCEL_TIMER_PREFIX, updated.order_id);
  cancel_timer.duration_sec = params_.cancel_timeout_sec;
  cancel_timer.generation = updated.timer_generation;  // 加一之后的新代次

  Reply reply;
  reply.accepted = true;

  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.events.push_back(record);
  result.commands.push_back(CancelNav{nav_op_id});
  result.commands.push_back(cancel_timer);
  result.reply = reply;
  return result;
}

HandleResult Orchestrator::cancel_waiting_order(const Order & order, OrderState next_state)
{
  // 先检查（09 第 2.5 节）：T25 的前提是订单确实在等待重试，即当前操作是失败的、类型与状态对应的
  // 导航（04 第 2 节）。转移表只知道“没有进行中的导航”，分不清“导航已失败、在等退避”和
  // “当前操作缺失或不对”；后者若按 T25 受理，旧导航可能还在执行，车辆却已被释放、分给新订单。
  // 检查项与 reissue_after_backoff 相同：有当前操作号、能找到、状态是 FAILED、类型与状态对应。
  // 任一项不满足都是内核自身不一致，什么都不写。
  if (!order.active_op_id.has_value()) {
    return make_internal_error_result(
      "CancelRequested", "等待重试的订单没有当前操作号：" + order.order_id);
  }
  const auto op_it = operations_.find(*order.active_op_id);
  if (op_it == operations_.end()) {
    return make_internal_error_result(
      "CancelRequested", "当前操作号找不到对应的操作：" + *order.active_op_id);
  }
  const Operation & current = op_it->second;
  if (current.status != OperationStatus::FAILED) {
    return make_internal_error_result(
      "CancelRequested",
      "等待重试的当前操作不是失败状态：" + order.order_id + "（操作号：" + current.op_id + "）");
  }
  const std::optional<OpType> retry_op_type = retry_op_type_for_state(order.state);
  if (!retry_op_type.has_value() || current.op_type != *retry_op_type) {
    return make_internal_error_result(
      "CancelRequested",
      "当前操作的类型与订单状态不对应：" + order.order_id + "（操作号：" + current.op_id + "）");
  }

  // 订单名下应恰好是自己的车、取货站、放货站（T03 一次性锁定，T10 之前不释放）。
  // 不是的话说明资源与订单状态不一致，什么都不写；否则释放后会留下不明归属的资源。
  if (!holds_all_three_resources(order)) {
    return make_internal_error_result(
      "CancelRequested", "等待重试的订单名下不是恰好车、取货站、放货站三项资源：" + order.order_id);
  }

  // 下面是写入。资源写入放在最前：它是唯一可能失败的写入，失败时订单还没动。
  HandleResult result;
  if (!release_all_resources(order, result)) {
    // 检查和释放用的是同一份持有者表，正常走不到这里
    return make_internal_error_result(
      "CancelRequested", "资源释放结果与检查不一致：" + order.order_id);
  }

  // T25：失败的操作不改（它仍是 FAILED，终结结果仍是 FAILED）；退避定时器靠代次加一作废，
  // 不发 CancelTimer（M1 的做法，04 第 3.5 节：作废即代次加一）；
  // 也不发 CancelNav，因为没有进行中的导航。
  Order updated = order;
  updated.state = next_state;     // T25：CANCELED
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一；旧的退避定时器到期时记为“过期”
  // amr_id 和 active_op_id 保留：订单已是终态，资源归属以持有者表为准（与 T07 相同）
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = "CancelRequested";
  record.reason = "T25：等待重试期间取消，订单取消，释放全部资源";

  Reply reply;
  reply.accepted = true;

  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.events.push_back(record);
  result.reply = reply;
  // 资源释放后的重新调度由 handle 收尾的轮询完成（04 第 6 节），这里不调用。
  return result;
}

// ---------- 导航结果 ----------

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
  return handle_device_result("NavFinished", event.op_id, outcome->event, outcome->terminal_result);
}

HandleResult Orchestrator::handle_device_result(
  const std::string & trigger, const std::string & op_id, TransitionEvent event,
  TerminalResult terminal_result)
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
    // 转移表中没有这一行（例如 TO_SOURCE 中收到“已取消”，M1 不应出现）：记录并报警。
    // 这是外部输入与订单状态不符，不是程序错误。
    // ILLEGAL 等于“不处理”，不算接受了终结结果：不写 terminal_result，操作保持 ISSUED，
    // 之后同一操作真正的结果到达时，仍能按 E2 之前的流程被接受。
    return make_record_only_result(
      trigger, order,
      "转移表中没有这一行，不处理，需要人工核查（操作号：" + operation.op_id + "）", true);
  }
  if (decision.kind == TransitionKind::TRANSITION && decision.next_state.has_value()) {
    return apply_device_transition(trigger, order, operation, decision, terminal_result);
  }
  // 转移表对设备结果只会给出 TRANSITION 或 ILLEGAL。走到这里说明判断结果与这里的理解不一致，
  // 是内核自身的错误。
  return make_program_error_result(
    trigger, order.order_id, "设备结果得到预期以外的转移判断（操作号：" + operation.op_id + "）");
}

HandleResult Orchestrator::release_quarantine_after_nav_result(
  const std::string & trigger, const Order & order, const Operation & operation)
{
  // 调用方已确认车辆存在、为 QUARANTINED、记下的操作号与本操作号一致，覆盖了这个函数的
  // 全部失败条件，正常走不到失败；失败时它不改任何状态，所以这里什么都还没写。
  if (resources_.release_quarantine_by_nav_result(operation.device_id, operation.op_id) !=
    ResourceResult::OK)
  {
    return make_program_error_result(
      trigger, order.order_id, "解除隔离在检查后仍失败（操作号：" + operation.op_id + "）");
  }

  // 只改车辆（V04）。订单保持终态、代次不变（E5、Q29）；操作不改，仍为 ISSUED（Q2）。
  // 这是终态订单收到的事件，记录关联它，前后状态相同；不是成功推进，不带 trigger_op_id（I4）。
  EventRecord record;
  record.order_id = order.order_id;
  record.from_state = order.state;
  record.to_state = order.state;
  record.trigger = trigger;
  record.reason = "E5：订单已是终态，只记录；V04：隔离前那个导航操作的终结结果到达，车辆 " +
    operation.device_id + " 解除隔离（操作号：" + operation.op_id + "）";

  HandleResult result;
  const std::optional<Vehicle> released = resources_.find_vehicle(operation.device_id);
  if (released.has_value()) {
    result.changes.vehicles.insert_or_assign(operation.device_id, *released);
  }
  result.changes.events.push_back(record);
  // 车辆可用后的重新调度由 handle 收尾的轮询完成（04 第 6 节），这里不调用。
  return result;
}

HandleResult Orchestrator::apply_device_transition(
  const std::string & trigger, const Order & order, const Operation & operation,
  const TransitionResult & decision, TerminalResult terminal_result)
{
  const OrderState next_state = *decision.next_state;  // 调用方已确认有值

  if (decision.id == TransitionId::T05) {
    return start_loading(trigger, order, operation, terminal_result, next_state);
  }
  if (decision.id == TransitionId::T06) {
    return wait_for_retry(
      trigger, order, operation, terminal_result, params_.nav_backoff_sec,
      "T06：去取货站的导航失败，等待重试");
  }
  if (decision.id == TransitionId::T07) {
    return fail_and_release_all(
      trigger, order, operation, terminal_result, next_state,
      "T07：去取货站的导航本轮尝试用尽，订单失败");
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
      "T15：去放货站的导航失败，等待重试");
  }
  if (decision.id == TransitionId::T16) {
    return escalate_after_exhausted(
      trigger, order, operation, terminal_result, next_state,
      "T16：去放货站的导航本轮尝试用尽，货在车上，转人工核验");
  }
  if (decision.id == TransitionId::T13) {
    return escalate_after_fault(
      trigger, order, operation, terminal_result, next_state,
      "T13：装货返回 FAULT，结果无法判定，转人工核验");
  }
  if (decision.id == TransitionId::T11) {
    // 装卸用自己的退避时长，不用导航的（04 第 4.3 节）
    return wait_for_retry(
      trigger, order, operation, terminal_result, params_.station_backoff_sec,
      "T11：装货被拒或失败，等待重试");
  }
  if (decision.id == TransitionId::T12) {
    return fail_and_release_all(
      trigger, order, operation, terminal_result, next_state,
      "T12：装货本轮尝试用尽，订单失败");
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
      "T18：卸货被拒或失败，等待重试");
  }
  if (decision.id == TransitionId::T19) {
    // 转移表对 T19 的两个分支给的编号相同，只能按终结结果区分：
    // FAULT 是结果无法判定；被拒或失败是设备明确报告了失败，只是本轮尝试已用尽。
    if (terminal_result == TerminalResult::FAULT) {
      return escalate_after_fault(
        trigger, order, operation, terminal_result, next_state,
        "T19：卸货返回 FAULT，结果无法判定，转人工核验");
    }
    if (terminal_result == TerminalResult::REJECTED || terminal_result == TerminalResult::FAILED) {
      return escalate_after_exhausted(
        trigger, order, operation, terminal_result, next_state,
        "T19：卸货本轮尝试用尽，货仍在车上，转人工核验");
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
  // 先检查：订单名下应恰好是自己的车和放货站（T10 已释放取货站，T14 不释放任何资源）。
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

  // E3（Q29）：订单状态和当前操作号都没变，代次不变，退避定时器带当前代次。
  StartTimer backoff_timer;
  backoff_timer.timer_id = make_timer_id(BACKOFF_TIMER_PREFIX, order.order_id);
  backoff_timer.duration_sec = backoff_sec;
  backoff_timer.generation = order.timer_generation;

  EventRecord record;
  record.order_id = order.order_id;
  record.from_state = order.state;
  record.to_state = order.state;
  record.trigger = trigger;
  record.reason = reason;

  // 订单本身没变，不进 changes.orders；资源不变。
  HandleResult result;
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
  // 被拒或失败没有物理效果（04 第 4.2 节），货没离开取货站（T07、T12）。
  // 之前本来就是 SOURCE，这里写明是为了让结束时的记录一目了然
  updated.cargo_location = CargoLocation::SOURCE;
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一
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

bool Orchestrator::release_all_resources(const Order & order, HandleResult & result)
{
  const HeldResources released = resources_.release_all(order.order_id);  // V02：车辆回到 AVAILABLE
  // 调用方已用 holds_all_three_resources 检查过，释放结果应是自己的车和两个工作站。
  // 车辆编号为空时不能往下解引用，一并按不一致处理。
  if (!released.amr_id.has_value() || released.amr_id != order.amr_id ||
    released.station_ids.size() != 2u)
  {
    return false;
  }

  // 订单释放了全部资源，holdings 的值是空结构（ChangeSet 的约定）
  result.changes.holdings.insert_or_assign(order.order_id, HeldResources{});
  const std::optional<Vehicle> vehicle = resources_.find_vehicle(*released.amr_id);
  if (vehicle.has_value()) {
    result.changes.vehicles.insert_or_assign(vehicle->amr_id, *vehicle);
  }
  return true;
}

bool Orchestrator::holds_all_three_resources(const Order & order) const
{
  if (!order.amr_id.has_value()) {
    return false;
  }
  const HeldResources held = resources_.held_by(order.order_id);
  if (held.amr_id != order.amr_id) {
    return false;
  }
  // held_by 返回的工作站按编号排序，期望值也按同样的顺序排好再比较。
  std::vector<std::string> expected_stations = {order.source_station, order.dest_station};
  std::sort(expected_stations.begin(), expected_stations.end());
  return held.station_ids == expected_stations;
}

bool Orchestrator::holds_amr_and_dest_station(const Order & order) const
{
  if (!order.amr_id.has_value()) {
    return false;
  }
  const HeldResources held = resources_.held_by(order.order_id);
  if (held.amr_id != order.amr_id) {
    return false;
  }
  // 只剩放货站一个工作站：取货站在 T10 已经释放
  const std::vector<std::string> expected_stations = {order.dest_station};
  return held.station_ids == expected_stations;
}

std::optional<Operation> Orchestrator::make_next_operation(
  const Order & order, OpType op_type, const std::string & device_id, int attempt)
{
  const std::optional<std::string> op_id = make_op_id(order.order_id, order.next_op_seq, op_type);
  if (!op_id.has_value()) {
    return std::nullopt;
  }
  Operation operation;
  operation.op_id = *op_id;
  operation.order_id = order.order_id;
  operation.device_id = device_id;
  operation.op_type = op_type;
  operation.round = order.current_round;
  operation.attempt = attempt;
  operation.status = OperationStatus::ISSUED;
  return operation;
}

std::optional<Command> Orchestrator::make_operation_command(
  const Order & order, const Operation & operation)
{
  // 调用方已确认 amr_id 有值；value_or 只是避免对空值解引用。
  const std::string amr_id = order.amr_id.value_or("");
  // 不写 default：OpType 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (operation.op_type) {
    case OpType::NAV_SOURCE:
      return Command{SendNav{operation.op_id, amr_id, order.source_station}};
    case OpType::NAV_DEST:
      return Command{SendNav{operation.op_id, amr_id, order.dest_station}};
    case OpType::LOAD:
      return Command{SendStationOp{
          operation.op_id, order.source_station, amr_id, OpType::LOAD, order.cargo_id}};
    case OpType::UNLOAD:
      return Command{SendStationOp{
          operation.op_id, order.dest_station, amr_id, OpType::UNLOAD, order.cargo_id}};
  }
  return std::nullopt;  // 操作类型是强转出来的非法值
}

// ---------- 装卸结果 ----------

HandleResult Orchestrator::handle_event(const StationFinished & event)
{
  const std::string trigger = "StationFinished";

  // 第 0 步，入口校验（09 第 2.5 节）：与导航结果不同，无法识别的结果码按 FAULT 处理，
  // 继续往下判断。
  // 装卸不是幂等的（04 第 4.1 节），结果说不清时不能当作失败去重试，只能转人工核验（T13）。
  // 这里不另外报警：需要报警的处理（T13、ILLEGAL）自己会报，同一事件不报两次。
  const std::optional<StationOutcome> outcome = classify_station_result(event.code);
  if (outcome.has_value()) {
    return handle_device_result(trigger, event.op_id, outcome->event, outcome->terminal_result);
  }
  HandleResult result = handle_device_result(
    trigger, event.op_id, TransitionEvent::STATION_FAULT, TerminalResult::FAULT);
  // 记录里注明设备报的是无法识别的码，人工核查时才不会误以为设备报的是 FAULT。
  // 收尾轮询在 handle_event 返回之后才执行，所以第一条记录就是本事件自己的。
  if (!result.changes.events.empty()) {
    result.changes.events.front().reason += "；结果码不是合法取值，按 FAULT 处理";
  }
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

HandleResult Orchestrator::escalate_after_exhausted(
  const std::string & trigger, const Order & order, const Operation & operation,
  TerminalResult terminal_result, OrderState next_state, const std::string & reason)
{
  // 没有会失败的步骤，不需要预先检查：不动资源，不生成新操作，不发设备命令。
  // 顺序：操作表，再订单表。
  Operation failed = operation;
  // 设备明确报告了失败或拒绝，且没有物理效果（04 第 4.2 节），所以记为 FAILED，
  // 不是 UNDETERMINED：结果并不是说不清。
  failed.status = OperationStatus::FAILED;
  failed.terminal_result = terminal_result;  // E2：之后同一操作的结果记为“重复”
  operations_.insert_or_assign(failed.op_id, failed);

  Order updated = order;
  updated.state = next_state;     // NEEDS_RECONCILIATION
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一
  // 货物位置不改：货在车上，设备没有执行成功，位置仍是 AMR，不能直接失败（04 第 2 节原则）。
  // 当前操作号不变：核验被接受时要把它记为 ABANDONED（04 第 3.5 节）。
  // 资源保持：车、放货站都不释放，核验之前不能分给别的订单，所以不进 holdings、vehicles。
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
  result.changes.operations.insert_or_assign(failed.op_id, failed);
  result.changes.events.push_back(record);
  // 只报警，交给操作员核验；不发任何设备命令，也不再启动退避定时器
  result.commands.push_back(RaiseAlarm{updated.order_id, trigger + "：" + reason});
  return result;
}

// ---------- 定时器 ----------

HandleResult Orchestrator::handle_event(const TimerFired & event)
{
  // 判断顺序：解析编号 -> 订单不存在 -> 订单状态非法 -> E3 -> 按种类分派。

  // 第 1 步：编号无法解析。定时器编号由内核生成（03 第 4.3 节），外壳应原样带回；
  // 解析不了说明外部输入异常，记录并报警，交给人工核查，不是程序错误（09 第 2.5 节）。
  const std::optional<ParsedTimerId> parsed = parse_timer_id(event.timer_id);
  if (!parsed.has_value()) {
    return make_record_only_result(
      "TimerFired", std::nullopt,
      "无法识别的定时器编号，不处理，需要人工核查（编号：" + event.timer_id + "）", true);
  }

  // 第 2 步：编号里的订单不存在。订单只会增加、不会删除，内核生成的编号一定能找到订单，
  // 找不到同样是外部输入异常：记录并报警，不是程序错误。
  const auto order_it = orders_.find(parsed->order_id);
  if (order_it == orders_.end()) {
    return make_record_only_result(
      "TimerFired", std::nullopt,
      "定时器关联的订单不存在，不处理，需要人工核查（编号：" + event.timer_id + "）", true);
  }
  // 复制一份：后面的写入会覆盖 orders_ 里的订单，判断和事件记录要用处理前的内容。
  const Order order = order_it->second;

  // 第 3 步：订单状态不是合法枚举值。订单表只由内核写，这是内核自身不一致，不是外部输入异常。
  // 必须排在 E3 之前：代次相同与否的判断建立在一条已损坏的订单记录上，没有意义。
  // 合法状态不受影响，后面的判断顺序不变。
  if (!is_valid_order_state(order.state)) {
    return make_program_error_result(
      "TimerFired", order.order_id,
      "订单状态不是合法取值（取值：" + std::to_string(static_cast<int>(order.state)) +
      "，编号：" + event.timer_id + "）");
  }

  // 第 4 步，E3：代次与订单当前代次不同，说明订单在定时器启动之后已经变过（状态或当前操作号），
  // 这个定时器已经作废，记为“过期”。这是正常现象（例如 T25 之后旧的退避定时器到期），不报警。
  if (event.generation != order.timer_generation) {
    return make_record_only_result(
      "TimerFired", order,
      "E3：过期，定时器代次 " + std::to_string(event.generation) + " 与订单当前代次 " +
      std::to_string(order.timer_generation) + " 不同（编号：" + event.timer_id + "）",
      false);
  }

  // 第 5 步：按种类分派。
  if (parsed->kind == TimerKind::CANCEL_TIMEOUT) {
    // 取消超时只有 CANCELING 有对应的转移（T24）；TO_SOURCE、TO_DEST 中的取消超时属于 M4 的
    // T27、T28（04 第 9 节），M1 中转移表返回 ILLEGAL，按外部输入异常记录并报警。
    const TransitionResult decision =
      decide_transition(order.state, TransitionEvent::CANCEL_TIMEOUT, TransitionFacts{});
    if (decision.kind == TransitionKind::ILLEGAL) {
      return make_record_only_result(
        "TimerFired", order,
        "取消超时：转移表中没有这一行，不处理，需要人工核查（编号：" + event.timer_id + "）", true);
    }
    if (decision.kind == TransitionKind::TRANSITION && decision.id == TransitionId::T24 &&
      decision.next_state.has_value())
    {
      return apply_cancel_timeout(order, *decision.next_state);
    }
    // 转移表对取消超时只会给出 T24 或 ILLEGAL。走到这里说明判断结果与这里的理解不一致，
    // 是内核自身的错误。
    return make_program_error_result(
      "TimerFired", order.order_id,
      "取消超时得到预期以外的转移判断（编号：" + event.timer_id + "）");
  }
  return reissue_after_backoff(order);
}

HandleResult Orchestrator::apply_cancel_timeout(const Order & order, OrderState next_state)
{
  const std::string trigger = "TimerFired";

  // 先检查、后写入（09 第 2.5 节）：下面任何一项不满足都是内核自身不一致，什么都不写。
  // 这些检查覆盖了 quarantine_amr 和两次 release_station 的全部前置条件，
  // 通过之后三次写入都不会失败。

  // 订单名下应恰好是自己的车、取货站、放货站：CANCELING 由 T08 进入，T08 不释放任何资源。
  // 这一项同时保证订单有 amr_id、车和两个站都归本订单、两个站不同；
  // 两个站相同时，释放取货站之后再释放放货站会失败，留下改了一半的状态。
  if (!holds_all_three_resources(order)) {
    return make_program_error_result(
      trigger, order.order_id, "订单名下不是恰好车、取货站、放货站三项资源");
  }
  // V03 的起点是 ASSIGNED。已隔离的车 quarantine_amr 会拒绝，所以在写入前确认。
  const std::string amr_id = *order.amr_id;  // 上一项已确认有值
  const std::optional<Vehicle> vehicle = resources_.find_vehicle(amr_id);
  if (!vehicle.has_value() || vehicle->state != VehicleState::ASSIGNED) {
    return make_program_error_result(trigger, order.order_id, "车辆不是 ASSIGNED：" + amr_id);
  }
  // 隔离要记下取消超时的那个导航操作：只有它的终结结果才能解除隔离（V04、E5）。
  // 记成别的操作，车辆就只能等操作员解除。CANCELING 的当前操作就是 T08 取消的那个导航。
  if (!order.active_op_id.has_value()) {
    return make_program_error_result(trigger, order.order_id, "取消中的订单没有当前操作号");
  }
  const auto op_it = operations_.find(*order.active_op_id);
  if (op_it == operations_.end()) {
    return make_program_error_result(
      trigger, order.order_id, "当前操作号找不到对应的操作：" + *order.active_op_id);
  }
  const Operation nav_op = op_it->second;  // 复制一份，下面的写入之后不再用迭代器（09 第 2.6 节）
  const bool is_nav =
    nav_op.op_type == OpType::NAV_SOURCE || nav_op.op_type == OpType::NAV_DEST;
  if (nav_op.status != OperationStatus::ISSUED || !is_nav) {
    return make_program_error_result(
      trigger, order.order_id, "当前操作不是处于 ISSUED 的导航（操作号：" + nav_op.op_id + "）");
  }

  // 下面是写入。先隔离、再释放工作站：万一隔离失败，工作站还没有放出去，
  // 不会出现“工作站已释放、车却没有隔离”的状态。
  if (resources_.quarantine_amr(order.order_id, amr_id, nav_op.op_id) != ResourceResult::OK) {
    // 检查覆盖了它的全部前置条件，正常走不到这里；此时还什么都没写
    return make_program_error_result(trigger, order.order_id, "车辆隔离在检查后仍失败");
  }
  if (resources_.release_station(order.order_id, order.source_station) != ResourceResult::OK ||
    resources_.release_station(order.order_id, order.dest_station) != ResourceResult::OK)
  {
    // 同上，正常走不到。车辆已隔离，已成功的写入不撤销，状态可能已改了一半；
    // 按程序错误处理，M1 中按测试失败对待（Q26）
    return make_program_error_result(
      trigger, order.order_id, "释放工作站在检查后仍失败，车辆已隔离，状态可能已改了一半");
  }

  // 当前导航操作不改：保持 ISSUED，不写终结结果（Q2），之后它的终结结果用于解除隔离（V04）。
  Order updated = order;
  updated.state = next_state;     // T24：CANCELED
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一
  // amr_id、active_op_id 保留（与 T07 相同）；货物位置不变：取消前货一直在取货站。
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  record.reason = "T24：取消超时，订单取消，释放取货站和放货站；车辆 " + amr_id +
    " 隔离（V03），等待操作 " + nav_op.op_id + " 的终结结果或操作员解除（V04）";

  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  // 订单名下已没有任何资源：车已隔离（I1：隔离的车不属于任何订单），两个站已释放
  result.changes.holdings.insert_or_assign(updated.order_id, HeldResources{});
  const std::optional<Vehicle> quarantined = resources_.find_vehicle(amr_id);
  if (quarantined.has_value()) {
    result.changes.vehicles.insert_or_assign(amr_id, *quarantined);
  }
  result.changes.events.push_back(record);
  // 只报警。不追发取消（04 第 3.4 节：迟到的取消可能误伤之后分配给这台车的订单）；
  // 不发 CancelTimer、StartTimer：没有要作废或新启动的定时器。
  result.commands.push_back(RaiseAlarm{updated.order_id, trigger + "：" + record.reason});
  // 工作站释放后的重新调度由 handle 收尾的轮询完成（04 第 6 节），这里不调用；
  // 那时车辆已是 QUARANTINED，不会被分配（Q26）。
  return result;
}

HandleResult Orchestrator::reissue_after_backoff(const Order & order)
{
  const std::string trigger = "TimerFired";

  // 种类与状态不符：只有四种状态有退避重发（T06、T11、T15、T18）。其他合法状态收到代次相符的
  // 退避事件，正常流程走不到（进入其他状态时代次都会加一），说明外部输入异常：记录并报警。
  // 订单状态是非法枚举值的情况已在 handle_event(TimerFired) 按程序错误处理，到不了这里。
  const std::optional<OpType> retry_op_type = retry_op_type_for_state(order.state);
  if (!retry_op_type.has_value()) {
    return make_record_only_result(
      trigger, order, "退避定时器到期，但订单不在等待重试的状态，不处理，需要人工核查", true);
  }

  // 处于这四种状态的订单一定有当前操作（T03 起一直有值）。没有，或指向不存在的操作，
  // 说明订单表和操作表不一致，是内核自身的错误，什么都不写。
  if (!order.active_op_id.has_value()) {
    return make_program_error_result(trigger, order.order_id, "等待重试的订单没有当前操作号");
  }
  const auto op_it = operations_.find(*order.active_op_id);
  if (op_it == operations_.end()) {
    return make_program_error_result(
      trigger, order.order_id, "当前操作号找不到对应的操作：" + *order.active_op_id);
  }
  const Operation failed = op_it->second;

  // 当前操作还在执行（ISSUED），订单并不在等待重试。代次相符时正常走不到：
  // 退避定时器启动之后，只有重发才会让当前操作重新处于 ISSUED，而重发会让代次加一。
  // 按外部输入异常处理：不重发（否则同一个目标会有两个操作在执行），记录并报警。
  if (failed.status == OperationStatus::ISSUED) {
    return make_record_only_result(
      trigger, order,
      "退避定时器到期，但当前操作仍在执行，不重发，需要人工核查（操作号：" + failed.op_id + "）",
      true);
  }

  // 一致性检查：等待重试的当前操作只可能是失败的操作（T06、T11、T15、T18
  // 都把它记为 FAILED）。不是 FAILED，说明内核自身不一致，什么都不写。
  // 防的是：已经成功的装货（SUCCEEDED）被退避重发，造成重复装货；装卸不是幂等的（04 第 4.1 节）。
  if (failed.status != OperationStatus::FAILED) {
    return make_program_error_result(
      trigger, order.order_id, "等待重试的当前操作不是失败状态（操作号：" + failed.op_id + "）");
  }

  // 一致性检查：失败操作的类型必须是这个状态该重发的类型。
  // 新操作沿用失败操作的类型，类型不对就会在错误的状态下发出错误的命令，
  // 例如订单还在去取货站（TO_SOURCE），却向工作站发出装货，车可能还没到站。
  if (failed.op_type != *retry_op_type) {
    return make_program_error_result(
      trigger, order.order_id,
      "当前操作的类型与订单状态不对应（操作号：" + failed.op_id + "）");
  }

  // 先检查：下面任何一项不满足都是内核自身不一致，什么都不写。
  // 命令要带车辆编号；T03 一定会写入 amr_id。
  if (!order.amr_id.has_value()) {
    return make_program_error_result(trigger, order.order_id, "订单没有分配车辆");
  }
  // 同一轮次、同一操作类型、同一设备，尝试次数加一（04 第 1.2 节）；
  // 每次新的尝试用新的操作号（04 第 1.2 节）。操作号生成失败说明 next_op_seq 不合法。
  // 不再检查“尝试是否用尽”：失败结果到达时已由转移表判断过还有次数（T06 而不是 T07）。
  const std::optional<Operation> new_op =
    make_next_operation(order, failed.op_type, failed.device_id, failed.attempt + 1);
  if (!new_op.has_value()) {
    return make_program_error_result(trigger, order.order_id, "无法生成重发的操作号");
  }
  const std::optional<Command> command = make_operation_command(order, *new_op);
  if (!command.has_value()) {
    return make_program_error_result(trigger, order.order_id, "无法生成重发的命令");
  }

  // 下面只有写入，不会再失败。顺序：操作表，再订单表。
  // 失败的旧操作不改：它仍是 FAILED，终结结果不变，之后它的迟到结果按 E2 记为“重复”。
  operations_.insert_or_assign(new_op->op_id, *new_op);

  Order updated = order;
  updated.active_op_id = new_op->op_id;
  updated.next_op_seq += 1;
  // E3（Q29）：当前操作号变了，代次加一；这个退避事件再到一次时代次不同，记为“过期”
  updated.timer_generation += 1;
  orders_.insert_or_assign(updated.order_id, updated);

  // 订单状态不变（仍在 T06/T11/T15/T18 的那个状态），记录前后状态相同。
  // 不是设备操作的成功推进，不带 trigger_op_id（I4）。
  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  record.reason = "退避到期，用新操作号重发（新操作号：" + new_op->op_id + "）";

  // 资源不变，不进 holdings、vehicles。
  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(new_op->op_id, *new_op);
  result.changes.events.push_back(record);
  result.commands.push_back(*command);
  return result;
}

// ---------- 解除车辆隔离（V04） ----------

HandleResult Orchestrator::handle_event(const ReleaseAmrRequested & event)
{
  const std::string trigger = "ReleaseAmrRequested";

  // 车辆编号为空或未登记：没有车辆可关联，只回应答（09 第 2.5 节）。
  // 空编号、工作站的编号在车辆表里同样找不到，不用单独判断。
  const std::optional<Vehicle> vehicle = resources_.find_vehicle(event.amr_id);
  if (!vehicle.has_value()) {
    return make_rejected_result(ReplyReason::AMR_NOT_FOUND);
  }

  // 05 ReleaseAmr：只对隔离中的车辆有效，其他状态一律拒绝。车辆存在，留一条记录：
  // 操作员想放出一台没被隔离的车（例如正在执行订单的车），值得追溯。这是业务拒绝，不报警。
  // 请求与订单无关，不关联订单（06 events.order_id）。
  if (vehicle->state != VehicleState::QUARANTINED) {
    EventRecord record;
    record.trigger = trigger;
    record.reason = "车辆不在隔离中，不解除：" + event.amr_id + "；备注：" + event.note;

    Reply reply;
    reply.accepted = false;
    reply.reason = ReplyReason::AMR_NOT_QUARANTINED;

    HandleResult result;
    result.changes.events.push_back(record);
    result.reply = reply;
    return result;
  }

  // 写进记录用：解除之后车辆上的这个操作号就清空了。隔离中的车一定记着它（V03）。
  const std::string quarantine_op_id = vehicle->quarantine_op_id.value_or("");

  // 上面两项检查覆盖了 release_quarantine_by_operator 的全部失败条件，正常走不到失败；
  // 失败时它不改任何状态。
  if (resources_.release_quarantine_by_operator(event.amr_id) != ResourceResult::OK) {
    return make_internal_error_result(trigger, "解除隔离在检查后仍失败：" + event.amr_id);
  }

  // 只改车辆（V04）：隔离前的订单早已是终态，不改它，也不改它的操作（Q2）。
  // 记录不关联订单；原因里写隔离时记下的操作号，操作号里带订单号，可以追溯到原订单。
  // 备注原样写入（05 ReleaseAmr：备注写入事件记录），为空也照样受理。
  EventRecord record;
  record.trigger = trigger;
  record.reason = "V04：操作员确认车辆已停止，车辆 " + event.amr_id +
    " 解除隔离（隔离时记下的操作号：" + quarantine_op_id + "）；备注：" + event.note;

  Reply reply;
  reply.accepted = true;

  HandleResult result;
  const std::optional<Vehicle> released = resources_.find_vehicle(event.amr_id);
  if (released.has_value()) {
    result.changes.vehicles.insert_or_assign(event.amr_id, *released);
  }
  result.changes.events.push_back(record);
  result.reply = reply;
  // 车辆可用后的重新调度由 handle 收尾的轮询完成（04 第 6 节），这里不调用。
  return result;
}

// ---------- 核验请求 ----------

HandleResult Orchestrator::handle_event(const ResolveRequested & event)
{
  const std::string trigger = "ResolveRequested";

  // 第 1 步，入口校验（09 第 2.5 节）：货物位置不是合法枚举值。
  // 这与合法的 UNKNOWN（操作员未说明货物位置，T26 业务拒绝）不同：外壳应按 05 把接口取值显式映射为
  // 合法值，出现未定义的值说明外壳有错，要报警让人核查；内核自身没有不一致，不是程序错误。
  // 这一步不依赖订单，所以放在“订单是否存在”之前；订单存在时记录关联它，便于追溯。
  if (!is_valid_cargo_location(event.cargo_location)) {
    const std::optional<Order> related_order = find_order(event.order_id);
    EventRecord record;
    if (related_order.has_value()) {
      record.order_id = related_order->order_id;
      record.from_state = related_order->state;
      record.to_state = related_order->state;
    }
    record.trigger = trigger;
    // 订单不存在时记录不关联订单，订单号只能写在原因里
    record.reason = "货物位置不是合法取值，拒绝核验，需要人工核查（订单号：" + event.order_id +
      "）；备注：" + event.note;

    Reply reply;
    reply.accepted = false;
    reply.reason = ReplyReason::INVALID_CARGO_LOCATION;

    HandleResult result;
    result.changes.events.push_back(record);
    result.commands.push_back(
      RaiseAlarm{record.order_id.value_or(""), trigger + "：" + record.reason});
    result.reply = reply;
    return result;
  }

  // 第 2 步：订单号为空或不存在：没有订单可关联，只回应答（09 第 2.5 节）。
  // 空订单号在 orders_ 里同样找不到，不用单独判断。
  const auto order_it = orders_.find(event.order_id);
  if (order_it == orders_.end()) {
    return make_rejected_result(ReplyReason::ORDER_NOT_FOUND);
  }
  const Order order = order_it->second;

  // 第 3 步：算出 T20、T26 的条件“订单仍持有取货站”，连同操作员的陈述交给转移表。
  // 判断顺序（订单已结束、不在人工核验状态、设备是否停止、货物位置、abort）由转移表保证
  // （04 第 3.5 节），这里不重复判断。
  TransitionFacts facts;
  facts.holds_source_station = resources_.owner_of_station(order.source_station) == order.order_id;
  facts.cargo_location = event.cargo_location;
  facts.device_stopped = event.device_stopped;
  facts.abort = event.abort;
  const TransitionResult decision =
    decide_transition(order.state, TransitionEvent::RESOLVE_REQUESTED, facts);
  const std::optional<ReplyReason> reject_reply =
    reply_reason_for_resolve_rejection(decision.reject_reason);

  // 按转移表分派。不属于下面任何一种预期情形的结果，在 switch 之后按程序错误处理。
  switch (decision.kind) {
    case TransitionKind::TRANSITION:
      if ((decision.id == TransitionId::T20 || decision.id == TransitionId::T21 ||
        decision.id == TransitionId::T22) && decision.next_state.has_value())
      {
        // 核验被接受：放弃当前操作、作废全部定时器、按 T20–T22 推进（04 第 3.5 节）
        return apply_resolution(order, event, decision);
      }
      break;
    case TransitionKind::REJECTED:
      if (reject_reply.has_value()) {
        // 订单已结束（04 第 3.3 节表后一句）、不在人工核验状态（04 第 3.5 节）、
        // T26 的四种原因：都是业务拒绝，订单不变，写一条前后状态相同的记录（含操作员备注）；
        // 不发命令、不报警。T26 的原因带编号前缀，另外两种没有对应的转移编号
        const std::string prefix = decision.id == TransitionId::T26 ? "T26：" : "";
        const std::string reason_text(reply_reason_text(*reject_reply));
        return make_unchanged_order_result(
          order, trigger, false, *reject_reply,
          prefix + reason_text + "，拒绝核验；备注：" + event.note);
      }
      break;
    case TransitionKind::NO_CHANGE:
    case TransitionKind::ILLEGAL:
      break;
  }
  // 货物位置已在入口校验过，订单存在时转移表对核验只会给出上面几种结果。走到这里说明内存中的
  // 订单状态不是合法枚举值，或判断结果与这里的理解不一致，都是内核自身的错误。
  return make_internal_error_result(
    trigger, "核验请求得到预期以外的转移判断：" + order.order_id);
}

HandleResult Orchestrator::apply_resolution(
  const Order & order, const ResolveRequested & event, const TransitionResult & decision)
{
  const std::string trigger = "ResolveRequested";

  // 先检查：下面四项是 T20–T22 共用的，任一项不满足都是内核自身不一致，什么都不写。
  // 人工核验中的订单一定有当前操作：进入人工核验的 T13、T16、T19 都不改当前操作号，
  // 核验被接受时要把它记为 ABANDONED（04 第 3.5 节）。
  if (!order.active_op_id.has_value()) {
    return make_internal_error_result(trigger, "人工核验中的订单没有当前操作号：" + order.order_id);
  }
  const auto op_it = operations_.find(*order.active_op_id);
  if (op_it == operations_.end()) {
    return make_internal_error_result(
      trigger, "当前操作号找不到对应的操作：" + *order.active_op_id);
  }
  // 复制一份：后面的写入会覆盖操作表，之后不再用这个迭代器（09 第 2.6 节）
  const Operation active_op = op_it->second;
  // 四个分支都要用车：继续时导航命令要带车辆编号，结束时要核对释放的车。T03 一定会写入 amr_id。
  // 排在资源检查之前：没有 amr_id 时资源检查同样不通过，先查这一项，出错原因更明确。
  if (!order.amr_id.has_value()) {
    return make_internal_error_result(trigger, "订单没有分配车辆：" + order.order_id);
  }
  // 名下的资源取决于从哪条转移进入人工核验：T13（装货返回 FAULT）时还没到 T10，是三项；
  // T16、T19 时取货站已在 T10 释放，是车和放货站两项。两者都不是，说明资源与订单状态不一致。
  // 两个判断互斥（期望的工作站列表不同），所以只需记下是不是三项。
  const bool holds_three = holds_all_three_resources(order);
  if (!holds_three && !holds_amr_and_dest_station(order)) {
    return make_internal_error_result(
      trigger, "订单名下既不是车、取货站、放货站三项，也不是车、放货站两项：" + order.order_id);
  }

  // 按转移表分派。T20 的两个分支编号相同，只能按下一状态区分：
  // 不带 abort 回到 TO_SOURCE（新一轮），带 abort 进入 FAILED。
  const OrderState next_state = *decision.next_state;  // 调用方已确认有值
  if ((decision.id == TransitionId::T20 && next_state == OrderState::TO_SOURCE) ||
    decision.id == TransitionId::T21)
  {
    return start_new_round_after_resolution(order, event, decision, active_op, holds_three);
  }
  if ((decision.id == TransitionId::T20 && next_state == OrderState::FAILED) ||
    decision.id == TransitionId::T22)
  {
    return end_order_after_resolution(order, event, decision, active_op);
  }
  // 转移表对被接受的核验只会给出上面四种结果。走到这里说明判断结果与这里的理解不一致，
  // 是内核自身的错误。
  return make_internal_error_result(
    trigger, "核验被接受，但得到预期以外的转移判断：" + order.order_id);
}

HandleResult Orchestrator::start_new_round_after_resolution(
  const Order & order, const ResolveRequested & event, const TransitionResult & decision,
  const Operation & abandoned_op, bool holds_source)
{
  const std::string trigger = "ResolveRequested";
  // T20 回到取货站，而不是直接重新装货：人工处理期间车可能被挪动过（04 第 3.5 节）。T21 去放货站。
  const bool to_source = decision.id == TransitionId::T20;
  const OpType nav_type = to_source ? OpType::NAV_SOURCE : OpType::NAV_DEST;

  // 先检查：下面任何一项不满足都是内核自身不一致，什么都不写。
  // T20 不带 abort 的条件是“订单仍持有取货站”；调用方已确认名下是三项或两项之一，
  // 取货站与放货站不同（A2）时名下必是三项，这一项只作防御。
  if (to_source && !holds_source) {
    return make_internal_error_result(
      trigger, "订单名下不是恰好车、取货站、放货站三项资源：" + order.order_id);
  }
  // 新一轮（04 第 1.2 节）：先把副本的轮次加一，再生成新操作——make_next_operation 用的是
  // 传入订单的轮次，用处理前的订单会生成旧轮次的操作。新一轮的尝试次数从 1 重新开始。
  // 操作号生成失败说明 next_op_seq 不合法。
  Order updated = order;
  updated.current_round += 1;
  const std::optional<Operation> nav_op =
    make_next_operation(updated, nav_type, *order.amr_id, 1);  // 调用方已确认 amr_id 有值
  if (!nav_op.has_value()) {
    return make_internal_error_result(trigger, "无法生成新一轮的导航操作号：" + order.order_id);
  }
  // 命令也在写入之前算好：释放取货站之后才发现生成不了命令，就留下改了一半的状态。
  const std::optional<Command> nav_command = make_operation_command(updated, *nav_op);
  if (!nav_command.has_value()) {
    return make_internal_error_result(trigger, "无法生成新一轮的导航命令：" + order.order_id);
  }

  // 下面是写入。顺序：资源管理器，再操作表，再订单表。
  // T21：名下还有取货站（由 T13 进入人工核验）时释放它（04 T21“释放取货站（若仍持有）”）。
  // 资源写入放在最前：它是唯一可能失败的写入，失败时它不改任何状态，其他表也还没动。
  const bool releases_source = !to_source && holds_source;
  if (releases_source &&
    resources_.release_station(order.order_id, order.source_station) != ResourceResult::OK)
  {
    // 上面已确认取货站归本订单，正常走不到这里
    return make_internal_error_result(trigger, "释放取货站在检查后仍失败：" + order.order_id);
  }

  // 当前操作记为 ABANDONED，之后它再收到结果都只报警（E4）。
  // 终结结果保留：它记的是设备给出的第一个终结结果（06 operations.terminal_result），
  // 与人工放弃是两件事，保留才能事后看出当初是 FAULT 还是失败。
  Operation abandoned = abandoned_op;
  abandoned.status = OperationStatus::ABANDONED;
  operations_.insert_or_assign(abandoned.op_id, abandoned);
  operations_.insert_or_assign(nav_op->op_id, *nav_op);

  updated.state = *decision.next_state;  // T20：TO_SOURCE；T21：TO_DEST
  updated.cargo_location = event.cargo_location;  // 按操作员陈述：T20 为 SOURCE，T21 为 AMR
  updated.active_op_id = nav_op->op_id;
  updated.next_op_seq += 1;
  // E3（Q29）：“作废全部定时器”与状态、当前操作号的变化合计只加一（04 第 3.1 节）。
  // 不发 CancelTimer：作废即代次加一，旧定时器到期时按 E3 记为“过期”。
  updated.timer_generation += 1;
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  // 由人工核验触发，不是设备操作的成功推进，不带 trigger_op_id（I4）；放弃的操作号写在原因里
  const std::string round_text = "开始第 " + std::to_string(updated.current_round) + " 轮，";
  if (to_source) {
    record.reason = "T20：核验被接受，货在取货站，放弃操作 " + abandoned.op_id + "，" + round_text +
      "重新导航到取货站；备注：" + event.note;
  } else {
    record.reason = "T21：核验被接受，货在车上，放弃操作 " + abandoned.op_id + "，" +
      (releases_source ? "释放取货站，" : "") + round_text + "导航到放货站；备注：" + event.note;
  }

  Reply reply;
  reply.accepted = true;

  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(abandoned.op_id, abandoned);
  result.changes.operations.insert_or_assign(nav_op->op_id, *nav_op);
  if (releases_source) {
    // 订单还持有车和放货站：写释放之后实际查到的结果，不手工拼。车辆没变，不进 vehicles。
    result.changes.holdings.insert_or_assign(
      updated.order_id, resources_.held_by(updated.order_id));
  }
  result.changes.events.push_back(record);
  result.commands.push_back(*nav_command);
  result.reply = reply;
  // 取货站释放后，等它的排队订单由 handle 收尾的轮询分配（04 第 6 节），这里不调用。
  return result;
}

HandleResult Orchestrator::end_order_after_resolution(
  const Order & order, const ResolveRequested & event, const TransitionResult & decision,
  const Operation & abandoned_op)
{
  const std::string trigger = "ResolveRequested";
  const bool aborts = decision.id == TransitionId::T20;

  // 调用方已确认名下是三项或两项之一。先记下释放前的资源，释放之后按它核对。
  // 不用 release_all_resources：它写死“恰好两个工作站”，只适用于名下三项资源的转移。
  const HeldResources expected = resources_.held_by(order.order_id);

  // 下面是写入。顺序：资源管理器，再操作表，再订单表。
  // 资源写入放在最前：它是唯一可能失败的写入，失败时其他表还没动。
  const HeldResources released = resources_.release_all(order.order_id);  // V02：车辆回到 AVAILABLE
  if (!released.amr_id.has_value() || released.amr_id != expected.amr_id ||
    released.station_ids != expected.station_ids)
  {
    // 查询和释放用的是同一份持有者表，正常走不到这里；此时资源已释放，状态可能已改了一半
    return make_internal_error_result(
      trigger, "资源释放结果与检查不一致，状态可能已改了一半：" + order.order_id);
  }

  // 当前操作记为 ABANDONED，终结结果保留（理由同 start_new_round_after_resolution）。
  Operation abandoned = abandoned_op;
  abandoned.status = OperationStatus::ABANDONED;
  operations_.insert_or_assign(abandoned.op_id, abandoned);

  Order updated = order;
  updated.state = *decision.next_state;  // T20 带 abort：FAILED；T22：COMPLETED
  updated.cargo_location = event.cargo_location;  // 按操作员陈述：T20 为 SOURCE，T22 为 DEST
  // E3（Q29）：“作废全部定时器”与状态变化合计只加一
  updated.timer_generation += 1;
  // amr_id、当前操作号、轮次保留：订单已是终态，资源归属以持有者表为准（与 T07、T17 相同）
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  // 由人工核验触发，不带 trigger_op_id（I4）
  if (aborts) {
    record.reason = "T20：核验被接受，货在取货站，放弃订单，放弃操作 " + abandoned.op_id +
      "，释放全部资源；备注：" + event.note;
  } else {
    record.reason = "T22：核验被接受，货在放货站，放弃操作 " + abandoned.op_id +
      "，订单完成，释放全部资源；备注：" + event.note;
  }

  Reply reply;
  reply.accepted = true;

  HandleResult result;
  result.changes.orders.insert_or_assign(updated.order_id, updated);
  result.changes.operations.insert_or_assign(abandoned.op_id, abandoned);
  // 订单释放了全部资源，holdings 的值是空结构（ChangeSet 的约定）
  result.changes.holdings.insert_or_assign(updated.order_id, HeldResources{});
  const std::optional<Vehicle> vehicle = resources_.find_vehicle(*released.amr_id);
  if (vehicle.has_value()) {
    result.changes.vehicles.insert_or_assign(vehicle->amr_id, *vehicle);
  }
  result.changes.events.push_back(record);
  result.reply = reply;
  // 不发任何命令。资源释放后的重新调度由 handle 收尾的轮询完成（04 第 6 节），这里不调用。
  return result;
}

// ---------- 设备事件 ----------

HandleResult Orchestrator::handle_event(const DeviceOnline & event)
{
  // V05、E6：只更新在线标志，不直接改变订单状态。
  const ResourceResult flag_result = resources_.set_device_online(event.device_id, true);
  return finish_device_event("DeviceOnline", event.device_id, flag_result, "E6：设备上线");
}

HandleResult Orchestrator::handle_event(const DeviceOffline & event)
{
  // V05、E6：只更新在线标志。已分配给订单的设备离线，订单状态和持有的资源都不变。
  const ResourceResult flag_result = resources_.set_device_online(event.device_id, false);
  return finish_device_event("DeviceOffline", event.device_id, flag_result, "E6：设备离线");
}

HandleResult Orchestrator::handle_event(const DeviceReadyChanged & event)
{
  // V05、E6：只更新就绪标志。
  const ResourceResult flag_result = resources_.set_device_ready(event.device_id, event.ready);
  return finish_device_event(
    "DeviceReadyChanged", event.device_id, flag_result,
    event.ready ? "E6：设备就绪" : "E6：设备未就绪");
}

HandleResult Orchestrator::finish_device_event(
  const std::string & trigger, const std::string & device_id, ResourceResult flag_result,
  const std::string & success_reason)
{
  EventRecord record;  // 与订单无关，order_id 为空
  record.trigger = trigger;

  HandleResult result;
  if (flag_result != ResourceResult::OK) {
    // set_device_online / set_device_ready 只会返回 OK、INVALID_ARGUMENT、UNKNOWN_DEVICE。
    // 设备编号为空或没登记过，说明配置与现场不一致：不改任何状态，
    // 但不能静默忽略（09 第 2.5 节），记录并报警，交给人工核查。
    record.reason = (flag_result == ResourceResult::INVALID_ARGUMENT) ?
      "设备编号为空，需要人工核查" :
      "设备未登记：" + device_id + "，配置与现场不一致，需要人工核查";
    result.changes.events.push_back(record);
    result.commands.push_back(RaiseAlarm{"", trigger + "：" + record.reason});
    return result;
  }

  record.reason = success_reason;
  result.changes.events.push_back(record);
  // 车辆的标志要持久化（06 vehicles 表）；工作站没有对应的表，标志只在内存里（Q25）。
  const std::optional<Vehicle> vehicle = resources_.find_vehicle(device_id);
  if (vehicle.has_value()) {
    result.changes.vehicles.insert_or_assign(device_id, *vehicle);
  }
  return result;
}

// ---------- 调度轮询 ----------

void Orchestrator::schedule_poll(HandleResult & result)
{
  // 每一单都是“检查全部通过后再写入”：循环中某一单出错时，前面已经分配成功的订单
  // 保留在 result 里，不受影响；出错那一单什么都没写。
  while (true) {
    // 严格先进先出（04 第 6 节，M1–M5）：只看队头订单。
    // orders_ 按订单号排序，订单号的序号是补零的，所以第一个 QUEUED 的订单就是最早提交的。
    Order * head = nullptr;
    for (auto & entry : orders_) {
      if (entry.second.state == OrderState::QUEUED) {
        head = &entry.second;
        break;
      }
    }
    if (head == nullptr) {
      return;  // 没有排队的订单
    }

    // 选车：编号最小的可用车。M1 是单车；多车时取编号最小的，输出才是确定的。
    // 更聪明的选车策略留到 M6，规格没有要求（04 第 6 节只规定订单的顺序）。
    std::optional<std::string> amr_id;
    for (const auto & entry : resources_.vehicles()) {
      if (resources_.is_amr_available(entry.first)) {
        amr_id = entry.first;
        break;
      }
    }
    // 队头拿不到车或站点，立即结束本次轮询，后面的订单不看，哪怕它们的资源都空着。
    // 否则队头可能一直被后来的订单越过，饿死（04 第 6 节）。
    if (!amr_id.has_value() || !resources_.is_station_idle(head->source_station) ||
      !resources_.is_station_idle(head->dest_station))
    {
      return;
    }

    // T03：状态由转移表判断。can_dispatch 就是上面刚检查过的“AMR 可用、两个站空闲、轮到该订单”。
    TransitionFacts facts;
    facts.can_dispatch = true;
    const TransitionResult decision =
      decide_transition(head->state, TransitionEvent::SCHEDULE_POLL, facts);
    if (decision.kind != TransitionKind::TRANSITION || decision.id != TransitionId::T03 ||
      !decision.next_state.has_value())
    {
      add_poll_error(result, "调度未得到 T03：" + head->order_id);
      return;
    }

    // 先做可能失败的事：生成操作号（ids.cpp 在序号不合法时返回空）。
    const std::optional<std::string> op_id =
      make_op_id(head->order_id, head->next_op_seq, OpType::NAV_SOURCE);
    if (!op_id.has_value()) {
      add_poll_error(result, "无法生成操作号：" + head->order_id);
      return;
    }

    // 一次性锁定三项资源（ADR-05、V01）。上面刚检查过，正常不会失败；
    // 失败说明检查和申请的条件不一致，是程序错误：什么都不写，报警，停止轮询。
    if (resources_.try_acquire_all(
        head->order_id, *amr_id, head->source_station, head->dest_station) != ResourceResult::OK)
    {
      add_poll_error(result, "资源申请在检查后仍失败：" + head->order_id);
      return;
    }

    // 下面只有写入，不会再失败。
    head->state = *decision.next_state;  // T03：TO_SOURCE
    head->amr_id = *amr_id;
    head->active_op_id = *op_id;
    head->next_op_seq += 1;
    head->timer_generation += 1;  // E3：订单状态变了，代次加一

    Operation operation;
    operation.op_id = *op_id;
    operation.order_id = head->order_id;
    operation.device_id = *amr_id;  // 导航的设备是 AMR
    operation.op_type = OpType::NAV_SOURCE;
    operation.round = head->current_round;
    operation.attempt = 1;
    operation.status = OperationStatus::ISSUED;
    operations_.insert_or_assign(operation.op_id, operation);

    // 同一次 handle 里先 T01 后 T03 时，订单在 changes.orders 里只有一份，是最终状态。
    result.changes.orders.insert_or_assign(head->order_id, *head);
    result.changes.operations.insert_or_assign(operation.op_id, operation);
    result.changes.holdings.insert_or_assign(head->order_id, resources_.held_by(head->order_id));
    const std::optional<Vehicle> vehicle = resources_.find_vehicle(*amr_id);
    if (vehicle.has_value()) {
      result.changes.vehicles.insert_or_assign(*amr_id, *vehicle);
    }

    EventRecord record;
    record.order_id = head->order_id;
    record.from_state = OrderState::QUEUED;
    record.to_state = head->state;
    // 触发源是 04 I4 列出的“调度”，不是外部事件的类型名。
    // 这条转移不是设备操作的成功推进，所以不带 trigger_op_id（I4）。
    record.trigger = "SchedulePoll";
    record.reason = "T03：调度，锁定资源并下发导航";
    result.changes.events.push_back(record);

    result.commands.push_back(SendNav{*op_id, *amr_id, head->source_station});
    // 继续循环：多车时下一单也许还能分配；单车时下一轮找不到可用车，随即结束。
  }
}

}  // namespace core
}  // namespace wcs
