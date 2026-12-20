// GetOrder、GetAmr 的取值，以及发现记录损坏后停止受理（05 第 1.3 节；07 第 1 节“对外接口”L1）。
// 正常场景由真实内核走出来；损坏场景只改状态副本，内核本身不变。

#include <gtest/gtest.h>

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/status_view.hpp"

using wcs::core::CancelRequested;
using wcs::core::CargoLocation;
using wcs::core::CoreStateCopy;
using wcs::core::Operation;
using wcs::core::OpType;
using wcs::core::OrderState;
using wcs::core::TimerFired;
using wcs::server::ActionStatus;
using wcs::server::AmrView;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::make_amr_view;
using wcs::server::make_order_view;
using wcs::server::make_unreadable_amr_view;
using wcs::server::make_unreadable_order_view;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecords;
using wcs::server::OrderEventStream;
using wcs::server::OrderView;
using wcs::server::ProcessingOutcome;
using wcs::server::ProcessingReport;
using wcs::server::SendCall;
using wcs::server::ServerCheck;
using wcs::server::StationResultReceived;
using wcs::server::StopTrigger;

namespace
{

const char * const CANCEL_TIMER = "cancel-ORD-000001";

CoreStateCopy copy_of(const Bench & bench)
{
  return wcs::core::copy_core_state(bench.orchestrator);
}

OrderView view_order(const Bench & bench, const std::string & order_id)
{
  return make_order_view(copy_of(bench), order_id);
}

AmrView view_robot1(const Bench & bench)
{
  return make_amr_view(copy_of(bench), bench.records, "robot1");
}

/// 取消订单 1，再让取消超时到期：robot1 因原导航被隔离（T24、V03）。
void quarantine_robot1(Bench & bench)
{
  bench.processor.handle_request(CancelRequested{ORDER_1});
  bench.processor.handle_fact(TimerFired{CANCEL_TIMER, 2});
}

/// 订单 1 到达取货站，开始装货，然后工作站报告 FAULT，转人工核验（T13）。
void enter_reconciliation(Bench & bench)
{
  accept_order(bench);
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  bench.processor.handle_fact(GoalAccepted{LOAD_1});
  bench.processor.handle_fact(
    StationResultReceived{LOAD_1, ActionStatus::SUCCEEDED, true, 3, "夹爪卡住"});
}

/// 记录完好、值都能给出的应答。
void expect_intact(const std::vector<std::string> & unavailable, const Lines & damages)
{
  EXPECT_EQ(unavailable, (Lines{}));
  EXPECT_EQ(damages, (Lines{}));
}

/// 一种损坏：怎样改副本，应当列出哪些字段，说明文字是什么。
struct Broken
{
  std::string name;
  std::function<void(CoreStateCopy &)> damage;
  Lines unavailable;
  Lines texts;
};

}  // namespace

// ---------- GetOrder ----------

TEST(OrderView, NotFound_AllEmpty)
{
  Bench bench;
  start_order(bench);
  for (const std::string & order_id : {std::string(), std::string("ORD-000009")}) {
    const OrderView view = view_order(bench, order_id);
    EXPECT_FALSE(view.is_found) << order_id;
    EXPECT_EQ(
      view.state + view.amr_id + view.active_op_id + view.cargo_location + view.last_error, "");
    expect_intact(view.unavailable_fields, view.damages);
  }
}

TEST(OrderView, NeverAssigned_EmptyButAvailable)
{
  Bench bench;  // 设备都没有上线，订单一直排队
  submit(bench, 1);
  const OrderView queued = view_order(bench, ORDER_1);
  EXPECT_TRUE(queued.is_found);
  EXPECT_EQ(queued.state, "QUEUED");
  EXPECT_EQ(queued.amr_id, "");
  EXPECT_EQ(queued.active_op_id, "");
  EXPECT_EQ(queued.cargo_location, "SOURCE");
  EXPECT_EQ(queued.last_error, "");
  expect_intact(queued.unavailable_fields, queued.damages);

  // 从未分配就取消：仍没有当前操作号，这是合法的空值。
  bench.processor.handle_request(CancelRequested{ORDER_1});
  const OrderView canceled = view_order(bench, ORDER_1);
  EXPECT_EQ(canceled.state, "CANCELED");
  EXPECT_EQ(canceled.active_op_id, "");
  expect_intact(canceled.unavailable_fields, canceled.damages);
}

