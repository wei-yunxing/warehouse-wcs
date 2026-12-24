// 订单快照记录的测试：编码后的整行与 06 第 7.4 节的字段表逐字节比对。
// 单项场景直接构造状态副本；最后一个用例用真实内核走完一张订单。

#include <gtest/gtest.h>

#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "event_processor_bench.hpp"
#include "wcs_server/check_log_snapshot.hpp"

using wcs::core::CancelRequested;
using wcs::core::CargoLocation;
using wcs::core::ChangeSet;
using wcs::core::CoreStateCopy;
using wcs::core::DeviceReadyChanged;
using wcs::core::Event;
using wcs::core::EventRecord;
using wcs::core::NavFinished;
using wcs::core::NavResult;
using wcs::core::Operation;
using wcs::core::OperationStatus;
using wcs::core::OpType;
using wcs::core::Order;
using wcs::core::OrderState;
using wcs::core::StationFinished;
using wcs::core::StationResultCode;
using wcs::core::Vehicle;
using wcs::core::VehicleState;
using wcs::server::ActionStatus;
using wcs::server::CheckLogRecord;
using wcs::server::GoalAccepted;
using wcs::server::make_snapshot_record;
using wcs::server::NavResultReceived;
using wcs::server::ProcessingReport;
using wcs::server::StationResultReceived;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

std::string encode(const CheckLogRecord & record)
{
  return wcs::server::encode_record(1, 2, RUN_ID, record.kind, record.fields);
}

// 没有发生替换时应得的整行；fields 是公共字段之后的部分。
std::string make_line(const std::string & fields)
{
  return std::string(R"({"seq":1,"mono_ns":2,"run_id":")") + RUN_ID +
         R"(","kind":"SNAPSHOT","replaced":[],)" + fields + "}\n";
}

// 设备事件、没有隔离车辆时应得的整行；orders 是订单数组方括号里的内容。
std::string make_orders_line(const std::string & orders)
{
  return make_line(
    R"("event":"DeviceReadyChanged","event_op_id":null,"orders":[)" + orders +
    R"(],"quarantined":[])");
}

std::string encode_state(const CoreStateCopy & state, const ChangeSet & changes = {})
{
  return encode(make_snapshot_record(DeviceReadyChanged{"AMR-1", true}, changes, state));
}

void add_operation(
  CoreStateCopy & state, const std::string & op_id, const std::string & order_id,
  const std::string & device_id, OpType op_type)
{
  Operation operation;
  operation.op_id = op_id;
  operation.order_id = order_id;
  operation.device_id = device_id;
  operation.op_type = op_type;
  state.operations[op_id] = operation;
}

void add_vehicle(CoreStateCopy & state, const std::string & amr_id, VehicleState vehicle_state)
{
  Vehicle vehicle;
  vehicle.amr_id = amr_id;
  vehicle.state = vehicle_state;
  state.vehicles[amr_id] = vehicle;
}

// 一张正在去放货站的订单：持有 AMR-1，当前操作是发出中的导航。各字符串互不相同。
CoreStateCopy make_state()
{
  CoreStateCopy state;
  Order order;
  order.order_id = "ORDER-1";
  order.client_request_id = "REQUEST-1";
  order.source_station = "SOURCE-1";
  order.dest_station = "DEST-1";
  order.cargo_id = "CARGO-1";
  order.state = OrderState::TO_DEST;
  order.cargo_location = CargoLocation::AMR;
  order.amr_id = "AMR-1";
  order.active_op_id = "OP-1";
  state.orders["ORDER-1"] = order;
  add_operation(state, "OP-1", "ORDER-1", "AMR-1", OpType::NAV_DEST);
  add_vehicle(state, "AMR-1", VehicleState::ASSIGNED);
  state.amr_owners["AMR-1"] = "ORDER-1";
  return state;
}

// make_state 中那张订单应得的对象，当前操作的类型和状态按参数给出。
std::string make_order_object(const std::string & op_type, const std::string & op_status)
{
  return std::string(
    R"({"replaced":[],"order_id":"ORDER-1","state":"TO_DEST","cargo_id":"CARGO-1",)"
    R"("cargo_location":"AMR","source_station":"SOURCE-1","dest_station":"DEST-1",)"
    R"("amr_id":"AMR-1","active_op_id":"OP-1","active_op_type":")") + op_type +
         R"(","active_op_status":")" + op_status + R"("})";
}

