// 不变量检查器的测试：逐字段比较的自检、变更集核对（相同、完整）、
// I1（含隔离操作号、进入和解除隔离的来源，V03、V04）、I2、I3、
// I4（含非成功推进的事件内容、成功推进的处理后状态、调度记录的顺序）、I9、
// 资源集合（04 第 2 节，含 A2 和 QUEUED 订单的字段）、货物位置（04 第 2 节）、取值合法、
// 状态副本的持有者表和工作站登记表复制，
// 合法流程不误报的正向测试，以及检查入口的判定函数和豁免入口。
//
// 负向测试从一次真实、合法的处理出发（处理前后的状态副本、输入事件和处理结果），只改其中一处，
// 断言违反项正好只有被测的这一项：先确认其余检查项仍然满足，再确认被测项报出违反。
// 状态类检查（I1、I2、I9、资源集合）在处理前和处理后的副本上做同样的修改：前后一致，
// 变更集核对和解除隔离的来源核对都不受影响。每个子情形用新的 Orchestrator。

#include <gtest/gtest.h>
#include <gtest/gtest-spi.h>

#include <cstddef>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"
#include "orchestrator_test_support.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀
using namespace wcs_test;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace
{

constexpr char ORDER_ID[] = "ORD-000001";
constexpr char NAV_OP_01[] = "ORD-000001-01-NAV_SOURCE";
constexpr char CANCEL_TIMER_ID[] = "cancel-ORD-000001";
constexpr char BACKOFF_TIMER_ID[] = "backoff-ORD-000001";

// 一次经过检查入口的处理：处理前的状态副本、输入事件、处理结果、处理后的状态副本。
struct Step
{
  CoreStateCopy before;
  Event event;
  HandleResult result;
  CoreStateCopy after;
};

Step run_step(Orchestrator & orchestrator, const Event & event)
{
  Step step;
  step.before = copy_core_state(orchestrator);
  step.event = event;
  step.result = handle_and_check(orchestrator, event);
  step.after = copy_core_state(orchestrator);
  return step;
}

// 布置：robot1 和四个站点全部上线并就绪，提交 A->B。同一次处理中受理（T01）并调度（T03），
// 变更集里订单、操作、持有关系、车辆、next_order_seq 五类都有。
Step run_dispatch_step(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  bring_up_all(orchestrator);
  return run_step(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
}

// 确认布置得到的变更集确实五类都有，负向测试改的那一项才存在。
void expect_full_dispatch_change_set(const Step & step)
{
  const ChangeSet & changes = step.result.changes;
  ASSERT_EQ(changes.orders.count(ORDER_ID), 1u);
  ASSERT_EQ(changes.operations.count(NAV_OP_01), 1u);
  ASSERT_EQ(changes.holdings.count(ORDER_ID), 1u);
  ASSERT_EQ(changes.vehicles.count("robot1"), 1u);
  ASSERT_TRUE(changes.next_order_seq.has_value());
  ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
}

// 在 run_dispatch_step 之后再处理一次：去取货站的导航成功（T05），订单和操作 01 有变化，
// 新增装货操作 02。
Step run_nav_success_step(Orchestrator & orchestrator)
{
  NavFinished event;
  event.op_id = NAV_OP_01;
  event.result = NavResult::SUCCEEDED;
  return run_step(orchestrator, event);
}

CancelRequested make_cancel(const std::string & order_id)
{
  CancelRequested event;
  event.order_id = order_id;
  return event;
}

NavFinished make_nav_result(const std::string & op_id, NavResult result)
{
  NavFinished event;
  event.op_id = op_id;
  event.result = result;
  return event;
}

DeviceOnline make_online(const std::string & device_id)
{
  DeviceOnline event;
  event.device_id = device_id;
  return event;
}

StationFinished make_station_result(const std::string & op_id, StationResultCode code)
{
  StationFinished event;
  event.op_id = op_id;
  event.code = code;
  return event;
}

ResolveRequested make_resolve(
  const std::string & order_id, const std::string & active_op_id, CargoLocation cargo_location,
  bool device_stopped, bool abort)
{
  ResolveRequested event;
  event.order_id = order_id;
  event.active_op_id = active_op_id;
  event.cargo_location = cargo_location;
  event.device_stopped = device_stopped;
  event.abort = abort;
  event.note = "现场确认设备已停止";
  return event;
}

TimerFired make_timer(const std::string & timer_id, int generation)
{
  TimerFired event;
  event.timer_id = timer_id;
  event.generation = generation;
  return event;
}

ReleaseAmrRequested make_release(const std::string & amr_id, const std::string & quarantine_op_id)
{
  ReleaseAmrRequested event;
  event.amr_id = amr_id;
  event.quarantine_op_id = quarantine_op_id;
  return event;
}

// 在 run_dispatch_step 之后取消订单：先 T08（进入 CANCELING），再收到导航“已取消”（T09），
// 订单 CANCELED，三项资源全部释放。返回 T09 这一步。
Step run_cancel_release_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  run_step(orchestrator, make_cancel(ORDER_ID));
  return run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::CANCELED));
}

// 在 run_dispatch_step 之后取消订单并让取消超时：T08 之后取消超时定时器到期（T24），
// 订单 CANCELED，两个站释放，robot1 隔离并记下操作 01（V03）。返回 T24 这一步。
Step run_cancel_timeout_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  run_step(orchestrator, make_cancel(ORDER_ID));
  TimerFired timer;
  timer.timer_id = CANCEL_TIMER_ID;
  const std::optional<Order> order = orchestrator.find_order(ORDER_ID);
  timer.generation = order.has_value() ? order->timer_generation : -1;
  return run_step(orchestrator, timer);
}

// 在 run_dispatch_step 之后取消订单（T08）：订单 TO_SOURCE -> CANCELING，一条记录。
Step run_cancel_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  return run_step(orchestrator, make_cancel(ORDER_ID));
}

// 在 run_dispatch_step 之后，导航失败（T06，等待重试），退避定时器到期后用新操作号重发：
// 订单仍为 TO_SOURCE，一条前后状态相同的记录，订单（当前操作号、代次）有变化。返回重发这一步。
Step run_backoff_reissue_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::FAILED));
  TimerFired timer;
  timer.timer_id = BACKOFF_TIMER_ID;
  const std::optional<Order> order = orchestrator.find_order(ORDER_ID);
  timer.generation = order.has_value() ? order->timer_generation : -1;
  return run_step(orchestrator, timer);
}

// 在 run_cancel_step 之后再次取消（T29）：订单仍为 CANCELING，一条前后状态相同的记录。
Step run_repeated_cancel_step(Orchestrator & orchestrator)
{
  run_cancel_step(orchestrator);
  return run_step(orchestrator, make_cancel(ORDER_ID));
}

// 受理并调度之后，去取货站的导航成功（T05）。返回 T05 这一步。
Step run_t05_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  return run_nav_success_step(orchestrator);
}

// T05 之后装货成功（T10）。返回 T10 这一步。
Step run_t10_step(Orchestrator & orchestrator)
{
  run_t05_step(orchestrator);
  return run_step(
    orchestrator, make_station_result("ORD-000001-02-LOAD", StationResultCode::SUCCEEDED));
}

// 状态类检查的布置：在 run_dispatch_step 的基础上另登记 robot2（离线、AVAILABLE、没人持有），
// 再处理一次不改任何订单和资源的事件（STATION_C 再次上线）。
// 此时 ORD-000001 为 TO_SOURCE，持有 robot1、STATION_A、STATION_B。
Step run_idle_step(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  EXPECT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  bring_up_all(orchestrator);
  run_step(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  return run_step(orchestrator, make_online("STATION_C"));
}

// 确认 run_idle_step 的布置符合预期，并且本身没有任何违反。
void expect_idle_step_legal(const Step & step)
{
  ASSERT_EQ(step.after.orders.count(ORDER_ID), 1u);
  ASSERT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::TO_SOURCE);
  ASSERT_EQ(step.after.amr_owners.count("robot1"), 1u);
  ASSERT_EQ(step.after.station_owners.count("STATION_A"), 1u);
  ASSERT_EQ(step.after.station_owners.count("STATION_B"), 1u);
  ASSERT_EQ(step.after.vehicles.count("robot2"), 1u);
  ASSERT_EQ(step.after.vehicles.at("robot2").state, VehicleState::AVAILABLE);
  ASSERT_TRUE(step.result.changes.orders.empty());
  ASSERT_TRUE(step.result.changes.vehicles.empty());
  ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
}

// 状态类检查的一个子情形：对处理前、处理后两份副本做同样的修改，期望只有 target 报违反。
struct StateCase
{
  std::string name;
  std::function<void(CoreStateCopy &)> change;
  InvariantCheck target;
  std::string subject_part;
  std::string detail_part;  // 违反的期望或实际中必须含有的说明，用来确认报出的是哪一类问题
  // 目标检查项应报出的违反条数；0 表示不核对条数（只有这一个子情形的根因只有一个时才填）
  std::size_t violation_count = 0;
};

void expect_only_check_fails(
  const std::vector<InvariantViolation> & violations, InvariantCheck target,
  const std::string & subject_part, const std::string & detail_part = "",
  std::optional<std::size_t> record_number = std::nullopt, std::size_t violation_count = 0);

void run_state_cases(const std::vector<StateCase> & cases)
{
  for (const StateCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    Step step = run_idle_step(orchestrator);
    ASSERT_NO_FATAL_FAILURE(expect_idle_step_legal(step));
    test_case.change(step.before);
    test_case.change(step.after);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, step.result, step.after), test_case.target,
      test_case.subject_part, test_case.detail_part, std::nullopt, test_case.violation_count);
  }
}

// 违反项正好只有 target 这一项：先确认其余检查项都没有报违反，再确认 target 报出的违反中
// 有一条同时满足：对象含 subject_part；期望或实际含 detail_part（不为空时），用来确认报出的是
// 哪一类问题；第几条事件记录等于 record_number（有值时）。violation_count 不为 0 时，
// 还要求 target 报出的违反恰好这么多条。
void expect_only_check_fails(
  const std::vector<InvariantViolation> & violations, InvariantCheck target,
  const std::string & subject_part, const std::string & detail_part,
  std::optional<std::size_t> record_number, std::size_t violation_count)
{
  std::size_t target_count = 0;
  for (const InvariantViolation & violation : violations) {
    if (violation.check != target) {
      ADD_FAILURE() << "其余检查项也报了违反：" << describe_violation(violation);
    } else {
      ++target_count;
    }
  }
  bool has_match = false;
  std::string listing;
  for (const InvariantViolation & violation : violations) {
    listing += "\n" + describe_violation(violation);
    const bool is_detail_matching = detail_part.empty() ||
      violation.expected.find(detail_part) != std::string::npos ||
      violation.actual.find(detail_part) != std::string::npos;
    const bool is_record_matching =
      !record_number.has_value() || violation.record_number == record_number;
    if (violation.check == target && violation.subject.find(subject_part) != std::string::npos &&
      is_detail_matching && is_record_matching)
    {
      has_match = true;
    }
  }
  EXPECT_TRUE(has_match) << "期望 [" << invariant_check_name(target) << "] 报出对象含“" <<
    subject_part << "”、说明含“" << detail_part << "”、第 " <<
    (record_number.has_value() ? std::to_string(*record_number) : std::string("（不限）")) <<
    " 条事件记录的违反，实际全部违反：" << listing;
  if (violation_count != 0) {
    EXPECT_EQ(target_count, violation_count) << "目标检查项报出的违反条数不对：" << listing;
  }
}

// ---------- 逐字段比较的自检 ----------

// 字段全部有值、且不是默认值的订单：改任何一个字段都能看出来。
Order make_full_order()
{
  Order order;
  order.order_id = "ORD-000001";
  order.client_request_id = "req-1";
  order.source_station = "STATION_A";
  order.dest_station = "STATION_B";
  order.cargo_id = "CARGO-01";
  order.state = OrderState::TO_SOURCE;
  order.cargo_location = CargoLocation::AMR;
  order.amr_id = "robot1";
  order.active_op_id = "ORD-000001-01-NAV_SOURCE";
  order.current_round = 2;
  order.next_op_seq = 3;
  order.timer_generation = 4;
  order.last_error = "上一次的错误";
  return order;
}

Operation make_full_operation()
{
  Operation operation;
  operation.op_id = "ORD-000001-02-LOAD";
  operation.order_id = "ORD-000001";
  operation.device_id = "STATION_A";
  operation.op_type = OpType::LOAD;
  operation.round = 2;
  operation.attempt = 3;
  operation.status = OperationStatus::FAILED;
  operation.terminal_result = TerminalResult::REJECTED;
  return operation;
}

Vehicle make_full_vehicle()
{
  Vehicle vehicle;
  vehicle.amr_id = "robot1";
  vehicle.state = VehicleState::QUARANTINED;
  vehicle.online = true;
  vehicle.ready = true;
  vehicle.quarantine_op_id = "ORD-000001-01-NAV_SOURCE";
  return vehicle;
}

HeldResources make_full_held_resources()
{
  HeldResources held;
  held.amr_id = "robot1";
  held.station_ids = {"STATION_A", "STATION_B"};
  return held;
}

// 字段自检的一个子情形：改哪个字段、改成什么样、怎么改。四种结构各一个，写法相同。
struct OrderFieldCase
{
  std::string field;
  std::string how;
  std::function<void(Order &)> change;
};

struct OperationFieldCase
{
  std::string field;
  std::string how;
  std::function<void(Operation &)> change;
};

struct VehicleFieldCase
{
  std::string field;
  std::string how;
  std::function<void(Vehicle &)> change;
};

struct HeldResourcesFieldCase
{
  std::string field;
  std::string how;
  std::function<void(HeldResources &)> change;
};

}  // namespace

TEST(FieldCompare, OrderEachFieldChange_DetectedAsThatFieldOnly)
{
  const Order base = make_full_order();
  ASSERT_TRUE(differing_order_fields(base, base).empty());

  const std::vector<OrderFieldCase> cases = {
    {"order_id", "另一个值", [](Order & o) {o.order_id = "ORD-000009";}},
    {"client_request_id", "另一个值", [](Order & o) {o.client_request_id = "req-9";}},
    {"source_station", "另一个值", [](Order & o) {o.source_station = "STATION_C";}},
    {"dest_station", "另一个值", [](Order & o) {o.dest_station = "STATION_D";}},
    {"cargo_id", "另一个值", [](Order & o) {o.cargo_id = "CARGO-09";}},
    {"state", "另一个值", [](Order & o) {o.state = OrderState::LOADING;}},
    {"cargo_location", "另一个值", [](Order & o) {o.cargo_location = CargoLocation::DEST;}},
    {"amr_id", "另一个值", [](Order & o) {o.amr_id = "robot2";}},
    {"amr_id", "无值", [](Order & o) {o.amr_id = std::nullopt;}},
    {"active_op_id", "另一个值", [](Order & o) {o.active_op_id = "ORD-000001-02-LOAD";}},
    {"active_op_id", "无值", [](Order & o) {o.active_op_id = std::nullopt;}},
    {"current_round", "另一个值", [](Order & o) {o.current_round = 3;}},
    {"next_op_seq", "另一个值", [](Order & o) {o.next_op_seq = 9;}},
    {"timer_generation", "另一个值", [](Order & o) {o.timer_generation = 9;}},
    {"last_error", "另一个值", [](Order & o) {o.last_error = "另一个错误";}},
    {"last_error", "无值", [](Order & o) {o.last_error = std::nullopt;}},
  };
  for (const OrderFieldCase & test_case : cases) {
    SCOPED_TRACE(test_case.field + " 改为" + test_case.how);
    Order changed = base;
    test_case.change(changed);
    const std::vector<FieldDifference> differences = differing_order_fields(changed, base);
    ASSERT_EQ(differences.size(), 1u);
    EXPECT_EQ(differences[0].field, test_case.field);
    EXPECT_NE(differences[0].left, differences[0].right);
  }
}

TEST(FieldCompare, OperationEachFieldChange_DetectedAsThatFieldOnly)
{
  const Operation base = make_full_operation();
  ASSERT_TRUE(differing_operation_fields(base, base).empty());

  const std::vector<OperationFieldCase> cases = {
    {"op_id", "另一个值", [](Operation & o) {o.op_id = "ORD-000001-09-LOAD";}},
    {"order_id", "另一个值", [](Operation & o) {o.order_id = "ORD-000009";}},
    {"device_id", "另一个值", [](Operation & o) {o.device_id = "STATION_C";}},
    {"op_type", "另一个值", [](Operation & o) {o.op_type = OpType::UNLOAD;}},
    {"round", "另一个值", [](Operation & o) {o.round = 3;}},
    {"attempt", "另一个值", [](Operation & o) {o.attempt = 1;}},
    {"status", "另一个值", [](Operation & o) {o.status = OperationStatus::ABANDONED;}},
    {"terminal_result", "另一个值",
      [](Operation & o) {o.terminal_result = TerminalResult::FAILED;}},
    {"terminal_result", "无值", [](Operation & o) {o.terminal_result = std::nullopt;}},
  };
  for (const OperationFieldCase & test_case : cases) {
    SCOPED_TRACE(test_case.field + " 改为" + test_case.how);
    Operation changed = base;
    test_case.change(changed);
    const std::vector<FieldDifference> differences = differing_operation_fields(changed, base);
    ASSERT_EQ(differences.size(), 1u);
    EXPECT_EQ(differences[0].field, test_case.field);
    EXPECT_NE(differences[0].left, differences[0].right);
  }
}

TEST(FieldCompare, VehicleEachFieldChange_DetectedAsThatFieldOnly)
{
  const Vehicle base = make_full_vehicle();
  ASSERT_TRUE(differing_vehicle_fields(base, base).empty());

  const std::vector<VehicleFieldCase> cases = {
    {"amr_id", "另一个值", [](Vehicle & v) {v.amr_id = "robot2";}},
    {"state", "另一个值", [](Vehicle & v) {v.state = VehicleState::AVAILABLE;}},
    {"online", "另一个值", [](Vehicle & v) {v.online = false;}},
    {"ready", "另一个值", [](Vehicle & v) {v.ready = false;}},
    {"quarantine_op_id", "另一个值",
      [](Vehicle & v) {v.quarantine_op_id = "ORD-000002-01-NAV_SOURCE";}},
    {"quarantine_op_id", "无值", [](Vehicle & v) {v.quarantine_op_id = std::nullopt;}},
  };
  for (const VehicleFieldCase & test_case : cases) {
    SCOPED_TRACE(test_case.field + " 改为" + test_case.how);
    Vehicle changed = base;
    test_case.change(changed);
    const std::vector<FieldDifference> differences = differing_vehicle_fields(changed, base);
    ASSERT_EQ(differences.size(), 1u);
    EXPECT_EQ(differences[0].field, test_case.field);
    EXPECT_NE(differences[0].left, differences[0].right);
  }
}

TEST(FieldCompare, HeldResourcesEachFieldChange_DetectedAsThatFieldOnly)
{
  const HeldResources base = make_full_held_resources();
  ASSERT_TRUE(differing_held_resources_fields(base, base).empty());

  const std::vector<HeldResourcesFieldCase> cases = {
    {"amr_id", "另一个值", [](HeldResources & h) {h.amr_id = "robot2";}},
    {"amr_id", "无值", [](HeldResources & h) {h.amr_id = std::nullopt;}},
    {"station_ids", "少一个站", [](HeldResources & h) {h.station_ids = {"STATION_B"};}},
    {"station_ids", "换一个站",
      [](HeldResources & h) {h.station_ids = {"STATION_A", "STATION_C"};}},
  };
  for (const HeldResourcesFieldCase & test_case : cases) {
    SCOPED_TRACE(test_case.field + " 改为" + test_case.how);
    HeldResources changed = base;
    test_case.change(changed);
    const std::vector<FieldDifference> differences =
      differing_held_resources_fields(changed, base);
    ASSERT_EQ(differences.size(), 1u);
    EXPECT_EQ(differences[0].field, test_case.field);
    EXPECT_NE(differences[0].left, differences[0].right);
  }
}

// ---------- 变更集核对 ----------

TEST(ChangeSetCheck, LegalDispatchAndNavSuccess_NoViolation)
{
  Orchestrator orchestrator;
  const Step dispatch = run_dispatch_step(orchestrator);
  ASSERT_NO_FATAL_FAILURE(expect_full_dispatch_change_set(dispatch));

  const Step nav_success = run_nav_success_step(orchestrator);
  EXPECT_TRUE(
    check_after_handle(
      nav_success.before, nav_success.event, nav_success.result, nav_success.after).empty());
  // 这一步确实改了已有的订单和操作、新增了操作：后面“完整”的负向测试要用到它
  EXPECT_EQ(nav_success.result.changes.orders.count(ORDER_ID), 1u);
  EXPECT_EQ(nav_success.result.changes.operations.count(NAV_OP_01), 1u);
  EXPECT_EQ(nav_success.result.changes.operations.count("ORD-000001-02-LOAD"), 1u);
}

TEST(ChangeSetCheck, Match_EntryDiffersFromMemory_Violation)
{
  struct Case
  {
    std::string name;
    std::function<void(ChangeSet &)> change;
    std::string subject_part;
  };
  const std::vector<Case> cases = {
    {"订单的一个字段",
      [](ChangeSet & c) {c.orders.at(ORDER_ID).cargo_location = CargoLocation::AMR;},
      "changes.orders[ORD-000001] 的字段 cargo_location"},
    {"操作的一个字段", [](ChangeSet & c) {c.operations.at(NAV_OP_01).attempt = 2;},
      "changes.operations[ORD-000001-01-NAV_SOURCE] 的字段 attempt"},
    {"车辆的一个字段", [](ChangeSet & c) {c.vehicles.at("robot1").ready = false;},
      "changes.vehicles[robot1] 的字段 ready"},
    {"持有关系少一个站", [](ChangeSet & c) {c.holdings.at(ORDER_ID).station_ids = {"STATION_A"};},
      "changes.holdings[ORD-000001] 的字段 station_ids"},
    {"next_order_seq", [](ChangeSet & c) {c.next_order_seq = 5;}, "changes.next_order_seq"},
  };
  for (const Case & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    const Step step = run_dispatch_step(orchestrator);
    ASSERT_NO_FATAL_FAILURE(expect_full_dispatch_change_set(step));
    HandleResult changed = step.result;
    test_case.change(changed.changes);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, changed, step.after),
      InvariantCheck::CHANGES_MATCH_MEMORY,
      test_case.subject_part);
  }
}

TEST(ChangeSetCheck, Match_KeyNotInMemory_Violation)
{
  struct Case
  {
    std::string name;
    std::function<void(ChangeSet &)> change;
    std::string subject_part;
  };
  const std::vector<Case> cases = {
    {"订单", [](ChangeSet & c) {c.orders.insert_or_assign("ORD-000009", c.orders.at(ORDER_ID));},
      "changes.orders[ORD-000009]"},
    {"操作",
      [](ChangeSet & c) {
        c.operations.insert_or_assign("ORD-000009-01-NAV_SOURCE", c.operations.at(NAV_OP_01));
      },
      "changes.operations[ORD-000009-01-NAV_SOURCE]"},
    {"车辆", [](ChangeSet & c) {c.vehicles.insert_or_assign("robot9", c.vehicles.at("robot1"));},
      "changes.vehicles[robot9]"},
    {"持有关系的订单",
      [](ChangeSet & c) {c.holdings.insert_or_assign("ORD-000009", HeldResources{});},
      "changes.holdings[ORD-000009]"},
  };
  for (const Case & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    const Step step = run_dispatch_step(orchestrator);
    ASSERT_NO_FATAL_FAILURE(expect_full_dispatch_change_set(step));
    HandleResult changed = step.result;
    test_case.change(changed.changes);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, changed, step.after),
      InvariantCheck::CHANGES_MATCH_MEMORY,
      test_case.subject_part);
  }
}

TEST(ChangeSetCheck, Complete_EntryMissingAfterDispatch_Violation)
{
  // 受理并调度：订单、操作是新增的，车辆、持有关系、next_order_seq 是有变化的
  struct Case
  {
    std::string name;
    std::function<void(ChangeSet &)> change;
    std::string subject_part;
  };
  const std::vector<Case> cases = {
    {"新增的订单", [](ChangeSet & c) {c.orders.erase(ORDER_ID);}, "订单 ORD-000001"},
    {"新增的操作", [](ChangeSet & c) {c.operations.erase(NAV_OP_01);},
      "操作 ORD-000001-01-NAV_SOURCE"},
    {"有变化的车辆", [](ChangeSet & c) {c.vehicles.erase("robot1");}, "车辆 robot1"},
    {"有变化的持有关系", [](ChangeSet & c) {c.holdings.erase(ORDER_ID);},
      "订单 ORD-000001 持有的资源"},
    {"有变化的 next_order_seq", [](ChangeSet & c) {c.next_order_seq = std::nullopt;},
      "next_order_seq"},
  };
  for (const Case & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    const Step step = run_dispatch_step(orchestrator);
    ASSERT_NO_FATAL_FAILURE(expect_full_dispatch_change_set(step));
    HandleResult changed = step.result;
    test_case.change(changed.changes);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, changed, step.after),
      InvariantCheck::CHANGES_COMPLETE,
      test_case.subject_part);
  }
}

TEST(ChangeSetCheck, Complete_ChangedEntryMissingAfterNavSuccess_Violation)
{
  // 导航成功：已有的订单和操作 01 内容变了（不是新增），从变更集中去掉也要被发现
  struct Case
  {
    std::string name;
    std::function<void(ChangeSet &)> change;
    std::string subject_part;
  };
  const std::vector<Case> cases = {
    {"有变化的订单", [](ChangeSet & c) {c.orders.erase(ORDER_ID);}, "订单 ORD-000001"},
    {"有变化的操作", [](ChangeSet & c) {c.operations.erase(NAV_OP_01);},
      "操作 ORD-000001-01-NAV_SOURCE"},
  };
  for (const Case & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    ASSERT_NO_FATAL_FAILURE(expect_full_dispatch_change_set(run_dispatch_step(orchestrator)));
    const Step step = run_nav_success_step(orchestrator);
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    HandleResult changed = step.result;
    test_case.change(changed.changes);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, changed, step.after),
      InvariantCheck::CHANGES_COMPLETE,
      test_case.subject_part);
  }
}

TEST(ChangeSetCheck, Complete_HoldingsMissingAfterAllReleased_Violation)
{
  // T09 释放三项资源后订单不再持有任何资源，它只出现在处理前的持有者表里；
  // 这一项持有关系的变化同样必须进变更集
  Orchestrator orchestrator;
  const Step step = run_cancel_release_step(orchestrator);
  ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
  ASSERT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::CANCELED);
  ASSERT_EQ(step.before.amr_owners.at("robot1"), ORDER_ID);
  ASSERT_TRUE(step.after.amr_owners.empty());
  ASSERT_TRUE(step.after.station_owners.empty());
  ASSERT_EQ(step.result.changes.holdings.count(ORDER_ID), 1u);

  HandleResult changed = step.result;
  changed.changes.holdings.erase(ORDER_ID);
  expect_only_check_fails(
    check_after_handle(step.before, step.event, changed, step.after),
    InvariantCheck::CHANGES_COMPLETE, "订单 ORD-000001 持有的资源");
}

TEST(ChangeSetCheck, Complete_EntryRemovedFromMemory_Violation)
{
  // 处理后内存里少了一项：变更集没有“删除”这种写法，外壳无法把它写进数据库。
  // 布置在订单取消、资源全部释放之后，被删的订单和车辆没有被任何持有关系引用，
  // 所以只有“完整”核对会报
  struct Case
  {
    std::string name;
    std::function<void(CoreStateCopy &)> remove;
    std::string subject_part;
  };
  const std::vector<Case> cases = {
    {"操作", [](CoreStateCopy & s) {s.operations.erase(NAV_OP_01);},
      "操作 ORD-000001-01-NAV_SOURCE"},
    {"订单", [](CoreStateCopy & s) {s.orders.erase(ORDER_ID);}, "订单 ORD-000001"},
    {"车辆", [](CoreStateCopy & s) {s.vehicles.erase("robot1");}, "车辆 robot1"},
  };
  for (const Case & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    run_cancel_release_step(orchestrator);
    const Step step = run_step(orchestrator, make_online("STATION_C"));
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    ASSERT_TRUE(step.result.changes.orders.empty());
    ASSERT_TRUE(step.result.changes.operations.empty());
    ASSERT_TRUE(step.result.changes.vehicles.empty());

    CoreStateCopy changed_after = step.after;
    test_case.remove(changed_after);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, step.result, changed_after),
      InvariantCheck::CHANGES_COMPLETE, test_case.subject_part);
  }
}

