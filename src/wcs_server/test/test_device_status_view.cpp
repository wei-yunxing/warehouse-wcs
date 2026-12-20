// DeviceStatus 的取值（05 第 1.3 节；07 第 1 节“对外接口”L1）。
// 正常场景由真实内核走出来；损坏场景只改状态副本，内核本身不变。

#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/device_status_view.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/status_view.hpp"

using wcs::core::CancelRequested;
using wcs::core::CoreStateCopy;
using wcs::core::DeviceOffline;
using wcs::core::DeviceReadyChanged;
using wcs::core::OperationStatus;
using wcs::core::OpType;
using wcs::core::OrderState;
using wcs::core::Station;
using wcs::core::TimerFired;
using wcs::core::VehicleState;
using wcs::server::ActionStatus;
using wcs::server::AmrView;
using wcs::server::DeviceState;
using wcs::server::DeviceStatusView;
using wcs::server::GoalRejected;
using wcs::server::make_amr_view;
using wcs::server::make_device_status_views;
using wcs::server::NavResultReceived;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::StopTrigger;

namespace
{

const char * const CANCEL_TIMER = "cancel-ORD-000001";

using Views = std::map<std::string, DeviceStatusView>;

CoreStateCopy copy_of(const Bench & bench)
{
  return wcs::core::copy_core_state(bench.orchestrator);
}

/// 按设备编号整理，方便逐台查看。顺序由 SeveralDevices_VehiclesThenStationsById 单独核对。
Views view_by_id(const CoreStateCopy & state, const std::map<std::string, Station> & stations)
{
  Views views;
  for (const DeviceStatusView & view : make_device_status_views(state, stations)) {
    views[view.device_id] = view;
  }
  return views;
}

Views view_all(const Bench & bench)
{
  return view_by_id(copy_of(bench), bench.orchestrator.resources().stations());
}

/// 取消订单 1，再让取消超时到期：robot1 因原导航被隔离（T24、V03）。
void quarantine_robot1(Bench & bench)
{
  bench.processor.handle_request(CancelRequested{ORDER_1});
  bench.processor.handle_fact(TimerFired{CANCEL_TIMER, 2});
}

/// 订单 1 正在取货站装货，装货目标已发出。
void start_loading(Bench & bench)
{
  accept_order(bench);
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
}

/// 记录完好，状态和当前操作号与期望相同。
void expect_intact(
  const DeviceStatusView & view, DeviceState state, const std::string & current_op_id)
{
  SCOPED_TRACE(view.device_id);
  EXPECT_EQ(view.state, state);
  EXPECT_EQ(view.current_op_id, current_op_id);
  EXPECT_EQ(view.unavailable_fields, (Lines{}));
  EXPECT_EQ(view.damages, (Lines{}));
}

/// 一种损坏：怎样改副本，这台设备应当列出哪些字段，说明文字是什么。
struct Broken
{
  std::string name;
  std::string device_id;
  std::function<void(CoreStateCopy &)> damage;
  Lines unavailable;
  Lines texts;
};

/// 列入的字段为 0 或空，没有列入的字段和在线、就绪照常给出。
void expect_broken(const Broken & broken, const CoreStateCopy & intact, const Bench & bench)
{
  SCOPED_TRACE(broken.name);
  const std::map<std::string, Station> & stations = bench.orchestrator.resources().stations();
  const DeviceStatusView whole = view_by_id(intact, stations).at(broken.device_id);
  CoreStateCopy state = intact;
  broken.damage(state);

  const DeviceStatusView view = view_by_id(state, stations).at(broken.device_id);

  EXPECT_EQ(view.unavailable_fields, broken.unavailable);
  EXPECT_EQ(view.damages, broken.texts);
  EXPECT_EQ(view.is_online, whole.is_online);
  EXPECT_EQ(view.is_ready, whole.is_ready);
  for (const std::string & field : broken.unavailable) {
    if (field == "state") {
      EXPECT_EQ(view.state, DeviceState::NONE);
    } else {
      EXPECT_EQ(view.current_op_id, "");
    }
  }
  if (broken.unavailable == Lines{"current_op_id"}) {
    EXPECT_EQ(view.state, whole.state);
  }
}

}  // namespace