TEST(OrderView, Ended_KeepsHistoricalOp)
{
  Bench bench;
  accept_order(bench);
  const OrderView running = view_order(bench, ORDER_1);
  EXPECT_EQ(running.state, "TO_SOURCE");
  EXPECT_EQ(running.amr_id, "robot1");
  EXPECT_EQ(running.active_op_id, NAV_1);

  quarantine_robot1(bench);

  const OrderView ended = view_order(bench, ORDER_1);
  EXPECT_EQ(ended.state, "CANCELED");
  EXPECT_EQ(ended.active_op_id, NAV_1);
  // 订单记录中仍保留历史车辆号，对外取持有表，所以为空。
  ASSERT_EQ(bench.orchestrator.find_order(ORDER_1).value().amr_id, "robot1");
  EXPECT_EQ(ended.amr_id, "");
  EXPECT_EQ(
    ended.last_error, bench.orchestrator.find_order(ORDER_1).value().last_error.value());
  EXPECT_NE(ended.last_error, "");
  expect_intact(ended.unavailable_fields, ended.damages);
}

TEST(OrderView, WaitingRetry_VehicleShown)
{
  Bench bench;
  start_order(bench);
  bench.processor.handle_fact(GoalRejected{NAV_1});  // T06：等待退避，车辆不释放

  const OrderView view = view_order(bench, ORDER_1);

  EXPECT_EQ(view.state, "TO_SOURCE");
  EXPECT_EQ(view.amr_id, "robot1");
  EXPECT_EQ(view.active_op_id, NAV_1);  // 上次失败的操作号
  expect_intact(view.unavailable_fields, view.damages);
}

TEST(OrderView, EachBrokenLink_FieldUnavailable)
{
  Bench bench;
  enter_reconciliation(bench);
  submit(bench, 2);  // 订单 2 的导航操作，供“属于别的订单”使用
  const CoreStateCopy intact = copy_of(bench);
  const OrderView whole = make_order_view(intact, ORDER_1);
  ASSERT_EQ(whole.state, "NEEDS_RECONCILIATION");
  ASSERT_EQ(whole.active_op_id, LOAD_1);
  ASSERT_EQ(whole.amr_id, "robot1");
  ASSERT_EQ(whole.cargo_location, "UNKNOWN");
  expect_intact(whole.unavailable_fields, whole.damages);

  const std::vector<Broken> cases = {
    {"非法订单状态",
      [](CoreStateCopy & state) {
        state.orders.at(ORDER_1).state = static_cast<OrderState>(99);
      }, {"state"}, {"订单 ORD-000001 的状态不是合法取值，原值 99"}},
    {"持有多台车",
      [](CoreStateCopy & state) {state.amr_owners["robot2"] = ORDER_1;},
      {"amr_id"}, {"订单 ORD-000001 持有多台车或未登记的车：“robot1”“robot2”"}},
    {"持有未登记的车",
      [](CoreStateCopy & state) {state.vehicles.erase("robot1");},
      {"amr_id"}, {"订单 ORD-000001 持有多台车或未登记的车：“robot1”"}},
    {"核验中缺少当前操作号",
      [](CoreStateCopy & state) {state.orders.at(ORDER_1).active_op_id = std::nullopt;},
      {"active_op_id"}, {"订单 ORD-000001 处于人工核验，却没有当前操作号"}},
    {"核验中当前操作号为空串",
      [](CoreStateCopy & state) {state.orders.at(ORDER_1).active_op_id = "";},
      {"active_op_id"}, {"订单 ORD-000001 处于人工核验，却没有当前操作号"}},
    {"当前操作不存在",
      [](CoreStateCopy & state) {state.operations.erase(LOAD_1);},
      {"active_op_id"},
      {"订单 ORD-000001 的当前操作“ORD-000001-02-LOAD”在操作表中不存在"}},
    {"当前操作属于别的订单",
      [](CoreStateCopy & state) {state.orders.at(ORDER_1).active_op_id = NAV_2;},
      {"active_op_id"},
      {"订单 ORD-000001 的当前操作“ORD-000002-01-NAV_SOURCE”属于订单“ORD-000002”"}},
    {"非法货物位置",
      [](CoreStateCopy & state) {
        state.orders.at(ORDER_1).cargo_location = static_cast<CargoLocation>(77);
      }, {"cargo_location"}, {"订单 ORD-000001 的货物位置不是合法取值，原值 77"}}};

  for (const Broken & broken : cases) {
    SCOPED_TRACE(broken.name);
    CoreStateCopy state = intact;
    broken.damage(state);

    const OrderView view = make_order_view(state, ORDER_1);

    EXPECT_TRUE(view.is_found);
    EXPECT_EQ(view.unavailable_fields, broken.unavailable);
    EXPECT_EQ(view.damages, broken.texts);
    // 列入的字段为空，其余字段照常给出。
    const std::string broken_field = broken.unavailable.front();
    EXPECT_EQ(view.state, broken_field == "state" ? "" : whole.state);
    EXPECT_EQ(view.amr_id, broken_field == "amr_id" ? "" : whole.amr_id);
    EXPECT_EQ(view.active_op_id, broken_field == "active_op_id" ? "" : whole.active_op_id);
    EXPECT_EQ(
      view.cargo_location, broken_field == "cargo_location" ? "" : whole.cargo_location);
    EXPECT_EQ(view.last_error, whole.last_error);
  }
}