// 一张没有车、没有当前操作的订单。
Order make_idle_order(const std::string & order_id, OrderState state)
{
  Order order;
  order.order_id = order_id;
  order.source_station = "SOURCE-2";
  order.dest_station = "DEST-2";
  order.cargo_id = "CARGO-2";
  order.state = state;
  return order;
}

std::string make_idle_object(const std::string & order_id, const std::string & state)
{
  return R"({"replaced":[],"order_id":")" + order_id + R"(","state":")" + state +
         R"(","cargo_id":"CARGO-2","cargo_location":"SOURCE","source_station":"SOURCE-2",)"
         R"("dest_station":"DEST-2","amr_id":"","active_op_id":null,"active_op_type":null,)"
         R"("active_op_status":null})";
}

void add_quarantine(
  CoreStateCopy & state, const std::string & amr_id, const std::string & op_id)
{
  add_operation(state, op_id, "ORDER-1", amr_id, OpType::NAV_SOURCE);
  state.vehicles[amr_id] = {amr_id, VehicleState::QUARANTINED, true, true, op_id};
}

EventRecord make_record(const std::string & order_id, OrderState from, OrderState to)
{
  EventRecord record;
  record.order_id = order_id;
  record.from_state = from;
  record.to_state = to;
  return record;
}

/// 用刚处理完的这一次的变更集和内核状态生成快照。
std::string encode_after(Bench & bench, const Event & event, const ProcessingReport & report)
{
  return encode(
    make_snapshot_record(
      event, report.result.value().changes, wcs::core::copy_core_state(bench.orchestrator)));
}

// 真实内核那张订单的快照中，订单对象里随步骤变化的部分。
std::string make_bench_object(
  const std::string & state, const std::string & location, const std::string & amr_id,
  const std::string & op_id, const std::string & op_type, const std::string & op_status)
{
  return R"({"replaced":[],"order_id":"ORD-000001","state":")" + state +
         R"(","cargo_id":"cargo_1","cargo_location":")" + location +
         R"(","source_station":"station_1","dest_station":"station_2","amr_id":")" + amr_id +
         R"(","active_op_id":")" + op_id + R"(","active_op_type":")" + op_type +
         R"(","active_op_status":")" + op_status + R"("})";
}

std::string make_bench_line(
  const std::string & event, const std::string & event_op_id, const std::string & order)
{
  return make_line(
    R"("event":")" + event + R"(","event_op_id":")" + event_op_id + R"(","orders":[)" + order +
    R"(],"quarantined":[])");
}

}  // namespace

TEST(CheckLogSnapshot, Example_MatchesSpec)
{
  CoreStateCopy state;
  Order order;
  order.order_id = "ORD-000001";
  order.source_station = "STATION_A";
  order.dest_station = "STATION_B";
  order.cargo_id = "CARGO-01";
  order.state = OrderState::TO_DEST;
  order.cargo_location = CargoLocation::AMR;
  order.active_op_id = "ORD-000001-03-NAV_DEST";
  state.orders["ORD-000001"] = order;
  add_operation(state, "ORD-000001-03-NAV_DEST", "ORD-000001", "robot1", OpType::NAV_DEST);
  add_vehicle(state, "robot1", VehicleState::ASSIGNED);
  state.amr_owners["robot1"] = "ORD-000001";

  const CheckLogRecord record = make_snapshot_record(
    StationFinished{"ORD-000001-02-LOAD", StationResultCode::SUCCEEDED}, ChangeSet{}, state);

  EXPECT_EQ(
    wcs::server::encode_record(20, 9000000900, RUN_ID, record.kind, record.fields),
    R"({"seq":20,"mono_ns":9000000900,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"SNAPSHOT","replaced":[],"event":"StationFinished",)"
    R"("event_op_id":"ORD-000001-02-LOAD","orders":[{"replaced":[],"order_id":"ORD-000001",)"
    R"("state":"TO_DEST","cargo_id":"CARGO-01","cargo_location":"AMR",)"
    R"("source_station":"STATION_A","dest_station":"STATION_B","amr_id":"robot1",)"
    R"("active_op_id":"ORD-000001-03-NAV_DEST","active_op_type":"NAV_DEST",)"
    R"("active_op_status":"ISSUED"}],"quarantined":[]})"
    "\n");
}

TEST(CheckLogSnapshot, NoOrdersNoQuarantine_WritesEmptyArrays)
{
  EXPECT_EQ(encode_state(CoreStateCopy{}), make_orders_line(""));
}