TEST(DeviceStatusView, StateValues_MatchInterface)
{
  EXPECT_EQ(static_cast<int>(DeviceState::NONE), 0);
  EXPECT_EQ(static_cast<int>(DeviceState::READY), 1);
  EXPECT_EQ(static_cast<int>(DeviceState::BUSY), 2);
  EXPECT_EQ(static_cast<int>(DeviceState::ERROR), 3);
  EXPECT_EQ(static_cast<int>(DeviceState::OFFLINE), 4);
}

TEST(DeviceStatusView, EachFlagCombination_FirstMatchingState)
{
  // 三种车辆状态和两种工作站状态各取自真实场景，再套上在线、就绪的全部组合。
  struct Row
  {
    bool is_online;
    bool is_ready;
    DeviceState idle;         // 没有持有者，也不在隔离中
    DeviceState held;         // 被活动订单持有
    DeviceState quarantined;  // 车辆在隔离中
  };
  const std::vector<Row> rows = {
    {true, true, DeviceState::READY, DeviceState::BUSY, DeviceState::ERROR},
    {true, false, DeviceState::BUSY, DeviceState::BUSY, DeviceState::ERROR},
    {false, true, DeviceState::OFFLINE, DeviceState::OFFLINE, DeviceState::OFFLINE},
    {false, false, DeviceState::OFFLINE, DeviceState::OFFLINE, DeviceState::OFFLINE}};
  Bench held_bench;
  accept_order(held_bench);  // 订单 1 持有 robot1、station_1、station_2
  Bench quarantined_bench;
  accept_order(quarantined_bench);
  quarantine_robot1(quarantined_bench);

  for (const Row & row : rows) {
    SCOPED_TRACE(std::to_string(row.is_online) + std::to_string(row.is_ready));
    CoreStateCopy held = copy_of(held_bench);
    CoreStateCopy quarantined = copy_of(quarantined_bench);
    for (CoreStateCopy * state : {&held, &quarantined}) {
      for (auto & entry : state->vehicles) {
        entry.second.online = row.is_online;
        entry.second.ready = row.is_ready;
      }
    }
    std::map<std::string, Station> stations = held_bench.orchestrator.resources().stations();
    for (auto & entry : stations) {
      entry.second.online = row.is_online;
      entry.second.ready = row.is_ready;
    }

    const Views views = view_by_id(held, stations);
    EXPECT_EQ(views.at("robot2").state, row.idle);
    EXPECT_EQ(views.at("station_3").state, row.idle);
    EXPECT_EQ(views.at("robot1").state, row.held);
    EXPECT_EQ(views.at("station_1").state, row.held);
    EXPECT_EQ(view_by_id(quarantined, stations).at("robot1").state, row.quarantined);
    // 标志原样给出，“离线且就绪”也能看出。
    for (const auto & [device_id, view] : views) {
      EXPECT_EQ(view.is_online, row.is_online) << device_id;
      EXPECT_EQ(view.is_ready, row.is_ready) << device_id;
      EXPECT_EQ(view.unavailable_fields, (Lines{})) << device_id;
    }
  }
}

TEST(DeviceStatusView, SeveralDevices_VehiclesThenStationsById)
{
  Bench bench;
  Lines lines;
  for (const DeviceStatusView & view : make_device_status_views(
      copy_of(bench), bench.orchestrator.resources().stations()))
  {
    lines.push_back(view.device_id + " " + view.protocol);
  }
  EXPECT_EQ(
    lines,
    (Lines{"robot1 nav2", "robot2 nav2", "station_1 ros2_action", "station_2 ros2_action",
      "station_3 ros2_action", "station_4 ros2_action"}));
}