TEST(OrderView, SeveralBroken_DefinitionOrderAndPlaceholders)
{
  Bench bench;
  enter_reconciliation(bench);
  CoreStateCopy state = copy_of(bench);
  state.orders.at(ORDER_1).cargo_location = static_cast<CargoLocation>(77);
  state.operations.erase(LOAD_1);
  state.amr_owners["robot2"] = ORDER_1;
  state.orders.at(ORDER_1).state = static_cast<OrderState>(99);

  const OrderView view = make_order_view(state, ORDER_1);

  EXPECT_TRUE(view.is_found);
  EXPECT_EQ(
    view.unavailable_fields, (Lines{"state", "amr_id", "active_op_id", "cargo_location"}));
  EXPECT_EQ(view.state + view.amr_id + view.active_op_id + view.cargo_location, "");
  EXPECT_NE(view.last_error, "");
  EXPECT_EQ(view.damages.size(), 4u);
}

TEST(OrderView, Unreadable_FoundUnavailable)
{
  const OrderView view = make_unreadable_order_view();
  EXPECT_FALSE(view.is_found);
  EXPECT_EQ(
    view.unavailable_fields,
    (Lines{"found", "state", "amr_id", "active_op_id", "cargo_location", "last_error"}));
  EXPECT_EQ(
    view.state + view.amr_id + view.active_op_id + view.cargo_location + view.last_error, "");
}

// ---------- GetAmr ----------

TEST(AmrView, NotFound_AllEmpty)
{
  Bench bench;
  start_order(bench);
  for (const std::string & amr_id : {std::string(), std::string("robot9"),
      std::string("station_1")})
  {
    const AmrView view = make_amr_view(copy_of(bench), bench.records, amr_id);
    EXPECT_FALSE(view.is_found) << amr_id;
    EXPECT_FALSE(view.is_online);
    EXPECT_FALSE(view.is_ready);
    EXPECT_EQ(view.state + view.order_id + view.quarantine_op_id, "");
    EXPECT_EQ(view.quarantine_op_send_state, 0);
    expect_intact(view.unavailable_fields, view.damages);
  }
}

TEST(AmrView, NotQuarantined_SendStateZero)
{
  Bench bench;
  accept_order(bench);  // robot1 的导航已受理，但不在隔离中

  const AmrView assigned = view_robot1(bench);
  EXPECT_TRUE(assigned.is_found);
  EXPECT_EQ(assigned.state, "ASSIGNED");
  EXPECT_TRUE(assigned.is_online);
  EXPECT_TRUE(assigned.is_ready);
  EXPECT_EQ(assigned.order_id, ORDER_1);
  EXPECT_EQ(assigned.quarantine_op_id, "");
  EXPECT_EQ(assigned.quarantine_op_send_state, 0);
  expect_intact(assigned.unavailable_fields, assigned.damages);

  bench.processor.handle_fact(wcs::core::DeviceReadyChanged{"robot2", false});
  const AmrView idle = make_amr_view(copy_of(bench), bench.records, "robot2");
  EXPECT_EQ(idle.state, "AVAILABLE");
  EXPECT_TRUE(idle.is_online);
  EXPECT_FALSE(idle.is_ready);
  EXPECT_EQ(idle.order_id, "");
  expect_intact(idle.unavailable_fields, idle.damages);
}

