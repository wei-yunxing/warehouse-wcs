// 整批预检的测试（04 第 4.5 节“重复命令”、第 4.6 节“处理路径”）。

#include <gtest/gtest.h>

#include <cstddef>
#include <functional>
#include <string>
#include <variant>
#include <vector>

#include "fake_ports.hpp"
#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/preflight.hpp"

using wcs::core::CancelNav;
using wcs::core::CancelTimer;
using wcs::core::Command;
using wcs::core::CoreStateCopy;
using wcs::core::Operation;
using wcs::core::OpType;
using wcs::core::Order;
using wcs::core::RaiseAlarm;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::core::StartTimer;
using wcs::server::BusinessTimers;
using wcs::server::FactQueue;
using wcs::server::NavGoal;
using wcs::server::OperationRecords;
using wcs::server::PreflightContext;
using wcs::server::PreflightFailure;
using wcs::server::ResolvedCommand;
using wcs::server::ResolvedNav;
using wcs::server::ResolvedStationOp;
using wcs::server::StationGoal;
using wcs::server::check_batch;

namespace
{

// 订单号故意与操作号的前缀不同：从操作号中切出订单号的写法会得到 ORD-000001。
const char * const ORDER_ID = "ORD-000777";
const char * const NAV_OP = "ORD-000001-01-NAV_SOURCE";
const char * const LOAD_OP = "ORD-000001-02-LOAD";
const char * const SENT_NAV_OP = "ORD-000001-03-NAV_DEST";
const char * const TIMER_ID = "backoff-ORD-000001";

using BatchResult = std::variant<std::vector<ResolvedCommand>, PreflightFailure>;

/// 一次预检用到的全部资料。默认内容能让 nav_command 和 load_command 通过，
/// 每个失败用例只改坏其中一处。
struct Bench
{
  CoreStateCopy state;
  FactQueue queue;
  PortScript script;
  FakeTimers timer_port{script};
  BusinessTimers timers{queue, timer_port};
  FakeAmrDriver amr_driver{script};
  FakeStationDriver station_driver{script};
  OperationRecords records;
  std::string run_id = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

  SendNav nav{NAV_OP, "robot1", "station_1"};
  SendStationOp load{LOAD_OP, "station_1", "robot1", OpType::LOAD, "cargo_1"};
};

void add_operation(
  CoreStateCopy & state, const std::string & op_id, const std::string & device_id, OpType op_type)
{
  Operation operation;
  operation.op_id = op_id;
  operation.order_id = ORDER_ID;
  operation.device_id = device_id;
  operation.op_type = op_type;
  state.operations[op_id] = operation;
}

void fill(Bench & bench)
{
  Order order;
  order.order_id = ORDER_ID;
  bench.state.orders[ORDER_ID] = order;
  add_operation(bench.state, NAV_OP, "robot1", OpType::NAV_SOURCE);
  add_operation(bench.state, LOAD_OP, "station_1", OpType::LOAD);
  add_operation(bench.state, SENT_NAV_OP, "robot1", OpType::NAV_DEST);
  bench.records.register_operation(bench.state.operations.at(SENT_NAV_OP));
}

BatchResult run_check(Bench & bench, const std::vector<Command> & commands)
{
  const PreflightContext context{
    bench.state, bench.records, bench.timers, bench.amr_driver, bench.station_driver,
    bench.run_id};
  return check_batch(commands, context);
}

/// 预检应当在第 index 条命令处失败，原因含 reason_part，并且没有留下任何痕迹。
void expect_failure(
  Bench & bench, const std::vector<Command> & commands, std::size_t index,
  const std::string & reason_part)
{
  SCOPED_TRACE(reason_part);
  const BatchResult result = run_check(bench, commands);
  ASSERT_TRUE(std::holds_alternative<PreflightFailure>(result));
  const PreflightFailure failure = std::get<PreflightFailure>(result);
  EXPECT_EQ(failure.command_index, index);
  EXPECT_NE(failure.reason.find(reason_part), std::string::npos) << failure.reason;
  EXPECT_FALSE(bench.records.find(NAV_OP).has_value());
  EXPECT_FALSE(bench.records.find(LOAD_OP).has_value());
  EXPECT_TRUE(bench.script.calls.empty());
  EXPECT_TRUE(bench.queue.is_empty());
}

}  // namespace

