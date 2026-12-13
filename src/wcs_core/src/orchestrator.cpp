// Orchestrator 的实现：登记、事件入口与收尾、提交订单、解除车辆隔离、设备事件、调度轮询，
// 以及多个文件共用的辅助函数和成员函数。
//
// 登记、配置、查询；handle 分派事件，finish_handle 统一收尾。
// 提交订单的受理（A3 -> A5 -> A1 -> A2 -> A4）、T01、T02。
// 解除车辆隔离（V04）。
// 设备上线、离线、就绪事件（V05、E6）。
// 调度轮询与 T03（严格先进先出）。
// Q26：调度轮询由 handle 在分派之后统一收尾，各事件处理函数不得单独调用。
//
// 类的实现按事件类型拆在多个文件里，同一个类、同一个头文件 orchestrator.hpp：
// 取消请求在 orchestrator_cancel.cpp，导航结果和装卸结果在 orchestrator_device_result.cpp，
// 定时器在 orchestrator_timer.cpp，核验请求在 orchestrator_resolve.cpp。
// 被多个文件共用的辅助函数声明在 orchestrator_internal.hpp。

#include "wcs_core/orchestrator.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "orchestrator_internal.hpp"
#include "wcs_core/ids.hpp"
#include "wcs_core/order_transition.hpp"

namespace wcs
{
namespace core
{

// ---------- 多个文件共用的辅助函数（声明见 orchestrator_internal.hpp） ----------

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

namespace
{

/// A5 的“参数完全相同”：取货站、放货站、货物号逐字相等（请求号已经相同）。
/// 不去空格、不忽略大小写：客户端原样重发的请求一定逐字相同。
bool has_same_parameters(const Order & original, const OrderSubmitted & event)
{
  return original.source_station == event.source_station &&
         original.dest_station == event.dest_station &&
         original.cargo_id == event.cargo_id;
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

// ---------- 登记、配置、事件入口与收尾、查询 ----------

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

// ---------- 多个文件共用的资源与操作辅助成员 ----------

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
  // 只剩放货站一个工作站：取货站已在 T10 或 T21 释放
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

  // 内核数据检查（04 第 3.4 节）：隔离中的车一定记着本次隔离的操作号（V03）。缺失或为空串是
  // 内核自身不一致，按程序错误处理（04 第 6 节），不解除。必须先于比对操作号：
  // 内核缺了操作号，不能当作请求的操作号不一致，更不能让请求和内核都是空串时比对通过。
  if (!vehicle->quarantine_op_id.has_value() || vehicle->quarantine_op_id->empty()) {
    return make_internal_error_result(trigger, "隔离中的车辆没有隔离操作号：" + event.amr_id);
  }
  // 写进记录用：解除之后车辆上的这个操作号就清空了。
  const std::string quarantine_op_id = *vehicle->quarantine_op_id;

  // 04 第 3.4 节：请求的操作号必须与本次隔离记录的完整字符串一致，请求为空串时自然不相等。
  // 不一致是业务拒绝：车辆保持隔离，写一条不关联订单的记录（不标为 V04，trigger_op_id 为空），
  // 不报警、不发命令；收尾调度轮询照常执行（04 第 6 节）。
  if (event.quarantine_op_id != quarantine_op_id) {
    const std::string requested_op_id =
      event.quarantine_op_id.empty() ? "（空）" : event.quarantine_op_id;
    EventRecord record;
    record.trigger = trigger;
    record.reason = std::string(reply_reason_text(ReplyReason::QUARANTINE_OP_MISMATCH)) +
      "，不解除：" + event.amr_id + "（请求的操作号：" + requested_op_id + "，隔离操作号：" +
      quarantine_op_id + "）；备注：" + event.note;

    Reply reply;
    reply.accepted = false;
    reply.reason = ReplyReason::QUARANTINE_OP_MISMATCH;

    HandleResult result;
    result.changes.events.push_back(record);
    result.reply = reply;
    return result;
  }

  // 前面的检查已覆盖 release_quarantine 的全部失败条件（参数非空、车辆已登记、在隔离中、
  // 操作号一致），正常走不到失败；失败时它不改任何状态。
  if (resources_.release_quarantine(event.amr_id, event.quarantine_op_id) != ResourceResult::OK) {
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

HandleResult Orchestrator::release_quarantine_after_nav_result(
  const std::string & trigger, const Order & order, const Operation & operation)
{
  // 调用方已确认车辆存在、为 QUARANTINED、记下的操作号与本操作号一致，覆盖了这个函数的
  // 全部失败条件，正常走不到失败；失败时它不改任何状态，所以这里什么都还没写。
  // 传入的是导航结果对应的操作号，不是车辆自己记录的那个：核对的就是两者相等（E5）。
  if (resources_.release_quarantine(operation.device_id, operation.op_id) != ResourceResult::OK) {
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

// ---------- 设备事件 ----------

HandleResult Orchestrator::handle_event(const DeviceOnline & event)
{
  // V05、E6：只更新在线标志，不直接改变订单状态。
  const ResourceResult flag_result = resources_.set_device_online(event.device_id, true);
  return finish_device_event("DeviceOnline", event.device_id, flag_result, "E6：设备上线");
}

HandleResult Orchestrator::handle_event(const DeviceOffline & event)
{
  // V05、E6：清除在线和就绪标志（04 第 2.1 节）。
  // 已分配给订单的设备离线，订单状态和持有的资源都不变。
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