TEST(CheckLogSnapshot, EachEvent_NameAndOpId)
{
  // 事件、应写的事件名、应写的操作号（已带引号）。
  const std::vector<std::pair<Event, std::string>> cases = {
    {wcs::core::OrderSubmitted{"R", "S", "D", "C"},
      R"("OrderSubmitted","event_op_id":null)"},
    {CancelRequested{"ORDER-1"}, R"("CancelRequested","event_op_id":null)"},
    {wcs::core::ResolveRequested{"ORDER-1", "OP-2", CargoLocation::AMR, true, false, ""},
      R"("ResolveRequested","event_op_id":"OP-2")"},
    {wcs::core::ReleaseAmrRequested{"AMR-1", "OP-3", ""},
      R"("ReleaseAmrRequested","event_op_id":"OP-3")"},
    {NavFinished{"OP-4", NavResult::SUCCEEDED, ""}, R"("NavFinished","event_op_id":"OP-4")"},
    {StationFinished{"OP-5"}, R"("StationFinished","event_op_id":"OP-5")"},
    {wcs::core::TimerFired{"TIMER-1", 1}, R"("TimerFired","event_op_id":null)"},
    {wcs::core::DeviceOnline{"AMR-1"}, R"("DeviceOnline","event_op_id":null)"},
    {wcs::core::DeviceOffline{"AMR-1"}, R"("DeviceOffline","event_op_id":null)"},
    {DeviceReadyChanged{"AMR-1", true}, R"("DeviceReadyChanged","event_op_id":null)"}};

  for (const auto & [event, expected] : cases) {
    EXPECT_EQ(
      encode(make_snapshot_record(event, ChangeSet{}, CoreStateCopy{})),
      make_line(R"("event":)" + expected + R"(,"orders":[],"quarantined":[])"));
  }
}

TEST(CheckLogSnapshot, EmptyOpId_WritesEmptyString)
{
  const std::vector<std::pair<Event, std::string>> cases = {
    {wcs::core::ResolveRequested{"ORDER-1", "", CargoLocation::AMR, true, false, ""},
      "ResolveRequested"},
    {wcs::core::ReleaseAmrRequested{"AMR-1", "", ""}, "ReleaseAmrRequested"},
    {NavFinished{"", NavResult::SUCCEEDED, ""}, "NavFinished"},
    {StationFinished{""}, "StationFinished"}};

  for (const auto & [event, name] : cases) {
    EXPECT_EQ(
      encode(make_snapshot_record(event, ChangeSet{}, CoreStateCopy{})),
      make_line(
        R"("event":")" + name + R"(","event_op_id":"","orders":[],"quarantined":[])"));
  }
}

TEST(CheckLogSnapshot, ManyItems_SortedByIdAndOnlyQuarantinedVehicles)
{
  CoreStateCopy state = make_state();
  state.orders["ORDER-3"] = make_idle_order("ORDER-3", OrderState::QUEUED);
  state.orders["ORDER-0"] = make_idle_order("ORDER-0", OrderState::QUEUED);
  add_quarantine(state, "AMR-3", "OP-3");
  add_quarantine(state, "AMR-2", "OP-2");
  add_vehicle(state, "AMR-4", VehicleState::AVAILABLE);

  EXPECT_EQ(
    encode_state(state),
    make_line(
      R"("event":"DeviceReadyChanged","event_op_id":null,"orders":[)" +
      make_idle_object("ORDER-0", "QUEUED") + "," + make_order_object("NAV_DEST", "ISSUED") + "," +
      make_idle_object("ORDER-3", "QUEUED") +
      R"(],"quarantined":[{"replaced":[],"amr_id":"AMR-2","quarantine_op_id":"OP-2"},)"
      R"({"replaced":[],"amr_id":"AMR-3","quarantine_op_id":"OP-3"}])"));
}

TEST(CheckLogSnapshot, NoActiveOp_WritesNulls)
{
  CoreStateCopy state;
  state.orders["ORDER-2"] = make_idle_order("ORDER-2", OrderState::QUEUED);

  EXPECT_EQ(encode_state(state), make_orders_line(make_idle_object("ORDER-2", "QUEUED")));
}