TEST(AmrView, EachSendStage_MapsToState)
{
  // 每一种都让 robot1 保持隔离，受理状态取自原导航的发送阶段。
  const std::vector<std::function<void(Bench &)>> stages = {
    [](Bench & bench) {  // 1：服务器不可用，没有发出；代投失败还在队列中
      bring_up(bench);
      bench.script.check_result = ServerCheck::NOT_READY;
      submit(bench, 1);
      quarantine_robot1(bench);
    },
    [](Bench & bench) {  // 2：已调用，等待受理
      start_order(bench);
      quarantine_robot1(bench);
    },
    [](Bench & bench) {  // 3：已受理
      accept_order(bench);
      quarantine_robot1(bench);
    },
    [](Bench & bench) {  // 4：已拒绝；停止受理之后才收到，所以没有解除隔离
      start_order(bench);
      quarantine_robot1(bench);
      stop_system(bench);
      bench.processor.handle_fact(GoalRejected{NAV_1});
    },
    [](Bench & bench) {  // 5：已收到终结回调；同样是停止之后
      accept_order(bench);
      quarantine_robot1(bench);
      stop_system(bench);
      bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::CANCELED});
    }};

  for (std::size_t index = 0; index < stages.size(); ++index) {
    SCOPED_TRACE(index + 1);
    Bench bench;
    stages.at(index)(bench);

    const AmrView view = view_robot1(bench);

    EXPECT_EQ(view.state, "QUARANTINED");
    EXPECT_EQ(view.order_id, "");
    EXPECT_EQ(view.quarantine_op_id, NAV_1);
    EXPECT_EQ(view.quarantine_op_send_state, index + 1);
    expect_intact(view.unavailable_fields, view.damages);
  }
}

TEST(AmrView, SendCallFails_WaitingAccept)
{
  Bench bench;
  bring_up(bench);
  bench.script.send_result = SendCall::CALL_FAILED;  // 不能证明没有发出
  submit(bench, 1);
  quarantine_robot1(bench);

  const AmrView view = view_robot1(bench);

  EXPECT_EQ(view.quarantine_op_id, NAV_1);
  EXPECT_EQ(view.quarantine_op_send_state, 2);
  expect_intact(view.unavailable_fields, view.damages);
}

TEST(AmrView, NavEndsUnknown_Ended)
{
  Bench bench;
  accept_order(bench);
  quarantine_robot1(bench);

  // 非法结果码不解除隔离（04 第 3.1 节），但终结回调已经收到。
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::UNKNOWN});

  const AmrView view = view_robot1(bench);
  EXPECT_FALSE(bench.stop_state.is_stopped());
  EXPECT_EQ(view.state, "QUARANTINED");
  EXPECT_EQ(view.quarantine_op_send_state, 5);
  expect_intact(view.unavailable_fields, view.damages);
}