TEST(ChangeSetCheck, Complete_NewVehicleNotInChanges_Violation)
{
  // 车辆只通过 add_vehicle 登记，handle 不会新增车辆，所以只能手工改“处理后”的副本。
  // 新车取默认值（AVAILABLE、没有持有者和隔离操作号），其他检查项不会因它报违反
  Orchestrator orchestrator;
  run_cancel_release_step(orchestrator);
  const Step step = run_step(orchestrator, make_online("STATION_C"));
  ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
  ASSERT_TRUE(step.result.changes.vehicles.empty());
  ASSERT_EQ(step.before.vehicles.count("robot2"), 0u);

  CoreStateCopy changed_after = step.after;
  Vehicle added;
  added.amr_id = "robot2";
  changed_after.vehicles.insert_or_assign(added.amr_id, added);
  // 带说明文字：与“有变化的车辆”那一类违反区分开
  expect_only_check_fails(
    check_after_handle(step.before, step.event, step.result, changed_after),
    InvariantCheck::CHANGES_COMPLETE, "车辆 robot2", "新增的车辆出现在 changes.vehicles",
    std::nullopt, 1u);
}

TEST(ChangeSetCheck, Complete_UnchangedEntryPresent_NoViolation)
{
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(expect_full_dispatch_change_set(run_dispatch_step(orchestrator)));
  // robot1 已经在线，再次上线：车辆没有变化，但设备状态事件仍把它写进 changes.vehicles
  DeviceOnline online;
  online.device_id = "robot1";
  const Step step = run_step(orchestrator, online);
  ASSERT_EQ(step.result.changes.vehicles.count("robot1"), 1u);
  const Vehicle vehicle_before = step.before.vehicles.at("robot1");
  const Vehicle vehicle_after = step.after.vehicles.at("robot1");
  ASSERT_TRUE(differing_vehicle_fields(vehicle_before, vehicle_after).empty());
  EXPECT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());

  // 再手工放进一个没变化的订单和它没变化的持有关系：同样不算错误
  HandleResult with_extra = step.result;
  with_extra.changes.orders.insert_or_assign(ORDER_ID, step.after.orders.at(ORDER_ID));
  with_extra.changes.holdings.insert_or_assign(ORDER_ID, held_resources_of(step.after, ORDER_ID));
  EXPECT_TRUE(check_after_handle(step.before, step.event, with_extra, step.after).empty());
}

// ---------- I1 ----------

TEST(Invariant, I1_AssignedVehicleWithoutOwner_Violation)
{
  run_state_cases(
  {
    {"robot2 为 ASSIGNED，持有者表中没有它",
      [](CoreStateCopy & s) {s.vehicles.at("robot2").state = VehicleState::ASSIGNED;},
      InvariantCheck::I1, "车辆 robot2", "ASSIGNED 时在持有者表中"},
  });
}

TEST(Invariant, I1_OwnedVehicleNotAssigned_Violation)
{
  run_state_cases(
  {
    {"robot1 有持有者，状态却是 AVAILABLE",
      [](CoreStateCopy & s) {s.vehicles.at("robot1").state = VehicleState::AVAILABLE;},
      InvariantCheck::I1, "车辆 robot1", "时状态为 ASSIGNED"},
    {"robot1 有持有者，状态却是 QUARANTINED（隔离操作号齐全）",
      [](CoreStateCopy & s) {
        s.vehicles.at("robot1").state = VehicleState::QUARANTINED;
        s.vehicles.at("robot1").quarantine_op_id = NAV_OP_01;
      },
      InvariantCheck::I1, "车辆 robot1", "时状态为 ASSIGNED"},
  });
}

TEST(Invariant, I1_OwnerOrderMissingOrEnded_Violation)
{
  run_state_cases(
  {
    {"持有者订单不存在",
      [](CoreStateCopy & s) {
        s.amr_owners.insert_or_assign("robot2", "ORD-000009");
        s.vehicles.at("robot2").state = VehicleState::ASSIGNED;
      },
      InvariantCheck::I1, "车辆 robot2", "订单表中没有"},
    {"持有者订单已结束（两个站已释放，只剩车）",
      [](CoreStateCopy & s) {
        s.orders.at(ORDER_ID).state = OrderState::COMPLETED;
        s.orders.at(ORDER_ID).cargo_location = CargoLocation::DEST;  // 与 COMPLETED 相符
        s.station_owners.clear();
      },
      InvariantCheck::I1, "车辆 robot1", "是活动订单"},
  });
}

TEST(Invariant, I1_OrderHoldsTwoVehicles_Violation)
{
  // 按订单汇总持有资源时只能留下一台车，第二台车会被掩盖；逐项遍历持有者表才能发现
  run_state_cases(
  {
    {"ORD-000001 同时持有 robot1 和 robot2",
      [](CoreStateCopy & s) {
        s.amr_owners.insert_or_assign("robot2", ORDER_ID);
        s.vehicles.at("robot2").state = VehicleState::ASSIGNED;
      },
      InvariantCheck::I1, "车辆 robot2", "的 amr_id 是这台车"},
    // 订单改为持有未登记的 robot9，robot1 同时放回 AVAILABLE：这样 amr_id 与持有者表一致、
    // 车辆状态也一致，只剩“持有者表中的车没有登记”这一个根因，必须恰好报一条
    {"持有者表中有一台未登记的车",
      [](CoreStateCopy & s) {
        s.amr_owners.erase("robot1");
        s.vehicles.at("robot1").state = VehicleState::AVAILABLE;
        s.amr_owners.insert_or_assign("robot9", ORDER_ID);
        s.orders.at(ORDER_ID).amr_id = std::string("robot9");
      },
      InvariantCheck::I1, "车辆 robot9", "车辆表中没有这台车", 1u},
  });
}

TEST(Invariant, I1_QuarantineOpIdNotMatchingState_Violation)
{
  run_state_cases(
  {
    {"QUARANTINED 却没有隔离操作号",
      [](CoreStateCopy & s) {s.vehicles.at("robot2").state = VehicleState::QUARANTINED;},
      InvariantCheck::I1, "车辆 robot2", "QUARANTINED 时记有隔离操作号"},
    {"AVAILABLE 却有隔离操作号",
      [](CoreStateCopy & s) {s.vehicles.at("robot2").quarantine_op_id = NAV_OP_01;},
      InvariantCheck::I1, "车辆 robot2", "AVAILABLE 时没有隔离操作号"},
    {"ASSIGNED 却有隔离操作号",
      [](CoreStateCopy & s) {s.vehicles.at("robot1").quarantine_op_id = NAV_OP_01;},
      InvariantCheck::I1, "车辆 robot1", "ASSIGNED 时没有隔离操作号"},
  });
}

TEST(Invariant, I1_QuarantineReleasedByV04_NoViolation)
{
  {
    SCOPED_TRACE("T24 之后：旧订单已取消并保留 amr_id，车辆隔离");
    Orchestrator orchestrator;
    const Step step = run_cancel_timeout_step(orchestrator);
    EXPECT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::CANCELED);
    EXPECT_EQ(step.after.orders.at(ORDER_ID).amr_id, std::string("robot1"));
    EXPECT_EQ(step.after.vehicles.at("robot1").state, VehicleState::QUARANTINED);
    EXPECT_EQ(step.after.vehicles.at("robot1").quarantine_op_id, std::string(NAV_OP_01));
  }
  {
    SCOPED_TRACE("操作员解除隔离（ReleaseAmrRequested 被接受）");
    Orchestrator orchestrator;
    run_cancel_timeout_step(orchestrator);
    const Step step = run_step(orchestrator, make_release("robot1", NAV_OP_01));
    ASSERT_EQ(step.after.vehicles.at("robot1").state, VehicleState::AVAILABLE);
    EXPECT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
  }
  {
    SCOPED_TRACE("隔离前那个导航操作的终结结果到达（E5 的例外）");
    Orchestrator orchestrator;
    run_cancel_timeout_step(orchestrator);
    const Step step = run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));
    ASSERT_EQ(step.after.vehicles.at("robot1").state, VehicleState::AVAILABLE);
    EXPECT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
  }
}

TEST(Invariant, I1_QuarantineLeftWithoutV04Cause_Violation)
{
  {
    SCOPED_TRACE("无关事件之后车辆不再隔离");
    Orchestrator orchestrator;
    run_cancel_timeout_step(orchestrator);
    Step step = run_step(orchestrator, make_online("STATION_C"));
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    // 车辆在处理后变为 AVAILABLE，并同样写进变更集：只有来源核对会报
    Vehicle & vehicle = step.after.vehicles.at("robot1");
    vehicle.state = VehicleState::AVAILABLE;
    vehicle.quarantine_op_id = std::nullopt;
    step.result.changes.vehicles.insert_or_assign("robot1", vehicle);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, step.result, step.after), InvariantCheck::I1,
      "车辆 robot1", "解除隔离来自");
  }
  {
    SCOPED_TRACE("解除隔离请求的应答为拒绝");
    Orchestrator orchestrator;
    run_cancel_timeout_step(orchestrator);
    Step step = run_step(orchestrator, make_release("robot1", NAV_OP_01));
    ASSERT_TRUE(step.result.reply.has_value());
    step.result.reply->accepted = false;
    expect_only_check_fails(
      check_after_handle(step.before, step.event, step.result, step.after), InvariantCheck::I1,
      "车辆 robot1", "解除隔离来自");
  }
  {
    SCOPED_TRACE("解除隔离请求没有应答");
    Orchestrator orchestrator;
    run_cancel_timeout_step(orchestrator);
    Step step = run_step(orchestrator, make_release("robot1", NAV_OP_01));
    step.result.reply = std::nullopt;
    expect_only_check_fails(
      check_after_handle(step.before, step.event, step.result, step.after), InvariantCheck::I1,
      "车辆 robot1", "解除隔离来自");
  }
  {
    SCOPED_TRACE("解除隔离请求针对的是另一台车");
    Orchestrator orchestrator;
    run_cancel_timeout_step(orchestrator);
    const Step step = run_step(orchestrator, make_release("robot1", NAV_OP_01));
    expect_only_check_fails(
      check_after_handle(step.before, make_release("robot2", NAV_OP_01), step.result, step.after),
      InvariantCheck::I1, "车辆 robot1", "解除隔离来自");
  }
  {
    SCOPED_TRACE("导航结果的操作号不是隔离时记下的那个");
    Orchestrator orchestrator;
    run_cancel_timeout_step(orchestrator);
    const Step step = run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));
    expect_only_check_fails(
      check_after_handle(
        step.before, make_nav_result("ORD-000001-09-NAV_SOURCE", NavResult::SUCCEEDED),
        step.result, step.after),
      InvariantCheck::I1, "车辆 robot1", "解除隔离来自");
  }
}

// ---------- I1：隔离操作号与隔离的来源（V03、V04、E4、E5） ----------

namespace
{

// 从一次真实的处理出发，改输入事件、处理前或处理后的状态（必要时连同变更集），
// 期望只有 target 报违反。字段含义同 TriggerCase。
struct StepCase
{
  std::string name;
  std::function<Step(Orchestrator &)> run;
  std::function<void(Step &)> change;
  std::string subject_part;
  std::string detail_part;
  // 违反必须指向第几条事件记录；不属于某一条记录的违反为空，不核对
  std::optional<std::size_t> record_number = std::nullopt;
  std::size_t violation_count = 0;  // 目标检查项应报出的违反条数；0 表示不核对条数
};

void run_step_cases(InvariantCheck target, const std::vector<StepCase> & cases)
{
  for (const StepCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    Step step = test_case.run(orchestrator);
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    test_case.change(step);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, step.result, step.after), target,
      test_case.subject_part, test_case.detail_part, test_case.record_number,
      test_case.violation_count);
  }
}

// 违反项恰好来自 expected_checks 中的检查项：其中每一项都报了，其他检查项都没有报。
// 用于一个构造同时违反两项规则、两项都应报出的组合情形。
void expect_exactly_checks_fail(
  const std::vector<InvariantViolation> & violations,
  const std::set<InvariantCheck> & expected_checks)
{
  std::set<InvariantCheck> reported;
  std::string listing;
  for (const InvariantViolation & violation : violations) {
    reported.insert(violation.check);
    listing += "\n" + describe_violation(violation);
  }
  EXPECT_EQ(reported, expected_checks) << "报出违反的检查项不对，实际全部违反：" << listing;
}

// 改处理后的一个操作，并把变更集中的同一项改成同样的内容：变更集核对仍然满足。
void change_operation_after(
  Step & step, const std::string & op_id, const std::function<void(Operation &)> & change)
{
  change(step.after.operations.at(op_id));
  change(step.result.changes.operations.at(op_id));
}

// 改处理后的 ORD-000001，并把变更集中的同一项改成同样的内容。
void change_order_after(Step & step, const std::function<void(Order &)> & change)
{
  change(step.after.orders.at(ORDER_ID));
  change(step.result.changes.orders.at(ORDER_ID));
}

// 改处理后的一辆车，并把它写进变更集（变更集里原来没有也加上）。
void change_vehicle_after(
  Step & step, const std::string & amr_id, const std::function<void(Vehicle &)> & change)
{
  Vehicle & vehicle = step.after.vehicles.at(amr_id);
  change(vehicle);
  step.result.changes.vehicles.insert_or_assign(amr_id, vehicle);
}

// 改处理前、处理后两份副本中的同一个操作（前后一致，变更集核对不受影响）。
void change_operation_both(
  Step & step, const std::string & op_id, const std::function<void(Operation &)> & change)
{
  change(step.before.operations.at(op_id));
  change(step.after.operations.at(op_id));
}

// 只改处理前的一个操作，处理后不动（模拟本次处理把这个字段改成了别的值）。处理后的同一操作
// 写进变更集：处理前后不同的操作必须出现在变更集中，这样变更集核对仍然满足。
void change_operation_before_only(
  Step & step, const std::string & op_id, const std::function<void(Operation &)> & change)
{
  change(step.before.operations.at(op_id));
  step.result.changes.operations.insert_or_assign(op_id, step.after.operations.at(op_id));
}

// 在处理前、处理后两份副本中加入同一个 ISSUED 操作，作为隔离操作号可以指向的对象。
// 前后相同，变更集核对不受影响；没有订单把它作为当前操作，其他检查项不看它。
void add_operation_both(
  Step & step, const std::string & op_id, const std::string & device_id, OpType op_type)
{
  Operation operation;
  operation.op_id = op_id;
  operation.order_id = ORDER_ID;
  operation.device_id = device_id;
  operation.op_type = op_type;
  step.before.operations.insert_or_assign(op_id, operation);
  step.after.operations.insert_or_assign(op_id, operation);
}

constexpr char EXTRA_NAV_OP[] = "ORD-000001-09-NAV_SOURCE";

// 取消超时后 robot1 隔离，记下 NAV_OP_01；随后 NAV_OP_01 的成功结果到达，按 V04 解除隔离
// （E5 的例外）。返回解除隔离这一步。
Step run_v04_nav_release_step(Orchestrator & orchestrator)
{
  run_cancel_timeout_step(orchestrator);
  return run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));
}

// 取消超时后 robot1 隔离，再处理一次无关事件（STATION_C 再次上线）：robot1 前后都隔离。
Step run_idle_while_quarantined_step(Orchestrator & orchestrator)
{
  run_cancel_timeout_step(orchestrator);
  return run_step(orchestrator, make_online("STATION_C"));
}

// 定义在后面的 I4 部分：T14 之后卸货成功（T17）。
Step run_t17_step(Orchestrator & orchestrator);

// ORD-000001 走完全程（T01–T17）后提交 ORD-000002（C->D），同一次处理中分给 robot1；
// 再取消 ORD-000002（T08）并让取消超时（T24）：robot1 隔离，记下 ORD-000002-01-NAV_SOURCE。
// 返回 T24 这一步。
Step run_t24_after_completed_order(Orchestrator & orchestrator)
{
  run_t17_step(orchestrator);
  run_step(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));
  run_step(orchestrator, make_cancel("ORD-000002"));
  const std::optional<Order> order = orchestrator.find_order("ORD-000002");
  return run_step(
    orchestrator,
    make_timer("cancel-ORD-000002", order.has_value() ? order->timer_generation : -1));
}

// 在副本中登记一辆处理前空闲的 robot2（run_backoff_reissue_step 的布置里没有它）。
void add_idle_robot2_both(Step & step)
{
  Vehicle vehicle;
  vehicle.amr_id = "robot2";
  step.before.vehicles.insert_or_assign("robot2", vehicle);
  step.after.vehicles.insert_or_assign("robot2", vehicle);
}

}  // namespace

TEST(Invariant, I1_QuarantineReleasedByEachNavResult_NoViolation)
{
  // 隔离前那个导航操作的三种终结结果都能按 V04 解除隔离
  const std::vector<std::pair<std::string, NavResult>> cases = {
    {"成功", NavResult::SUCCEEDED}, {"失败", NavResult::FAILED}, {"已取消", NavResult::CANCELED},
  };
  for (const auto & [name, result] : cases) {
    SCOPED_TRACE(name);
    Orchestrator orchestrator;
    run_cancel_timeout_step(orchestrator);
    const Step step = run_step(orchestrator, make_nav_result(NAV_OP_01, result));
    ASSERT_EQ(step.after.vehicles.at("robot1").state, VehicleState::AVAILABLE);
    EXPECT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
  }
}

TEST(Invariant, I1_QuarantineReleasedByInvalidNavResult_Violation)
{
  // 导航结果的操作号等于隔离操作号，但结果本身或隔离操作不满足 V04、E4、E5：不能据此解除隔离
  run_step_cases(
    InvariantCheck::I1,
  {
    {"结果不是合法的导航终结结果", run_v04_nav_release_step,
      [](Step & step) {step.event = make_nav_result(NAV_OP_01, static_cast<NavResult>(99));},
      "车辆 robot1", "不是合法的导航终结结果", std::nullopt, 1u},
    {"隔离操作已放弃（E4）", run_v04_nav_release_step,
      [](Step & step) {
        change_operation_both(
          step, NAV_OP_01, [](Operation & o) {o.status = OperationStatus::ABANDONED;});
      },
      "车辆 robot1", "已放弃（E4）", std::nullopt, 1u},
    {"隔离操作属于另一台车", run_v04_nav_release_step,
      [](Step & step) {
        change_operation_both(step, NAV_OP_01, [](Operation & o) {o.device_id = "robot2";});
      },
      "车辆 robot1", "不是这台车的导航操作", std::nullopt, 1u},
    {"隔离操作不是导航", run_v04_nav_release_step,
      [](Step & step) {
        change_operation_both(step, NAV_OP_01, [](Operation & o) {o.op_type = OpType::LOAD;});
      },
      "车辆 robot1", "不是这台车的导航操作", std::nullopt, 1u},
    {"隔离操作处理前不存在", run_v04_nav_release_step,
      [](Step & step) {
        step.before.operations.erase(NAV_OP_01);
        step.after.operations.erase(NAV_OP_01);
      },
      "车辆 robot1", "处理前不存在", std::nullopt, 1u},
    {"隔离操作所属订单处理前未结束（E5）", run_v04_nav_release_step,
      [](Step & step) {
        // 订单改为排队中、不持有任何东西，其他检查项都满足
        for (CoreStateCopy * state : {&step.before, &step.after}) {
          Order & order = state->orders.at(ORDER_ID);
          order.state = OrderState::QUEUED;
          order.amr_id = std::nullopt;
          order.active_op_id = std::nullopt;
        }
        step.result.changes.events.at(0).from_state = OrderState::QUEUED;
        step.result.changes.events.at(0).to_state = OrderState::QUEUED;
      },
      "车辆 robot1", "处理前不是终态（E5）", std::nullopt, 1u},
    // 处理前的非法值、处理后已合法：“取值合法”只看处理后，不会报，所以这里按条件不成立报
    {"隔离操作处理前类型为非法值，处理后合法", run_v04_nav_release_step,
      [](Step & step) {
        change_operation_before_only(
          step, NAV_OP_01, [](Operation & o) {o.op_type = static_cast<OpType>(99);});
      },
      "车辆 robot1", "类型 非法取值(99)", std::nullopt, 1u},
    {"隔离操作处理前状态为非法值，处理后合法", run_v04_nav_release_step,
      [](Step & step) {
        change_operation_before_only(
          step, NAV_OP_01, [](Operation & o) {o.status = static_cast<OperationStatus>(99);});
      },
      "车辆 robot1", "无从确认不是 ABANDONED", std::nullopt, 1u},
  });
}

TEST(Invariant, I1_QuarantineOpIdNotValidOperation_Violation)
{
  // 处理后为 QUARANTINED 的车，隔离操作号必须指向这台车的导航操作（V04 靠它解除隔离）；
  // 进入隔离时还必须是处理前持有者订单的当前操作
  run_step_cases(
    InvariantCheck::I1,
  {
    {"隔离操作号指向不存在的操作", run_cancel_timeout_step,
      [](Step & step) {
        change_vehicle_after(
          step, "robot1", [](Vehicle & v) {v.quarantine_op_id = std::string(EXTRA_NAV_OP);});
      },
      "车辆 robot1", "指向处理后存在的操作", std::nullopt, 1u},
    {"隔离操作号指向另一台车的导航", run_cancel_timeout_step,
      [](Step & step) {
        add_operation_both(step, EXTRA_NAV_OP, "robot2", OpType::NAV_SOURCE);
        change_vehicle_after(
          step, "robot1", [](Vehicle & v) {v.quarantine_op_id = std::string(EXTRA_NAV_OP);});
      },
      "车辆 robot1", "指向这台车的导航操作", std::nullopt, 1u},
    {"隔离操作号指向装货操作", run_cancel_timeout_step,
      [](Step & step) {
        add_operation_both(step, "ORD-000001-09-LOAD", "robot1", OpType::LOAD);
        change_vehicle_after(
          step, "robot1",
          [](Vehicle & v) {v.quarantine_op_id = std::string("ORD-000001-09-LOAD");});
      },
      "车辆 robot1", "指向这台车的导航操作", std::nullopt, 1u},
    // 进入隔离时，隔离操作号是隔离前那个导航操作：处理前持有者订单的当前操作（04 V04、E5）
    {"隔离操作号指向这台车此前已完成订单的导航", run_t24_after_completed_order,
      [](Step & step) {
        change_vehicle_after(
          step, "robot1", [](Vehicle & v) {v.quarantine_op_id = std::string(NAV_OP_01);});
      },
      "车辆 robot1", "等于处理前持有者订单", std::nullopt, 1u},
    {"处理前持有者订单没有当前操作号", run_t24_after_completed_order,
      [](Step & step) {step.before.orders.at("ORD-000002").active_op_id = std::nullopt;},
      "车辆 robot1", "当前操作号为 null", std::nullopt, 1u},
  });
}

TEST(Invariant, I1_QuarantineOpIdChangedWhileQuarantined_Violation)
{
  // 隔离期间隔离操作号不得改变，否则另一个操作的结果会把尚未确认停下的车放出来
  run_step_cases(
    InvariantCheck::I1,
  {
    {"改为另一个合法的导航操作", run_idle_while_quarantined_step,
      [](Step & step) {
        add_operation_both(step, EXTRA_NAV_OP, "robot1", OpType::NAV_SOURCE);
        change_vehicle_after(
          step, "robot1", [](Vehicle & v) {v.quarantine_op_id = std::string(EXTRA_NAV_OP);});
      },
      "车辆 robot1", "隔离期间隔离操作号不变", std::nullopt, 1u},
    // 改为不存在的操作号，同时违反“不变”和“指向存在的操作”两条
    {"改为不存在的操作号", run_idle_while_quarantined_step,
      [](Step & step) {
        change_vehicle_after(
          step, "robot1",
          [](Vehicle & v) {v.quarantine_op_id = std::string("ORD-000002-01-NAV_SOURCE");});
      },
      "车辆 robot1", "隔离期间隔离操作号不变", std::nullopt, 2u},
  });
}

TEST(Invariant, I1_QuarantineEnteredWithoutCancelTimeout_Violation)
{
  // 进入隔离（V03）只能来自取消超时：本次输入是 TimerFired，且处理前持有这台车的订单本次状态改变
  run_step_cases(
    InvariantCheck::I1,
  {
    {"空闲车在设备上线事件中被隔离", run_idle_step,
      [](Step & step) {
        add_operation_both(step, EXTRA_NAV_OP, "robot2", OpType::NAV_SOURCE);
        change_vehicle_after(
          step, "robot2", [](Vehicle & v) {
            v.state = VehicleState::QUARANTINED;
            v.quarantine_op_id = std::string(EXTRA_NAV_OP);
          });
      },
      "车辆 robot2", "进入隔离（V03）", std::nullopt, 1u},
    {"定时器事件中，没有持有者的车被隔离", run_backoff_reissue_step,
      [](Step & step) {
        add_idle_robot2_both(step);
        add_operation_both(step, EXTRA_NAV_OP, "robot2", OpType::NAV_SOURCE);
        change_vehicle_after(
          step, "robot2", [](Vehicle & v) {
            v.state = VehicleState::QUARANTINED;
            v.quarantine_op_id = std::string(EXTRA_NAV_OP);
          });
      },
      "车辆 robot2", "进入隔离（V03）", std::nullopt, 1u},
    // 隔离操作号为空串，同时违反 V03 和“指向存在的操作”两条
    {"空闲车在设备上线事件中被隔离，隔离操作号为空串", run_idle_step,
      [](Step & step) {
        change_vehicle_after(
          step, "robot2", [](Vehicle & v) {
            v.state = VehicleState::QUARANTINED;
            v.quarantine_op_id = std::string("");
          });
      },
      "车辆 robot2", "进入隔离（V03）", std::nullopt, 2u},
    // 持有者订单本次状态改变（T09），但输入不是 TimerFired
    {"导航结果事件中，持有者订单状态改变的车被隔离", run_cancel_release_step,
      [](Step & step) {
        change_vehicle_after(
          step, "robot1", [](Vehicle & v) {
            v.state = VehicleState::QUARANTINED;
            v.quarantine_op_id = std::string(NAV_OP_01);
          });
      },
      "车辆 robot1", "进入隔离（V03）", std::nullopt, 1u},
    // 输入是 TimerFired、处理前有持有者，但持有者订单本次只有一条前后状态相同的记录。
    // 用另一台车 robot2，只在处理前让 ORD-000001 持有它：处理后它没有持有者，可以是隔离状态；
    // 订单的持有资源因此有变化，同时写进变更集
    {"退避定时器事件中，持有者订单状态没有改变的车被隔离", run_backoff_reissue_step,
      [](Step & step) {
        add_idle_robot2_both(step);
        add_operation_both(step, EXTRA_NAV_OP, "robot2", OpType::NAV_SOURCE);
        step.before.amr_owners.insert_or_assign("robot2", ORDER_ID);
        step.result.changes.holdings.insert_or_assign(
          ORDER_ID, held_resources_of(step.after, ORDER_ID));
        change_vehicle_after(
          step, "robot2", [](Vehicle & v) {
            v.state = VehicleState::QUARANTINED;
            v.quarantine_op_id = std::string(EXTRA_NAV_OP);
          });
      },
      "车辆 robot2", "进入隔离（V03）", std::nullopt, 1u},
  });
}

// ---------- I2 ----------

TEST(Invariant, I2_StationOwnerMissingOrEnded_Violation)
{
  run_state_cases(
  {
    {"持有者订单不存在",
      [](CoreStateCopy & s) {s.station_owners.insert_or_assign("STATION_C", "ORD-000009");},
      InvariantCheck::I2, "工作站 STATION_C", "订单表中没有"},
    {"持有者订单已结束（车和取货站已释放，只剩放货站）",
      [](CoreStateCopy & s) {
        s.orders.at(ORDER_ID).state = OrderState::COMPLETED;
        s.orders.at(ORDER_ID).cargo_location = CargoLocation::DEST;  // 与 COMPLETED 相符
        s.amr_owners.clear();
        s.vehicles.at("robot1").state = VehicleState::AVAILABLE;
        s.station_owners.erase("STATION_A");
      },
      InvariantCheck::I2, "工作站 STATION_B", "是活动订单"},
  });
}