TEST(CheckLogSnapshot, OperationStatusNames)
{
  const std::vector<std::pair<OperationStatus, std::string>> cases = {
    {OperationStatus::ISSUED, "ISSUED"}, {OperationStatus::SUCCEEDED, "SUCCEEDED"},
    {OperationStatus::FAILED, "FAILED"}, {OperationStatus::CANCELED, "CANCELED"},
    {OperationStatus::UNDETERMINED, "UNDETERMINED"},
    {OperationStatus::ABANDONED, "ABANDONED"}};

  for (const auto & [status, name] : cases) {
    CoreStateCopy state = make_state();
    state.operations.at("OP-1").status = status;

    EXPECT_EQ(encode_state(state), make_orders_line(make_order_object("NAV_DEST", name)));
  }
}

TEST(CheckLogSnapshot, OperationTypeNames)
{
  const std::vector<std::pair<OpType, std::string>> cases = {
    {OpType::NAV_SOURCE, "NAV_SOURCE"}, {OpType::LOAD, "LOAD"},
    {OpType::NAV_DEST, "NAV_DEST"}, {OpType::UNLOAD, "UNLOAD"}};

  for (const auto & [op_type, name] : cases) {
    CoreStateCopy state = make_state();
    state.operations.at("OP-1").op_type = op_type;

    EXPECT_EQ(encode_state(state), make_orders_line(make_order_object(name, "ISSUED")));
  }
}

TEST(CheckLogSnapshot, HistoricalAmrNotHeld_WritesEmptyString)
{
  CoreStateCopy state;
  Order order = make_idle_order("ORDER-2", OrderState::QUEUED);
  order.amr_id = "AMR-9";
  state.orders["ORDER-2"] = order;

  EXPECT_EQ(encode_state(state), make_orders_line(make_idle_object("ORDER-2", "QUEUED")));
}

TEST(CheckLogSnapshot, CompletedByUnload_IsListed)
{
  CoreStateCopy state;
  state.orders["ORDER-2"] = make_idle_order("ORDER-2", OrderState::COMPLETED);
  ChangeSet changes;
  changes.events = {make_record("ORDER-2", OrderState::UNLOADING, OrderState::COMPLETED)};

  EXPECT_EQ(
    encode_state(state, changes),
    make_orders_line(make_idle_object("ORDER-2", "COMPLETED")));
}

TEST(CheckLogSnapshot, OtherEndedOrders_AreNotListed)
{
  CoreStateCopy state;
  state.orders["BY_RESOLVE"] = make_idle_order("BY_RESOLVE", OrderState::COMPLETED);
  state.orders["EARLIER"] = make_idle_order("EARLIER", OrderState::COMPLETED);
  state.orders["REPEATED"] = make_idle_order("REPEATED", OrderState::COMPLETED);
  state.orders["FAILED"] = make_idle_order("FAILED", OrderState::FAILED);
  state.orders["CANCELED"] = make_idle_order("CANCELED", OrderState::CANCELED);
  ChangeSet changes;
  changes.events = {
    make_record("BY_RESOLVE", OrderState::NEEDS_RECONCILIATION, OrderState::COMPLETED),
    make_record("REPEATED", OrderState::COMPLETED, OrderState::COMPLETED),
    make_record("FAILED", OrderState::TO_SOURCE, OrderState::FAILED),
    make_record("CANCELED", OrderState::CANCELING, OrderState::CANCELED)};

  EXPECT_EQ(encode_state(state, changes), make_orders_line(""));
}

TEST(CheckLogSnapshot, EachDamage_Throws)
{
  // 一种损坏：怎样改状态，异常的说明应当是什么。
  const std::vector<std::pair<std::function<void(CoreStateCopy &)>, std::string>> cases = {
    {[](CoreStateCopy & state) {
        state.orders[""] = make_idle_order("", OrderState::QUEUED);
      }, "订单“”查询不到"},
    // 同时弄坏两处，只报第一处。
    {[](CoreStateCopy & state) {
        state.orders.at("ORDER-1").state = static_cast<OrderState>(99);
        state.orders.at("ORDER-1").cargo_location = static_cast<CargoLocation>(77);
      }, "订单 ORDER-1 的状态不是合法取值，原值 99"},
    {[](CoreStateCopy & state) {state.operations.erase("OP-1");},
      "订单 ORDER-1 的当前操作“OP-1”在操作表中不存在"},
    {[](CoreStateCopy & state) {
        state.operations.at("OP-1").op_type = static_cast<OpType>(98);
      }, "当前操作“OP-1”的类型不是合法取值，原值 98"},
    {[](CoreStateCopy & state) {
        state.operations.at("OP-1").status = static_cast<OperationStatus>(97);
      }, "当前操作“OP-1”的状态不是合法取值，原值 97"},
    {[](CoreStateCopy & state) {
        add_vehicle(state, "AMR-2", VehicleState::QUARANTINED);
      }, "隔离的车辆 AMR-2 没有隔离操作号"},
    {[](CoreStateCopy & state) {
        add_quarantine(state, "AMR-2", "OP-2");
        state.operations.erase("OP-2");
      }, "车辆 AMR-2 的隔离操作“OP-2”在操作表中不存在"}};

  for (const auto & [damage, reason] : cases) {
    CoreStateCopy state = make_state();
    damage(state);

    try {
      encode_state(state);
      ADD_FAILURE() << "没有抛出异常: " << reason;
    } catch (const std::logic_error & error) {
      EXPECT_EQ(std::string(error.what()), "不能生成订单快照: " + reason);
    }
  }
}