TEST(DeviceStatusView, Loading_VehicleOpEmptyStationOpShown)
{
  Bench bench;
  accept_order(bench);
  const Views moving = view_all(bench);
  expect_intact(moving.at("robot1"), DeviceState::BUSY, NAV_1);
  expect_intact(moving.at("station_1"), DeviceState::BUSY, "");
  expect_intact(moving.at("robot2"), DeviceState::READY, "");

  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});

  const Views loading = view_all(bench);
  expect_intact(loading.at("robot1"), DeviceState::BUSY, "");
  expect_intact(loading.at("station_1"), DeviceState::BUSY, LOAD_1);
  expect_intact(loading.at("station_2"), DeviceState::BUSY, "");
  expect_intact(loading.at("station_3"), DeviceState::READY, "");
}

TEST(DeviceStatusView, WaitingRetry_OpEmpty)
{
  Bench bench;
  start_order(bench);
  bench.processor.handle_fact(GoalRejected{NAV_1});  // T06：原导航已离开 ISSUED，等待退避

  expect_intact(view_all(bench).at("robot1"), DeviceState::BUSY, "");
}

TEST(DeviceStatusView, ReassignedAfterQuarantine_OnlyNewNavShown)
{
  // 只有 robot1 可用，订单 2 排队等它。
  Bench bench;
  accept_order(bench);
  bench.processor.handle_fact(DeviceOffline{"robot2"});
  submit(bench, 2);
  quarantine_robot1(bench);
  expect_intact(view_all(bench).at("robot1"), DeviceState::ERROR, NAV_1);
  ASSERT_EQ(order_state(bench, ORDER_2), OrderState::QUEUED);

  // 旧导航的终结结果解除隔离（V04），同一次处理中 robot1 分配给订单 2（T03）。
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::CANCELED});

  ASSERT_EQ(order_state(bench, ORDER_2), OrderState::TO_SOURCE);
  const Views views = view_all(bench);
  expect_intact(views.at("robot1"), DeviceState::BUSY, NAV_2);
  expect_intact(views.at("robot2"), DeviceState::OFFLINE, "");
}

TEST(DeviceStatusView, QuarantinedNavEnded_OpEmpty)
{
  // M2 的内核中，导航离开 ISSUED 的同时就解除隔离，所以这个组合只能改副本得到。
  Bench bench;
  accept_order(bench);
  quarantine_robot1(bench);
  CoreStateCopy state = copy_of(bench);
  state.operations.at(NAV_1).status = OperationStatus::UNDETERMINED;

  const Views views = view_by_id(state, bench.orchestrator.resources().stations());

  expect_intact(views.at("robot1"), DeviceState::ERROR, "");
}