TEST(Invariant, I2_StationNotOwnersSourceOrDest_Violation)
{
  run_state_cases(
  {
    {"ORD-000001（A->B）持有 STATION_C",
      [](CoreStateCopy & s) {s.station_owners.insert_or_assign("STATION_C", ORDER_ID);},
      InvariantCheck::I2, "工作站 STATION_C", "取货站或放货站"},
  });
}

TEST(Invariant, I2_StationNotRegistered_Violation)
{
  // 未登记的站 STATION_X 恰好是持有者订单的取货站：持有者存在、是活动订单、站名对得上，
  // 只有“未登记”这一项能发现。副本中把订单的取货站改成 STATION_X，持有者表同步改，
  // 资源集合（TO_SOURCE 持有三项）仍然满足
  Orchestrator orchestrator;
  Step step = run_idle_step(orchestrator);
  ASSERT_NO_FATAL_FAILURE(expect_idle_step_legal(step));
  ASSERT_EQ(step.after.registered_stations.count("STATION_X"), 0u);
  for (CoreStateCopy * state : {&step.before, &step.after}) {
    state->orders.at(ORDER_ID).source_station = "STATION_X";
    state->station_owners.erase("STATION_A");
    state->station_owners.insert_or_assign("STATION_X", ORDER_ID);
  }

  const std::vector<InvariantViolation> violations =
    check_after_handle(step.before, step.event, step.result, step.after);

  std::string listing;
  for (const InvariantViolation & violation : violations) {
    listing += "\n" + describe_violation(violation);
  }
  ASSERT_EQ(violations.size(), 1u) << "实际全部违反：" << listing;
  EXPECT_EQ(violations[0].check, InvariantCheck::I2);
  EXPECT_EQ(violations[0].subject, "工作站 STATION_X");
  EXPECT_FALSE(violations[0].record_number.has_value());
  EXPECT_EQ(violations[0].expected, "持有者表中的工作站已登记");
  EXPECT_EQ(violations[0].actual, "工作站登记表中没有这个站");
}

// ---------- I3 ----------

namespace
{

// I3 的一个子情形：从一次真实的处理出发，改其中的事件记录（必要时连同处理前后的订单状态、
// 变更集中的订单一起改，使其余检查项仍然满足），期望只有 I3 报违反。
struct RecordCase
{
  std::string name;
  std::function<Step(Orchestrator &)> run;
  std::function<void(Step &)> change;
  std::string subject_part;
  std::string detail_part;  // 违反的期望或实际中必须含有的说明
  // 违反必须指向第几条事件记录；与某一条记录无关的违反（回放终点等）为空，不核对
  std::optional<std::size_t> record_number = std::nullopt;
};

void run_record_cases(const std::vector<RecordCase> & cases)
{
  for (const RecordCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    Step step = test_case.run(orchestrator);
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    test_case.change(step);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, step.result, step.after), InvariantCheck::I3,
      test_case.subject_part, test_case.detail_part, test_case.record_number);
  }
}

// 把订单在处理前、处理后（以及变更集中）的状态改成给定值，用来构造转移表外的边。
void set_order_state_before(Step & step, OrderState state)
{
  step.before.orders.at(ORDER_ID).state = state;
}

void set_order_state_after(Step & step, OrderState state)
{
  step.after.orders.at(ORDER_ID).state = state;
  step.result.changes.orders.at(ORDER_ID).state = state;
}

}  // namespace

TEST(Invariant, I3_FromStateNotReplayedState_Violation)
{
  run_record_cases(
  {
    {"新订单的第一条记录带了原状态", run_dispatch_step,
      [](Step & step) {step.result.changes.events.at(0).from_state = OrderState::QUEUED;},
      "订单 ORD-000001", "from_state 为 （无）", 1u},
    {"已有订单的记录原状态与处理前不同", run_cancel_step,
      [](Step & step) {step.result.changes.events.at(0).from_state = OrderState::QUEUED;},
      "订单 ORD-000001", "from_state 为 TO_SOURCE", 1u},
  });
}

TEST(Invariant, I3_RecordsOutOfOrder_Violation)
{
  // 同一订单的两条记录颠倒后接不上。用不涉及调度记录的两条：T08（TO_SOURCE -> CANCELING）
  // 之后追加一条 CANCELING 自环（T29 的形状），再把两条颠倒。调度记录排在前面的情形
  // 见 I4_PollRecordBeforeEventRecord_Violation
  run_record_cases(
  {
    {"T29 形状的自环排在 T08 之前", run_cancel_step,
      [](Step & step) {
        std::vector<EventRecord> & events = step.result.changes.events;
        ASSERT_EQ(events.size(), 1u);
        EventRecord self_loop = events.at(0);
        self_loop.from_state = OrderState::CANCELING;
        self_loop.to_state = OrderState::CANCELING;
        events.push_back(self_loop);
        std::swap(events.at(0), events.at(1));
      },
      "订单 ORD-000001", "from_state 为", 1u},
  });
}

TEST(Invariant, I3_StateChangeWithoutMatchingRecord_Violation)
{
  run_record_cases(
  {
    {"缺 T03 的记录：回放终点 QUEUED 与处理后的 TO_SOURCE 不同", run_dispatch_step,
      [](Step & step) {step.result.changes.events.pop_back();},
      "订单 ORD-000001", "处理后的状态等于回放终点"},
    {"已有订单的状态变了却没有记录", run_cancel_step,
      [](Step & step) {step.result.changes.events.clear();},
      "订单 ORD-000001", "状态变化有事件记录"},
    {"新增的订单没有任何记录", run_dispatch_step,
      [](Step & step) {step.result.changes.events.clear();},
      "订单 ORD-000001", "新增的订单有事件记录"},
  });
}

TEST(Invariant, I3_EdgeNotInM1Table_Violation)
{
  run_record_cases(
  {
    {"T27 的形状：TO_SOURCE -> FAILED 由定时器触发（M4）", run_cancel_timeout_step,
      [](Step & step) {
        set_order_state_before(step, OrderState::TO_SOURCE);
        set_order_state_after(step, OrderState::FAILED);
        step.result.changes.events.at(0).from_state = OrderState::TO_SOURCE;
        step.result.changes.events.at(0).to_state = OrderState::FAILED;
      },
      "订单 ORD-000001", "在 M1 边表中", 1u},
    {"T28 的形状：TO_DEST -> NEEDS_RECONCILIATION 由定时器触发（M4）", run_backoff_reissue_step,
      [](Step & step) {
        set_order_state_before(step, OrderState::TO_DEST);
        set_order_state_after(step, OrderState::NEEDS_RECONCILIATION);
        // 货物位置随状态一起改成相符的 AMR（去放货站时货在车上），只留下边不在表中这一个问题
        step.before.orders.at(ORDER_ID).cargo_location = CargoLocation::AMR;
        step.after.orders.at(ORDER_ID).cargo_location = CargoLocation::AMR;
        step.result.changes.orders.at(ORDER_ID).cargo_location = CargoLocation::AMR;
        // 进入人工核验的边不改当前操作号（04 第 3.3 节）：真实的重发产生了新的操作号，
        // 这里把处理后订单和变更集中的订单改回处理前的值，使手工拼出的状态符合这条规定，
        // 只留下边不在表中这一个问题
        step.after.orders.at(ORDER_ID).active_op_id = step.before.orders.at(ORDER_ID).active_op_id;
        step.result.changes.orders.at(ORDER_ID).active_op_id =
        step.before.orders.at(ORDER_ID).active_op_id;
        step.result.changes.events.at(0).from_state = OrderState::TO_DEST;
        step.result.changes.events.at(0).to_state = OrderState::NEEDS_RECONCILIATION;
      },
      "订单 ORD-000001", "在 M1 边表中", 1u},
    {"T08 的状态对由定时器触发", run_backoff_reissue_step,
      [](Step & step) {
        set_order_state_after(step, OrderState::CANCELING);
        step.result.changes.events.at(0).to_state = OrderState::CANCELING;
      },
      "订单 ORD-000001", "在 M1 边表中", 1u},
    {"跳过中间状态：新订单直接进入 LOADING", run_dispatch_step,
      [](Step & step) {
        set_order_state_after(step, OrderState::LOADING);
        step.result.changes.events.pop_back();
        step.result.changes.events.at(0).to_state = OrderState::LOADING;
      },
      "订单 ORD-000001", "在 M1 边表中", 1u},
  });
}

TEST(Invariant, I3_RecordStateFieldsInvalid_Violation)
{
  run_record_cases(
  {
    {"关联订单的记录没有 to_state", run_dispatch_step,
      [](Step & step) {step.result.changes.events.at(1).to_state = std::nullopt;},
      "订单 ORD-000001", "关联订单的记录带 to_state", 2u},
    {"不关联订单的记录带了状态", run_idle_step,
      [](Step & step) {
        step.result.changes.events.at(0).from_state = OrderState::QUEUED;
        step.result.changes.events.at(0).to_state = OrderState::QUEUED;
      },
      "不关联订单的记录", "不带订单状态", 1u},
    {"记录指向的订单在处理前后都不存在", run_idle_step,
      [](Step & step) {
        EventRecord & record = step.result.changes.events.at(0);
        record.order_id = std::string("ORD-000009");
        record.from_state = OrderState::QUEUED;
        record.to_state = OrderState::QUEUED;
      },
      "订单 ORD-000009", "记录指向的订单存在", 1u},
  });
}

TEST(Invariant, I3_InvalidStateValue_ReportedWithoutCrash)
{
  const OrderState invalid = static_cast<OrderState>(99);
  run_record_cases(
  {
    {"新状态是非法取值", run_dispatch_step,
      [invalid](Step & step) {
        set_order_state_after(step, invalid);
        step.result.changes.events.at(1).to_state = invalid;
      },
      "订单 ORD-000001", "在 M1 边表中", 2u},
    {"原状态是非法取值", run_cancel_step,
      [invalid](Step & step) {
        set_order_state_before(step, invalid);
        step.result.changes.events.at(0).from_state = invalid;
      },
      "订单 ORD-000001", "在 M1 边表中", 1u},
  });

  // 违反记录里写出非法取值本身，便于定位
  Orchestrator orchestrator;
  Step step = run_dispatch_step(orchestrator);
  set_order_state_after(step, invalid);
  step.result.changes.events.at(1).to_state = invalid;
  bool has_invalid_text = false;
  for (const InvariantViolation & violation : check_i3(step.before, step.result, step.after)) {
    has_invalid_text =
      has_invalid_text || violation.actual.find("非法取值(99)") != std::string::npos;
  }
  EXPECT_TRUE(has_invalid_text);
}

TEST(Invariant, I3_SelfLoopRecordsConsistent_NoViolation)
{
  // 前后状态相同的记录只要求与回放一致：退避到期后重发（TO_SOURCE 自环），
  // 以及取消中再次取消（T29，CANCELING 自环）
  {
    SCOPED_TRACE("退避到期后重发");
    Orchestrator orchestrator;
    const Step step = run_backoff_reissue_step(orchestrator);
    ASSERT_EQ(step.result.changes.events.size(), 1u);
    EXPECT_EQ(step.result.changes.events.at(0).from_state, OrderState::TO_SOURCE);
    EXPECT_EQ(step.result.changes.events.at(0).to_state, OrderState::TO_SOURCE);
    EXPECT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
  }
  {
    SCOPED_TRACE("取消中再次取消（T29）");
    Orchestrator orchestrator;
    run_cancel_step(orchestrator);
    const Step step = run_step(orchestrator, make_cancel(ORDER_ID));
    ASSERT_EQ(step.result.changes.events.size(), 1u);
    EXPECT_EQ(step.result.changes.events.at(0).from_state, OrderState::CANCELING);
    EXPECT_EQ(step.result.changes.events.at(0).to_state, OrderState::CANCELING);
    EXPECT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
  }
}

// ---------- I4 ----------

namespace
{

// I4 的一个子情形：从一次真实的处理出发，改事件记录、输入事件或处理前的状态，
// 期望只有 I4 报违反，并且报出的是 detail_part 说明的那一类问题。
struct TriggerCase
{
  std::string name;
  std::function<Step(Orchestrator &)> run;
  std::function<void(Step &)> change;
  std::string subject_part;
  std::string detail_part;
  std::optional<std::size_t> record_number = std::nullopt;  // 违反必须指向第几条事件记录
  std::size_t violation_count = 0;  // I4 应报出的违反条数；0 表示不核对条数
};

void run_trigger_cases(const std::vector<TriggerCase> & cases)
{
  for (const TriggerCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    Step step = test_case.run(orchestrator);
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    test_case.change(step);
    expect_only_check_fails(
      check_after_handle(step.before, step.event, step.result, step.after), InvariantCheck::I4,
      test_case.subject_part, test_case.detail_part, test_case.record_number,
      test_case.violation_count);
  }
}

}  // namespace

TEST(Invariant, I4_TriggerOnUnchangedOrUnlinkedRecord_Violation)
{
  run_trigger_cases(
  {
    {"状态不变的记录（T29）触发源为 SchedulePoll", run_repeated_cancel_step,
      [](Step & step) {step.result.changes.events.at(0).trigger = "SchedulePoll";},
      "订单 ORD-000001", "SchedulePoll 只用于 T03", 1u, 1u},
    {"不关联订单的记录触发源与输入事件不同", run_idle_step,
      [](Step & step) {step.result.changes.events.at(0).trigger = "NavFinished";},
      "不关联订单的记录", "本次输入事件的类型名 DeviceOnline", 1u, 1u},
  });
}

TEST(Invariant, I4_EdgeTriggerNotInputEvent_Violation)
{
  // 输入是取消超时，却出现由导航结果触发的 T09 记录：这条边在表中，I3 不报，由 I4 报
  run_trigger_cases(
  {
    {"输入 TimerFired，记录为 NavFinished 触发的 T09", run_cancel_timeout_step,
      [](Step & step) {step.result.changes.events.at(0).trigger = "NavFinished";},
      "订单 ORD-000001", "T09 的 trigger 等于本次输入事件的类型名 TimerFired", 1u, 1u},
  });
}

TEST(Invariant, I4_TriggerOpIdOnNonAdvanceRecord_Violation)
{
  run_trigger_cases(
  {
    {"状态不变的记录（退避到期重发）带 trigger_op_id", run_backoff_reissue_step,
      [](Step & step) {
        step.result.changes.events.at(0).trigger_op_id = std::string("ORD-000001-02-NAV_SOURCE");
      },
      "订单 ORD-000001", "非成功推进的记录不带 trigger_op_id", 1u, 1u},
    {"不是成功推进的边（T08）带 trigger_op_id", run_cancel_step,
      [](Step & step) {step.result.changes.events.at(0).trigger_op_id = std::string(NAV_OP_01);},
      "订单 ORD-000001", "（T08）不带 trigger_op_id", 1u, 1u},
    // 第 2 条记录：T03 不是成功推进，同样不带 trigger_op_id
    {"同一次处理的第 2 条记录（T03）带 trigger_op_id", run_dispatch_step,
      [](Step & step) {step.result.changes.events.at(1).trigger_op_id = std::string(NAV_OP_01);},
      "订单 ORD-000001", "（T03）不带 trigger_op_id", 2u, 1u},
  });
}

TEST(Invariant, I4_SuccessAdvanceTriggerOpIdMismatch_Violation)
{
  run_trigger_cases(
  {
    {"T05 没有 trigger_op_id", run_t05_step,
      [](Step & step) {step.result.changes.events.at(0).trigger_op_id = std::nullopt;},
      "订单 ORD-000001", "T05 成功推进带 trigger_op_id", 1u, 1u},
    {"trigger_op_id 与输入事件的操作号不同", run_t05_step,
      [](Step & step) {
        step.event = make_nav_result("ORD-000001-09-NAV_SOURCE", NavResult::SUCCEEDED);
      },
      "订单 ORD-000001", "等于输入事件的操作号", 1u, 1u},
    {"trigger_op_id 不是处理前订单的当前操作号", run_t05_step,
      [](Step & step) {
        step.before.orders.at(ORDER_ID).active_op_id = std::string("ORD-000001-09-NAV_SOURCE");
      },
      "订单 ORD-000001", "等于处理前订单的当前操作号", 1u, 1u},
  });
}

TEST(Invariant, I4_SuccessAdvanceOperationNotValidBefore_Violation)
{
  // 都改处理前的操作：处理后操作 01 已是 SUCCEEDED，只有用处理前的状态才能看出问题
  run_trigger_cases(
  {
    {"处理前操作不是 ISSUED（E1）", run_t05_step,
      [](Step & step) {
        step.before.operations.at(NAV_OP_01).status = OperationStatus::FAILED;
      },
      "订单 ORD-000001", "处理前为 ISSUED", 1u, 1u},
    {"处理前操作已有终结结果（E2）", run_t05_step,
      [](Step & step) {
        step.before.operations.at(NAV_OP_01).terminal_result = TerminalResult::FAILED;
      },
      "订单 ORD-000001", "处理前没有终结结果", 1u, 1u},
    {"T05 的操作类型不是 NAV_SOURCE", run_t05_step,
      [](Step & step) {step.before.operations.at(NAV_OP_01).op_type = OpType::NAV_DEST;},
      "订单 ORD-000001", "类型为 NAV_SOURCE", 1u, 1u},
    // 处理前操作不存在：处理后操作已写入变更集，所以变更集“完整”核对不会报，只剩 I4
    {"处理前操作不存在", run_t05_step,
      [](Step & step) {step.before.operations.erase(NAV_OP_01);},
      "订单 ORD-000001", "处理前已存在", 1u, 1u},
    {"T10 的操作类型不是 LOAD", run_t10_step,
      [](Step & step) {
        step.before.operations.at("ORD-000001-02-LOAD").op_type = OpType::UNLOAD;
      },
      "订单 ORD-000001", "类型为 LOAD", 1u, 1u},
    {"处理前操作状态为非法值，处理后合法", run_t05_step,
      [](Step & step) {
        change_operation_before_only(
          step, NAV_OP_01, [](Operation & o) {o.status = static_cast<OperationStatus>(99);});
      },
      "订单 ORD-000001", "处理前为 ISSUED", 1u, 1u},
  });
}

TEST(Invariant, I4_SuccessAdvanceInputNotSuccess_Violation)
{
  run_trigger_cases(
  {
    {"输入的导航结果不是成功", run_t05_step,
      [](Step & step) {step.event = make_nav_result(NAV_OP_01, NavResult::FAILED);},
      "订单 ORD-000001", "输入结果为成功", 1u, 1u},
    {"输入的装卸结果不是成功", run_t10_step,
      [](Step & step) {
        step.event = make_station_result("ORD-000001-02-LOAD", StationResultCode::REJECTED);
      },
      "订单 ORD-000001", "输入结果为成功", 1u, 1u},
    // 输入类型与记录的触发源不同、成功推进不由设备结果触发，两项各报一条
    {"输入不是设备结果", run_t05_step,
      [](Step & step) {step.event = make_cancel(ORDER_ID);},
      "订单 ORD-000001", "由设备结果", 1u, 2u},
  });
}

TEST(Invariant, I4_EdgeNotInTable_ReportedOnlyByI3)
{
  // 状态改变、三元组不在边表中的记录只由 I3 报，即使触发源是 SchedulePoll、或带 trigger_op_id
  run_record_cases(
  {
    {"SchedulePoll 触发的 QUEUED -> LOADING", run_dispatch_step,
      [](Step & step) {
        set_order_state_after(step, OrderState::LOADING);
        step.result.changes.events.at(1).to_state = OrderState::LOADING;
      },
      "订单 ORD-000001", "在 M1 边表中", 2u},
    {"不在表中的边带 trigger_op_id", run_dispatch_step,
      [](Step & step) {
        set_order_state_after(step, OrderState::LOADING);
        step.result.changes.events.at(1).to_state = OrderState::LOADING;
        step.result.changes.events.at(1).trigger_op_id = std::string(NAV_OP_01);
      },
      "订单 ORD-000001", "在 M1 边表中", 2u},
  });
}

// ---------- I4：非成功推进的事件内容（04 第 3.3 节“事件”列） ----------
//
// 下面的布置各自走到一条非成功推进的边，返回这条边那一次处理。负向测试从这一次真实、合法的
// 处理出发，只改输入事件或处理前的状态，使这条边在边表中、触发源类型也对，但事件内容与边不符。

namespace
{

constexpr char ORDER_ID_2[] = "ORD-000002";
constexpr char LOAD_OP_02[] = "ORD-000001-02-LOAD";
constexpr char NAV_DEST_OP_03[] = "ORD-000001-03-NAV_DEST";
constexpr char UNLOAD_OP_04[] = "ORD-000001-04-UNLOAD";

// 处理第一个事件之前，把导航或装卸的尝试次数上限设为 1：第一次失败就用尽（T07、T12、T16）。
void configure_nav_attempts_one(Orchestrator & orchestrator)
{
  CoreParams params;
  params.nav_max_attempts = 1;
  EXPECT_TRUE(orchestrator.configure(params));
}

void configure_station_attempts_one(Orchestrator & orchestrator)
{
  CoreParams params;
  params.station_max_attempts = 1;
  EXPECT_TRUE(orchestrator.configure(params));
}

// ORD-000001 被调度后，再提交 ORD-000002（C->D）：只有一台车，它排队；然后取消它（T04）。
Step run_t04_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  run_step(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));
  return run_step(orchestrator, make_cancel(ORDER_ID_2));
}

// 导航失败进入等待重试（T06），然后取消（T25）。
Step run_t25_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::FAILED));
  return run_step(orchestrator, make_cancel(ORDER_ID));
}

// 导航尝试上限为 1，去取货站的导航失败：用尽，订单失败（T07）。
Step run_t07_step(Orchestrator & orchestrator)
{
  configure_nav_attempts_one(orchestrator);
  run_dispatch_step(orchestrator);
  return run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::FAILED));
}

// 装卸尝试上限为 1，装货被拒：用尽，订单失败（T12）。
Step run_t12_step(Orchestrator & orchestrator)
{
  configure_station_attempts_one(orchestrator);
  run_t05_step(orchestrator);
  return run_step(orchestrator, make_station_result(LOAD_OP_02, StationResultCode::REJECTED));
}

// 装货返回 FAULT：转人工核验（T13），订单仍持有车、取货站、放货站。
Step run_t13_step(Orchestrator & orchestrator)
{
  run_t05_step(orchestrator);
  return run_step(orchestrator, make_station_result(LOAD_OP_02, StationResultCode::FAULT));
}

// 导航尝试上限为 1，装货成功后去放货站的导航失败：用尽，货在车上，转人工核验（T16）。
Step run_t16_step(Orchestrator & orchestrator)
{
  configure_nav_attempts_one(orchestrator);
  run_t10_step(orchestrator);
  return run_step(orchestrator, make_nav_result(NAV_DEST_OP_03, NavResult::FAILED));
}

// 去取货站的导航被取消，内核没有发起取消：转人工核验（T30），订单仍持有车、取货站、放货站。
Step run_t30_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  return run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::CANCELED));
}

// 装货成功后去放货站的导航被取消：转人工核验（T31）。边与 T16 相同，只有输入和操作的记录不同。
Step run_t31_step(Orchestrator & orchestrator)
{
  run_t10_step(orchestrator);
  return run_step(orchestrator, make_nav_result(NAV_DEST_OP_03, NavResult::CANCELED));
}

// 到达放货站（T14）后卸货返回 FAULT：转人工核验（T19）。
Step run_t19_step(Orchestrator & orchestrator)
{
  run_t10_step(orchestrator);
  run_step(orchestrator, make_nav_result(NAV_DEST_OP_03, NavResult::SUCCEEDED));
  return run_step(orchestrator, make_station_result(UNLOAD_OP_04, StationResultCode::FAULT));
}

// T13 之后核验，确认设备已停止。货在取货站不带 abort 为 T20（回到取货站），带 abort 为
// T20（失败）；货在车上为 T21；货在放货站为 T22。
Step run_t20_to_source_step(Orchestrator & orchestrator)
{
  run_t13_step(orchestrator);
  return run_step(
    orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, true, false));
}

Step run_t20_abort_step(Orchestrator & orchestrator)
{
  run_t13_step(orchestrator);
  return run_step(
    orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, true, true));
}

Step run_t21_step(Orchestrator & orchestrator)
{
  run_t13_step(orchestrator);
  return run_step(
    orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::AMR, true, false));
}

Step run_t22_step(Orchestrator & orchestrator)
{
  run_t13_step(orchestrator);
  return run_step(
    orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::DEST, true, false));
}

}  // namespace

TEST(Invariant, I4_RequestNotForRecordOrder_Violation)
{
  // 请求带的订单号（或 T01 受理的请求内容）与记录关联的订单对不上
  run_trigger_cases(
  {
    {"T01：订单的请求号与输入不同", run_dispatch_step,
      [](Step & step) {
        step.event = make_submit("req-9", "STATION_A", "STATION_B", "CARGO-01");
      },
      "订单 ORD-000001", "client_request_id 与输入相同", 1u, 1u},
    {"T01：订单的货物号与输入不同", run_dispatch_step,
      [](Step & step) {
        step.event = make_submit("req-1", "STATION_A", "STATION_B", "CARGO-09");
      },
      "订单 ORD-000001", "cargo_id 与输入相同", 1u, 1u},
    {"T01：订单的取货站与输入不同", run_dispatch_step,
      [](Step & step) {
        step.event = make_submit("req-1", "STATION_C", "STATION_B", "CARGO-01");
      },
      "订单 ORD-000001", "source_station 与输入相同", 1u, 1u},
    {"T01：订单的放货站与输入不同", run_dispatch_step,
      [](Step & step) {
        step.event = make_submit("req-1", "STATION_A", "STATION_D", "CARGO-01");
      },
      "订单 ORD-000001", "dest_station 与输入相同", 1u, 1u},
    {"T04：取消 ORD-000001，却把排队中的 ORD-000002 取消", run_t04_step,
      [](Step & step) {step.event = make_cancel(ORDER_ID);},
      "订单 ORD-000002", "取消请求指向记录的订单", 1u, 1u},
    {"T08：取消一个不存在的订单，却让 ORD-000001 进入取消中", run_cancel_step,
      [](Step & step) {step.event = make_cancel("ORD-999999");},
      "订单 ORD-000001", "取消请求指向记录的订单", 1u, 1u},
    {"T25：取消另一个订单，却把等待重试的 ORD-000001 取消", run_t25_step,
      [](Step & step) {step.event = make_cancel(ORDER_ID_2);},
      "订单 ORD-000001", "取消请求指向记录的订单", 1u, 1u},
    {"T21：核验另一个订单，却让 ORD-000001 去放货站", run_t21_step,
      [](Step & step) {
        step.event = make_resolve("ORD-999999", LOAD_OP_02, CargoLocation::AMR, true, false);
      },
      "订单 ORD-000001", "核验请求指向记录的订单", 1u, 1u},
  });
}

TEST(Invariant, I4_CancelActiveNavNotMatchingEdge_Violation)
{
  // T08 只用于有进行中导航的订单，T25 只用于没有的（04 T08、T25 的“当前状态”列）。
  // 处理前、处理后的当前操作做同样的修改，变更集核对不受影响
  run_trigger_cases(
  {
    {"T08：处理前当前操作已不是 ISSUED", run_cancel_step,
      [](Step & step) {
        step.before.operations.at(NAV_OP_01).status = OperationStatus::FAILED;
        step.after.operations.at(NAV_OP_01).status = OperationStatus::FAILED;
      },
      "订单 ORD-000001", "处理前当前操作是进行中（ISSUED）的导航", 1u, 1u},
    {"T08：处理前当前操作是 ISSUED 的 LOAD", run_cancel_step,
      [](Step & step) {
        step.before.operations.at(NAV_OP_01).op_type = OpType::LOAD;
        step.after.operations.at(NAV_OP_01).op_type = OpType::LOAD;
      },
      "订单 ORD-000001", "处理前当前操作是进行中（ISSUED）的导航", 1u, 1u},
    {"T25：处理前当前导航仍在进行（ISSUED）", run_t25_step,
      [](Step & step) {
        step.before.operations.at(NAV_OP_01).status = OperationStatus::ISSUED;
        step.after.operations.at(NAV_OP_01).status = OperationStatus::ISSUED;
      },
      "订单 ORD-000001", "处理前没有进行中（ISSUED）的导航", 1u, 1u},
    // 处理前当前操作的状态为非法值、处理后已合法：有没有进行中的导航无从证明，T08、T25 都报
    {"T08：处理前当前操作状态为非法值，处理后合法", run_cancel_step,
      [](Step & step) {
        change_operation_before_only(
          step, NAV_OP_01, [](Operation & o) {o.status = static_cast<OperationStatus>(99);});
      },
      "订单 ORD-000001", "处理前当前操作是进行中（ISSUED）的导航", 1u, 1u},
    {"T25：处理前当前操作状态为非法值，处理后合法", run_t25_step,
      [](Step & step) {
        change_operation_before_only(
          step, NAV_OP_01, [](Operation & o) {o.status = static_cast<OperationStatus>(99);});
      },
      "订单 ORD-000001", "处理前没有进行中（ISSUED）的导航", 1u, 1u},
  });
}