TEST(Preflight, ValidBatch_ResolvedInOrder)
{
  Bench bench;
  fill(bench);

  const BatchResult result = run_check(
    bench, {RaiseAlarm{"", ""}, bench.nav, bench.load, CancelNav{SENT_NAV_OP},
      StartTimer{TIMER_ID, 0, 0}, CancelTimer{TIMER_ID}});

  ASSERT_TRUE(std::holds_alternative<std::vector<ResolvedCommand>>(result));
  const auto & batch = std::get<std::vector<ResolvedCommand>>(result);
  ASSERT_EQ(batch.size(), 6u);
  EXPECT_TRUE(std::holds_alternative<RaiseAlarm>(batch.at(0)));
  const NavGoal nav = std::get<ResolvedNav>(batch.at(1)).goal;
  EXPECT_EQ(nav.op_id, NAV_OP);
  EXPECT_EQ(nav.order_id, ORDER_ID);
  EXPECT_EQ(nav.amr_id, "robot1");
  EXPECT_EQ(nav.target, "station_1");
  EXPECT_EQ(std::get<ResolvedNav>(batch.at(1)).operation.op_type, OpType::NAV_SOURCE);
  EXPECT_EQ(std::get<CancelNav>(batch.at(3)).op_id, SENT_NAV_OP);
  EXPECT_EQ(std::get<StartTimer>(batch.at(4)).timer_id, TIMER_ID);
  EXPECT_EQ(std::get<CancelTimer>(batch.at(5)).timer_id, TIMER_ID);
  // 预检只读：通过了也不登记、不发送。
  EXPECT_FALSE(bench.records.find(NAV_OP).has_value());
  EXPECT_TRUE(bench.script.calls.empty());
}

TEST(Preflight, StationGoal_HasOrderAndRunId)
{
  Bench bench;
  fill(bench);

  const BatchResult result = run_check(bench, {bench.load});

  ASSERT_TRUE(std::holds_alternative<std::vector<ResolvedCommand>>(result));
  const ResolvedCommand first = std::get<std::vector<ResolvedCommand>>(result).at(0);
  const StationGoal goal = std::get<ResolvedStationOp>(first).goal;
  EXPECT_EQ(goal.op_id, LOAD_OP);
  EXPECT_EQ(goal.order_id, ORDER_ID);
  EXPECT_EQ(goal.run_id, "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b");
  EXPECT_EQ(goal.station_id, "station_1");
  EXPECT_EQ(goal.amr_id, "robot1");
  EXPECT_EQ(goal.op_type, OpType::LOAD);
  EXPECT_EQ(goal.cargo_id, "cargo_1");
  EXPECT_EQ(std::get<ResolvedStationOp>(first).operation.order_id, ORDER_ID);
}

TEST(Preflight, EachMissingAssociation_Rejected)
{
  struct Sample
  {
    std::string reason_part;
    std::function<void(Bench &)> damage;
  };
  const std::vector<Sample> nav_samples = {
    {"操作号为空", [](Bench & s) {s.nav.op_id = "";}},
    {"内核中没有操作", [](Bench & s) {s.state.operations.erase(NAV_OP);}},
    {"所属的订单", [](Bench & s) {s.state.orders.clear();}},
    {"所属的订单“”", [](Bench & s) {
        s.state.operations.at(NAV_OP).order_id = "";
        s.state.orders[""] = Order{};
      }},
    {"不是导航", [](Bench & s) {s.state.operations.at(NAV_OP).op_type = OpType::LOAD;}},
    {"设备是“robot1”", [](Bench & s) {s.nav.amr_id = "robot2";}},
    {"车辆或目标为空", [](Bench & s) {s.nav.target = "";}},
    {"车辆或目标为空", [](Bench & s) {
        s.nav.amr_id = "";
        s.state.operations.at(NAV_OP).device_id = "";
      }},
    {"不认识车辆", [](Bench & s) {s.script.devices.erase("robot1");}}};
  for (const Sample & sample : nav_samples) {
    Bench bench;
    fill(bench);
    sample.damage(bench);
    expect_failure(bench, {bench.nav}, 0, sample.reason_part);
  }

  const std::vector<Sample> load_samples = {
    {"操作号为空", [](Bench & s) {s.load.op_id = "";}},
    {"内核中没有操作", [](Bench & s) {s.state.operations.erase(LOAD_OP);}},
    {"所属的订单", [](Bench & s) {s.state.orders.clear();}},
    {"类型不是装货或卸货", [](Bench & s) {s.load.op_type = OpType::UNLOAD;}},
    {"类型不是装货或卸货", [](Bench & s) {
        s.load.op_type = OpType::NAV_SOURCE;
        s.state.operations.at(LOAD_OP).op_type = OpType::NAV_SOURCE;
      }},
    {"设备是“station_1”", [](Bench & s) {s.load.station_id = "station_2";}},
    {"工作站、车辆或货物为空", [](Bench & s) {
        s.load.station_id = "";
        s.state.operations.at(LOAD_OP).device_id = "";
      }},
    {"工作站、车辆或货物为空", [](Bench & s) {s.load.amr_id = "";}},
    {"工作站、车辆或货物为空", [](Bench & s) {s.load.cargo_id = "";}},
    {"不认识工作站", [](Bench & s) {s.script.devices.erase("station_1");}}};
  for (const Sample & sample : load_samples) {
    Bench bench;
    fill(bench);
    sample.damage(bench);
    expect_failure(bench, {bench.load}, 0, sample.reason_part);
  }
}

