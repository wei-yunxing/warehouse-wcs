// 不变量检查器的测试：逐字段比较的自检、变更集核对（相同、完整），
// 以及检查入口的判定函数和豁免入口。
//
// 负向测试从一次真实、合法的处理出发（处理前后的状态副本和处理结果），只改其中一处，
// 断言违反项正好只有被测的这一项：先确认其余检查项仍然满足，再确认被测项报出违反。
// 每个子情形用新的 Orchestrator。

#include <gtest/gtest.h>
#include <gtest/gtest-spi.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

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

// 一次经过检查入口的处理：处理前的状态副本、处理结果、处理后的状态副本。
struct Step
{
  CoreStateCopy before;
  HandleResult result;
  CoreStateCopy after;
};

Step run_step(Orchestrator & orchestrator, const Event & event)
{
  Step step;
  step.before = copy_core_state(orchestrator);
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
  ASSERT_TRUE(check_after_handle(step.before, step.result, step.after).empty());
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

// 违反项正好只有 target 这一项：先确认其余检查项都没有报违反，再确认 target 报出的违反中
// 有一条的对象含 subject_part。
void expect_only_check_fails(
  const std::vector<InvariantViolation> & violations, InvariantCheck target,
  const std::string & subject_part)
{
  for (const InvariantViolation & violation : violations) {
    if (violation.check != target) {
      ADD_FAILURE() << "其余检查项也报了违反：" << describe_violation(violation);
    }
  }
  bool found = false;
  std::string listing;
  for (const InvariantViolation & violation : violations) {
    listing += "\n" + describe_violation(violation);
    if (violation.check == target && violation.subject.find(subject_part) != std::string::npos) {
      found = true;
    }
  }
  EXPECT_TRUE(found) << "期望 [" << invariant_check_name(target) << "] 报出对象含“" <<
    subject_part << "”的违反，实际全部违反：" << listing;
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
  order.cargo_location = CargoLocation::SOURCE;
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
    {"cargo_location", "另一个值", [](Order & o) {o.cargo_location = CargoLocation::AMR;}},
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
    check_after_handle(nav_success.before, nav_success.result, nav_success.after).empty());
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
      check_after_handle(step.before, changed, step.after), InvariantCheck::CHANGES_MATCH_MEMORY,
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
      check_after_handle(step.before, changed, step.after), InvariantCheck::CHANGES_MATCH_MEMORY,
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
      check_after_handle(step.before, changed, step.after), InvariantCheck::CHANGES_COMPLETE,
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
    ASSERT_TRUE(check_after_handle(step.before, step.result, step.after).empty());
    HandleResult changed = step.result;
    test_case.change(changed.changes);
    expect_only_check_fails(
      check_after_handle(step.before, changed, step.after), InvariantCheck::CHANGES_COMPLETE,
      test_case.subject_part);
  }
}

TEST(ChangeSetCheck, Complete_OperationRemovedFromMemory_Violation)
{
  // 处理后内存里少了一个操作：变更集没有“删除”这种写法，外壳无法把它写进数据库
  Orchestrator orchestrator;
  ASSERT_NO_FATAL_FAILURE(expect_full_dispatch_change_set(run_dispatch_step(orchestrator)));
  DeviceOnline online;
  online.device_id = "robot1";
  const Step step = run_step(orchestrator, online);
  ASSERT_TRUE(check_after_handle(step.before, step.result, step.after).empty());
  ASSERT_TRUE(step.result.changes.operations.empty());

  CoreStateCopy changed_after = step.after;
  ASSERT_EQ(changed_after.operations.erase(NAV_OP_01), 1u);
  expect_only_check_fails(
    check_after_handle(step.before, step.result, changed_after), InvariantCheck::CHANGES_COMPLETE,
    "操作 ORD-000001-01-NAV_SOURCE");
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
  EXPECT_TRUE(check_after_handle(step.before, step.result, step.after).empty());

  // 再手工放进一个没变化的订单和它没变化的持有关系：同样不算错误
  HandleResult with_extra = step.result;
  with_extra.changes.orders.insert_or_assign(ORDER_ID, step.after.orders.at(ORDER_ID));
  with_extra.changes.holdings.insert_or_assign(ORDER_ID, held_resources_of(step.after, ORDER_ID));
  EXPECT_TRUE(check_after_handle(step.before, with_extra, step.after).empty());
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