TEST(Invariant, I4_DeviceResultNotCurrentIssuedOperation_Violation)
{
  // 设备结果推动的非成功推进，也必须来自当前操作、处于 ISSUED、还没有终结结果（E1、E2），
  // 操作类型与边对应
  run_trigger_cases(
  {
    {"T12：输入的操作号不是处理前订单的当前操作", run_t12_step,
      [](Step & step) {
        step.event = make_station_result("ORD-000001-09-LOAD", StationResultCode::REJECTED);
      },
      "订单 ORD-000001", "等于处理前订单的当前操作号", 1u, 1u},
    {"T19：处理前没有这个操作", run_t19_step,
      [](Step & step) {step.before.operations.erase(UNLOAD_OP_04);},
      "订单 ORD-000001", "处理前已存在", 1u, 1u},
    {"T07：处理前操作不是 ISSUED（E1）", run_t07_step,
      [](Step & step) {step.before.operations.at(NAV_OP_01).status = OperationStatus::FAILED;},
      "订单 ORD-000001", "处理前为 ISSUED", 1u, 1u},
    {"T16：处理前操作已有终结结果（E2）", run_t16_step,
      [](Step & step) {
        step.before.operations.at(NAV_DEST_OP_03).terminal_result = TerminalResult::FAILED;
      },
      "订单 ORD-000001", "处理前没有终结结果", 1u, 1u},
    {"T13：操作类型不是 LOAD", run_t13_step,
      [](Step & step) {step.before.operations.at(LOAD_OP_02).op_type = OpType::UNLOAD;},
      "订单 ORD-000001", "类型为 LOAD", 1u, 1u},
    {"T30：操作类型不是 NAV_SOURCE", run_t30_step,
      [](Step & step) {step.before.operations.at(NAV_OP_01).op_type = OpType::NAV_DEST;},
      "订单 ORD-000001", "类型为 NAV_SOURCE", 1u, 1u},
    {"T31：操作类型不是 NAV_DEST", run_t31_step,
      [](Step & step) {step.before.operations.at(NAV_DEST_OP_03).op_type = OpType::NAV_SOURCE;},
      "订单 ORD-000001", "类型为 NAV_DEST", 1u, 1u},
    {"T09：操作类型不是导航", run_cancel_release_step,
      [](Step & step) {step.before.operations.at(NAV_OP_01).op_type = OpType::LOAD;},
      "订单 ORD-000001", "类型为导航", 1u, 1u},
    {"T13：处理前操作类型为非法值，处理后合法", run_t13_step,
      [](Step & step) {
        change_operation_before_only(
          step, LOAD_OP_02, [](Operation & o) {o.op_type = static_cast<OpType>(99);});
      },
      "订单 ORD-000001", "类型为 LOAD", 1u, 1u},
    {"T13：操作属于另一个订单", run_t13_step,
      [](Step & step) {
        step.before.operations.at(LOAD_OP_02).order_id = "ORD-000009";
        change_operation_after(step, LOAD_OP_02, [](Operation & o) {o.order_id = "ORD-000009";});
      },
      "订单 ORD-000001", "属于记录的订单 ORD-000001", 1u, 1u},
  });
}

TEST(Invariant, I4_DeviceResultCategoryNotMatchingEdge_Violation)
{
  // 结果类别必须与边的“事件”列相符：已取消不算导航失败，失败也不算已取消；
  // 无法识别的装卸结果码按 FAULT 处理（09 第 2.5 节）
  run_trigger_cases(
  {
    {"T07 由“已取消”触发", run_t07_step,
      [](Step & step) {step.event = make_nav_result(NAV_OP_01, NavResult::CANCELED);},
      "订单 ORD-000001", "输入结果为导航失败", 1u, 1u},
    {"T07 由导航成功触发", run_t07_step,
      [](Step & step) {step.event = make_nav_result(NAV_OP_01, NavResult::SUCCEEDED);},
      "订单 ORD-000001", "输入结果为导航失败", 1u, 1u},
    {"T09 由非法的导航结果值触发", run_cancel_release_step,
      [](Step & step) {step.event = make_nav_result(NAV_OP_01, static_cast<NavResult>(99));},
      "订单 ORD-000001", "输入结果为导航的终结结果", 1u, 1u},
    {"T12 由 FAULT 触发", run_t12_step,
      [](Step & step) {step.event = make_station_result(LOAD_OP_02, StationResultCode::FAULT);},
      "订单 ORD-000001", "输入结果为被拒或失败", 1u, 1u},
    {"T13 由装货成功触发", run_t13_step,
      [](Step & step) {
        step.event = make_station_result(LOAD_OP_02, StationResultCode::SUCCEEDED);
      },
      "订单 ORD-000001", "输入结果为 FAULT", 1u, 1u},
    {"T13 由装货被拒触发", run_t13_step,
      [](Step & step) {
        step.event = make_station_result(LOAD_OP_02, StationResultCode::REJECTED);
      },
      "订单 ORD-000001", "输入结果为 FAULT", 1u, 1u},
    {"T16 由导航成功触发", run_t16_step,
      [](Step & step) {step.event = make_nav_result(NAV_DEST_OP_03, NavResult::SUCCEEDED);},
      "订单 ORD-000001", "输入结果为导航失败", 1u, 1u},
    {"T30 由导航失败触发", run_t30_step,
      [](Step & step) {step.event = make_nav_result(NAV_OP_01, NavResult::FAILED);},
      "订单 ORD-000001", "输入结果为导航已取消", 1u, 1u},
    {"T19 由卸货成功触发", run_t19_step,
      [](Step & step) {
        step.event = make_station_result(UNLOAD_OP_04, StationResultCode::SUCCEEDED);
      },
      "订单 ORD-000001", "输入结果为被拒、失败或 FAULT", 1u, 1u},
  });
}

TEST(Invariant, I4_NavEscalationNotMatchingInput_Violation)
{
  // T16 与 T31 的状态、触发源、操作类型都相同，应执行哪一条只能由输入结果推出。
  // 前两例：实际执行的与输入不符，原因的编号、操作的状态、终结结果三项都要报（逐项核对期望文字）；
  // 后面各例：执行的转移正确，只改坏其中一项，恰好报一条
  struct EscalationCase
  {
    std::string name;
    std::function<Step(Orchestrator &)> run;
    std::function<void(Step &)> change;
    std::vector<std::string> expected;  // 各条违反的期望文字，按报出的顺序
  };
  const std::vector<EscalationCase> cases = {
    {"实际执行 T16，输入为已取消", run_t16_step,
      [](Step & step) {step.event = make_nav_result(NAV_DEST_OP_03, NavResult::CANCELED);},
      {"按输入结果应执行 T31，原因以“T31：”开头",
        "T31 处理后操作 ORD-000001-03-NAV_DEST 为 CANCELED",
        "T31 处理后操作 ORD-000001-03-NAV_DEST 的终结结果为 CANCELED"}},
    {"实际执行 T31，输入为失败", run_t31_step,
      [](Step & step) {step.event = make_nav_result(NAV_DEST_OP_03, NavResult::FAILED);},
      {"按输入结果应执行 T16，原因以“T16：”开头",
        "T16 处理后操作 ORD-000001-03-NAV_DEST 为 FAILED",
        "T16 处理后操作 ORD-000001-03-NAV_DEST 的终结结果为 FAILED"}},
    {"T31 的原因写成 T16", run_t31_step,
      [](Step & step) {step.result.changes.events.at(0).reason = "T16：说明";},
      {"按输入结果应执行 T31，原因以“T31：”开头"}},
    {"T30 的原因没有编号", run_t30_step,
      [](Step & step) {step.result.changes.events.at(0).reason = "导航被取消";},
      {"按输入结果应执行 T30，原因以“T30：”开头"}},
    {"T30 把操作记为 FAILED", run_t30_step,
      [](Step & step) {
        change_operation_after(
          step, NAV_OP_01, [](Operation & o) {o.status = OperationStatus::FAILED;});
      },
      {"T30 处理后操作 ORD-000001-01-NAV_SOURCE 为 CANCELED"}},
    {"T30 没有记终结结果", run_t30_step,
      [](Step & step) {
        change_operation_after(
          step, NAV_OP_01, [](Operation & o) {o.terminal_result = std::nullopt;});
        // 没有“已取消”时，货物位置检查不再按 T30 判断；改成那时允许的 UNKNOWN，只留下 I4 要报的问题
        change_order_after(step, [](Order & o) {o.cargo_location = CargoLocation::UNKNOWN;});
      },
      {"T30 处理后操作 ORD-000001-01-NAV_SOURCE 的终结结果为 CANCELED"}},
  };

  for (const EscalationCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    Step step = test_case.run(orchestrator);
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    test_case.change(step);

    const std::vector<InvariantViolation> violations =
      check_after_handle(step.before, step.event, step.result, step.after);

    std::vector<std::string> expected_texts;
    for (const InvariantViolation & violation : violations) {
      EXPECT_EQ(violation.check, InvariantCheck::I4) << describe_violation(violation);
      EXPECT_EQ(violation.subject, "订单 ORD-000001");
      EXPECT_EQ(violation.record_number, std::size_t{1});
      expected_texts.push_back(violation.expected);
    }
    EXPECT_EQ(expected_texts, test_case.expected);
  }
}

TEST(Invariant, I4_CancelTimeoutTimerNotMatching_Violation)
{
  // T24 只能由该订单的取消超时定时器、以订单当前代次触发（E3）
  run_trigger_cases(
  {
    {"退避定时器", run_cancel_timeout_step,
      [](Step & step) {
        const int generation = step.before.orders.at(ORDER_ID).timer_generation;
        step.event = make_timer(BACKOFF_TIMER_ID, generation);
      },
      "订单 ORD-000001", "取消超时定时器", 1u, 1u},
    {"另一个订单的取消超时定时器", run_cancel_timeout_step,
      [](Step & step) {
        const int generation = step.before.orders.at(ORDER_ID).timer_generation;
        step.event = make_timer("cancel-ORD-000002", generation);
      },
      "订单 ORD-000001", "取消超时定时器", 1u, 1u},
    {"过期的代次", run_cancel_timeout_step,
      [](Step & step) {step.event = make_timer(CANCEL_TIMER_ID, 0);},
      "订单 ORD-000001", "代次等于处理前订单的代次", 1u, 1u},
  });
}

TEST(Invariant, I4_ResolveStatementNotMatchingEdge_Violation)
{
  // 核验被接受的前提：确认设备已停止，货物位置和 abort 与边相符（04 T20–T22、第 3.5 节）；
  // T20 回到取货站时订单仍持有取货站
  run_trigger_cases(
  {
    {"T20 回到取货站：未确认设备已停止", run_t20_to_source_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, false, false);
      },
      "订单 ORD-000001", "确认设备已停止", 1u, 1u},
    {"T20 回到取货站：货物位置是 AMR", run_t20_to_source_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::AMR, true, false);
      },
      "订单 ORD-000001", "货物位置为 SOURCE", 1u, 1u},
    {"T20 回到取货站：带 abort", run_t20_to_source_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, true, true);
      },
      "订单 ORD-000001", "abort 为 false", 1u, 1u},
    {"T20 回到取货站：处理前订单不持有取货站", run_t20_to_source_step,
      [](Step & step) {
        // 只让处理前不持有：持有关系因此有变化，同时写进变更集，变更集核对仍然满足
        step.before.station_owners.erase("STATION_A");
        step.result.changes.holdings.insert_or_assign(
          ORDER_ID, held_resources_of(step.after, ORDER_ID));
      },
      "订单 ORD-000001", "处理前订单持有取货站", 1u, 1u},
    {"T20 失败：不带 abort", run_t20_abort_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, true, false);
      },
      "订单 ORD-000001", "abort 为 true", 1u, 1u},
    {"T21：带 abort", run_t21_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::AMR, true, true);
      },
      "订单 ORD-000001", "abort 为 false", 1u, 1u},
    {"T21：货物位置是 DEST", run_t21_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::DEST, true, false);
      },
      "订单 ORD-000001", "货物位置为 AMR", 1u, 1u},
    {"T22：货物位置是 SOURCE", run_t22_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, true, false);
      },
      "订单 ORD-000001", "货物位置为 DEST", 1u, 1u},
    {"T22：未确认设备已停止", run_t22_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::DEST, false, false);
      },
      "订单 ORD-000001", "确认设备已停止", 1u, 1u},
  });
}

// ---------- 操作号核对：解除隔离、核验、人工核验期间当前操作号不变 ----------

namespace
{

// 定义在后面的正向测试部分：ORD-000001 取消超时、robot1 隔离，ORD-000002 排队。
Step run_t24_with_queued_order(Orchestrator & orchestrator);

// 与真实的当前操作号、隔离操作号都不同的另一个操作号
constexpr char OTHER_LOAD_OP[] = "ORD-000001-09-LOAD";

// 取消超时、robot1 隔离之后，操作员带着本次隔离的操作号解除（V04）。返回解除这一步。
Step run_operator_release_step(Orchestrator & orchestrator)
{
  run_cancel_timeout_step(orchestrator);
  return run_step(orchestrator, make_release("robot1", NAV_OP_01));
}

// ORD-000001 取消超时、robot1 隔离、ORD-000002 排队；操作员解除隔离，同一次处理的收尾调度
// 把 robot1 分给 ORD-000002（T03），处理后车辆是 ASSIGNED。返回解除这一步。
Step run_operator_release_then_t03_step(Orchestrator & orchestrator)
{
  run_t24_with_queued_order(orchestrator);
  Step step = run_step(orchestrator, make_release("robot1", NAV_OP_01));
  EXPECT_EQ(step.after.vehicles.at("robot1").state, VehicleState::ASSIGNED);
  return step;
}

// T13 之后设备状态事件（与该订单无关）：订单停留在人工核验，只写一条不关联订单的 E6 记录。
Step run_t13_then_device_event_step(Orchestrator & orchestrator)
{
  run_t13_step(orchestrator);
  return run_step(orchestrator, make_online("STATION_C"));
}

// T13 之后核验被拒绝（T26 自环）：设备未确认已停止，操作号正确。
Step run_t13_then_t26_step(Orchestrator & orchestrator)
{
  run_t13_step(orchestrator);
  return run_step(
    orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, false, false));
}

// T13 之后取消被拒绝（T23）。
Step run_t13_then_t23_step(Orchestrator & orchestrator)
{
  run_t13_step(orchestrator);
  return run_step(orchestrator, make_cancel(ORDER_ID));
}

// 只改处理后订单的当前操作号（可以改成无值或空串），并写进变更集（订单原来不在变更集中时
// 也加上）：变更集核对仍然满足，只有“当前操作号不变”会报。
void set_active_op_after(Step & step, const std::optional<std::string> & op_id)
{
  Order & order = step.after.orders.at(ORDER_ID);
  order.active_op_id = op_id;
  step.result.changes.orders.insert_or_assign(ORDER_ID, order);
}

// 取处理前订单的当前操作号，用来确认布置出来的步骤确实处在预期的位置。
std::optional<std::string> active_op_before(const Step & step)
{
  return step.before.orders.at(ORDER_ID).active_op_id;
}

}  // namespace

TEST(Invariant, I1_OperatorReleaseWithOtherQuarantineOpId_Violation)
{
  // 操作员解除被接受，但请求中的隔离操作号不是处理前记录的那一个（04 第 3.4 节）：
  // 不能算作解除隔离的来源。处理后车辆是 AVAILABLE，或同一次处理中已被分配，都要核对
  run_step_cases(
    InvariantCheck::I1,
  {
    {"处理后 AVAILABLE：请求的隔离操作号是另一个非空操作号", run_operator_release_step,
      [](Step & step) {step.event = make_release("robot1", EXTRA_NAV_OP);},
      "车辆 robot1", "请求中的隔离操作号为 \"ORD-000001-09-NAV_SOURCE\"，处理前记录的隔离操作号为 "
      "\"ORD-000001-01-NAV_SOURCE\"", std::nullopt, 1u},
    {"处理后 ASSIGNED（T03）：请求的隔离操作号是另一个非空操作号",
      run_operator_release_then_t03_step,
      [](Step & step) {step.event = make_release("robot1", EXTRA_NAV_OP);},
      "车辆 robot1", "请求中的隔离操作号为 \"ORD-000001-09-NAV_SOURCE\"，处理前记录的隔离操作号为 "
      "\"ORD-000001-01-NAV_SOURCE\"", std::nullopt, 1u},
  });
}

TEST(Invariant, I1_OperatorReleaseWithEmptyOrMissingQuarantineOpId_Violation)
{
  // 两边相等但为空串不算一致；处理前的隔离操作号缺值也不能作为来源，说明里写 null
  run_step_cases(
    InvariantCheck::I1,
  {
    {"请求和处理前记录的隔离操作号都是空串", run_operator_release_step,
      [](Step & step) {
        step.before.vehicles.at("robot1").quarantine_op_id = std::string();
        step.event = make_release("robot1", "");
      },
      "车辆 robot1", "请求中的隔离操作号为 \"\"，处理前记录的隔离操作号为 \"\"", std::nullopt, 1u},
    {"处理前记录的隔离操作号缺值", run_operator_release_step,
      [](Step & step) {
        step.before.vehicles.at("robot1").quarantine_op_id = std::nullopt;
        step.event = make_release("robot1", "");
      },
      "车辆 robot1", "请求中的隔离操作号为 \"\"，处理前记录的隔离操作号为 null", std::nullopt, 1u},
  });
}

TEST(Invariant, I4_ResolveRequestOpIdNotActiveOp_Violation)
{
  // 四条核验边（T20 两个分支、T21、T22）都要求请求的操作号等于处理前订单的当前操作号
  // （04 第 3.3 节、第 3.5 节）；只改输入事件的操作号，其余内容仍与边相符
  const std::string detail =
    "请求中的操作号为 \"ORD-000001-09-LOAD\"，处理前订单的当前操作号为 \"ORD-000001-02-LOAD\"";
  run_trigger_cases(
  {
    {"T20 回到取货站", run_t20_to_source_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, OTHER_LOAD_OP, CargoLocation::SOURCE, true, false);
      },
      "订单 ORD-000001", detail, 1u, 1u},
    {"T20 失败（带 abort）", run_t20_abort_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, OTHER_LOAD_OP, CargoLocation::SOURCE, true, true);
      },
      "订单 ORD-000001", detail, 1u, 1u},
    {"T21", run_t21_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, OTHER_LOAD_OP, CargoLocation::AMR, true, false);
      },
      "订单 ORD-000001", detail, 1u, 1u},
    {"T22", run_t22_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, OTHER_LOAD_OP, CargoLocation::DEST, true, false);
      },
      "订单 ORD-000001", detail, 1u, 1u},
  });
}

TEST(Invariant, I4_ResolveRequestOpIdEmpty_Violation)
{
  // 处理前订单的当前操作号和请求中的操作号都是空串：相等也不算一致
  run_trigger_cases(
  {
    {"T21：两边都是空串", run_t21_step,
      [](Step & step) {
        step.before.orders.at(ORDER_ID).active_op_id = std::string();
        step.event = make_resolve(ORDER_ID, "", CargoLocation::AMR, true, false);
      },
      "订单 ORD-000001", "请求中的操作号为 \"\"，处理前订单的当前操作号为 \"\"", 1u, 1u},
    {"T22：处理前订单的当前操作号缺值", run_t22_step,
      [](Step & step) {
        step.before.orders.at(ORDER_ID).active_op_id = std::nullopt;
        step.event = make_resolve(ORDER_ID, "", CargoLocation::DEST, true, false);
      },
      "订单 ORD-000001", "请求中的操作号为 \"\"，处理前订单的当前操作号为 null", 1u, 1u},
  });
}

TEST(Invariant, I4_ResolveRequestOpIdNotActiveOpWithRejectedReply_Violation)
{
  // 核对不依赖应答：记录中仍有核验边，应答被改成拒绝也不能掩盖操作号不一致
  run_trigger_cases(
  {
    {"T21：应答为拒绝", run_t21_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, OTHER_LOAD_OP, CargoLocation::AMR, true, false);
        ASSERT_TRUE(step.result.reply.has_value());
        step.result.reply->accepted = false;
      },
      "订单 ORD-000001", "请求中的操作号为 \"ORD-000001-09-LOAD\"", 1u, 1u},
    {"T20 失败：没有应答", run_t20_abort_step,
      [](Step & step) {
        step.event = make_resolve(ORDER_ID, OTHER_LOAD_OP, CargoLocation::SOURCE, true, true);
        step.result.reply = std::nullopt;
      },
      "订单 ORD-000001", "请求中的操作号为 \"ORD-000001-09-LOAD\"", 1u, 1u},
  });
}

TEST(Invariant, I4_EnteringReconciliationChangesActiveOp_Violation)
{
  // 进入人工核验的五条边都不改当前操作号：处理后订单的当前操作号与处理前不同
  const std::string detail = "处理后当前操作号为 \"ORD-000001-09-LOAD\"";
  const auto tamper = [](Step & step) {set_active_op_after(step, OTHER_LOAD_OP);};
  run_step_cases(
    InvariantCheck::I4,
  {
    {"T13", run_t13_step, tamper, "订单 ORD-000001", detail, std::nullopt, 1u},
    {"T16", run_t16_step, tamper, "订单 ORD-000001", detail, std::nullopt, 1u},
    {"T19", run_t19_step, tamper, "订单 ORD-000001", detail, std::nullopt, 1u},
    {"T30", run_t30_step, tamper, "订单 ORD-000001", detail, std::nullopt, 1u},
    {"T31", run_t31_step, tamper, "订单 ORD-000001", detail, std::nullopt, 1u},
  });
}

TEST(Invariant, I4_StayingInReconciliationChangesActiveOp_Violation)
{
  // 停留在人工核验期间，任何处理都不改当前操作号：T26 自环、T23、与该订单无关的设备状态事件
  const std::string detail =
    "处理前状态为 NEEDS_RECONCILIATION，处理后当前操作号为 \"ORD-000001-09-LOAD\"";
  const auto tamper = [](Step & step) {set_active_op_after(step, OTHER_LOAD_OP);};
  const auto clear = [](Step & step) {set_active_op_after(step, std::nullopt);};
  const auto empty = [](Step & step) {set_active_op_after(step, std::string());};
  run_step_cases(
    InvariantCheck::I4,
  {
    {"T26 自环", run_t13_then_t26_step, tamper, "订单 ORD-000001", detail, std::nullopt, 1u},
    {"T23", run_t13_then_t23_step, tamper, "订单 ORD-000001", detail, std::nullopt, 1u},
    {"设备状态事件", run_t13_then_device_event_step, tamper, "订单 ORD-000001", detail,
      std::nullopt, 1u},
    {"T26 自环：当前操作号被清空", run_t13_then_t26_step, clear, "订单 ORD-000001",
      "处理前状态为 NEEDS_RECONCILIATION，处理后当前操作号为 null", std::nullopt, 1u},
    {"T26 自环：当前操作号被改成空串", run_t13_then_t26_step, empty, "订单 ORD-000001",
      "处理前状态为 NEEDS_RECONCILIATION，处理后当前操作号为 \"\"", std::nullopt, 1u},
    {"设备状态事件：当前操作号被清空", run_t13_then_device_event_step, clear, "订单 ORD-000001",
      "处理前状态为 NEEDS_RECONCILIATION，处理后当前操作号为 null", std::nullopt, 1u},
    {"设备状态事件：当前操作号被改成空串", run_t13_then_device_event_step, empty,
      "订单 ORD-000001", "处理前状态为 NEEDS_RECONCILIATION，处理后当前操作号为 \"\"",
      std::nullopt, 1u},
  });
}

TEST(Invariant, I4_StayingInReconciliationWithoutAnyRecord_ChangesActiveOp_Violation)
{
  // 本次处理没有产生任何事件记录（取消一个不存在的订单，被拒绝且不留记录）：订单停留在
  // 人工核验，当前操作号仍要核对，不能只在有记录时才查
  Orchestrator orchestrator;
  run_t13_step(orchestrator);
  Step step = run_step(orchestrator, make_cancel("ORD-000099"));
  ASSERT_TRUE(step.result.changes.events.empty());
  ASSERT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
  ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());

  set_active_op_after(step, OTHER_LOAD_OP);

  expect_only_check_fails(
    check_after_handle(step.before, step.event, step.result, step.after), InvariantCheck::I4,
    "订单 ORD-000001",
    "处理前状态为 NEEDS_RECONCILIATION，处理后当前操作号为 \"ORD-000001-09-LOAD\"",
    std::nullopt, 1u);
}

TEST(Invariant, I4_ActiveOpUnchangedCheck_SkipsUnusablePriorOrder)
{
  // 处理前订单不存在，或处理前订单状态是非法值：无从比较，跳过（由 I3 报）。
  // 直接调用 check_i4：这两种篡改会同时触发别的检查项，这里只看这一项
  Orchestrator orchestrator;
  Step step = run_t13_then_device_event_step(orchestrator);
  ASSERT_TRUE(check_i4(step.before, step.event, step.result, step.after).empty());
  set_active_op_after(step, OTHER_LOAD_OP);
  ASSERT_EQ(check_i4(step.before, step.event, step.result, step.after).size(), 1u);

  step.before.orders.at(ORDER_ID).state = static_cast<OrderState>(99);
  EXPECT_TRUE(check_i4(step.before, step.event, step.result, step.after).empty());

  step.before.orders.erase(ORDER_ID);
  EXPECT_TRUE(check_i4(step.before, step.event, step.result, step.after).empty());
}

TEST(Invariant, I4_DescribeEvent_ResolveAndReleaseShowOpId)
{
  // 诊断信息中写出请求的操作号；空串显示为 ""
  EXPECT_EQ(
    describe_event(make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::AMR, true, false)),
    "ResolveRequested order_id=\"ORD-000001\" active_op_id=\"ORD-000001-02-LOAD\" "
    "cargo_location=AMR device_stopped=true abort=false");
  EXPECT_NE(
    describe_event(make_resolve(ORDER_ID, "", CargoLocation::AMR, true, false))
    .find("active_op_id=\"\""), std::string::npos);
  EXPECT_EQ(
    describe_event(make_release("robot1", NAV_OP_01)),
    "ReleaseAmrRequested amr_id=\"robot1\" quarantine_op_id=\"ORD-000001-01-NAV_SOURCE\"");
  EXPECT_NE(
    describe_event(make_release("robot1", "")).find("quarantine_op_id=\"\""),
    std::string::npos);
}

// ---------- I4：成功推进的处理后状态、调度顺序 ----------

namespace
{

constexpr char UNLOAD_OP_04_ID[] = "ORD-000001-04-UNLOAD";

// 定义在后面的正向测试部分：ORD-000001 取消超时、robot1 隔离，ORD-000002 排队。
Step run_t24_with_queued_order(Orchestrator & orchestrator);

// T10 之后到达放货站（T14）。返回 T14 这一步。
Step run_t14_step(Orchestrator & orchestrator)
{
  run_t10_step(orchestrator);
  return run_step(orchestrator, make_nav_result("ORD-000001-03-NAV_DEST", NavResult::SUCCEEDED));
}

// T14 之后卸货成功（T17）。返回 T17 这一步。
Step run_t17_step(Orchestrator & orchestrator)
{
  run_t14_step(orchestrator);
  return run_step(
    orchestrator, make_station_result(UNLOAD_OP_04_ID, StationResultCode::SUCCEEDED));
}

}  // namespace