TEST(AmrView, EachBrokenLink_FieldUnavailable)
{
  Bench bench;
  accept_order(bench);
  quarantine_robot1(bench);
  const CoreStateCopy intact = copy_of(bench);
  const Lines both = {"quarantine_op_id", "quarantine_op_send_state"};
  const std::string prefix = "车辆 robot1 的隔离操作“ORD-000001-01-NAV_SOURCE”";

  // 内核中的关联有问题：两个字段都不可用。
  const std::vector<Broken> kernel_cases = {
    {"没有隔离操作号",
      [](CoreStateCopy & state) {state.vehicles.at("robot1").quarantine_op_id = std::nullopt;},
      both, {"隔离的车辆 robot1 没有隔离操作号"}},
    {"隔离操作号为空串",
      [](CoreStateCopy & state) {state.vehicles.at("robot1").quarantine_op_id = "";},
      both, {"隔离的车辆 robot1 没有隔离操作号"}},
    {"操作不存在",
      [](CoreStateCopy & state) {state.operations.erase(NAV_1);},
      both, {prefix + "在操作表中不存在"}},
    {"不是导航",
      [](CoreStateCopy & state) {state.operations.at(NAV_1).op_type = OpType::LOAD;},
      both, {prefix + "不是导航，操作类型的取值为 1"}},
    {"所属订单不存在",
      [](CoreStateCopy & state) {state.orders.erase(ORDER_1);},
      both, {prefix + "所属的订单“ORD-000001”不存在"}},
    {"执行设备是别的车",
      [](CoreStateCopy & state) {state.operations.at(NAV_1).device_id = "robot2";},
      both, {prefix + "的执行设备是“robot2”"}}};
  for (const Broken & broken : kernel_cases) {
    SCOPED_TRACE(broken.name);
    CoreStateCopy state = intact;
    broken.damage(state);
    const AmrView view = make_amr_view(state, bench.records, "robot1");
    EXPECT_TRUE(view.is_found);
    EXPECT_EQ(view.state, "QUARANTINED");
    EXPECT_TRUE(view.is_online);
    EXPECT_TRUE(view.is_ready);
    EXPECT_EQ(view.quarantine_op_id, "");
    EXPECT_EQ(view.quarantine_op_send_state, 0);
    EXPECT_EQ(view.unavailable_fields, broken.unavailable);
    EXPECT_EQ(view.damages, broken.texts);
  }

  // 内核完好，只是外壳的记录有问题：操作号照常给出。
  const std::string record_prefix = "外壳对隔离操作“ORD-000001-01-NAV_SOURCE”的记录";
  const OperationRecords missing;
  Operation other_order = intact.operations.at(NAV_1);
  other_order.order_id = ORDER_2;
  OperationRecords wrong_order;
  wrong_order.register_operation(other_order);
  Operation other_device = intact.operations.at(NAV_1);
  other_device.device_id = "robot2";
  OperationRecords wrong_device;
  wrong_device.register_operation(other_device);
  const std::vector<std::pair<const OperationRecords *, std::string>> record_cases = {
    {&missing, record_prefix + "缺失"},
    {&wrong_order, record_prefix + "与内核不一致，订单是“ORD-000002”"},
    {&wrong_device, record_prefix + "与内核不一致，设备是“robot2”"}};
  for (const auto & [records, text] : record_cases) {
    SCOPED_TRACE(text);
    const AmrView view = make_amr_view(intact, *records, "robot1");
    EXPECT_EQ(view.quarantine_op_id, NAV_1);
    EXPECT_EQ(view.quarantine_op_send_state, 0);
    EXPECT_EQ(view.unavailable_fields, (Lines{"quarantine_op_send_state"}));
    EXPECT_EQ(view.damages, (Lines{text}));
  }
}

TEST(AmrView, SeveralBroken_DefinitionOrderAndPlaceholders)
{
  // 内核关联和外壳记录同时有问题：各字段只列一次，按定义顺序，只报内核的问题。
  Bench bench;
  accept_order(bench);
  quarantine_robot1(bench);
  CoreStateCopy state = copy_of(bench);
  state.operations.erase(NAV_1);

  const AmrView view = make_amr_view(state, OperationRecords{}, "robot1");

  EXPECT_EQ(
    view.unavailable_fields, (Lines{"quarantine_op_id", "quarantine_op_send_state"}));
  EXPECT_EQ(view.quarantine_op_id, "");
  EXPECT_EQ(view.quarantine_op_send_state, 0);
  EXPECT_EQ(view.state, "QUARANTINED");
  EXPECT_EQ(view.damages.size(), 1u);
}

TEST(AmrView, Unreadable_FoundUnavailable)
{
  const AmrView view = make_unreadable_amr_view();
  EXPECT_FALSE(view.is_found);
  EXPECT_EQ(
    view.unavailable_fields,
    (Lines{"found", "state", "online", "ready", "order_id", "quarantine_op_id",
      "quarantine_op_send_state"}));
  EXPECT_FALSE(view.is_online);
  EXPECT_FALSE(view.is_ready);
  EXPECT_EQ(view.state + view.order_id + view.quarantine_op_id, "");
  EXPECT_EQ(view.quarantine_op_send_state, 0);
}

// ---------- 发现损坏后停止受理 ----------