TEST(Preflight, BadRunId_StationGoalRejected)
{
  for (const std::string & run_id : std::vector<std::string>{
    "", "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6", "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b0",
    "3F9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b", "3g9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",
    "3f9c0a1e7b2d4c6f 8a0b1c2d3e4f5a6"})
  {
    Bench bench;
    fill(bench);
    bench.run_id = run_id;
    expect_failure(bench, {bench.load}, 0, "运行编号");
  }
}

TEST(Preflight, RepeatedGoal_Rejected)
{
  // 同一批内出现两次。
  Bench in_batch;
  fill(in_batch);
  expect_failure(in_batch, {in_batch.nav, in_batch.nav}, 1, "目标命令重复");

  // 以前登记过，哪怕从来没有发出。
  Bench sent_before;
  fill(sent_before);
  expect_failure(
    sent_before, {sent_before.nav, SendNav{SENT_NAV_OP, "robot1", "station_2"}}, 1,
    "目标命令重复");
  EXPECT_EQ(sent_before.records.find(SENT_NAV_OP).value().order_id, ORDER_ID);
}

TEST(Preflight, BadCancelNav_Rejected)
{
  Bench bench;
  fill(bench);
  expect_failure(bench, {CancelNav{""}}, 0, "不存在，或不是导航");
  expect_failure(bench, {CancelNav{"ORD-000009-01-NAV_SOURCE"}}, 0, "不存在，或不是导航");
  expect_failure(bench, {CancelNav{LOAD_OP}}, 0, "不存在，或不是导航");
  // 内核中有，外壳没有登记过。
  expect_failure(bench, {CancelNav{NAV_OP}}, 0, "外壳没有要取消的操作");
}

TEST(Preflight, BadTimerCommand_Rejected)
{
  Bench bench;
  fill(bench);
  expect_failure(bench, {StartTimer{"", 5, 1}}, 0, "编号为空，或时长、代次为负");
  expect_failure(bench, {StartTimer{TIMER_ID, -1, 1}}, 0, "编号为空，或时长、代次为负");
  expect_failure(bench, {StartTimer{TIMER_ID, 5, -1}}, 0, "编号为空，或时长、代次为负");
  expect_failure(bench, {CancelTimer{""}}, 0, "编号为空");
  expect_failure(
    bench, {StartTimer{TIMER_ID, 5, 1}, StartTimer{TIMER_ID, 7, 2}, StartTimer{TIMER_ID, 9, 1}},
    2, "重复启动");

  bench.timers.start(StartTimer{TIMER_ID, 5, 3});
  bench.script.calls.clear();
  expect_failure(bench, {StartTimer{TIMER_ID, 5, 3}}, 0, "重复启动");
}

TEST(Preflight, SeveralFailures_FirstReported)
{
  Bench bench;
  fill(bench);
  expect_failure(bench, {bench.nav, CancelTimer{""}, CancelNav{""}}, 1, "编号为空");
}

TEST(Preflight, OnlyRepeatedGoal_FlaggedAsDuplicate)
{
  Bench in_batch;
  fill(in_batch);
  Bench registered;
  fill(registered);
  Bench other;
  fill(other);

  const BatchResult first = run_check(in_batch, {in_batch.nav, in_batch.nav});
  const BatchResult second =
    run_check(registered, {SendNav{SENT_NAV_OP, "robot1", "station_2"}});
  const BatchResult third = run_check(other, {other.nav, CancelTimer{""}});

  EXPECT_TRUE(std::get<PreflightFailure>(first).is_duplicate_goal);
  EXPECT_TRUE(std::get<PreflightFailure>(second).is_duplicate_goal);
  EXPECT_FALSE(std::get<PreflightFailure>(third).is_duplicate_goal);
}