TEST(Invariant, I4_SuccessAdvanceAfterStateNotMatching_Violation)
{
  // 成功推进之后：旧操作为 SUCCEEDED、终结结果 SUCCEEDED，操作属于记录的订单；
  // 旧操作处理后仍属于记录的订单；T05、T10、T14 之后当前操作是新建的、类型对应的 ISSUED 操作，
  // 属于记录的订单，没有终结结果。T17 之后的当前操作号不核对
  run_step_cases(
    InvariantCheck::I4,
  {
    {"T05：旧操作处理后仍为 ISSUED", run_t05_step,
      [](Step & step) {
        change_operation_after(
          step, NAV_OP_01, [](Operation & o) {o.status = OperationStatus::ISSUED;});
      },
      "订单 ORD-000001", "处理后为 SUCCEEDED", 1u, 1u},
    {"T10：旧操作的终结结果不是 SUCCEEDED", run_t10_step,
      [](Step & step) {
        change_operation_after(
          step, "ORD-000001-02-LOAD",
          [](Operation & o) {o.terminal_result = TerminalResult::FAILED;});
      },
      "订单 ORD-000001", "处理后的终结结果为 SUCCEEDED", 1u, 1u},
    {"T17：旧操作处理后不是 SUCCEEDED", run_t17_step,
      [](Step & step) {
        change_operation_after(
          step, UNLOAD_OP_04_ID, [](Operation & o) {o.status = OperationStatus::FAILED;});
      },
      "订单 ORD-000001", "处理后为 SUCCEEDED", 1u, 1u},
    {"T17：操作属于另一个订单", run_t17_step,
      [](Step & step) {step.before.operations.at(UNLOAD_OP_04_ID).order_id = "ORD-000009";},
      "订单 ORD-000001", "属于记录的订单", 1u, 1u},
    {"T05：当前操作号没有切换", run_t05_step,
      [](Step & step) {
        change_order_after(step, [](Order & o) {o.active_op_id = std::string(NAV_OP_01);});
      },
      "订单 ORD-000001", "后当前操作是新建的", 1u, 1u},
    {"T10：当前操作号为空", run_t10_step,
      [](Step & step) {change_order_after(step, [](Order & o) {o.active_op_id = std::nullopt;});},
      "订单 ORD-000001", "后当前操作是新建的", 1u, 1u},
    {"T05：当前操作号指向处理后不存在的操作", run_t05_step,
      [](Step & step) {
        change_order_after(
          step, [](Order & o) {o.active_op_id = std::string("ORD-000001-09-LOAD");});
      },
      "订单 ORD-000001", "处理后没有这个操作", 1u, 1u},
    {"T14：新操作不是 ISSUED", run_t14_step,
      [](Step & step) {
        change_operation_after(
          step, UNLOAD_OP_04_ID, [](Operation & o) {o.status = OperationStatus::FAILED;});
      },
      "订单 ORD-000001", "新建的操作 ORD-000001-04-UNLOAD 为 ISSUED", 1u, 1u},
    {"T05：新操作类型不是 LOAD", run_t05_step,
      [](Step & step) {
        change_operation_after(
          step, "ORD-000001-02-LOAD", [](Operation & o) {o.op_type = OpType::UNLOAD;});
      },
      "订单 ORD-000001", "新建的操作 ORD-000001-02-LOAD 类型为 LOAD", 1u, 1u},
    // 只把订单推进到 LOADING，操作表完全不动。旧操作仍为 ISSUED、没有终结结果，
    // 当前操作号仍是旧操作，三项各报一条
    {"T05：只推进了订单状态，操作没有结束、也没有新操作", run_t05_step,
      [](Step & step) {
        Order only_state_changed = step.before.orders.at(ORDER_ID);
        only_state_changed.state = OrderState::LOADING;
        step.after.orders.insert_or_assign(ORDER_ID, only_state_changed);
        step.after.operations = step.before.operations;
        step.result.changes.orders.insert_or_assign(ORDER_ID, only_state_changed);
        step.result.changes.operations.clear();
      },
      "订单 ORD-000001", "处理后为 SUCCEEDED", 1u, 3u},
    {"T17：旧操作处理后属于另一个订单", run_t17_step,
      [](Step & step) {
        change_operation_after(
          step, UNLOAD_OP_04_ID, [](Operation & o) {o.order_id = "ORD-000009";});
      },
      "订单 ORD-000001", "处理后仍属于记录的订单", 1u, 1u},
    {"T05：新操作属于另一个订单", run_t05_step,
      [](Step & step) {
        change_operation_after(
          step, "ORD-000001-02-LOAD", [](Operation & o) {o.order_id = "ORD-000009";});
      },
      "订单 ORD-000001", "新建的操作 ORD-000001-02-LOAD 属于记录的订单", 1u, 1u},
    {"T05：新操作已有终结结果", run_t05_step,
      [](Step & step) {
        change_operation_after(
          step, "ORD-000001-02-LOAD",
          [](Operation & o) {o.terminal_result = TerminalResult::FAILED;});
      },
      "订单 ORD-000001", "新建的操作 ORD-000001-02-LOAD 没有终结结果", 1u, 1u},
  });
}

TEST(Invariant, I4_PollRecordBeforeEventRecord_Violation)
{
  // 04 第 6 节：调度轮询在输入事件自身的全部状态修改完成后统一执行，
  // 所以第一条 SchedulePoll 记录之后不能再有其他记录
  {
    SCOPED_TRACE("同一订单：T03 的记录排在 T01 之前，I3 的回放也接不上");
    Orchestrator orchestrator;
    Step step = run_dispatch_step(orchestrator);
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    std::vector<EventRecord> & events = step.result.changes.events;
    ASSERT_EQ(events.size(), 2u);
    std::swap(events.at(0), events.at(1));
    const std::vector<InvariantViolation> violations =
      check_after_handle(step.before, step.event, step.result, step.after);
    expect_exactly_checks_fail(violations, {InvariantCheck::I3, InvariantCheck::I4});
    bool has_order_violation = false;
    for (const InvariantViolation & violation : violations) {
      has_order_violation = has_order_violation ||
        (violation.check == InvariantCheck::I4 && violation.record_number == 2u &&
        violation.expected.find("SchedulePoll 记录之后") != std::string::npos);
    }
    EXPECT_TRUE(has_order_violation);
  }
  {
    SCOPED_TRACE("不同对象：解除隔离的记录排在把车分给 ORD-000002 的 T03 之后");
    Orchestrator orchestrator;
    run_t24_with_queued_order(orchestrator);
    Step step = run_step(orchestrator, make_release("robot1", NAV_OP_01));
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    std::vector<EventRecord> & events = step.result.changes.events;
    ASSERT_EQ(events.size(), 2u);
    ASSERT_EQ(events.at(1).trigger, "SchedulePoll");
    std::swap(events.at(0), events.at(1));
    expect_only_check_fails(
      check_after_handle(step.before, step.event, step.result, step.after), InvariantCheck::I4,
      "不关联订单的记录", "SchedulePoll 记录之后", 2u, 1u);
  }
}

// ---------- I9 ----------

// 给副本加一个排队中的订单 ORD-000002，货物与 ORD-000001 相同，不持有任何资源。
void add_queued_order_with_same_cargo(CoreStateCopy & state)
{
  Order second = state.orders.at(ORDER_ID);
  second.order_id = "ORD-000002";
  second.client_request_id = "req-2";
  second.state = OrderState::QUEUED;
  second.cargo_location = CargoLocation::SOURCE;
  second.amr_id = std::nullopt;
  second.active_op_id = std::nullopt;
  state.orders.insert_or_assign(second.order_id, second);
}

TEST(Invariant, I9_TwoActiveOrdersSameCargo_Violation)
{
  // ORD-000001 依次取 TO_SOURCE、CANCELING、NEEDS_RECONCILIATION：后两者也是活动订单，不能漏算。
  // 三种状态下 ORD-000001 持有三项资源都与 04 第 2 节相符，所以只有 I9 会报
  run_state_cases(
  {
    {"TO_SOURCE 与排队订单",
      [](CoreStateCopy & s) {add_queued_order_with_same_cargo(s);},
      InvariantCheck::I9, "货物 \"CARGO-01\"", "同时属于活动订单"},
    {"CANCELING 与排队订单",
      [](CoreStateCopy & s) {
        s.orders.at(ORDER_ID).state = OrderState::CANCELING;
        add_queued_order_with_same_cargo(s);
      },
      InvariantCheck::I9, "货物 \"CARGO-01\"", "同时属于活动订单"},
    {"NEEDS_RECONCILIATION 与排队订单",
      [](CoreStateCopy & s) {
        s.orders.at(ORDER_ID).state = OrderState::NEEDS_RECONCILIATION;
        // 仍持有三项资源，相当于由 T13 进入，货物位置是 UNKNOWN
        s.orders.at(ORDER_ID).cargo_location = CargoLocation::UNKNOWN;
        add_queued_order_with_same_cargo(s);
      },
      InvariantCheck::I9, "货物 \"CARGO-01\"", "同时属于活动订单"},
  });
}

TEST(Invariant, I9_EndedAndActiveSameCargo_NoViolation)
{
  // 订单取消、资源释放之后，同一件货物提交新订单（A4 允许），新订单受理并调度
  Orchestrator orchestrator;
  run_cancel_release_step(orchestrator);
  const Step step =
    run_step(orchestrator, make_submit("req-2", "STATION_A", "STATION_B", "CARGO-01"));
  ASSERT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::CANCELED);
  ASSERT_EQ(step.after.orders.count("ORD-000002"), 1u);
  ASSERT_EQ(step.after.orders.at("ORD-000002").cargo_id, "CARGO-01");
  ASSERT_EQ(step.after.orders.at("ORD-000002").state, OrderState::TO_SOURCE);
  EXPECT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
}

// ---------- 资源集合（04 第 2 节） ----------

TEST(HeldResourcesByState, RequiredOwnResourceMissing_Violation)
{
  run_state_cases(
  {
    {"TO_SOURCE 缺放货站",
      [](CoreStateCopy & s) {s.station_owners.erase("STATION_B");},
      InvariantCheck::HELD_RESOURCES_BY_STATE, "订单 ORD-000001（TO_SOURCE）的放货站", "没有持有"},
    {"TO_SOURCE 缺自己的车（车辆已回到 AVAILABLE）",
      [](CoreStateCopy & s) {
        s.amr_owners.erase("robot1");
        s.vehicles.at("robot1").state = VehicleState::AVAILABLE;
      },
      InvariantCheck::HELD_RESOURCES_BY_STATE, "订单 ORD-000001（TO_SOURCE）的自己的车",
      "没有持有"},
    {"NEEDS_RECONCILIATION 缺放货站",
      [](CoreStateCopy & s) {
        s.orders.at(ORDER_ID).state = OrderState::NEEDS_RECONCILIATION;
        s.orders.at(ORDER_ID).cargo_location = CargoLocation::UNKNOWN;  // 与状态相符
        s.station_owners.erase("STATION_B");
      },
      InvariantCheck::HELD_RESOURCES_BY_STATE,
      "订单 ORD-000001（NEEDS_RECONCILIATION）的放货站", "没有持有"},
  });
}

TEST(HeldResourcesByState, OwnResourceHeldBeyondState_Violation)
{
  run_state_cases(
  {
    {"QUEUED 却持有资源",
      [](CoreStateCopy & s) {s.orders.at(ORDER_ID).state = OrderState::QUEUED;},
      InvariantCheck::HELD_RESOURCES_BY_STATE, "订单 ORD-000001（QUEUED）的取货站", "仍持有"},
    {"TO_DEST 仍持有取货站（装货成功后漏释放）",
      [](CoreStateCopy & s) {
        s.orders.at(ORDER_ID).state = OrderState::TO_DEST;
        s.orders.at(ORDER_ID).cargo_location = CargoLocation::AMR;  // 与状态相符
      },
      InvariantCheck::HELD_RESOURCES_BY_STATE, "订单 ORD-000001（TO_DEST）的取货站", "仍持有"},
    {"UNLOADING 仍持有取货站",
      [](CoreStateCopy & s) {
        s.orders.at(ORDER_ID).state = OrderState::UNLOADING;
        s.orders.at(ORDER_ID).cargo_location = CargoLocation::AMR;  // 与状态相符
      },
      InvariantCheck::HELD_RESOURCES_BY_STATE, "订单 ORD-000001（UNLOADING）的取货站", "仍持有"},
  });
}

TEST(HeldResourcesByState, ReconciliationWithOrWithoutSource_NoViolation)
{
  const std::vector<std::pair<std::string, std::function<void(CoreStateCopy &)>>> cases = {
    {"车、取货站、放货站（由 T13 进入）",
      [](CoreStateCopy & s) {
        s.orders.at(ORDER_ID).state = OrderState::NEEDS_RECONCILIATION;
        s.orders.at(ORDER_ID).cargo_location = CargoLocation::UNKNOWN;  // T13 写 UNKNOWN
      }},
    {"车、放货站（由 T16、T19、T31 进入）",
      [](CoreStateCopy & s) {
        s.orders.at(ORDER_ID).state = OrderState::NEEDS_RECONCILIATION;
        s.orders.at(ORDER_ID).cargo_location = CargoLocation::AMR;  // T16 时货在车上
        s.station_owners.erase("STATION_A");
      }},
  };
  for (const auto & [name, change] : cases) {
    SCOPED_TRACE(name);
    Orchestrator orchestrator;
    Step step = run_idle_step(orchestrator);
    ASSERT_NO_FATAL_FAILURE(expect_idle_step_legal(step));
    change(step.before);
    change(step.after);
    EXPECT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
  }
}

TEST(HeldResourcesByState, EndedOrderHoldingResources_ReportedOnlyByI1AndI2)
{
  // 终态订单仍持有资源：由 I1（车）、I2（站）报告，资源集合核对不重复报
  Orchestrator orchestrator;
  Step step = run_idle_step(orchestrator);
  ASSERT_NO_FATAL_FAILURE(expect_idle_step_legal(step));
  step.before.orders.at(ORDER_ID).state = OrderState::COMPLETED;
  step.after.orders.at(ORDER_ID).state = OrderState::COMPLETED;
  // 货物位置与 COMPLETED 相符，只留下“终态订单仍持有资源”这一个问题
  step.before.orders.at(ORDER_ID).cargo_location = CargoLocation::DEST;
  step.after.orders.at(ORDER_ID).cargo_location = CargoLocation::DEST;
  const std::vector<InvariantViolation> violations =
    check_after_handle(step.before, step.event, step.result, step.after);
  bool has_i1 = false;
  bool has_i2 = false;
  for (const InvariantViolation & violation : violations) {
    EXPECT_TRUE(violation.check == InvariantCheck::I1 || violation.check == InvariantCheck::I2)
      << describe_violation(violation);
    has_i1 = has_i1 || violation.check == InvariantCheck::I1;
    has_i2 = has_i2 || violation.check == InvariantCheck::I2;
  }
  EXPECT_TRUE(has_i1);
  EXPECT_TRUE(has_i2);
}

namespace
{

// 在处理前、处理后两份副本中对 ORD-000001 做同样的修改。
void change_order_both(Step & step, const std::function<void(Order &)> & change)
{
  change(step.before.orders.at(ORDER_ID));
  change(step.after.orders.at(ORDER_ID));
}

// 在处理前、处理后两份副本中加一张排队订单 ORD-000002（C->D，货物 CARGO-02），
// 可以带上 amr_id 和当前操作号。它不持有任何资源。
void add_queued_order_both(
  Step & step, const std::optional<std::string> & amr_id,
  const std::optional<std::string> & active_op_id)
{
  Order queued;
  queued.order_id = "ORD-000002";
  queued.client_request_id = "req-2";
  queued.source_station = "STATION_C";
  queued.dest_station = "STATION_D";
  queued.cargo_id = "CARGO-02";
  queued.amr_id = amr_id;
  queued.active_op_id = active_op_id;
  step.before.orders.insert_or_assign(queued.order_id, queued);
  step.after.orders.insert_or_assign(queued.order_id, queued);
}

}  // namespace

TEST(HeldResourcesByState, SourceEqualsDest_Violation)
{
  // 取货站等于放货站（A2）时，“持有取货站”和“持有放货站”查的是同一个站，三项资源会被误判为齐全
  run_step_cases(
    InvariantCheck::HELD_RESOURCES_BY_STATE,
  {
    {"TO_SOURCE 订单的取货站和放货站都是 STATION_A，只持有车和 STATION_A", run_idle_step,
      [](Step & step) {
        change_order_both(step, [](Order & o) {o.dest_station = "STATION_A";});
        step.before.station_owners.erase("STATION_B");
        step.after.station_owners.erase("STATION_B");
      },
      "订单 ORD-000001", "取货站不等于放货站（A2）", std::nullopt, 1u},
  });
}

TEST(HeldResourcesByState, QueuedOrderWithAmrOrActiveOp_Violation)
{
  // QUEUED 订单还没有被调度（T03 才写 amr_id 和当前操作号）
  run_step_cases(
    InvariantCheck::HELD_RESOURCES_BY_STATE,
  {
    {"QUEUED 订单带 amr_id（持有者表中没有它）", run_idle_step,
      [](Step & step) {add_queued_order_both(step, std::string("robot2"), std::nullopt);},
      "订单 ORD-000002", "QUEUED 时没有 amr_id", std::nullopt, 1u},
    {"QUEUED 订单带当前操作号", run_idle_step,
      [](Step & step) {
        add_queued_order_both(step, std::nullopt, std::string("ORD-000002-01-NAV_SOURCE"));
      },
      "订单 ORD-000002", "QUEUED 时没有当前操作号", std::nullopt, 1u},
  });
}

// ---------- 货物位置（04 第 2 节） ----------

namespace
{

// 把副本中 ORD-000001 改成 state，并把它持有的资源改成与 state 相符（04 第 2 节“持有的资源”），
// 使资源集合、I1、I2 都满足，只剩货物位置要核对。布置是 run_idle_step 之后的副本：
// 订单持有 robot1、STATION_A、STATION_B。NEEDS_RECONCILIATION 保留三项（相当于由 T13 进入）。
void set_state_with_matching_resources(CoreStateCopy & s, OrderState state)
{
  Order & order = s.orders.at(ORDER_ID);
  order.state = state;
  // 不写 default：OrderState 新增取值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (state) {
    case OrderState::TO_SOURCE:
    case OrderState::LOADING:
    case OrderState::CANCELING:
    case OrderState::NEEDS_RECONCILIATION:
      return;  // 三项都持有，与布置相同
    case OrderState::TO_DEST:
    case OrderState::UNLOADING:
      s.station_owners.erase("STATION_A");  // 取货站已在 T10 释放
      return;
    case OrderState::QUEUED:
      // 还没被调度：什么都不持有，也没有 amr_id 和当前操作号
      order.amr_id = std::nullopt;
      order.active_op_id = std::nullopt;
      s.amr_owners.clear();
      s.station_owners.clear();
      s.vehicles.at("robot1").state = VehicleState::AVAILABLE;
      return;
    case OrderState::COMPLETED:
    case OrderState::FAILED:
    case OrderState::CANCELED:
      // 终态：资源全部释放，amr_id 保留（只用于追溯）
      s.amr_owners.clear();
      s.station_owners.clear();
      s.vehicles.at("robot1").state = VehicleState::AVAILABLE;
      return;
  }
}

// 定义在“正向：合法流程不误报”一节：全部检查项都不报违反，有违反时全部列出。
void expect_step_clean(const Step & step);

// 货物位置的一个子情形：订单状态、与它相符的位置、一个不相符的位置，以及违反中应写的期望文字。
struct CargoCase
{
  OrderState state;
  std::string state_text;
  CargoLocation matching;
  CargoLocation wrong;
  std::string wrong_text;
  std::string expected;
};

}  // namespace

TEST(CargoLocationByState, MismatchPerState_Violation)
{
  // 每个状态先配相符的位置，确认没有任何违反（构造本身干净）；再改成不相符的位置，
  // 确认全部违反恰好一条，而且是货物位置这一项
  const std::vector<CargoCase> cases = {
    {OrderState::QUEUED, "QUEUED", CargoLocation::SOURCE, CargoLocation::AMR, "AMR",
      "货物位置为 SOURCE"},
    {OrderState::TO_SOURCE, "TO_SOURCE", CargoLocation::SOURCE, CargoLocation::DEST, "DEST",
      "货物位置为 SOURCE"},
    {OrderState::LOADING, "LOADING", CargoLocation::SOURCE, CargoLocation::AMR, "AMR",
      "货物位置为 SOURCE"},
    {OrderState::CANCELING, "CANCELING", CargoLocation::SOURCE, CargoLocation::UNKNOWN,
      "UNKNOWN", "货物位置为 SOURCE"},
    {OrderState::TO_DEST, "TO_DEST", CargoLocation::AMR, CargoLocation::SOURCE, "SOURCE",
      "货物位置为 AMR"},
    {OrderState::UNLOADING, "UNLOADING", CargoLocation::AMR, CargoLocation::DEST, "DEST",
      "货物位置为 AMR"},
    {OrderState::NEEDS_RECONCILIATION, "NEEDS_RECONCILIATION", CargoLocation::UNKNOWN,
      CargoLocation::DEST, "DEST", "货物位置为 AMR 或 UNKNOWN（当前操作不是已取消的去取货站导航）"},
    {OrderState::COMPLETED, "COMPLETED", CargoLocation::DEST, CargoLocation::SOURCE, "SOURCE",
      "货物位置为 DEST"},
    {OrderState::FAILED, "FAILED", CargoLocation::SOURCE, CargoLocation::AMR, "AMR",
      "货物位置为 SOURCE"},
    {OrderState::CANCELED, "CANCELED", CargoLocation::SOURCE, CargoLocation::DEST, "DEST",
      "货物位置为 SOURCE"},
  };

  for (const CargoCase & test_case : cases) {
    SCOPED_TRACE(test_case.state_text + " 配 " + test_case.wrong_text);
    Orchestrator orchestrator;
    Step step = run_idle_step(orchestrator);
    ASSERT_NO_FATAL_FAILURE(expect_idle_step_legal(step));
    for (CoreStateCopy * state : {&step.before, &step.after}) {
      set_state_with_matching_resources(*state, test_case.state);
      state->orders.at(ORDER_ID).cargo_location = test_case.matching;
    }
    ASSERT_NO_FATAL_FAILURE(expect_step_clean(step));

    for (CoreStateCopy * state : {&step.before, &step.after}) {
      state->orders.at(ORDER_ID).cargo_location = test_case.wrong;
    }
    const std::vector<InvariantViolation> violations =
      check_after_handle(step.before, step.event, step.result, step.after);

    std::string listing;
    for (const InvariantViolation & violation : violations) {
      listing += "\n" + describe_violation(violation);
    }
    ASSERT_EQ(violations.size(), 1u) << "实际全部违反：" << listing;
    EXPECT_EQ(violations[0].check, InvariantCheck::CARGO_LOCATION_BY_STATE);
    EXPECT_EQ(violations[0].subject, "订单 ORD-000001（" + test_case.state_text + "）");
    EXPECT_FALSE(violations[0].record_number.has_value());
    EXPECT_EQ(violations[0].expected, test_case.expected);
    EXPECT_EQ(violations[0].actual, "货物位置为 " + test_case.wrong_text);
  }

  // 失败信息里的检查项名字（describe_violation 用它开头）
  EXPECT_EQ(
    invariant_check_name(InvariantCheck::CARGO_LOCATION_BY_STATE), "货物位置（04 第 2 节）");
}

TEST(CargoLocationByState, ReconciliationMatchesActiveOp_NoViolation)
{
  // 人工核验中允许的货物位置由当前操作决定：去取货站的导航已取消（T30）时只有 SOURCE；
  // 其他情况为 AMR（货在车上却无法继续）或 UNKNOWN（说不清货在哪）。三种都不报
  struct MatchingCase
  {
    std::string name;
    bool is_nav_source_canceled;  // 当前操作是否改成“去取货站的导航已取消”
    CargoLocation location;
  };
  const std::vector<MatchingCase> cases = {
    {"导航已取消，SOURCE", true, CargoLocation::SOURCE},
    {"其他情况，AMR", false, CargoLocation::AMR},
    {"其他情况，UNKNOWN", false, CargoLocation::UNKNOWN},
  };
  for (const MatchingCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    Step step = run_idle_step(orchestrator);
    ASSERT_NO_FATAL_FAILURE(expect_idle_step_legal(step));
    for (CoreStateCopy * state : {&step.before, &step.after}) {
      set_state_with_matching_resources(*state, OrderState::NEEDS_RECONCILIATION);
      state->orders.at(ORDER_ID).cargo_location = test_case.location;
      if (test_case.is_nav_source_canceled) {
        state->operations.at(NAV_OP_01).status = OperationStatus::CANCELED;
        state->operations.at(NAV_OP_01).terminal_result = TerminalResult::CANCELED;
      }
    }
    expect_step_clean(step);
  }
}

TEST(CargoLocationByState, ReconciliationNotMatchingActiveOp_Violation)
{
  // 从真实处理出发：T13、T16、T19、T30、T31 各走一遍，先确认没有违反，再只把货物位置改错。
  // 内存和变更集一起改，所以不会由“变更集与内存相同”代为报出，恰好只有货物位置一条
  struct EntryCase
  {
    std::string name;
    std::function<Step(Orchestrator &)> run;
    CargoLocation real;   // 真实处理写下的位置
    CargoLocation wrong;  // 改成的位置
    std::string wrong_text;
    std::string expected;
  };
  const std::string not_t30 = "货物位置为 AMR 或 UNKNOWN（当前操作不是已取消的去取货站导航）";
  const std::string t30 = "货物位置为 SOURCE（当前操作是已取消的去取货站导航，T30）";
  const std::vector<EntryCase> cases = {
    {"T13 之后为 SOURCE", run_t13_step, CargoLocation::UNKNOWN, CargoLocation::SOURCE, "SOURCE",
      not_t30},
    {"T16 之后为 SOURCE", run_t16_step, CargoLocation::AMR, CargoLocation::SOURCE, "SOURCE",
      not_t30},
    {"T19 之后为 SOURCE", run_t19_step, CargoLocation::UNKNOWN, CargoLocation::SOURCE, "SOURCE",
      not_t30},
    {"T31 之后为 SOURCE", run_t31_step, CargoLocation::AMR, CargoLocation::SOURCE, "SOURCE",
      not_t30},
    {"T30 之后为 AMR", run_t30_step, CargoLocation::SOURCE, CargoLocation::AMR, "AMR", t30},
    {"T30 之后为 UNKNOWN", run_t30_step, CargoLocation::SOURCE, CargoLocation::UNKNOWN, "UNKNOWN",
      t30},
  };
  for (const EntryCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    Step step = test_case.run(orchestrator);
    ASSERT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
    ASSERT_EQ(step.after.orders.at(ORDER_ID).cargo_location, test_case.real);
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());

    change_order_after(
      step, [&test_case](Order & o) {o.cargo_location = test_case.wrong;});
    const std::vector<InvariantViolation> violations =
      check_after_handle(step.before, step.event, step.result, step.after);

    std::string listing;
    for (const InvariantViolation & violation : violations) {
      listing += "\n" + describe_violation(violation);
    }
    ASSERT_EQ(violations.size(), 1u) << "实际全部违反：" << listing;
    EXPECT_EQ(violations[0].check, InvariantCheck::CARGO_LOCATION_BY_STATE);
    EXPECT_EQ(violations[0].subject, "订单 ORD-000001（NEEDS_RECONCILIATION）");
    EXPECT_EQ(violations[0].expected, test_case.expected);
    EXPECT_EQ(violations[0].actual, "货物位置为 " + test_case.wrong_text);
  }
}

