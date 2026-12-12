// Orchestrator 的实现：取消请求。
//
// 取消请求的分派，T04（排队中取消）、T08（取消进行中的导航）、T25（等待重试中取消），
// 以及 T23、T29、订单已结束、订单不存在的应答。类的声明见 orchestrator.hpp。
// 导航终结结果引起的 T09 在 orchestrator_device_result.cpp，取消超时 T24 在
// orchestrator_timer.cpp。

#include "wcs_core/orchestrator.hpp"

#include <optional>
#include <string>

#include "orchestrator_internal.hpp"
#include "wcs_core/order_transition.hpp"

namespace wcs
{
namespace core
{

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
        // T23：当前订单状态不允许取消。订单不变，只回应答并留一条记录；不发命令、不报警。
        // 原因只说当前状态：适用的四个状态中，订单不一定下发过装货（例如 T30 转入人工核验）。
        return make_unchanged_order_result(
          order, "CancelRequested", false, ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE,
          "T23：当前订单状态不允许取消");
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

}  // namespace core
}  // namespace wcs
