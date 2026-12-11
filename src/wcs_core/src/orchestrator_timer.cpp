// Orchestrator 的实现：定时器。
//
// 定时器编号的生成和解析（03 第 4.3 节，两者放在一起才看得出互为逆过程）、E3（代次过期）、
// 退避到期后的重发（T06、T11、T15、T18 之后）、取消超时（T24）。
// 类的声明见 orchestrator.hpp。

#include "wcs_core/orchestrator.hpp"

#include <optional>
#include <string>

#include "orchestrator_internal.hpp"
#include "wcs_core/order_transition.hpp"

namespace wcs
{
namespace core
{

// ---------- 编号的前缀与生成（其他文件共用，声明见 orchestrator_internal.hpp） ----------

// 定时器编号的前缀（03 第 4.3 节）。
extern const char CANCEL_TIMER_PREFIX[] = "cancel-";
extern const char BACKOFF_TIMER_PREFIX[] = "backoff-";

/// 定时器编号：种类前缀加订单号，例如 "cancel-ORD-000001"（03 第 4.3 节）。
/// 编号里带订单号，定时器到期时才能找到订单。同一订单同一种类的定时器编号相同，
/// 新旧定时器靠代次区分（E3）。
std::string make_timer_id(const char * prefix, const std::string & order_id)
{
  return prefix + order_id;
}

namespace
{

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

}  // namespace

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
  // quarantine_amr 和两次 release_station 中与车辆、工作站有关的失败情形，下面都先查过：
  // 车和两个站都归本订单且两个站不同、两个站都已登记、车已登记且为 ASSIGNED。
  // 隔离要记的操作号，取自操作表中查到的、属于本订单的、处于 ISSUED 的当前导航。

  // 订单名下应恰好是自己的车、取货站、放货站：CANCELING 由 T08 进入，T08 不释放任何资源。
  // 这一项同时保证订单有 amr_id、车和两个站都归本订单、两个站不同；
  // 两个站相同时，释放取货站之后再释放放货站会失败，留下改了一半的状态。
  if (!holds_all_three_resources(order)) {
    return make_program_error_result(
      trigger, order.order_id, "订单名下不是恰好车、取货站、放货站三项资源");
  }
  // 两个站都已登记。持有者表与登记表是两张表，持有者表里有不代表已登记；
  // 未登记的站 release_station 会拒绝，而那时车辆已经隔离，会留下改了一半的状态。
  for (const std::string & station_id : {order.source_station, order.dest_station}) {
    if (!resources_.find_station(station_id).has_value()) {
      return make_program_error_result(
        trigger, order.order_id, "订单的工作站没有登记：" + station_id);
    }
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
  // 当前操作必须是本订单自己的。指向别的订单的导航时，车辆会按别人的操作隔离，
  // 之后只有那个操作的结果才能解除隔离（V04），而那个结果属于另一张订单。
  if (nav_op.order_id != order.order_id) {
    return make_program_error_result(
      trigger, order.order_id,
      "当前操作不属于本订单（操作号：" + nav_op.op_id + "，所属订单：" + nav_op.order_id + "）");
  }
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

  // 原因先拼好：订单的 last_error 与事件记录用同一个字符串（04 第 2 节“最近错误”）。
  const std::string reason = "T24：取消超时，订单取消，释放取货站和放货站；车辆 " + amr_id +
    " 隔离（V03），等待操作 " + nav_op.op_id + " 的终结结果或操作员解除（V04）";

  // 当前导航操作不改：保持 ISSUED，不写终结结果（Q2），之后它的终结结果用于解除隔离（V04）。
  Order updated = order;
  updated.state = next_state;     // T24：CANCELED
  updated.timer_generation += 1;  // E3：订单状态变了，代次加一
  updated.last_error = reason;    // T24 是异常转移（04 第 2 节“最近错误”）
  // amr_id、active_op_id 保留（与 T07 相同）；货物位置不变：取消前货一直在取货站。
  orders_.insert_or_assign(updated.order_id, updated);

  EventRecord record;
  record.order_id = updated.order_id;
  record.from_state = order.state;
  record.to_state = updated.state;
  record.trigger = trigger;
  record.reason = reason;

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

}  // namespace core
}  // namespace wcs