TEST(CargoLocationByState, ReconciliationActiveOpUnusable_CheckedByStateOnly)
{
  // 当前操作不存在，或它的类型、终结结果是非法值时，看不出由哪条转移进入：退回只按状态检查，
  // SOURCE、AMR、UNKNOWN 都不报，DEST 仍报一条。非法值只由“取值合法”报，恰好一条
  struct FallbackCase
  {
    std::string name;
    std::function<void(CoreStateCopy &)> change;
    std::size_t invalid_value_count;  // “取值合法”应报的条数
  };
  const std::vector<FallbackCase> cases = {
    {"没有当前操作号",
      [](CoreStateCopy & s) {s.orders.at(ORDER_ID).active_op_id = std::nullopt;}, 0u},
    {"当前操作号找不到操作",
      [](CoreStateCopy & s) {s.operations.erase(NAV_OP_01);}, 0u},
    {"操作类型是非法值",
      [](CoreStateCopy & s) {s.operations.at(NAV_OP_01).op_type = static_cast<OpType>(99);}, 1u},
    {"终结结果是非法值",
      [](CoreStateCopy & s) {
        s.operations.at(NAV_OP_01).terminal_result = static_cast<TerminalResult>(99);
      }, 1u},
  };
  for (const FallbackCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    // T30 之后的状态：当前操作可用时只允许 SOURCE，下面 AMR、UNKNOWN 不报才说明确实退回了
    Orchestrator orchestrator;
    CoreStateCopy state = run_t30_step(orchestrator).after;
    ASSERT_EQ(state.orders.at(ORDER_ID).active_op_id, std::string(NAV_OP_01));
    test_case.change(state);

    for (const CargoLocation location :
      {CargoLocation::SOURCE, CargoLocation::AMR, CargoLocation::UNKNOWN})
    {
      SCOPED_TRACE("货物位置取值：" + std::to_string(static_cast<int>(location)));
      state.orders.at(ORDER_ID).cargo_location = location;
      EXPECT_TRUE(check_cargo_location_by_state(state).empty());
    }
    EXPECT_EQ(check_values_valid(state).size(), test_case.invalid_value_count);

    state.orders.at(ORDER_ID).cargo_location = CargoLocation::DEST;
    const std::vector<InvariantViolation> violations = check_cargo_location_by_state(state);
    ASSERT_EQ(violations.size(), 1u);
    EXPECT_EQ(
      violations[0].expected,
      "货物位置为 SOURCE 或 AMR 或 UNKNOWN（当前操作不存在或有非法值，只按状态检查）");
    EXPECT_EQ(violations[0].actual, "货物位置为 DEST");
  }
}

// ---------- 状态副本：持有者表完整复制 ----------

TEST(CopyCoreState, OwnerEntriesOfUnregisteredResources_ReportedByI1AndI2)
{
  // 持有者表中有、登记表中没有的车和站（持有者是不存在的订单）。副本必须照原样复制它们，
  // 否则检查器看不到，I1、I2 也就无从报告。这不是程序错误测试，不经过豁免入口
  Orchestrator orchestrator;
  run_dispatch_step(orchestrator);
  OrchestratorTestAccess::set_amr_owner(orchestrator, "robot9", "ORD-999999");
  OrchestratorTestAccess::set_station_owner(orchestrator, "STATION_X", "ORD-999999");

  {
    SCOPED_TRACE("直接复制：副本里有这两条，检查只报 I1 和 I2");
    const CoreStateCopy state = copy_core_state(orchestrator);
    EXPECT_EQ(state.amr_owners.count("robot9"), 1u);
    EXPECT_EQ(state.station_owners.count("STATION_X"), 1u);
    // 登记表只复制键，与 ResourceManager 的工作站登记表一致；只在持有者表中的 STATION_X 不在其中
    std::set<std::string> registered;
    for (const auto & entry : orchestrator.resources().stations()) {
      registered.insert(entry.first);
    }
    EXPECT_EQ(state.registered_stations, registered);
    EXPECT_EQ(
      state.registered_stations,
      (std::set<std::string>{"STATION_A", "STATION_B", "STATION_C", "STATION_D"}));
    EXPECT_EQ(state.registered_stations.count("STATION_X"), 0u);
    const std::vector<InvariantViolation> violations =
      check_after_handle(state, make_online("STATION_C"), HandleResult{}, state);
    expect_exactly_checks_fail(violations, {InvariantCheck::I1, InvariantCheck::I2});
    bool has_unregistered_vehicle = false;
    bool has_unregistered_station = false;
    bool has_missing_station_owner = false;
    for (const InvariantViolation & violation : violations) {
      has_unregistered_vehicle = has_unregistered_vehicle ||
        (violation.check == InvariantCheck::I1 && violation.subject == "车辆 robot9" &&
        violation.actual == "车辆表中没有这台车");
      has_unregistered_station = has_unregistered_station ||
        (violation.check == InvariantCheck::I2 && violation.subject == "工作站 STATION_X" &&
        violation.actual == "工作站登记表中没有这个站");
      has_missing_station_owner = has_missing_station_owner ||
        (violation.check == InvariantCheck::I2 && violation.subject == "工作站 STATION_X" &&
        violation.actual == "订单表中没有");
    }
    EXPECT_TRUE(has_unregistered_vehicle);
    // “未登记”和“持有者订单不存在”都要报：前者报完不能跳过后者
    EXPECT_TRUE(has_unregistered_station);
    EXPECT_TRUE(has_missing_station_owner);
  }
  {
    SCOPED_TRACE("经过检查入口：处理一个无关事件，检查入口报出失败");
    // 检查入口把全部违反合成一条失败信息，每次调用恰好一条非致命失败；分两次核对两段文字
    EXPECT_NONFATAL_FAILURE(
      handle_and_check(orchestrator, make_online("STATION_C")), "[I1] 车辆 robot9");
    EXPECT_NONFATAL_FAILURE(
      handle_and_check(orchestrator, make_online("STATION_C")), "[I2] 工作站 STATION_X");
  }
}

// ---------- 取值合法 ----------

namespace
{

// 改处理后的一个操作和变更集中的同一项，处理前的副本也做同样的修改（用于处理中被改写、
// 但这次要让处理前后都带同一个非法值的操作）。
void change_operation_everywhere(
  Step & step, const std::string & op_id, const std::function<void(Operation &)> & change)
{
  change(step.before.operations.at(op_id));
  change_operation_after(step, op_id, change);
}

}  // namespace

TEST(ValuesValid, InvalidEnumInState_Violation)
{
  // 处理后状态中的枚举字段为非法取值（例如从整数强转而来）：只由“取值合法”报，
  // 读到这个字段的其他检查项跳过，不重复报
  run_step_cases(
    InvariantCheck::VALUES_VALID,
  {
    {"空闲车的状态变为非法值", run_idle_step,
      [](Step & step) {
        change_vehicle_after(
          step, "robot2", [](Vehicle & v) {v.state = static_cast<VehicleState>(99);});
      },
      "车辆 robot2", "非法取值(99)", std::nullopt, 1u},
    {"有持有者的车的状态变为非法值（I1 不再报“不是 ASSIGNED”）", run_idle_step,
      [](Step & step) {
        change_vehicle_after(
          step, "robot1", [](Vehicle & v) {v.state = static_cast<VehicleState>(99);});
      },
      "车辆 robot1", "非法取值(99)", std::nullopt, 1u},
    {"隔离中的车的状态变为非法值（I1 不再报解除隔离的来源）", run_idle_while_quarantined_step,
      [](Step & step) {
        change_vehicle_after(
          step, "robot1", [](Vehicle & v) {v.state = static_cast<VehicleState>(99);});
      },
      "车辆 robot1", "非法取值(99)", std::nullopt, 1u},
    {"订单的货物位置为非法值", run_t05_step,
      [](Step & step) {
        change_order_after(
          step, [](Order & o) {o.cargo_location = static_cast<CargoLocation>(99);});
      },
      "订单 ORD-000001", "非法取值(99)", std::nullopt, 1u},
    {"成功推进后旧操作的状态为非法值（I4 不再报“处理后为 SUCCEEDED”）", run_t05_step,
      [](Step & step) {
        change_operation_after(
          step, NAV_OP_01, [](Operation & o) {o.status = static_cast<OperationStatus>(99);});
      },
      "操作 ORD-000001-01-NAV_SOURCE", "非法取值(99)", std::nullopt, 1u},
    {"成功推进后旧操作的终结结果为非法值", run_t05_step,
      [](Step & step) {
        change_operation_after(
          step, NAV_OP_01,
          [](Operation & o) {o.terminal_result = static_cast<TerminalResult>(99);});
      },
      "操作 ORD-000001-01-NAV_SOURCE", "非法取值(99)", std::nullopt, 1u},
    {"成功推进新建的操作类型为非法值", run_t05_step,
      [](Step & step) {
        change_operation_after(
          step, "ORD-000001-02-LOAD", [](Operation & o) {o.op_type = static_cast<OpType>(99);});
      },
      "操作 ORD-000001-02-LOAD", "非法取值(99)", std::nullopt, 1u},
    {"成功推进新建的操作状态为非法值", run_t05_step,
      [](Step & step) {
        change_operation_after(
          step, "ORD-000001-02-LOAD",
          [](Operation & o) {o.status = static_cast<OperationStatus>(99);});
      },
      "操作 ORD-000001-02-LOAD", "非法取值(99)", std::nullopt, 1u},
    {"隔离操作的类型为非法值（I1 不再报“指向这台车的导航操作”）", run_cancel_timeout_step,
      [](Step & step) {
        change_operation_both(
          step, NAV_OP_01, [](Operation & o) {o.op_type = static_cast<OpType>(99);});
      },
      "操作 ORD-000001-01-NAV_SOURCE", "非法取值(99)", std::nullopt, 1u},
    {"按导航结果解除隔离，隔离操作的类型为非法值（I1 不再报 V04 的来源）",
      run_v04_nav_release_step,
      [](Step & step) {
        change_operation_both(
          step, NAV_OP_01, [](Operation & o) {o.op_type = static_cast<OpType>(99);});
      },
      "操作 ORD-000001-01-NAV_SOURCE", "非法取值(99)", std::nullopt, 1u},
    {"T13 的装货操作类型为非法值（I4 不再报“类型为 LOAD”）", run_t13_step,
      [](Step & step) {
        change_operation_everywhere(
          step, "ORD-000001-02-LOAD", [](Operation & o) {o.op_type = static_cast<OpType>(99);});
      },
      "操作 ORD-000001-02-LOAD", "非法取值(99)", std::nullopt, 1u},
    {"T08 的当前导航状态为非法值（I4 不再报“进行中的导航”）", run_cancel_step,
      [](Step & step) {
        change_operation_both(
          step, NAV_OP_01, [](Operation & o) {o.status = static_cast<OperationStatus>(99);});
      },
      "操作 ORD-000001-01-NAV_SOURCE", "非法取值(99)", std::nullopt, 1u},
    {"成功推进前后旧操作的终结结果是同一个非法值（I4 不再报“处理前没有终结结果”）",
      run_t05_step,
      [](Step & step) {
        change_operation_everywhere(
          step, NAV_OP_01,
          [](Operation & o) {o.terminal_result = static_cast<TerminalResult>(99);});
      },
      "操作 ORD-000001-01-NAV_SOURCE", "非法取值(99)", std::nullopt, 1u},
    {"成功推进新建的操作终结结果为非法值（I4 不报“没有终结结果”）", run_t05_step,
      [](Step & step) {
        change_operation_after(
          step, "ORD-000001-02-LOAD",
          [](Operation & o) {o.terminal_result = static_cast<TerminalResult>(99);});
      },
      "操作 ORD-000001-02-LOAD", "非法取值(99)", std::nullopt, 1u},
  });
}

TEST(Invariant, I3_InvalidStateWithoutEdge_Violation)
{
  // 订单状态为非法值、却不出现在状态改变的边上（没有记录，或自环）：查边发现不了，由 I3 单独报；
  // 资源集合对非法状态无从判断，跳过
  run_step_cases(
    InvariantCheck::I3,
  {
    {"无关事件之后订单状态仍为非法值", run_idle_step,
      [](Step & step) {
        change_order_both(step, [](Order & o) {o.state = static_cast<OrderState>(99);});
      },
      "订单 ORD-000001", "非法取值(99)", std::nullopt, 1u},
    {"非法状态的自环记录", run_repeated_cancel_step,
      [](Step & step) {
        change_order_both(step, [](Order & o) {o.state = static_cast<OrderState>(99);});
        step.result.changes.events.at(0).from_state = static_cast<OrderState>(99);
        step.result.changes.events.at(0).to_state = static_cast<OrderState>(99);
      },
      "订单 ORD-000001", "非法取值(99)", 1u, 1u},
    {"非法状态的自环记录，订单还漏持放货站", run_repeated_cancel_step,
      [](Step & step) {
        change_order_both(step, [](Order & o) {o.state = static_cast<OrderState>(99);});
        step.result.changes.events.at(0).from_state = static_cast<OrderState>(99);
        step.result.changes.events.at(0).to_state = static_cast<OrderState>(99);
        step.before.station_owners.erase("STATION_B");
        step.after.station_owners.erase("STATION_B");
      },
      "订单 ORD-000001", "非法取值(99)", 1u, 1u},
  });
}

// ---------- 正向：合法流程不误报 ----------

namespace
{

// 一步处理之后，全部检查项都不报违反；有违反时把它们全部列出来。
void expect_step_clean(const Step & step)
{
  const std::vector<InvariantViolation> violations =
    check_after_handle(step.before, step.event, step.result, step.after);
  std::string listing;
  for (const InvariantViolation & violation : violations) {
    listing += "\n" + describe_violation(violation);
  }
  EXPECT_TRUE(violations.empty()) << "事件 " << describe_event(step.event) << " 之后：" << listing;
}

// 布置：设备全部就绪，ORD-000001（A->B）被调度到 robot1；再提交 ORD-000002（C->D），
// 只有一台车，所以它排队。然后取消 ORD-000001（T08），取消超时（T24）：robot1 隔离。
// 返回 T24 这一步。
Step run_t24_with_queued_order(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  run_step(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));
  run_step(orchestrator, make_cancel(ORDER_ID));
  const std::optional<Order> order = orchestrator.find_order(ORDER_ID);
  return run_step(
    orchestrator, make_timer(CANCEL_TIMER_ID, order.has_value() ? order->timer_generation : -1));
}

}  // namespace

TEST(InvariantPositive, T01T03_SameHandle_NoViolation)
{
  Orchestrator orchestrator;
  const Step step = run_dispatch_step(orchestrator);
  const std::vector<EventRecord> & events = step.result.changes.events;
  ASSERT_EQ(events.size(), 2u);
  EXPECT_FALSE(events.at(0).from_state.has_value());
  EXPECT_EQ(events.at(0).to_state, OrderState::QUEUED);
  EXPECT_EQ(events.at(0).trigger, "OrderSubmitted");
  EXPECT_EQ(events.at(1).from_state, OrderState::QUEUED);
  EXPECT_EQ(events.at(1).to_state, OrderState::TO_SOURCE);
  EXPECT_EQ(events.at(1).trigger, "SchedulePoll");
  // changes.orders 里只有最终状态 TO_SOURCE，回放两条边才能对上
  EXPECT_EQ(step.result.changes.orders.at(ORDER_ID).state, OrderState::TO_SOURCE);
  expect_step_clean(step);
}

TEST(InvariantPositive, T01ToT17_HappyPath_NoViolation)
{
  Orchestrator orchestrator;
  expect_step_clean(run_dispatch_step(orchestrator));
  // 每一步：名字、输入事件、触发这次成功推进的操作号
  struct AdvanceStep
  {
    std::string name;
    Event event;
    std::string op_id;
  };
  const std::vector<AdvanceStep> steps = {
    {"T05", make_nav_result(NAV_OP_01, NavResult::SUCCEEDED), NAV_OP_01},
    {"T10", make_station_result("ORD-000001-02-LOAD", StationResultCode::SUCCEEDED),
      "ORD-000001-02-LOAD"},
    {"T14", make_nav_result("ORD-000001-03-NAV_DEST", NavResult::SUCCEEDED),
      "ORD-000001-03-NAV_DEST"},
    {"T17", make_station_result("ORD-000001-04-UNLOAD", StationResultCode::SUCCEEDED),
      "ORD-000001-04-UNLOAD"},
  };
  for (const AdvanceStep & advance : steps) {
    SCOPED_TRACE(advance.name);
    const Step step = run_step(orchestrator, advance.event);
    expect_step_clean(step);
    // 成功推进的记录引用触发它的操作号（I4）
    ASSERT_EQ(step.result.changes.events.size(), 1u);
    EXPECT_EQ(step.result.changes.events.at(0).trigger_op_id, advance.op_id);
  }
  const std::optional<Order> final_order = orchestrator.find_order(ORDER_ID);
  ASSERT_TRUE(final_order.has_value());
  EXPECT_EQ(final_order->state, OrderState::COMPLETED);
}

TEST(InvariantPositive, T20_NewRoundAfterLoadFault_NoViolation)
{
  // 装货返回 FAULT（T13）进入人工核验，核验货在取货站、不带 abort（T20）：新一轮去取货站
  Orchestrator orchestrator;
  expect_step_clean(run_t05_step(orchestrator));
  expect_step_clean(
    run_step(orchestrator, make_station_result("ORD-000001-02-LOAD", StationResultCode::FAULT)));
  const Step step =
    run_step(orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::SOURCE, true, false));
  expect_step_clean(step);
  const Order order = step.after.orders.at(ORDER_ID);
  EXPECT_EQ(order.state, OrderState::TO_SOURCE);
  EXPECT_EQ(order.current_round, 2);
  EXPECT_EQ(order.active_op_id, std::string("ORD-000001-03-NAV_SOURCE"));
  EXPECT_EQ(step.after.operations.at("ORD-000001-02-LOAD").status, OperationStatus::ABANDONED);
}

TEST(InvariantPositive, T30_NavSourceCanceled_NoViolation)
{
  Orchestrator orchestrator;
  const Step step = run_t30_step(orchestrator);

  expect_step_clean(step);
  ASSERT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(step.after.orders.at(ORDER_ID).cargo_location, CargoLocation::SOURCE);
}

TEST(InvariantPositive, T30_ThenRejectedResolveAndDuplicateResult_NoViolation)
{
  // T30 之后的两步都不改订单和当前操作，货物位置仍按 T30 核对为 SOURCE：
  // 未确认设备已停止的核验被拒（T26），同一次导航再报成功（E2）
  Orchestrator orchestrator;
  expect_step_clean(run_t30_step(orchestrator));
  const Step rejected =
    run_step(orchestrator, make_resolve(ORDER_ID, NAV_OP_01, CargoLocation::SOURCE, false, false));
  ASSERT_TRUE(rejected.result.reply.has_value());
  EXPECT_EQ(rejected.result.reply->reason, ReplyReason::T26_DEVICE_NOT_STOPPED);
  expect_step_clean(rejected);

  const Step duplicate =
    run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));
  ASSERT_EQ(duplicate.result.changes.events.size(), 1u);
  EXPECT_EQ(
    duplicate.result.changes.events.at(0).reason,
    "E2：重复，该操作已有终结结果（操作号：ORD-000001-01-NAV_SOURCE）");
  expect_step_clean(duplicate);

  for (const Step * step : {&rejected, &duplicate}) {
    EXPECT_EQ(step->after.orders.at(ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
    EXPECT_EQ(step->after.orders.at(ORDER_ID).cargo_location, CargoLocation::SOURCE);
  }
}

TEST(InvariantPositive, T31_NavDestCanceled_NoViolation)
{
  Orchestrator orchestrator;
  const Step step = run_t31_step(orchestrator);

  expect_step_clean(step);
  ASSERT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(step.after.orders.at(ORDER_ID).cargo_location, CargoLocation::AMR);
}

TEST(InvariantPositive, T24_EndedOrderKeepsAmrIdVehicleQuarantined_NoViolation)
{
  // 取消超时后订单结束但保留 amr_id，车辆隔离、不属于任何订单，排队的订单也拿不到它
  Orchestrator orchestrator;
  const Step step = run_t24_with_queued_order(orchestrator);
  expect_step_clean(step);
  EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::CANCELED);
  EXPECT_EQ(step.after.orders.at(ORDER_ID).amr_id, std::string("robot1"));
  EXPECT_EQ(step.after.vehicles.at("robot1").state, VehicleState::QUARANTINED);
  EXPECT_EQ(step.after.amr_owners.count("robot1"), 0u);
  EXPECT_EQ(step.after.orders.at("ORD-000002").state, OrderState::QUEUED);
}

TEST(InvariantPositive, V04_VehicleHeldByNewOrder_NoViolation)
{
  // 隔离解除（V04 的两条路径）之后，同一次处理的收尾调度把 robot1 分给排队的 ORD-000002；
  // ORD-000001 已结束，仍保留 amr_id robot1，不算占用。
  // 导航结果路径在这里覆盖成功和已取消，失败见 V04_BothPathsAfterTwoReconciliationRounds
  const std::vector<std::pair<std::string, Event>> cases = {
    {"操作员解除隔离", make_release("robot1", NAV_OP_01)},
    {"隔离前那个导航操作的终结结果到达（E5 的例外）",
      make_nav_result(NAV_OP_01, NavResult::SUCCEEDED)},
    {"隔离前那个导航操作的终结结果到达（已取消），E5 的例外",
      make_nav_result(NAV_OP_01, NavResult::CANCELED)},
  };
  for (const auto & [name, event] : cases) {
    SCOPED_TRACE(name);
    Orchestrator orchestrator;
    run_t24_with_queued_order(orchestrator);
    const Step step = run_step(orchestrator, event);
    expect_step_clean(step);
    EXPECT_EQ(step.after.orders.at("ORD-000002").state, OrderState::TO_SOURCE);
    EXPECT_EQ(step.after.orders.at("ORD-000002").amr_id, std::string("robot1"));
    EXPECT_EQ(step.after.amr_owners.at("robot1"), "ORD-000002");
    EXPECT_EQ(step.after.vehicles.at("robot1").state, VehicleState::ASSIGNED);
    EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::CANCELED);
    EXPECT_EQ(step.after.orders.at(ORDER_ID).amr_id, std::string("robot1"));
  }
}

TEST(InvariantPositive, T09_NavResultThenPollDispatchesQueuedOrder_NoViolation)
{
  // 取消中收到导航的成功或失败结果（T09），同一次处理的收尾调度把 robot1 分给排队的
  // ORD-000002。“已取消”见 Schedule.T03_ResourceReleased_NextQueuedOrderDispatched
  const std::vector<std::pair<std::string, NavResult>> cases = {
    {"成功", NavResult::SUCCEEDED}, {"失败", NavResult::FAILED},
  };
  for (const auto & [name, result] : cases) {
    SCOPED_TRACE(name);
    Orchestrator orchestrator;
    expect_step_clean(run_dispatch_step(orchestrator));
    expect_step_clean(
      run_step(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")));
    expect_step_clean(run_step(orchestrator, make_cancel(ORDER_ID)));

    const Step step = run_step(orchestrator, make_nav_result(NAV_OP_01, result));
    expect_step_clean(step);
    EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::CANCELED);
    EXPECT_EQ(step.after.orders.at("ORD-000002").state, OrderState::TO_SOURCE);
    EXPECT_EQ(step.after.orders.at("ORD-000002").amr_id, std::string("robot1"));
    EXPECT_EQ(step.after.amr_owners.at("robot1"), "ORD-000002");
    EXPECT_EQ(step.after.vehicles.at("robot1").state, VehicleState::ASSIGNED);
    ASSERT_EQ(step.result.changes.events.size(), 2u);
    EXPECT_EQ(step.result.changes.events.at(0).trigger, "NavFinished");
    EXPECT_EQ(step.result.changes.events.at(1).trigger, "SchedulePoll");
  }
}

TEST(InvariantPositive, SelfLoopsAndStaleEvents_NoViolation)
{
  // 一连串不改变订单状态的处理：等待重试（T06）、重复结果（E2）、过期定时器（E3）、
  // 找不到操作的结果（E1）、重复提交（T02）、被 A4 拒绝的提交、退避重发，
  // 再走到 LOADING 后被拒绝的取消（T23）
  Orchestrator orchestrator;
  expect_step_clean(run_dispatch_step(orchestrator));
  const std::vector<std::pair<std::string, Event>> steps = {
    {"T06", make_nav_result(NAV_OP_01, NavResult::FAILED)},
    {"E2 重复结果", make_nav_result(NAV_OP_01, NavResult::FAILED)},
    {"E3 过期定时器", make_timer(BACKOFF_TIMER_ID, 0)},
    {"E1 找不到操作", make_nav_result("ORD-000001-09-NAV_SOURCE", NavResult::SUCCEEDED)},
    {"T02 重复提交", make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")},
    {"A4 拒绝", make_submit("req-3", "STATION_A", "STATION_B", "CARGO-01")},
    {"退避到期重发", make_timer(BACKOFF_TIMER_ID, 1)},
    {"T05", make_nav_result("ORD-000001-02-NAV_SOURCE", NavResult::SUCCEEDED)},
    {"T23", make_cancel(ORDER_ID)},
  };
  for (const auto & [name, event] : steps) {
    SCOPED_TRACE(name);
    expect_step_clean(run_step(orchestrator, event));
  }
  const std::optional<Order> final_order = orchestrator.find_order(ORDER_ID);
  ASSERT_TRUE(final_order.has_value());
  EXPECT_EQ(final_order->state, OrderState::LOADING);
}

namespace
{

// 布置：ORD-000001（A->B）经两轮核验（装货 FAULT、核验货在取货站，各一次）后进入第 3 轮，
// 再提交排队的 ORD-000002（C->D），然后取消 ORD-000001（T08）并让取消超时（T24）。
// robot1 隔离，记下第 3 轮去取货站的导航 ORD-000001-05-NAV_SOURCE。返回 T24 这一步。
// 前面的每一步都要求检查器不报违反。
Step run_t24_after_two_reconciliation_rounds(Orchestrator & orchestrator)
{
  expect_step_clean(run_dispatch_step(orchestrator));
  expect_step_clean(
    run_step(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")));
  const std::vector<Event> events = {
    make_nav_result(NAV_OP_01, NavResult::SUCCEEDED),                              // T05
    make_station_result("ORD-000001-02-LOAD", StationResultCode::FAULT),           // T13
    make_resolve(
      ORDER_ID, "ORD-000001-02-LOAD", CargoLocation::SOURCE, true, false),  // T20，第 2 轮
    make_nav_result("ORD-000001-03-NAV_SOURCE", NavResult::SUCCEEDED),             // T05
    make_station_result("ORD-000001-04-LOAD", StationResultCode::FAULT),           // T13
    make_resolve(
      ORDER_ID, "ORD-000001-04-LOAD", CargoLocation::SOURCE, true, false),  // T20，第 3 轮
    make_cancel(ORDER_ID),                                                         // T08
  };
  for (const Event & event : events) {
    SCOPED_TRACE(describe_event(event));
    expect_step_clean(run_step(orchestrator, event));
  }
  const std::optional<Order> order = orchestrator.find_order(ORDER_ID);
  return run_step(
    orchestrator, make_timer(CANCEL_TIMER_ID, order.has_value() ? order->timer_generation : -1));
}

}  // namespace

TEST(InvariantPositive, RejectedRequestThenTwoQueuedOrdersDispatchInOnePoll_NoViolation)
{
  // 两台车在线但未就绪，两张订单提交后都排队。用测试友元把两台车置为就绪（不经过 handle，
  // 不触发调度），再发一个被 A4 拒绝的提交：被拒绝的事件也执行收尾轮询，一次分配两张订单
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  for (const char * id : {"STATION_A", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "robot1");
  send_online(orchestrator, "robot2");
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    ORDER_ID);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    "ORD-000002");
  const std::optional<Order> first = orchestrator.find_order(ORDER_ID);
  const std::optional<Order> second = orchestrator.find_order("ORD-000002");
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  ASSERT_EQ(first->state, OrderState::QUEUED);
  ASSERT_EQ(second->state, OrderState::QUEUED);
  for (const char * id : {"robot1", "robot2"}) {
    ASSERT_EQ(
      OrchestratorTestAccess::resources(orchestrator).set_device_ready(id, true),
      ResourceResult::OK);
  }

  const Step step =
    run_step(orchestrator, make_submit("req-3", "STATION_A", "STATION_B", "CARGO-01"));
  expect_step_clean(step);
  ASSERT_TRUE(step.result.reply.has_value());
  EXPECT_FALSE(step.result.reply->accepted);
  // 被拒绝的提交没有自己的记录，两条记录都是调度轮询的 T03
  ASSERT_EQ(step.result.changes.events.size(), 2u);
  EXPECT_EQ(step.result.changes.events.at(0).trigger, "SchedulePoll");
  EXPECT_EQ(step.result.changes.events.at(1).trigger, "SchedulePoll");
  EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::TO_SOURCE);
  EXPECT_EQ(step.after.orders.at(ORDER_ID).amr_id, std::string("robot1"));
  EXPECT_EQ(step.after.orders.at("ORD-000002").state, OrderState::TO_SOURCE);
  EXPECT_EQ(step.after.orders.at("ORD-000002").amr_id, std::string("robot2"));
}

TEST(InvariantPositive, V04_BothPathsAfterTwoReconciliationRounds_NoViolation)
{
  // 多轮核验之后取消超时，车辆隔离；两条 V04 路径解除隔离后，同一次处理的收尾调度把车分给
  // 排队的 ORD-000002，旧订单保留 amr_id，不算占用
  const std::vector<std::pair<std::string, Event>> cases = {
    {"操作员解除隔离", make_release("robot1", "ORD-000001-05-NAV_SOURCE")},
    {"隔离前那个导航操作的终结结果到达（失败），E5 的例外",
      make_nav_result("ORD-000001-05-NAV_SOURCE", NavResult::FAILED)},
  };
  for (const auto & [name, event] : cases) {
    SCOPED_TRACE(name);
    Orchestrator orchestrator;
    const Step quarantine_step = run_t24_after_two_reconciliation_rounds(orchestrator);
    expect_step_clean(quarantine_step);
    ASSERT_EQ(quarantine_step.after.vehicles.at("robot1").state, VehicleState::QUARANTINED);
    ASSERT_EQ(
      quarantine_step.after.vehicles.at("robot1").quarantine_op_id,
      std::string("ORD-000001-05-NAV_SOURCE"));
    ASSERT_EQ(quarantine_step.after.orders.at(ORDER_ID).current_round, 3);

    const Step step = run_step(orchestrator, event);
    expect_step_clean(step);
    EXPECT_EQ(step.after.orders.at("ORD-000002").state, OrderState::TO_SOURCE);
    EXPECT_EQ(step.after.orders.at("ORD-000002").amr_id, std::string("robot1"));
    EXPECT_EQ(step.after.amr_owners.at("robot1"), "ORD-000002");
    EXPECT_EQ(step.after.vehicles.at("robot1").state, VehicleState::ASSIGNED);
    EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::CANCELED);
    EXPECT_EQ(step.after.orders.at(ORDER_ID).amr_id, std::string("robot1"));
  }
}

TEST(InvariantPositive, T21_ReleasedSourceDispatchesNextOrderInSameHandle_NoViolation)
{
  // 装货 FAULT 进入核验时 ORD-000001 还持有取货站 A；ORD-000002 也要从 A 取货，一直排队。
  // 核验货在车上（T21）释放 A，同一次处理的收尾调度把 A 和 robot2 分给 ORD-000002
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  ASSERT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  bring_up_all(orchestrator);
  bring_up(orchestrator, "robot2");
  expect_step_clean(
    run_step(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")));
  const Step queued =
    run_step(orchestrator, make_submit("req-2", "STATION_A", "STATION_D", "CARGO-02"));
  expect_step_clean(queued);
  ASSERT_EQ(queued.after.orders.at("ORD-000002").state, OrderState::QUEUED);
  expect_step_clean(run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED)));
  expect_step_clean(
    run_step(orchestrator, make_station_result("ORD-000001-02-LOAD", StationResultCode::FAULT)));

  const Step step =
    run_step(orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::AMR, true, false));
  expect_step_clean(step);
  EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::TO_DEST);
  EXPECT_EQ(step.after.orders.at("ORD-000002").state, OrderState::TO_SOURCE);
  EXPECT_EQ(step.after.orders.at("ORD-000002").amr_id, std::string("robot2"));
  EXPECT_EQ(step.after.station_owners.at("STATION_A"), "ORD-000002");
  // 同一次处理里先是核验的记录，再是调度的记录
  ASSERT_EQ(step.result.changes.events.size(), 2u);
  EXPECT_EQ(step.result.changes.events.at(0).trigger, "ResolveRequested");
  EXPECT_EQ(step.result.changes.events.at(1).trigger, "SchedulePoll");
}