TEST(DeviceStatusView, EachBrokenLink_FieldUnavailable)
{
  const Lines op_only = {"current_op_id"};
  const Lines state_only = {"state"};
  const Lines both = {"state", "current_op_id"};

  // 隔离的车（没有持有者）：只列 current_op_id。
  Bench quarantined;
  accept_order(quarantined);
  quarantine_robot1(quarantined);
  const std::string prefix = "车辆 robot1 的隔离操作“ORD-000001-01-NAV_SOURCE”";
  const std::vector<Broken> quarantine_cases = {
    {"没有隔离操作号", "robot1",
      [](CoreStateCopy & state) {state.vehicles.at("robot1").quarantine_op_id = std::nullopt;},
      op_only, {"隔离的车辆 robot1 没有隔离操作号"}},
    {"隔离操作不存在", "robot1",
      [](CoreStateCopy & state) {state.operations.erase(NAV_1);},
      op_only, {prefix + "在操作表中不存在"}},
    {"隔离操作不是导航", "robot1",
      [](CoreStateCopy & state) {state.operations.at(NAV_1).op_type = OpType::LOAD;},
      op_only, {prefix + "不是导航，操作类型的取值为 1"}},
    {"隔离操作的订单不存在", "robot1",
      [](CoreStateCopy & state) {state.orders.erase(ORDER_1);},
      op_only, {prefix + "所属的订单“ORD-000001”不存在"}},
    {"隔离操作指向别的车", "robot1",
      [](CoreStateCopy & state) {state.operations.at(NAV_1).device_id = "robot2";},
      op_only, {prefix + "的执行设备是“robot2”"}},
    {"隔离的车有持有者，关联完好", "robot1",
      [](CoreStateCopy & state) {
        state.amr_owners["robot1"] = ORDER_1;
        state.orders.at(ORDER_1).state = OrderState::TO_SOURCE;
      }, state_only, {"车辆 robot1 在隔离中，却有持有者“ORD-000001”"}},
    {"隔离的车有持有者，订单已结束", "robot1",
      [](CoreStateCopy & state) {state.amr_owners["robot1"] = ORDER_1;},
      both, {"车辆 robot1 在隔离中，却有持有者“ORD-000001”",
        "设备 robot1 的持有者订单“ORD-000001”已经结束"}}};
  for (const Broken & broken : quarantine_cases) {
    expect_broken(broken, copy_of(quarantined), quarantined);
  }

  // 有持有者的设备，以及车辆状态与持有、隔离关系矛盾。
  Bench loading;
  start_loading(loading);
  submit(loading, 2);  // 订单 2 的导航操作，供“属于别的订单”使用
  std::vector<Broken> owner_cases = {
    {"可用的车有持有者", "robot1",
      [](CoreStateCopy & state) {state.vehicles.at("robot1").state = VehicleState::AVAILABLE;},
      state_only, {"车辆 robot1 可用，却有持有者“ORD-000001”"}},
    {"已分配的车没有持有者", "robot1",
      [](CoreStateCopy & state) {state.amr_owners.erase("robot1");},
      state_only, {"车辆 robot1 已分配，却没有持有者"}},
    {"没有隔离的车留有隔离操作号", "robot1",
      [](CoreStateCopy & state) {state.vehicles.at("robot1").quarantine_op_id = NAV_1;},
      state_only,
      {"车辆 robot1 不在隔离中，却留有隔离操作号“ORD-000001-01-NAV_SOURCE”"}}};
  // 同一张订单持有的车辆和工作站，判据相同。
  for (const std::string & device_id : {std::string("robot1"), std::string("station_1")}) {
    const std::string owner_text = "设备 " + device_id + " 的持有者订单“ORD-000001”";
    const std::string op_text = "订单 ORD-000001 的当前操作“";
    const std::vector<Broken> shared = {
      {"持有者订单不存在", device_id,
        [](CoreStateCopy & state) {state.orders.erase(ORDER_1);},
        both, {owner_text + "不存在"}},
      {"持有者订单已结束", device_id,
        [](CoreStateCopy & state) {state.orders.at(ORDER_1).state = OrderState::COMPLETED;},
        both, {owner_text + "已经结束"}},
      {"没有当前操作号", device_id,
        [](CoreStateCopy & state) {state.orders.at(ORDER_1).active_op_id = std::nullopt;},
        op_only, {owner_text + "没有当前操作号"}},
      {"当前操作不存在", device_id,
        [](CoreStateCopy & state) {state.operations.erase(LOAD_1);},
        op_only, {op_text + "ORD-000001-02-LOAD”在操作表中不存在"}},
      {"当前操作属于别的订单", device_id,
        [](CoreStateCopy & state) {state.orders.at(ORDER_1).active_op_id = NAV_2;},
        op_only, {op_text + "ORD-000002-01-NAV_SOURCE”属于订单“ORD-000002”"}}};
    owner_cases.insert(owner_cases.end(), shared.begin(), shared.end());
  }
  for (const Broken & broken : owner_cases) {
    expect_broken(broken, copy_of(loading), loading);
  }

  // 只影响有关的设备。
  CoreStateCopy state = copy_of(loading);
  state.orders.at(ORDER_1).active_op_id = std::nullopt;
  const Views views = view_by_id(state, loading.orchestrator.resources().stations());
  expect_intact(views.at("robot2"), DeviceState::BUSY, NAV_2);
  expect_intact(views.at("station_3"), DeviceState::BUSY, "");
}