TEST(StatusView, BrokenRecord_StopsOnce)
{
  Bench bench;
  enter_reconciliation(bench);
  bench.script.calls.clear();
  CoreStateCopy state = copy_of(bench);
  state.orders.at(ORDER_1).state = static_cast<OrderState>(99);
  state.orders.at(ORDER_1).cargo_location = static_cast<CargoLocation>(77);
  const OrderView first = make_order_view(state, ORDER_1);

  const ProcessingReport stopped = bench.processor.report_problems(
    StopTrigger::BROKEN_ASSOCIATION, "查询订单 ORD-000001", "核实字段", first.damages);

  EXPECT_EQ(stopped.outcome, ProcessingOutcome::STOPPED);
  EXPECT_FALSE(stopped.is_handle_called);
  EXPECT_TRUE(bench.script.calls.empty());  // 没有碰内核和设备
  EXPECT_EQ(alarm_lines(stopped), (Lines{"stopped "}));
  const std::string reason =
    "订单 ORD-000001 的状态不是合法取值，原值 99；"
    "订单 ORD-000001 的货物位置不是合法取值，原值 77";
  ASSERT_TRUE(bench.stop_state.is_stopped());
  EXPECT_EQ(bench.stop_state.first_cause()->trigger, StopTrigger::BROKEN_ASSOCIATION);
  EXPECT_EQ(bench.stop_state.first_cause()->reason, reason);
  EXPECT_EQ(bench.stop_state.first_cause()->input, "查询订单 ORD-000001");
  EXPECT_EQ(bench.stop_state.first_cause()->step, "核实字段");
  EXPECT_NE(stopped.shell_alarms.front().reason.find(reason), std::string::npos);

  // 报警照常分到 seq，并带停止标记（05 第 1.3 节）。
  OrderEventStream stream("3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b");
  const auto batch = stream.take(stopped);
  ASSERT_EQ(batch.events.size(), 1u);
  EXPECT_EQ(batch.events.front().trigger, "SystemStopped");
  EXPECT_TRUE(batch.events.front().is_stop_triggering_batch);
  EXPECT_EQ(stream.stop_event_seq(), 1u);

  // 之后发现另一处损坏：只写一条日志，首个原因不变，不再报警。
  state.operations.erase(LOAD_1);
  const ProcessingReport later = bench.processor.report_problems(
    StopTrigger::BROKEN_ASSOCIATION, "查询订单 ORD-000001", "核实字段",
    make_order_view(state, ORDER_1).damages);
  EXPECT_EQ(later.outcome, ProcessingOutcome::RECORDED_ONLY);
  EXPECT_TRUE(later.shell_alarms.empty());
  ASSERT_EQ(later.logs.size(), 1u);
  EXPECT_NE(later.logs.front().text.find("在操作表中不存在"), std::string::npos);
  EXPECT_EQ(later.logs.front().text.find("原值 99"), std::string::npos);  // 已经报告过
  EXPECT_EQ(bench.stop_state.first_cause()->reason, reason);
}

TEST(StatusView, SameDamageAgain_LoggedOnce)
{
  Bench bench;
  start_order(bench);
  stop_system(bench);  // 已经因别的原因停止
  const Lines damages = {"甲处损坏", "甲处损坏", "乙处损坏"};

  const ProcessingReport first = bench.processor.report_problems(
    StopTrigger::BROKEN_ASSOCIATION, "发布设备状态", "核实字段", damages);
  EXPECT_EQ(first.outcome, ProcessingOutcome::RECORDED_ONLY);
  ASSERT_EQ(first.logs.size(), 1u);
  EXPECT_NE(first.logs.front().text.find("甲处损坏；乙处损坏"), std::string::npos);
  EXPECT_EQ(first.logs.front().text.find("甲处损坏；甲处损坏"), std::string::npos);

  const ProcessingReport again = bench.processor.report_problems(
    StopTrigger::BROKEN_ASSOCIATION, "发布设备状态", "核实字段", damages);
  EXPECT_TRUE(again.logs.empty());
  EXPECT_TRUE(again.shell_alarms.empty());
  EXPECT_EQ(bench.stop_state.first_cause()->trigger, StopTrigger::PROGRAM_ERROR);
}

TEST(StatusView, Stopped_QueriesStillAnswer)
{
  Bench bench;
  accept_order(bench);
  const OrderView before = view_order(bench, ORDER_1);
  stop_system(bench);
  // 停止之后收到的结果只记录，订单和车辆的对外内容不变。
  bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});

  const OrderView order = view_order(bench, ORDER_1);
  EXPECT_TRUE(order.is_found);
  EXPECT_EQ(order.state, "TO_SOURCE");
  EXPECT_EQ(order.amr_id, before.amr_id);
  EXPECT_EQ(order.active_op_id, before.active_op_id);
  EXPECT_EQ(order.cargo_location, "SOURCE");
  expect_intact(order.unavailable_fields, order.damages);

  const AmrView amr = view_robot1(bench);
  EXPECT_TRUE(amr.is_found);
  EXPECT_EQ(amr.state, "ASSIGNED");
  EXPECT_EQ(amr.order_id, ORDER_1);
  expect_intact(amr.unavailable_fields, amr.damages);
}