TEST(InvariantPositive, T22_LateResultOfAbandonedOperation_NoViolation)
{
  // 装货 FAULT 进入核验，核验货在放货站（T22）：订单完成，旧装货操作记为 ABANDONED。
  // 它之后又上报成功：按 E4 只记录并报警，订单、操作、资源都不变
  Orchestrator orchestrator;
  expect_step_clean(run_t05_step(orchestrator));
  expect_step_clean(
    run_step(orchestrator, make_station_result("ORD-000001-02-LOAD", StationResultCode::FAULT)));
  const Step completed =
    run_step(orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::DEST, true, false));
  expect_step_clean(completed);
  ASSERT_EQ(completed.after.orders.at(ORDER_ID).state, OrderState::COMPLETED);
  ASSERT_EQ(
    completed.after.operations.at("ORD-000001-02-LOAD").status, OperationStatus::ABANDONED);

  const Step step = run_step(
    orchestrator, make_station_result("ORD-000001-02-LOAD", StationResultCode::SUCCEEDED));
  expect_step_clean(step);
  EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::COMPLETED);
  EXPECT_EQ(step.after.operations.at("ORD-000001-02-LOAD").status, OperationStatus::ABANDONED);
  ASSERT_EQ(step.result.changes.events.size(), 1u);
  EXPECT_EQ(step.result.changes.events.at(0).order_id, std::string(ORDER_ID));
  EXPECT_EQ(step.result.changes.events.at(0).trigger, "StationFinished");
  bool has_alarm = false;
  for (const Command & command : step.result.commands) {
    has_alarm = has_alarm || std::get_if<RaiseAlarm>(&command) != nullptr;
  }
  EXPECT_TRUE(has_alarm);
}

TEST(InvariantPositive, T26_WrongOpIdResolveRejected_NoViolation)
{
  // 操作号不一致的核验被拒绝（T26 自环）：订单、操作、资源都不变，当前操作号不变
  Orchestrator orchestrator;
  expect_step_clean(run_t13_step(orchestrator));
  const Step step = run_step(
    orchestrator, make_resolve(ORDER_ID, OTHER_LOAD_OP, CargoLocation::SOURCE, true, false));
  ASSERT_TRUE(step.result.reply.has_value());
  EXPECT_FALSE(step.result.reply->accepted);
  EXPECT_EQ(step.result.reply->reason, ReplyReason::T26_ACTIVE_OP_MISMATCH);
  EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
  EXPECT_EQ(step.after.orders.at(ORDER_ID).active_op_id, std::string(LOAD_OP_02));
  expect_step_clean(step);
}

TEST(InvariantPositive, V04_WrongOpIdReleaseRejected_NoViolation)
{
  // 操作号不一致的解除隔离被拒绝：车辆保持隔离，隔离操作号不变，没有 V04 的解除
  Orchestrator orchestrator;
  expect_step_clean(run_cancel_timeout_step(orchestrator));
  const Step step = run_step(orchestrator, make_release("robot1", EXTRA_NAV_OP));
  ASSERT_TRUE(step.result.reply.has_value());
  EXPECT_FALSE(step.result.reply->accepted);
  EXPECT_EQ(step.result.reply->reason, ReplyReason::QUARANTINE_OP_MISMATCH);
  EXPECT_EQ(step.after.vehicles.at("robot1").state, VehicleState::QUARANTINED);
  EXPECT_EQ(step.after.vehicles.at("robot1").quarantine_op_id, std::string(NAV_OP_01));
  expect_step_clean(step);
}

TEST(InvariantPositive, V04_ReleaseByOperatorOrNavResult_AvailableOrReassigned_NoViolation)
{
  // 两种 V04 来源（操作员请求、导航结果）各走两遍：处理后车辆空闲，
  // 或同一次处理中被收尾调度分给排队的订单（T03）
  const std::vector<std::pair<std::string, Event>> events = {
    {"操作员请求", make_release("robot1", NAV_OP_01)},
    {"导航结果", make_nav_result(NAV_OP_01, NavResult::SUCCEEDED)},
  };
  for (const auto & [name, event] : events) {
    {
      SCOPED_TRACE(name + "，处理后 AVAILABLE");
      Orchestrator orchestrator;
      run_cancel_timeout_step(orchestrator);
      const Step step = run_step(orchestrator, event);
      EXPECT_EQ(step.after.vehicles.at("robot1").state, VehicleState::AVAILABLE);
      expect_step_clean(step);
    }
    {
      SCOPED_TRACE(name + "，处理后 ASSIGNED（T03）");
      Orchestrator orchestrator;
      run_t24_with_queued_order(orchestrator);
      const Step step = run_step(orchestrator, event);
      EXPECT_EQ(step.after.vehicles.at("robot1").state, VehicleState::ASSIGNED);
      EXPECT_EQ(step.after.amr_owners.at("robot1"), "ORD-000002");
      expect_step_clean(step);
    }
  }
}

TEST(InvariantPositive, T20T21_LeaveReconciliationWithNewActiveOp_NoViolation)
{
  // T20（不带 abort，新一轮）和 T21（继续送货）：当前操作号改变，但处理后已不在人工核验状态
  const std::vector<std::pair<std::string, std::function<Step(Orchestrator &)>>> cases = {
    {"T20 新一轮", run_t20_to_source_step}, {"T21", run_t21_step},
  };
  for (const auto & [name, run] : cases) {
    SCOPED_TRACE(name);
    Orchestrator orchestrator;
    const Step step = run(orchestrator);
    EXPECT_EQ(active_op_before(step), std::string(LOAD_OP_02));
    EXPECT_NE(step.after.orders.at(ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
    EXPECT_NE(step.after.orders.at(ORDER_ID).active_op_id, active_op_before(step));
    expect_step_clean(step);
  }
}

TEST(InvariantPositive, T20AbortT22_EndedOrderKeepsOldActiveOp_NoViolation)
{
  // T20（带 abort，订单失败）和 T22（订单完成）：终态订单保留旧的当前操作号
  const std::vector<std::pair<std::string, std::function<Step(Orchestrator &)>>> cases = {
    {"T20 带 abort", run_t20_abort_step}, {"T22", run_t22_step},
  };
  for (const auto & [name, run] : cases) {
    SCOPED_TRACE(name);
    Orchestrator orchestrator;
    const Step step = run(orchestrator);
    EXPECT_EQ(active_op_before(step), std::string(LOAD_OP_02));
    EXPECT_TRUE(
      step.after.orders.at(ORDER_ID).state == OrderState::FAILED ||
      step.after.orders.at(ORDER_ID).state == OrderState::COMPLETED);
    EXPECT_EQ(step.after.orders.at(ORDER_ID).active_op_id, active_op_before(step));
    expect_step_clean(step);
  }
}

TEST(InvariantPositive, T13T16T19T30T31_EnterReconciliationKeepsActiveOp_NoViolation)
{
  // 进入人工核验的五条边都不改当前操作号
  const std::vector<std::pair<std::string, std::function<Step(Orchestrator &)>>> cases = {
    {"T13", run_t13_step}, {"T16", run_t16_step}, {"T19", run_t19_step},
    {"T30", run_t30_step}, {"T31", run_t31_step},
  };
  for (const auto & [name, run] : cases) {
    SCOPED_TRACE(name);
    Orchestrator orchestrator;
    const Step step = run(orchestrator);
    EXPECT_EQ(step.after.orders.at(ORDER_ID).state, OrderState::NEEDS_RECONCILIATION);
    EXPECT_TRUE(active_op_before(step).has_value());
    EXPECT_EQ(step.after.orders.at(ORDER_ID).active_op_id, active_op_before(step));
    expect_step_clean(step);
  }
}

// ---------- 命令与状态一致 ----------
//
// 正向测试：真实处理产生的命令逐条写成文字，与期望的完整列表比较，并确认全部检查项都不报违反。
// 期望列表写死操作号、车辆、站点和代次，不从处理结果里取，免得跟着被测代码一起错。

namespace
{

// 一条命令的全部字段写成一行文字（StartTimer 的时长不在检查范围内，不写）。
std::string command_line(const Command & command)
{
  if (const SendNav * nav = std::get_if<SendNav>(&command)) {
    return "SendNav " + nav->op_id + " " + nav->amr_id + " " + nav->target;
  }
  if (const SendStationOp * station = std::get_if<SendStationOp>(&command)) {
    return "SendStationOp " + station->op_id + " " + station->station_id + " " +
           station->amr_id + " " +
           std::string(op_type_name(station->op_type).value_or("非法取值")) + " " +
           station->cargo_id;
  }
  if (const CancelNav * cancel = std::get_if<CancelNav>(&command)) {
    return "CancelNav " + cancel->op_id;
  }
  if (const StartTimer * timer = std::get_if<StartTimer>(&command)) {
    return "StartTimer " + timer->timer_id + " generation=" + std::to_string(timer->generation);
  }
  if (const CancelTimer * cancel_timer = std::get_if<CancelTimer>(&command)) {
    return "CancelTimer " + cancel_timer->timer_id;
  }
  if (const RaiseAlarm * alarm = std::get_if<RaiseAlarm>(&command)) {
    return "RaiseAlarm " + alarm->order_id;
  }
  return "未知命令";
}

// 这一步的命令恰好是 expected（按顺序），全部检查项都不报违反，新检查项单独调用也不报。
void expect_commands_clean(const Step & step, const std::vector<std::string> & expected)
{
  std::vector<std::string> actual;
  for (const Command & command : step.result.commands) {
    actual.push_back(command_line(command));
  }
  EXPECT_EQ(actual, expected);
  expect_step_clean(step);
  EXPECT_TRUE(
    check_commands_match_state(step.before, step.event, step.result, step.after).empty());
}

// ORD-000001 处理前后的代次：等待重试不改代次，重发和 T08 加一（E3）。
int generation_before(const Step & step)
{
  return step.before.orders.at(ORDER_ID).timer_generation;
}

int generation_after(const Step & step)
{
  return step.after.orders.at(ORDER_ID).timer_generation;
}

// 两台车在线但未就绪，两张订单都排队；用测试友元把两台车置为就绪（不经过 handle，不触发调度），
// 再发一个被 A4 拒绝的提交：它的收尾轮询一次分配两张订单。返回这一步。
Step run_two_orders_one_poll_step(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  EXPECT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  for (const char * id : {"STATION_A", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
  send_online(orchestrator, "robot1");
  send_online(orchestrator, "robot2");
  EXPECT_EQ(
    submit_accepted(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01")),
    ORDER_ID);
  EXPECT_EQ(
    submit_accepted(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02")),
    ORDER_ID_2);
  for (const char * id : {"robot1", "robot2"}) {
    EXPECT_EQ(
      OrchestratorTestAccess::resources(orchestrator).set_device_ready(id, true),
      ResourceResult::OK);
  }
  return run_step(orchestrator, make_submit("req-3", "STATION_A", "STATION_B", "CARGO-01"));
}

// ORD-000001 调度后提交 ORD-000002 排队，取消 ORD-000001（T08），导航成功（T09）：
// 同一次处理的收尾轮询把 robot1 分给 ORD-000002（T03）。返回 T09 这一步。
Step run_t09_then_poll_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  run_step(orchestrator, make_submit("req-2", "STATION_C", "STATION_D", "CARGO-02"));
  run_step(orchestrator, make_cancel(ORDER_ID));
  return run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));
}

// 四种等待重试（T06、T11、T15、T18）：当前操作第一次失败（尝试上限为 3，没有用尽）。
Step run_t06_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  return run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::FAILED));
}

Step run_t11_step(Orchestrator & orchestrator)
{
  run_t05_step(orchestrator);
  return run_step(orchestrator, make_station_result(LOAD_OP_02, StationResultCode::FAILED));
}

Step run_t15_step(Orchestrator & orchestrator)
{
  run_t10_step(orchestrator);
  return run_step(orchestrator, make_nav_result(NAV_DEST_OP_03, NavResult::FAILED));
}

Step run_t18_step(Orchestrator & orchestrator)
{
  run_t14_step(orchestrator);
  return run_step(orchestrator, make_station_result(UNLOAD_OP_04, StationResultCode::REJECTED));
}

// 退避定时器按处理后的代次到期一次：有效到期，用新操作号重发。返回到期这一步。
Step fire_backoff(Orchestrator & orchestrator)
{
  const std::optional<Order> order = orchestrator.find_order(ORDER_ID);
  return run_step(
    orchestrator,
    make_timer(BACKOFF_TIMER_ID, order.has_value() ? order->timer_generation : -1));
}

// 一个子情形：走到某一步的布置，以及这一步应产生的完整命令列表。
struct CommandsCase
{
  std::string name;
  std::function<Step(Orchestrator &)> run;
  std::vector<std::string> expected_commands;
};

void run_commands_cases(const std::vector<CommandsCase> & cases)
{
  for (const CommandsCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    const Step step = test_case.run(orchestrator);
    expect_commands_clean(step, test_case.expected_commands);
  }
}

}  // namespace

TEST(InvariantPositive, CommandsT03_OneSendNavPerDispatchedOrder_NoViolation)
{
  // T03 下发去取货站的导航：车辆是分配的车，目标是取货站，操作号是新建的当前操作
  run_commands_cases(
  {
    {"T01 之后同一次处理中 T03", run_dispatch_step,
      {"SendNav ORD-000001-01-NAV_SOURCE robot1 STATION_A"}},
    {"T09 的收尾轮询把车分给另一张订单", run_t09_then_poll_step,
      {"SendNav ORD-000002-01-NAV_SOURCE robot1 STATION_C"}},
    {"一次轮询分配两张订单，各一条", run_two_orders_one_poll_step,
      {"SendNav ORD-000001-01-NAV_SOURCE robot1 STATION_A",
        "SendNav ORD-000002-01-NAV_SOURCE robot2 STATION_C"}},
  });
}

TEST(InvariantPositive, CommandsT05T10T14_SendNextStageOperation_NoViolation)
{
  // 成功推进下发下一阶段的新操作：T05 装货、T10 去放货站、T14 卸货
  run_commands_cases(
  {
    {"T05", run_t05_step, {"SendStationOp ORD-000001-02-LOAD STATION_A robot1 LOAD CARGO-01"}},
    {"T10", run_t10_step, {"SendNav ORD-000001-03-NAV_DEST robot1 STATION_B"}},
    {"T14", run_t14_step,
      {"SendStationOp ORD-000001-04-UNLOAD STATION_B robot1 UNLOAD CARGO-01"}},
  });
}

TEST(InvariantPositive, CommandsT06T11T15T18_StartBackoffTimerSameGeneration_NoViolation)
{
  // 进入等待重试只启动退避定时器，不下发设备命令。代次不变：T03、T05、T10、T14 各加一，
  // 所以四种等待重试时依次为 1、2、3、4
  run_commands_cases(
  {
    {"T06", run_t06_step, {"StartTimer backoff-ORD-000001 generation=1"}},
    {"T11", run_t11_step, {"StartTimer backoff-ORD-000001 generation=2"}},
    {"T15", run_t15_step, {"StartTimer backoff-ORD-000001 generation=3"}},
    {"T18", run_t18_step, {"StartTimer backoff-ORD-000001 generation=4"}},
  });
  for (const auto & run : {run_t06_step, run_t11_step, run_t15_step, run_t18_step}) {
    Orchestrator orchestrator;
    const Step step = run(orchestrator);
    EXPECT_EQ(generation_after(step), generation_before(step));
  }
}

TEST(InvariantPositive, CommandsBackoffReissue_NewOperationEachKind_NoViolation)
{
  // 退避有效到期：同类型、同设备、尝试次数加一的新操作，新操作号，只发这一条命令
  run_commands_cases(
  {
    {"导航（T06 之后）",
      [](Orchestrator & o) {run_t06_step(o); return fire_backoff(o);},
      {"SendNav ORD-000001-02-NAV_SOURCE robot1 STATION_A"}},
    {"装货（T11 之后）",
      [](Orchestrator & o) {run_t11_step(o); return fire_backoff(o);},
      {"SendStationOp ORD-000001-03-LOAD STATION_A robot1 LOAD CARGO-01"}},
    {"去放货站（T15 之后）",
      [](Orchestrator & o) {run_t15_step(o); return fire_backoff(o);},
      {"SendNav ORD-000001-04-NAV_DEST robot1 STATION_B"}},
    {"卸货（T18 之后）",
      [](Orchestrator & o) {run_t18_step(o); return fire_backoff(o);},
      {"SendStationOp ORD-000001-05-UNLOAD STATION_B robot1 UNLOAD CARGO-01"}},
  });
}

TEST(InvariantPositive, CommandsRepeatedBackoffFire_NoCommand_NoViolation)
{
  // 同一个退避定时器重发之后再次到期（E3）：代次已经加一，旧代次的到期记为过期，没有命令
  Orchestrator orchestrator;
  run_t06_step(orchestrator);
  const Step reissue = fire_backoff(orchestrator);
  ASSERT_EQ(generation_after(reissue), generation_before(reissue) + 1);
  const Step repeated =
    run_step(orchestrator, make_timer(BACKOFF_TIMER_ID, generation_before(reissue)));
  ASSERT_EQ(repeated.result.changes.events.size(), 1u);
  EXPECT_EQ(repeated.result.changes.events.at(0).from_state, OrderState::TO_SOURCE);
  EXPECT_EQ(repeated.result.changes.events.at(0).to_state, OrderState::TO_SOURCE);
  expect_commands_clean(repeated, {});
}

TEST(InvariantPositive, CommandsT08_CancelNavAndCancelTimeoutTimer_NoViolation)
{
  // T08 取消进行中的导航（当前操作号不变），并启动取消超时定时器，代次加一（E3）
  Orchestrator orchestrator;
  const Step step = run_cancel_step(orchestrator);
  EXPECT_EQ(generation_after(step), generation_before(step) + 1);
  expect_commands_clean(
    step, {"CancelNav ORD-000001-01-NAV_SOURCE", "StartTimer cancel-ORD-000001 generation=2"});
}

TEST(InvariantPositive, CommandsT20T21_SendNavForNewRound_NoViolation)
{
  // 人工核验后开始新一轮：T20 回到取货站，T21 货在车上直接去放货站；带 abort 的 T20 没有命令
  run_commands_cases(
  {
    {"T20 回到取货站", run_t20_to_source_step,
      {"SendNav ORD-000001-03-NAV_SOURCE robot1 STATION_A"}},
    {"T21", run_t21_step, {"SendNav ORD-000001-03-NAV_DEST robot1 STATION_B"}},
    {"T20 带 abort", run_t20_abort_step, {}},
  });
}

namespace
{

// 这一步只有一条命令，且是 RaiseAlarm；全部检查项都不报违反，新检查项单独调用也不报。
void expect_only_alarm_clean(const Step & step)
{
  ASSERT_EQ(step.result.commands.size(), 1u);
  EXPECT_TRUE(std::holds_alternative<RaiseAlarm>(step.result.commands.at(0)));
  expect_step_clean(step);
  EXPECT_TRUE(
    check_commands_match_state(step.before, step.event, step.result, step.after).empty());
}

// 已调度的 ORD-000001 收到结果值非法（99）的导航结果：只记录（不关联订单）并报警。
Step run_invalid_nav_result_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  return run_step(orchestrator, make_nav_result(NAV_OP_01, static_cast<NavResult>(99)));
}

// 未登记的设备上线：只记录（不关联订单）并报警。
Step run_unknown_device_online_step(Orchestrator & orchestrator)
{
  run_dispatch_step(orchestrator);
  return run_step(orchestrator, make_online("robot9"));
}

// 装货 FAULT 后核验货在放货站（T22），被放弃的装货操作又上报成功：按 E4 只记录并报警。
Step run_late_result_step(Orchestrator & orchestrator)
{
  run_t05_step(orchestrator);
  run_step(orchestrator, make_station_result(LOAD_OP_02, StationResultCode::FAULT));
  run_step(orchestrator, make_resolve(ORDER_ID, LOAD_OP_02, CargoLocation::DEST, true, false));
  return run_step(orchestrator, make_station_result(LOAD_OP_02, StationResultCode::SUCCEEDED));
}

}  // namespace

TEST(InvariantPositive, CommandsAlarmOnlyResults_NoViolation)
{
  // 只报警的正常结果：报警可以没有关联订单，也可以没有对应的转移行，RaiseAlarm 不核对
  const std::vector<std::pair<std::string, std::function<Step(Orchestrator &)>>> cases = {
    {"非法导航结果码", run_invalid_nav_result_step},
    {"未知设备上线", run_unknown_device_online_step},
    {"E4 的迟到结果", run_late_result_step},
  };
  for (const auto & [name, run] : cases) {
    SCOPED_TRACE(name);
    Orchestrator orchestrator;
    const Step step = run(orchestrator);
    ASSERT_EQ(step.result.changes.events.size(), 1u);
    expect_only_alarm_clean(step);
  }
  // 迟到结果的记录关联订单（自环），另外两种不关联
  Orchestrator orchestrator;
  const Step late = run_late_result_step(orchestrator);
  EXPECT_EQ(late.result.changes.events.at(0).order_id, std::string(ORDER_ID));
  EXPECT_EQ(late.after.orders.at(ORDER_ID).state, OrderState::COMPLETED);
}

// ---------- 命令与状态一致：反例 ----------
//
// 从一次真实、合法的处理出发，只改命令（必要时连同处理前后的状态和变更集，使其他检查项仍满足），
// 断言违反项只来自“命令与状态一致”，条数精确，并且其中一条同时满足：对象含 commands[i]，
// 第几条事件记录精确相等（对应不上记录时必须为空），期望、实际各含指定的关键词。

namespace
{

constexpr char NAV_OP_02[] = "ORD-000001-02-NAV_SOURCE";

struct CommandViolationCase
{
  std::string name;
  std::function<Step(Orchestrator &)> run;
  std::function<void(Step &)> change;
  std::string subject_part;                  // 例如 "commands[0] SendNav"
  std::optional<std::size_t> record_number;  // 为空表示违反必须不带记录号
  std::string expected_part;
  std::string actual_part;
  std::size_t violation_count = 1;           // 新检查项报出的违反条数，精确比对
};

// 违反项中有一条属于新检查项，且对象、记录号、期望、实际都符合。
void expect_command_violation(
  const std::vector<InvariantViolation> & violations, const std::string & subject_part,
  const std::optional<std::size_t> & record_number, const std::string & expected_part,
  const std::string & actual_part)
{
  bool has_match = false;
  std::string listing;
  for (const InvariantViolation & violation : violations) {
    listing += "\n" + describe_violation(violation);
    if (violation.check == InvariantCheck::COMMANDS_MATCH_STATE &&
      violation.subject.find(subject_part) != std::string::npos &&
      violation.record_number == record_number &&
      violation.expected.find(expected_part) != std::string::npos &&
      violation.actual.find(actual_part) != std::string::npos)
    {
      has_match = true;
    }
  }
  EXPECT_TRUE(has_match) << "期望对象含“" << subject_part << "”、记录号为 " <<
    (record_number.has_value() ? std::to_string(*record_number) : std::string("空")) <<
    "、期望含“" << expected_part << "”、实际含“" << actual_part << "”，实际全部违反：" <<
    listing;
}

void run_command_violation_cases(const std::vector<CommandViolationCase> & cases)
{
  for (const CommandViolationCase & test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Orchestrator orchestrator;
    Step step = test_case.run(orchestrator);
    ASSERT_TRUE(check_after_handle(step.before, step.event, step.result, step.after).empty());
    test_case.change(step);
    const std::vector<InvariantViolation> violations =
      check_after_handle(step.before, step.event, step.result, step.after);
    // 其他检查项都不报，新检查项的条数精确
    expect_only_check_fails(
      violations, InvariantCheck::COMMANDS_MATCH_STATE, test_case.subject_part, "",
      std::nullopt, test_case.violation_count);
    expect_command_violation(
      violations, test_case.subject_part, test_case.record_number, test_case.expected_part,
      test_case.actual_part);
  }
}

SendNav & send_nav_at(Step & step, std::size_t index)
{
  return std::get<SendNav>(step.result.commands.at(index));
}

SendStationOp & send_station_op_at(Step & step, std::size_t index)
{
  return std::get<SendStationOp>(step.result.commands.at(index));
}

StartTimer & start_timer_at(Step & step, std::size_t index)
{
  return std::get<StartTimer>(step.result.commands.at(index));
}

// 改处理后的一个操作；变更集中没有它时加进去（处理前后不同的操作必须在变更集中）。
void change_operation_after_into_changes(
  Step & step, const std::string & op_id, const std::function<void(Operation &)> & change)
{
  Operation & operation = step.after.operations.at(op_id);
  change(operation);
  step.result.changes.operations.insert_or_assign(op_id, operation);
}

// ORD-000001（A->B）调度到 robot1 后，ORD-000002（A->D）因取货站 A 被占用而排队；
// ORD-000001 装货成功（T10）释放 A，同一次处理的收尾调度把 A 和 robot2 分给 ORD-000002（T03）。
// 返回 T10 这一步：记录为 [T10 ORD-000001, T03 ORD-000002]，命令为两条 SendNav。
Step run_t10_then_other_order_t03_step(Orchestrator & orchestrator)
{
  register_scheduling_devices(orchestrator);
  EXPECT_EQ(orchestrator.add_vehicle("robot2"), ResourceResult::OK);
  bring_up_all(orchestrator);
  bring_up(orchestrator, "robot2");
  run_step(orchestrator, make_submit("req-1", "STATION_A", "STATION_B", "CARGO-01"));
  run_step(orchestrator, make_submit("req-2", "STATION_A", "STATION_D", "CARGO-02"));
  run_step(orchestrator, make_nav_result(NAV_OP_01, NavResult::SUCCEEDED));
  return run_step(orchestrator, make_station_result(LOAD_OP_02, StationResultCode::SUCCEEDED));
}

}  // namespace