TEST(CheckLogSnapshot, InvalidBytes_ReplacedOnlyInTheirObject)
{
  CoreStateCopy state = make_state();
  state.orders.at("ORDER-1").cargo_id = "C\xFF";
  add_quarantine(state, "AMR-2", "OP-\xFF");

  EXPECT_EQ(
    encode_state(state),
    make_line(
      R"("event":"DeviceReadyChanged","event_op_id":null,"orders":[{"replaced":["cargo_id"],)"
      R"("order_id":"ORDER-1","state":"TO_DEST","cargo_id":"C)" "\xEF\xBF\xBD"
      R"(","cargo_location":"AMR","source_station":"SOURCE-1","dest_station":"DEST-1",)"
      R"("amr_id":"AMR-1","active_op_id":"OP-1","active_op_type":"NAV_DEST",)"
      R"("active_op_status":"ISSUED"}],"quarantined":[{"replaced":["quarantine_op_id"],)"
      R"("amr_id":"AMR-2","quarantine_op_id":"OP-)" "\xEF\xBF\xBD" R"("}])"));
}

TEST(CheckLogSnapshot, WholeOrder_WithRealKernel)
{
  const std::string load = LOAD_1;
  const std::string nav_dest = "ORD-000001-03-NAV_DEST";
  const std::string unload = "ORD-000001-04-UNLOAD";
  Bench bench;
  accept_order(bench);

  ProcessingReport report =
    bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  EXPECT_EQ(
    encode_after(bench, NavFinished{NAV_1, NavResult::SUCCEEDED, ""}, report),
    make_bench_line(
      "NavFinished", NAV_1,
      make_bench_object("LOADING", "SOURCE", "robot1", load, "LOAD", "ISSUED")));

  bench.processor.handle_fact(GoalAccepted{load});
  report = bench.processor.handle_fact(
    StationResultReceived{load, ActionStatus::SUCCEEDED, true, 0, ""});
  EXPECT_EQ(
    encode_after(bench, StationFinished{load, StationResultCode::SUCCEEDED}, report),
    make_bench_line(
      "StationFinished", load,
      make_bench_object("TO_DEST", "AMR", "robot1", nav_dest, "NAV_DEST", "ISSUED")));

  bench.processor.handle_fact(GoalAccepted{nav_dest});
  report = bench.processor.handle_fact(NavResultReceived{nav_dest, ActionStatus::SUCCEEDED});
  EXPECT_EQ(
    encode_after(bench, NavFinished{nav_dest, NavResult::SUCCEEDED, ""}, report),
    make_bench_line(
      "NavFinished", nav_dest,
      make_bench_object("UNLOADING", "AMR", "robot1", unload, "UNLOAD", "ISSUED")));

  bench.processor.handle_fact(GoalAccepted{unload});
  report = bench.processor.handle_fact(
    StationResultReceived{unload, ActionStatus::SUCCEEDED, true, 0, ""});
  EXPECT_EQ(
    encode_after(bench, StationFinished{unload, StationResultCode::SUCCEEDED}, report),
    make_bench_line(
      "StationFinished", unload,
      make_bench_object("COMPLETED", "DEST", "", unload, "UNLOAD", "SUCCEEDED")));

  report = bench.processor.handle_fact(DeviceReadyChanged{"robot2", false});
  EXPECT_EQ(
    encode_after(bench, DeviceReadyChanged{"robot2", false}, report), make_orders_line(""));
}
