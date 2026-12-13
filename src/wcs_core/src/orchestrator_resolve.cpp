// Orchestrator 的实现：核验请求。
//
// 入口校验，订单不存在、订单已结束、不在人工核验状态，当前操作的内核数据检查，T26 的五种拒绝，
// 以及核验被接受（T20、T21、T22）。类的声明见 orchestrator.hpp。

#include "wcs_core/orchestrator.hpp"

#include <optional>
#include <string>

#include "orchestrator_internal.hpp"
#include "wcs_core/order_transition.hpp"

namespace wcs
{
namespace core
{

namespace
{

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
/// @return 对应的应答原因。转移表对核验不会给出的原因（NONE、CANCEL_NOT_ALLOWED_IN_STATE）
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
    case RejectReason::ACTIVE_OP_MISMATCH:
      return ReplyReason::T26_ACTIVE_OP_MISMATCH;
    case RejectReason::NONE:
    case RejectReason::CANCEL_NOT_ALLOWED_IN_STATE:
      return std::nullopt;
  }
  return std::nullopt;
}

}  // namespace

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

  // 第 3 步，内核数据检查（04 第 3.5 节）：人工核验中的订单一定有当前操作——进入人工核验的
  // T13、T16、T19、T30、T31 都不改当前操作号。查不到就是内核自身不一致，
  // 按程序错误处理（04 第 6 节），不推进订单。
  // 必须先于比对操作号：内核缺了操作号，不能当作请求的操作号不一致，
  // 更不能让请求和内核都是空串时比对通过。
  // 其他状态的订单可以没有当前操作（例如 QUEUED），不查，由转移表按原有原因拒绝。
  std::optional<Operation> active_op;  // 只在人工核验状态下有值
  if (order.state == OrderState::NEEDS_RECONCILIATION) {
    if (!order.active_op_id.has_value() || order.active_op_id->empty()) {
      return make_internal_error_result(
        trigger, "人工核验中的订单没有当前操作号：" + order.order_id);
    }
    const auto op_it = operations_.find(*order.active_op_id);
    if (op_it == operations_.end()) {
      return make_internal_error_result(
        trigger, "当前操作号找不到对应的操作：" + *order.active_op_id);
    }
    // 当前操作必须是本订单自己的：T20–T22 会把它记为 ABANDONED，
    // 它若属于别的订单，就会改坏另一张订单的操作。
    if (op_it->second.order_id != order.order_id) {
      return make_internal_error_result(
        trigger, "当前操作不属于本订单（操作号：" + op_it->second.op_id + "，所属订单：" +
        op_it->second.order_id + "，订单号：" + order.order_id + "）");
    }
    // 复制一份：核验被接受时的写入会覆盖操作表，之后不再用这个迭代器（09 第 2.6 节）
    active_op = op_it->second;
  }

  // 第 4 步：算出转移条件“请求的操作号就是订单当前操作号”（T20–T22、T26）和“订单仍持有取货站”
  // （T20、T26），连同操作员的陈述交给转移表。判断顺序（订单已结束、不在人工核验状态、操作号、
  // 设备是否停止、货物位置、abort）由转移表保证（04 第 3.5 节），这里不重复判断。
  TransitionFacts facts;
  // 完整字符串相等才算一致；内核这边没有值时，与任何字符串（包括空串）都不相等
  facts.resolve_targets_active_op = order.active_op_id == event.active_op_id;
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
        decision.id == TransitionId::T22) && decision.next_state.has_value() &&
        active_op.has_value())
      {
        // 核验被接受：放弃当前操作、作废全部定时器、按 T20–T22 推进（04 第 3.5 节）
        return apply_resolution(order, event, decision, *active_op);
      }
      break;
    case TransitionKind::REJECTED:
      if (reject_reply.has_value()) {
        // 订单已结束（04 第 3.3 节表后一句）、不在人工核验状态（04 第 3.5 节）、
        // T26 的五种原因：都是业务拒绝，订单不变，写一条前后状态相同的记录（含操作员备注）；
        // 不发命令、不报警。T26 的原因带编号前缀，另外两种没有对应的转移编号
        const std::string prefix = decision.id == TransitionId::T26 ? "T26：" : "";
        const std::string reason_text(reply_reason_text(*reject_reply));
        // 操作号不一致时写明两个操作号，事后才看得出请求针对的是哪一次核验（04 第 3.5 节）
        std::string op_ids_text;
        if (*reject_reply == ReplyReason::T26_ACTIVE_OP_MISMATCH) {
          const std::string requested_op_id =
            event.active_op_id.empty() ? "（空）" : event.active_op_id;
          op_ids_text = "（请求的操作号：" + requested_op_id + "，当前操作号：" +
            order.active_op_id.value_or("") + "）";  // 第 3 步已确认有值
        }
        return make_unchanged_order_result(
          order, trigger, false, *reject_reply,
          prefix + reason_text + "，拒绝核验" + op_ids_text + "；备注：" + event.note);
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
  const Order & order, const ResolveRequested & event, const TransitionResult & decision,
  const Operation & active_op)
{
  const std::string trigger = "ResolveRequested";

  // 先检查：下面两项是 T20–T22 共用的，任一项不满足都是内核自身不一致，什么都不写。
  // 当前操作的存在和归属已由调用方检查过，不重复。
  // 四个分支都要用车：继续时导航命令要带车辆编号，结束时要核对释放的车。T03 一定会写入 amr_id。
  // 排在资源检查之前：没有 amr_id 时资源检查同样不通过，先查这一项，出错原因更明确。
  if (!order.amr_id.has_value()) {
    return make_internal_error_result(trigger, "订单没有分配车辆：" + order.order_id);
  }
  // 名下的资源取决于从哪条转移进入人工核验：T13（装货返回 FAULT）、T30（去取货站的导航被取消）
  // 时还没到 T10，是三项；T16、T19、T31 时取货站已在 T10 或 T21 释放，是车和放货站两项。
  // 两者都不是，说明资源与订单状态不一致。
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
  // T21：名下还有取货站（由 T13 或 T30 进入人工核验）时释放它
  // （04 T21“释放取货站（若仍持有）”）。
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
  // 与人工放弃是两件事，保留才能事后看出当初是 FAULT、被拒或失败，
  // 还是导航已取消（T30、T31）。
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

}  // namespace core
}  // namespace wcs