TEST(CommandsMatchState, ExtraCancelNavOnRepeatedCancel_Violation)
{
  // 再次取消（T29）不产生新动作：多出的 CancelNav 没有可对应的记录
  run_command_violation_cases(
  {
    {"T29 后多出 CancelNav", run_repeated_cancel_step,
      [](Step & step) {step.result.commands.push_back(CancelNav{NAV_OP_01});},
      "commands[0] CancelNav", std::nullopt, "应产生 CancelNav",
      "没有可对应的事件记录（所属订单 ORD-000001）"},
  });
}

TEST(CommandsMatchState, SendNavFieldNotMatching_Violation)
{
  // T03 是第 2 条记录（第 1 条是 T01）
  run_command_violation_cases(
  {
    {"车辆不是订单分配的车", run_dispatch_step,
      [](Step & step) {send_nav_at(step, 0).amr_id = "robot2";},
      "commands[0] SendNav", 2u, "amr_id 等于订单分配的车辆", "amr_id 为 \"robot2\"", 2u},
    {"目标不是取货站", run_dispatch_step,
      [](Step & step) {send_nav_at(step, 0).target = "STATION_B";},
      "commands[0] SendNav", 2u, "target 为 NAV_SOURCE 对应的站点 \"STATION_A\"",
      "target 为 \"STATION_B\""},
    {"命令种类写成 SendStationOp", run_dispatch_step,
      [](Step & step) {
        step.result.commands.at(0) =
        SendStationOp{NAV_OP_01, "STATION_A", "robot1", OpType::LOAD, "CARGO-01"};
      },
      "commands[0] SendStationOp", 2u, "下发 NAV_SOURCE 操作的命令为 SendNav",
      "命令为 SendStationOp"},
  });
}

TEST(CommandsMatchState, SendStationOpFieldNotMatching_Violation)
{
  // T05 是第 1 条记录，应下发装货
  run_command_violation_cases(
  {
    {"站点不是取货站", run_t05_step,
      [](Step & step) {send_station_op_at(step, 0).station_id = "STATION_B";},
      "commands[0] SendStationOp", 1u, "station_id 为 LOAD 对应的站点 \"STATION_A\"",
      "station_id 为 \"STATION_B\"", 2u},
    {"车辆不是订单分配的车", run_t05_step,
      [](Step & step) {send_station_op_at(step, 0).amr_id = "robot2";},
      "commands[0] SendStationOp", 1u, "amr_id 等于订单分配的车辆", "amr_id 为 \"robot2\""},
    {"操作类型不是装货", run_t05_step,
      [](Step & step) {send_station_op_at(step, 0).op_type = OpType::UNLOAD;},
      "commands[0] SendStationOp", 1u, "op_type 为 LOAD", "UNLOAD"},
    {"货物不是订单的货物", run_t05_step,
      [](Step & step) {send_station_op_at(step, 0).cargo_id = "CARGO-09";},
      "commands[0] SendStationOp", 1u, "cargo_id 等于订单的货物 \"CARGO-01\"",
      "cargo_id 为 \"CARGO-09\""},
    {"命令种类写成 SendNav", run_t05_step,
      [](Step & step) {
        step.result.commands.at(0) = SendNav{LOAD_OP_02, "robot1", "STATION_A"};
      },
      "commands[0] SendNav", 1u, "下发 LOAD 操作的命令为 SendStationOp", "命令为 SendNav"},
  });
}

TEST(CommandsMatchState, DeviceCommandOperationNotNewIssuedCurrent_Violation)
{
  // 从 T03 出发：命令指向的操作必须是订单处理后的当前操作，处理前不存在、处理后存在且为 ISSUED
  run_command_violation_cases(
  {
    {"操作处理后不存在（订单的当前操作号也指向它）", run_dispatch_step,
      [](Step & step) {
        change_order_after(
          step, [](Order & o) {o.active_op_id = std::string("ORD-000001-09-NAV_SOURCE");});
        send_nav_at(step, 0).op_id = "ORD-000001-09-NAV_SOURCE";
      },
      "commands[0] SendNav", 2u, "处理后存在", "处理后没有这个操作"},
    {"操作处理前已存在", run_dispatch_step,
      [](Step & step) {
        step.before.operations.insert_or_assign(NAV_OP_01, step.after.operations.at(NAV_OP_01));
      },
      "commands[0] SendNav", 2u, "处理前不存在", "处理前已存在"},
    {"操作不是订单的当前操作", run_dispatch_step,
      [](Step & step) {
        Operation other = step.after.operations.at(NAV_OP_01);
        other.op_id = NAV_OP_02;
        step.after.operations.insert_or_assign(NAV_OP_02, other);
        step.result.changes.operations.insert_or_assign(NAV_OP_02, other);
        send_nav_at(step, 0).op_id = NAV_OP_02;
      },
      "commands[0] SendNav", 2u, "处理后的当前操作 \"ORD-000001-01-NAV_SOURCE\"",
      "op_id 为 \"ORD-000001-02-NAV_SOURCE\""},
    {"操作处理后不为 ISSUED", run_dispatch_step,
      [](Step & step) {
        change_operation_after(
          step, NAV_OP_01, [](Operation & o) {o.status = OperationStatus::FAILED;});
      },
      "commands[0] SendNav", 2u, "处理后为 ISSUED", "FAILED"},
  });
}

TEST(CommandsMatchState, DeviceCommandOperationTypeOrOwnerNotMatching_Violation)
{
  // 命令指向的操作，类型必须是记录应下发的类型，且属于记录的订单。
  // T05、T10、T14 的这两项由 I4 报并整单跳过，所以从 T03 和 T08 出发
  run_command_violation_cases(
  {
    {"T03 下发的操作类型不是 NAV_SOURCE", run_dispatch_step,
      [](Step & step) {
        change_operation_after(
          step, NAV_OP_01, [](Operation & o) {o.op_type = OpType::NAV_DEST;});
      },
      "commands[0] SendNav", 2u, "类型为 NAV_SOURCE", "NAV_DEST"},
    {"T03 下发的操作属于别的订单", run_dispatch_step,
      [](Step & step) {
        change_operation_after(
          step, NAV_OP_01, [](Operation & o) {o.order_id = "ORD-000009";});
      },
      "commands[0] SendNav", 2u, "属于订单 ORD-000001", "操作属于 \"ORD-000009\""},
    {"T08 取消的导航属于别的订单", run_cancel_step,
      [](Step & step) {
        change_operation_after_into_changes(
          step, NAV_OP_01, [](Operation & o) {o.order_id = "ORD-000009";});
      },
      "commands[0] CancelNav", 1u, "属于订单 ORD-000001", "操作属于 \"ORD-000009\""},
  });
}

TEST(CommandsMatchState, CancelNavOrderNotCancelingAfter_Violation)
{
  // 有 T08 记录、处理后订单却不是 CANCELING，只能是同一次处理里又离开了 CANCELING。
  // 这里在 T08 之后补一条 T09 的记录并释放资源：记录能回放（I3 不报），第二条记录的触发源
  // 与输入事件不符由 I4 报，T08 的 CancelNav 由新检查项报
  Orchestrator orchestrator;
  Step step = run_cancel_step(orchestrator);
  change_order_after(step, [](Order & o) {o.state = OrderState::CANCELED;});
  EventRecord canceled;
  canceled.order_id = ORDER_ID;
  canceled.from_state = OrderState::CANCELING;
  canceled.to_state = OrderState::CANCELED;
  canceled.trigger = "NavFinished";
  step.result.changes.events.push_back(canceled);
  step.after.amr_owners.erase("robot1");
  step.after.station_owners.erase("STATION_A");
  step.after.station_owners.erase("STATION_B");
  step.result.changes.holdings.insert_or_assign(ORDER_ID, HeldResources{});
  change_vehicle_after(
    step, "robot1", [](Vehicle & v) {v.state = VehicleState::AVAILABLE;});

  const std::vector<InvariantViolation> violations =
    check_after_handle(step.before, step.event, step.result, step.after);
  expect_exactly_checks_fail(
    violations, {InvariantCheck::I4, InvariantCheck::COMMANDS_MATCH_STATE});
  EXPECT_EQ(
    check_commands_match_state(step.before, step.event, step.result, step.after).size(), 1u);
  expect_command_violation(
    violations, "commands[0] CancelNav", 1u, "订单 ORD-000001 处理后为 CANCELING", "CANCELED");
}

TEST(CommandsMatchState, CancelNavNotActiveIssuedNav_Violation)
{
  // T08 是第 1 条记录；CancelNav 必须指向订单当前的 ISSUED 导航
  run_command_violation_cases(
  {
    {"指向订单的另一个导航", run_cancel_step,
      [](Step & step) {
        add_operation_both(step, EXTRA_NAV_OP, "robot1", OpType::NAV_SOURCE);
        step.result.commands.at(0) = CancelNav{EXTRA_NAV_OP};
      },
      "commands[0] CancelNav", 1u, "处理后的当前操作 \"ORD-000001-01-NAV_SOURCE\"",
      "op_id 为 \"ORD-000001-09-NAV_SOURCE\""},
    {"指向订单的装货操作", run_cancel_step,
      [](Step & step) {
        add_operation_both(step, "ORD-000001-09-LOAD", "STATION_A", OpType::LOAD);
        step.result.commands.at(0) = CancelNav{"ORD-000001-09-LOAD"};
      },
      "commands[0] CancelNav", 1u, "是导航", "LOAD", 2u},
    {"当前导航处理后不为 ISSUED", run_cancel_step,
      [](Step & step) {
        change_operation_after_into_changes(
          step, NAV_OP_01, [](Operation & o) {o.status = OperationStatus::FAILED;});
      },
      "commands[0] CancelNav", 1u, "处理后为 ISSUED", "FAILED"},
    {"指向的操作处理后不存在（订单的当前操作号也指向它）", run_cancel_step,
      [](Step & step) {
        change_order_after(
          step, [](Order & o) {o.active_op_id = std::string(EXTRA_NAV_OP);});
        step.result.commands.at(0) = CancelNav{EXTRA_NAV_OP};
      },
      "commands[0] CancelNav", 1u, "处理后存在", "处理后没有这个操作"},
  });
}

TEST(CommandsMatchState, StartTimerIdOrGenerationNotMatching_Violation)
{
  run_command_violation_cases(
  {
    {"T06 的退避定时器写成取消超时的编号", run_t06_step,
      [](Step & step) {start_timer_at(step, 0).timer_id = CANCEL_TIMER_ID;},
      "commands[0] StartTimer", 1u, "timer_id 为 \"backoff-ORD-000001\"",
      "timer_id 为 \"cancel-ORD-000001\""},
    {"T06 的代次被加一", run_t06_step,
      [](Step & step) {start_timer_at(step, 0).generation = 2;},
      "commands[0] StartTimer", 1u, "代次等于订单处理后的代次 1", "代次为 2"},
    {"T08 的取消超时带旧代次", run_cancel_step,
      [](Step & step) {start_timer_at(step, 1).generation = 1;},
      "commands[1] StartTimer", 1u, "代次等于订单处理后的代次 2", "代次为 1"},
  });
}

TEST(CommandsMatchState, StartTimerWithUnknownIdOfSkippedOrder_ReportedOnlyByI3)
{
  // T06 之后订单状态被改而没有记录：记录无法回放，由 I3 报，这张订单的命令不再核对。
  // 定时器编号也写坏、查不出所属订单时，归给这张还有 StartTimer 记录没对应的订单，同样跳过
  Orchestrator orchestrator;
  Step step = run_t06_step(orchestrator);
  change_order_after(step, [](Order & o) {o.state = OrderState::LOADING;});
  start_timer_at(step, 0).timer_id = "unknown-timer";

  const std::vector<InvariantViolation> violations =
    check_after_handle(step.before, step.event, step.result, step.after);
  expect_exactly_checks_fail(violations, {InvariantCheck::I3});
  EXPECT_TRUE(
    check_commands_match_state(step.before, step.event, step.result, step.after).empty());
}

TEST(CommandsMatchState, ExtraCommandOfSameKindForOneRecord_Violation)
{
  // 一条记录每种命令只对应一条：第一条正常对应，复制出的第二条对应不上
  const std::function<void(Step &)> duplicate_first = [](Step & step) {
      step.result.commands.push_back(step.result.commands.at(0));
    };
  run_command_violation_cases(
  {
    {"T05 的装货命令多一条", run_t05_step, duplicate_first, "commands[1] SendStationOp",
      std::nullopt, "应产生 SendNav 或 SendStationOp", "（所属订单 ORD-000001）"},
    {"T06 的退避定时器多一条", run_t06_step, duplicate_first, "commands[1] StartTimer",
      std::nullopt, "应产生 StartTimer", "（所属订单 ORD-000001）"},
    {"T08 的 CancelNav 多一条", run_cancel_step, duplicate_first, "commands[2] CancelNav",
      std::nullopt, "应产生 CancelNav", "（所属订单 ORD-000001）"},
  });
}

TEST(CommandsMatchState, CommandWithoutRecord_Violation)
{
  // 一次不改任何订单的处理（工作站再次上线），却带了设备命令或定时器命令
  run_command_violation_cases(
  {
    {"指向已有操作的 SendNav", run_idle_step,
      [](Step & step) {
        step.result.commands.push_back(SendNav{NAV_OP_01, "robot1", "STATION_A"});
      },
      "commands[0] SendNav", std::nullopt, "应产生 SendNav 或 SendStationOp",
      "没有可对应的事件记录（所属订单 ORD-000001）"},
    {"指向不存在的操作的 SendNav", run_idle_step,
      [](Step & step) {
        step.result.commands.push_back(
          SendNav{"ORD-000009-01-NAV_SOURCE", "robot1", "STATION_A"});
      },
      "commands[0] SendNav", std::nullopt, "应产生 SendNav 或 SendStationOp",
      "没有可对应的事件记录（找不到所属订单）"},
    {"StartTimer", run_idle_step,
      [](Step & step) {step.result.commands.push_back(StartTimer{BACKOFF_TIMER_ID, 2, 1});},
      "commands[0] StartTimer", std::nullopt, "应产生 StartTimer",
      "没有可对应的事件记录（所属订单 ORD-000001）"},
  });
}

TEST(CommandsMatchState, CancelTimerPresent_Violation)
{
  // M1 作废定时器靠代次加一，没有一行产生 CancelTimer
  run_command_violation_cases(
  {
    {"不改订单的处理中出现", run_idle_step,
      [](Step & step) {step.result.commands.push_back(CancelTimer{CANCEL_TIMER_ID});},
      "commands[0] CancelTimer", std::nullopt, "M1 不产生 CancelTimer", "出现 CancelTimer"},
    {"T08 中出现", run_cancel_step,
      [](Step & step) {step.result.commands.push_back(CancelTimer{BACKOFF_TIMER_ID});},
      "commands[2] CancelTimer", std::nullopt, "M1 不产生 CancelTimer", "出现 CancelTimer"},
  });
}

TEST(CommandsMatchState, BackoffFireByInputGeneration_ValidReissuesRepeatedHasNoCommand)
{
  // 同一个退避定时器到期两次，只靠输入代次和处理前后的操作区分，不看原因文字
  Orchestrator orchestrator;
  run_t06_step(orchestrator);

  // 有效到期：输入代次等于处理前订单的代次，处理前当前操作为 FAILED，处理后换成新建的 ISSUED
  const Step valid = fire_backoff(orchestrator);
  const TimerFired & valid_input = std::get<TimerFired>(valid.event);
  EXPECT_EQ(valid_input.generation, generation_before(valid));
  EXPECT_EQ(valid.before.orders.at(ORDER_ID).active_op_id, std::string(NAV_OP_01));
  EXPECT_EQ(valid.before.operations.at(NAV_OP_01).status, OperationStatus::FAILED);
  EXPECT_EQ(valid.after.orders.at(ORDER_ID).active_op_id, std::string(NAV_OP_02));
  EXPECT_EQ(valid.before.operations.count(NAV_OP_02), 0u);
  EXPECT_EQ(valid.after.operations.at(NAV_OP_02).status, OperationStatus::ISSUED);
  expect_commands_clean(valid, {"SendNav ORD-000001-02-NAV_SOURCE robot1 STATION_A"});

  // 重复到期（E3）：输入代次是旧的，不产生新操作，也没有命令
  const Step repeated =
    run_step(orchestrator, make_timer(BACKOFF_TIMER_ID, valid_input.generation));
  EXPECT_NE(valid_input.generation, generation_before(repeated));
  EXPECT_EQ(repeated.after.orders.at(ORDER_ID).active_op_id, std::string(NAV_OP_02));
  EXPECT_EQ(repeated.after.operations.size(), repeated.before.operations.size());
  expect_commands_clean(repeated, {});

  // 重复到期补一条重发命令：记录是过期的自环，不产生命令，这条对应不上
  Step with_command = repeated;
  with_command.result.commands.push_back(SendNav{NAV_OP_02, "robot1", "STATION_A"});
  const std::vector<InvariantViolation> violations = check_after_handle(
    with_command.before, with_command.event, with_command.result, with_command.after);
  expect_only_check_fails(
    violations, InvariantCheck::COMMANDS_MATCH_STATE, "commands[0] SendNav", "", std::nullopt,
    1u);
  expect_command_violation(
    violations, "commands[0] SendNav", std::nullopt, "应产生 SendNav 或 SendStationOp",
    "没有可对应的事件记录（所属订单 ORD-000001）");
}

TEST(CommandsMatchState, StaleBackoffFireWhileWaiting_NoCommandExtraViolates)
{
  // 等待重试期间到达旧代次的退避事件（E3）：处理前当前操作仍为 FAILED，和有效到期只差输入代次。
  // 只有代次能区分两者，这里没有命令；补一条重发命令则对应不上
  Orchestrator orchestrator;
  const Step waiting = run_t06_step(orchestrator);
  const int stale_generation = generation_after(waiting) - 1;
  const Step stale = run_step(orchestrator, make_timer(BACKOFF_TIMER_ID, stale_generation));
  EXPECT_EQ(stale.before.operations.at(NAV_OP_01).status, OperationStatus::FAILED);
  EXPECT_EQ(stale.after.orders.at(ORDER_ID).active_op_id, std::string(NAV_OP_01));
  ASSERT_EQ(stale.result.changes.events.size(), 1u);
  EXPECT_EQ(stale.result.changes.events.at(0).to_state, OrderState::TO_SOURCE);
  expect_commands_clean(stale, {});

  Step with_command = stale;
  with_command.result.commands.push_back(SendNav{NAV_OP_01, "robot1", "STATION_A"});
  const std::vector<InvariantViolation> violations = check_after_handle(
    with_command.before, with_command.event, with_command.result, with_command.after);
  expect_only_check_fails(
    violations, InvariantCheck::COMMANDS_MATCH_STATE, "commands[0] SendNav", "", std::nullopt,
    1u);
  expect_command_violation(
    violations, "commands[0] SendNav", std::nullopt, "应产生 SendNav 或 SendStationOp",
    "没有可对应的事件记录（所属订单 ORD-000001）");
}

TEST(CommandsMatchState, OtherOrderCommandInSameHandle_StillChecked)
{
  // 同一次处理中有两张订单的记录：ORD-000001 的 T10（第 1 条）和 ORD-000002 的 T03（第 2 条）。
  // 跳过只作用于无从判断的订单：写错的 ORD-000002 命令照样报出
  const auto break_second_target = [](Step & step) {
      send_nav_at(step, 1).target = "STATION_D";
    };

  // ORD-000001 的成功推进合法：只有新检查项报，且只报 ORD-000002 的命令
  {
    SCOPED_TRACE("成功推进合法");
    Orchestrator orchestrator;
    Step step = run_t10_then_other_order_t03_step(orchestrator);
    expect_commands_clean(
      step, {"SendNav ORD-000001-03-NAV_DEST robot1 STATION_B",
        "SendNav ORD-000002-01-NAV_SOURCE robot2 STATION_A"});
    break_second_target(step);
    const std::vector<InvariantViolation> violations =
      check_after_handle(step.before, step.event, step.result, step.after);
    expect_only_check_fails(
      violations, InvariantCheck::COMMANDS_MATCH_STATE, "commands[1] SendNav", "", 2u, 1u);
    expect_command_violation(
      violations, "commands[1] SendNav", 2u, "target 为 NAV_SOURCE 对应的站点 \"STATION_A\"",
      "target 为 \"STATION_D\"");
  }

  // ORD-000001 的成功推进不成立（新操作不是 ISSUED）：它由 I4 报、命令跳过，
  // ORD-000002 写错的命令仍由新检查项报，新检查项只报这一条
  {
    SCOPED_TRACE("成功推进不成立");
    Orchestrator orchestrator;
    Step step = run_t10_then_other_order_t03_step(orchestrator);
    change_operation_after(
      step, NAV_DEST_OP_03, [](Operation & o) {o.status = OperationStatus::FAILED;});
    break_second_target(step);
    const std::vector<InvariantViolation> violations =
      check_after_handle(step.before, step.event, step.result, step.after);
    expect_exactly_checks_fail(
      violations, {InvariantCheck::I4, InvariantCheck::COMMANDS_MATCH_STATE});
    std::size_t command_violation_count = 0;
    for (const InvariantViolation & violation : violations) {
      if (violation.check == InvariantCheck::COMMANDS_MATCH_STATE) {
        ++command_violation_count;
      }
    }
    EXPECT_EQ(command_violation_count, 1u);
    expect_command_violation(
      violations, "commands[1] SendNav", 2u, "target 为 NAV_SOURCE 对应的站点 \"STATION_A\"",
      "target 为 \"STATION_D\"");
  }
}

// ---------- 检查入口 ----------

TEST(CheckEntry, ProgramErrorOutsideExemption_OneFailure)
{
  HandleResult result;
  result.program_error = true;
  EXPECT_NONFATAL_FAILURE(
    expect_handle_check_passed("测试用的事件", result, {}), "program_error 为 true");
}

TEST(CheckEntry, ViolationsListedInOneFailure)
{
  InvariantViolation first;
  first.check = InvariantCheck::CHANGES_MATCH_MEMORY;
  first.subject = "第一处对象";
  first.expected = "期望一";
  first.actual = "实际一";
  InvariantViolation second;
  second.check = InvariantCheck::CHANGES_COMPLETE;
  second.subject = "第二处对象";
  second.record_number = 2;
  second.expected = "期望二";
  second.actual = "实际二";
  const std::vector<InvariantViolation> violations = {first, second};
  const HandleResult result;

  // 每个 EXPECT_NONFATAL_FAILURE 都要求恰好一条失败：事件和两条违反都在同一条失败信息里
  EXPECT_NONFATAL_FAILURE(
    expect_handle_check_passed("测试用的事件", result, violations), "测试用的事件");
  EXPECT_NONFATAL_FAILURE(
    expect_handle_check_passed("测试用的事件", result, violations),
    "[变更集与内存相同] 第一处对象：期望 期望一；实际 实际一");
  EXPECT_NONFATAL_FAILURE(
    expect_handle_check_passed("测试用的事件", result, violations),
    "[变更集完整] 第二处对象（第 2 条事件记录）：期望 期望二；实际 实际二");
}

TEST(CheckEntry, NoProgramErrorNoViolation_NoFailure)
{
  // 判定函数本身：没有程序错误、没有违反时不发出失败（发出的话本测试会失败）
  expect_handle_check_passed("测试用的事件", HandleResult{}, {});

  // 检查入口：合法的处理不报失败，结果与直接调用 handle 相同
  Orchestrator orchestrator;
  ASSERT_EQ(orchestrator.add_vehicle("robot1"), ResourceResult::OK);
  DeviceOnline online;
  online.device_id = "robot1";
  const HandleResult result = handle_and_check(orchestrator, online);
  EXPECT_FALSE(result.program_error);
  EXPECT_EQ(result.changes.vehicles.count("robot1"), 1u);
}

TEST(CheckEntry, ProgramErrorOrViolation_NotPassed)
{
  EXPECT_TRUE(is_handle_check_passed(HandleResult{}, {}));
  EXPECT_FALSE(is_handle_check_passed(HandleResult{}, {InvariantViolation{}}));
  HandleResult result;
  result.program_error = true;
  EXPECT_FALSE(is_handle_check_passed(result, {}));
}

TEST(CheckEntry, ResultReflectsThisCallOnly)
{
  Orchestrator orchestrator;
  register_scheduling_devices(orchestrator);
  ASSERT_EQ(
    submit_accepted(orchestrator, make_submit("r", "STATION_A", "STATION_B", "c")), ORDER_ID);

  // 改坏状态：检查报出失败，这一次没有通过
  OrchestratorTestAccess::order(orchestrator, ORDER_ID).cargo_location =
    static_cast<CargoLocation>(99);
  CheckedHandle handled;
  EXPECT_NONFATAL_FAILURE(
    handled = handle_with_check(orchestrator, make_online("STATION_A")),
    "[取值合法] 订单 ORD-000001 的 cargo_location");
  EXPECT_FALSE(handled.has_passed);

  // 恢复状态：这一次通过。上面的失败已被拦截，HasFailure() 并不为真；先前真有失败的情形
  // 由 test_scenarios.cpp 的子进程测试覆盖。处理前后的状态就是这次检查用的
  // 处理事件之后重新取订单，不用处理之前取得的引用（09 第 2.6 节）
  OrchestratorTestAccess::order(orchestrator, ORDER_ID).cargo_location = CargoLocation::SOURCE;
  handled = handle_with_check(orchestrator, make_online("robot1"));
  EXPECT_TRUE(handled.has_passed);
  EXPECT_FALSE(handled.before.vehicles.at("robot1").online);
  EXPECT_TRUE(handled.after.vehicles.at("robot1").online);
  EXPECT_EQ(handled.result.changes.vehicles.count("robot1"), 1u);
}

TEST(CheckEntry, CountsOnlyRealChecks)
{
  Orchestrator orchestrator;
  ASSERT_EQ(orchestrator.add_vehicle("robot1"), ResourceResult::OK);
  std::size_t count_before = checked_handle_count();
  handle_with_check(orchestrator, make_online("robot1"));
  EXPECT_EQ(checked_handle_count() - count_before, 1u);
  handle_and_check(orchestrator, make_online("robot1"));
  EXPECT_EQ(checked_handle_count() - count_before, 2u);

  // 豁免入口和单独的判定函数都没有运行检查，不计数
  count_before = checked_handle_count();
  EXPECT_NONFATAL_FAILURE(
    handle_exempt_after_fault_injection(orchestrator, make_online("robot1")), "豁免入口只用于");
  expect_handle_check_passed("测试用的事件", HandleResult{}, {});
  EXPECT_EQ(checked_handle_count() - count_before, 0u);
}

TEST(CheckEntry, ExemptCallWithoutProgramError_Fails)
{
  // 豁免入口用在没有出错的调用上：要求 program_error 为 true，所以测试失败
  Orchestrator orchestrator;
  ASSERT_EQ(orchestrator.add_vehicle("robot1"), ResourceResult::OK);
  DeviceOnline online;
  online.device_id = "robot1";
  EXPECT_NONFATAL_FAILURE(
    handle_exempt_after_fault_injection(orchestrator, online), "豁免入口只用于");
}