TEST(DeviceStatusView, SeveralBroken_DefinitionOrderAndPlaceholders)
{
  // 状态矛盾和当前操作损坏是两处不同的问题：两个字段按定义顺序列出，说明各一条。
  Bench bench;
  start_loading(bench);
  CoreStateCopy state = copy_of(bench);
  state.vehicles.at("robot1").state = VehicleState::AVAILABLE;
  state.operations.erase(LOAD_1);

  const DeviceStatusView view =
    view_by_id(state, bench.orchestrator.resources().stations()).at("robot1");

  EXPECT_EQ(view.unavailable_fields, (Lines{"state", "current_op_id"}));
  EXPECT_EQ(view.state, DeviceState::NONE);
  EXPECT_EQ(view.current_op_id, "");
  EXPECT_EQ(view.device_id, "robot1");
  EXPECT_EQ(view.protocol, "nav2");
  EXPECT_TRUE(view.is_online);
  EXPECT_TRUE(view.is_ready);
  EXPECT_EQ(
    view.damages,
    (Lines{"车辆 robot1 可用，却有持有者“ORD-000001”",
      "订单 ORD-000001 的当前操作“ORD-000001-02-LOAD”在操作表中不存在"}));
}

TEST(StatusView, BrokenDeviceEveryRound_ReportedOnce)
{
  // 同一处损坏影响订单 1 持有的三台设备，而且每轮都会再发现一次。
  Bench bench;
  start_loading(bench);
  CoreStateCopy state = copy_of(bench);
  state.operations.erase(LOAD_1);
  Lines damages;
  for (const auto & [device_id, view] :
    view_by_id(state, bench.orchestrator.resources().stations()))
  {
    damages.insert(damages.end(), view.damages.begin(), view.damages.end());
  }
  ASSERT_EQ(damages.size(), 3u);

  const ProcessingReport first = bench.processor.report_problems(
    StopTrigger::BROKEN_ASSOCIATION, "发布设备状态", "核实字段", damages);
  EXPECT_EQ(first.outcome, ProcessingOutcome::STOPPED);
  EXPECT_EQ(
    bench.stop_state.first_cause()->reason,
    "订单 ORD-000001 的当前操作“ORD-000001-02-LOAD”在操作表中不存在");

  const ProcessingReport again = bench.processor.report_problems(
    StopTrigger::BROKEN_ASSOCIATION, "发布设备状态", "核实字段", damages);
  EXPECT_EQ(again.outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_TRUE(again.shell_alarms.empty());
  EXPECT_TRUE(again.logs.empty());
}

TEST(StatusView, Stopped_OnlineReadyFrozen)
{
  Bench bench;
  accept_order(bench);
  stop_system(bench);
  // 停止之后轮询看到的变化，只记在外壳的设备状态记录中。
  bench.processor.handle_fact(DeviceOffline{"robot1"});
  bench.processor.handle_fact(DeviceOffline{"station_1"});
  bench.processor.handle_fact(DeviceReadyChanged{"robot2", false});
  ASSERT_EQ(bench.observations.find("robot1").value().is_online, false);
  ASSERT_EQ(bench.observations.find("station_1").value().is_online, false);
  ASSERT_EQ(bench.observations.find("robot2").value().is_ready, false);

  const Views views = view_all(bench);
  expect_intact(views.at("robot1"), DeviceState::BUSY, NAV_1);
  expect_intact(views.at("station_1"), DeviceState::BUSY, "");
  expect_intact(views.at("robot2"), DeviceState::READY, "");
  for (const std::string & device_id : {std::string("robot1"), std::string("station_1"),
      std::string("robot2")})
  {
    EXPECT_TRUE(views.at(device_id).is_online) << device_id;
    EXPECT_TRUE(views.at(device_id).is_ready) << device_id;
  }

  for (const std::string & amr_id : {std::string("robot1"), std::string("robot2")}) {
    const AmrView amr = make_amr_view(copy_of(bench), bench.records, amr_id);
    EXPECT_TRUE(amr.is_online) << amr_id;
    EXPECT_TRUE(amr.is_ready) << amr_id;
  }
}
