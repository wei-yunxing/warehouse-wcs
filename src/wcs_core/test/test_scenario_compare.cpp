// 场景比对函数的测试，数据全部手工构造。
// 基本做法：先有一份与结果完全相符的期望，每次只改一处，要求恰好报出对应的那一项差异。

#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "scenario_compare.hpp"
#include "scenario_model.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀
using wcs_test::ExpectedAlarm;
using wcs_test::ExpectedFinal;
using wcs_test::LoggedKind;
using wcs_test::ScenarioStep;

namespace
{

// 一步的期望、处理结果和处理后的状态。
struct Sample
{
  ScenarioStep step;
  HandleResult result;
  CoreStateCopy after;
};

Order make_order(const std::string & order_id, OrderState state)
{
  Order order;
  order.order_id = order_id;
  order.state = state;
  return order;
}

Vehicle make_vehicle(const std::string & amr_id, VehicleState state)
{
  Vehicle vehicle;
  vehicle.amr_id = amr_id;
  vehicle.state = state;
  return vehicle;
}

// 处理后：订单 o1 前往取货站，车辆 r1 被它持有，另持有站点 A。
CoreStateCopy assigned_state()
{
  CoreStateCopy state;
  state.orders.emplace("o1", make_order("o1", OrderState::TO_SOURCE));
  state.vehicles.emplace("r1", make_vehicle("r1", VehicleState::ASSIGNED));
  state.amr_owners.emplace("r1", "o1");
  state.station_owners.emplace("A", "o1");
  return state;
}

// 提交被受理并立即调度的一步，期望与结果完全相符。
Sample submit_sample()
{
  Sample sample;
  sample.step.event = OrderSubmitted{"req", "A", "B", "cargo"};
  sample.step.reply = wcs_test::ExpectedReply{true, ReplyReason::NONE, "o1"};
  sample.step.order_states = {{"o1", OrderState::TO_SOURCE}};
  sample.step.commands = {SendNav{"op1", "r1", "A"}};

  sample.result.reply = Reply{true, "o1", ReplyReason::NONE};
  sample.result.commands = {SendNav{"op1", "r1", "A"}};
  sample.result.changes.events = {
    EventRecord{"o1", std::nullopt, OrderState::QUEUED, "OrderSubmitted", std::nullopt, "受理"}};
  sample.result.changes.orders.emplace("o1", make_order("o1", OrderState::TO_SOURCE));
  sample.after = assigned_state();
  return sample;
}

// 一个只被记录的装卸结果，reason 为记录的原因。
Sample record_only_sample(const std::string & reason)
{
  Sample sample;
  sample.step.event = StationFinished{"op1", StationResultCode::FAILED};
  sample.step.order_states = {{"o1", OrderState::TO_SOURCE}};
  sample.result.changes.events = {EventRecord{
      "o1", OrderState::TO_SOURCE, OrderState::TO_SOURCE, "StationFinished", std::nullopt, reason}};
  sample.after = assigned_state();
  return sample;
}

std::vector<std::string> differences_of(const Sample & sample)
{
  return wcs_test::compare_step(sample.step, sample.result, sample.after);
}

std::string joined(const std::vector<std::string> & differences)
{
  std::string text;
  for (const std::string & difference : differences) {
    text += "\n  " + difference;
  }
  return text;
}

void expect_no_difference(const std::vector<std::string> & differences)
{
  EXPECT_TRUE(differences.empty()) << joined(differences);
}

// 恰好一项差异，且包含全部给定的文字。
void expect_one_difference(
  const std::vector<std::string> & differences, const std::vector<std::string> & parts)
{
  ASSERT_EQ(differences.size(), 1u) << joined(differences);
  for (const std::string & part : parts) {
    EXPECT_NE(differences[0].find(part), std::string::npos) << differences[0];
  }
}

// 在提交样本上改一处，要求恰好报出一项差异。
void expect_change_reported(
  const std::function<void(Sample &)> & change, const std::vector<std::string> & parts)
{
  Sample sample = submit_sample();
  change(sample);
  expect_one_difference(differences_of(sample), parts);
}

// 期望命令与实际命令都换成给定的一条，改期望后要求恰好报出一项差异。
void expect_command_difference(
  const wcs_test::ExpectedCommand & expected, const Command & actual, const std::string & part)
{
  Sample sample = submit_sample();
  sample.step.commands = {expected};
  sample.result.commands = {actual};
  expect_one_difference(differences_of(sample), {"第 1 条命令", part});
}

// 带一条报警的样本：期望 order_id 和 cause，实际原因为 reason。
Sample alarm_sample(const std::string & cause, const std::string & reason)
{
  Sample sample = record_only_sample("E4：操作已放弃");
  sample.step.logged = LoggedKind::ABANDONED;
  sample.step.commands = {ExpectedAlarm{"o1", cause}};
  sample.result.commands = {RaiseAlarm{"o1", reason}};
  return sample;
}

}  // namespace

// ---------- 应答与订单状态 ----------

TEST(ScenarioCompare, Step_Matching_NoDifference)
{
  expect_no_difference(differences_of(submit_sample()));
  // 写了车辆和持有者且都相符
  Sample sample = submit_sample();
  sample.step.vehicle_states = {{"r1", VehicleState::ASSIGNED}};
  sample.step.held = {{"r1", "o1"}, {"A", "o1"}};
  expect_no_difference(differences_of(sample));
}

TEST(ScenarioCompare, Reply_AnyFieldWrong_Reported)
{
  expect_change_reported(
    [](Sample & s) {s.step.reply->accepted = false;}, {"accepted", "期望 false", "实际 true"});
  expect_change_reported(
    [](Sample & s) {s.step.reply->reason = ReplyReason::ORDER_NOT_FOUND;},
    {"reason", "期望 ORDER_NOT_FOUND", "实际 NONE"});
  expect_change_reported(
    [](Sample & s) {s.step.reply->order_id = "o2";}, {"order_id \"o2\"", "order_id \"o1\""});
  // 期望没写订单号，实际有
  expect_change_reported(
    [](Sample & s) {s.step.reply->order_id.reset();}, {"期望 order_id 无"});
  // 期望写了订单号，实际没有
  expect_change_reported(
    [](Sample & s) {s.result.reply->order_id.reset();}, {"实际 order_id 无"});
  expect_change_reported([](Sample & s) {s.result.reply.reset();}, {"期望有，实际没有"});
}

TEST(ScenarioCompare, Reply_PresentButNotExpected_Reported)
{
  Sample sample = record_only_sample("E1：过期");
  sample.step.logged = LoggedKind::STALE;
  sample.result.reply = Reply{true, std::nullopt, ReplyReason::NONE};
  expect_one_difference(differences_of(sample), {"期望没有，实际有"});
}

TEST(ScenarioCompare, OrderStates_MissingExtraOrDifferent_Reported)
{
  expect_change_reported(
    [](Sample & s) {s.step.order_states["o1"] = OrderState::LOADING;},
    {"订单状态 o1", "期望 LOADING", "实际 TO_SOURCE"});
  expect_change_reported(
    [](Sample & s) {s.step.order_states["o2"] = OrderState::QUEUED;},
    {"订单状态 o2", "实际没有"});
  expect_change_reported(
    [](Sample & s) {s.step.order_states.clear();}, {"订单状态 o1", "期望中没有列出"});
}

// ---------- 命令 ----------

TEST(ScenarioCompare, Commands_CountDiffers_Reported)
{
  Sample missing = submit_sample();
  missing.step.commands.push_back(CancelNav{"op9"});
  const std::vector<std::string> fewer = differences_of(missing);
  ASSERT_EQ(fewer.size(), 2u) << joined(fewer);
  EXPECT_EQ(fewer[0], "命令条数：期望 2 条，实际 1 条");
  EXPECT_EQ(fewer[1], "缺少第 2 条命令：CancelNav op_id=\"op9\"");

  Sample extra = submit_sample();
  extra.step.commands.clear();
  const std::vector<std::string> more = differences_of(extra);
  ASSERT_EQ(more.size(), 2u) << joined(more);
  EXPECT_EQ(more[0], "命令条数：期望 0 条，实际 1 条");
  EXPECT_EQ(more[1], "多出第 1 条命令：SendNav op_id=\"op1\" amr_id=\"r1\" target=\"A\"");
}

TEST(ScenarioCompare, Commands_TypeOrOrderDiffers_Reported)
{
  expect_command_difference(CancelNav{"op1"}, SendNav{"op1", "r1", "A"}, "实际是 SendNav");
  expect_command_difference(
    ExpectedAlarm{"o1", "E4"}, CancelNav{"op1"}, "RaiseAlarm：实际是 CancelNav");
  // 两条命令都对，顺序反了
  Sample sample = submit_sample();
  sample.step.commands = {CancelNav{"op2"}, StartTimer{"t", 10, 1}};
  sample.result.commands = {StartTimer{"t", 10, 1}, CancelNav{"op2"}};
  const std::vector<std::string> differences = differences_of(sample);
  ASSERT_EQ(differences.size(), 2u) << joined(differences);
  EXPECT_NE(differences[0].find("第 1 条命令 CancelNav"), std::string::npos);
  EXPECT_NE(differences[1].find("第 2 条命令 StartTimer"), std::string::npos);
}

TEST(ScenarioCompare, Commands_AnyFieldDiffers_Reported)
{
  const SendNav nav{"op", "r", "A"};
  expect_command_difference(SendNav{"x", "r", "A"}, nav, "的 op_id");
  expect_command_difference(SendNav{"op", "x", "A"}, nav, "的 amr_id");
  expect_command_difference(SendNav{"op", "r", "x"}, nav, "的 target");
  expect_command_difference(CancelNav{"x"}, CancelNav{"op"}, "的 op_id");
  const SendStationOp station{"op", "s", "r", OpType::LOAD, "c"};
  expect_command_difference(SendStationOp{"x", "s", "r", OpType::LOAD, "c"}, station, "的 op_id");
  expect_command_difference(
    SendStationOp{"op", "x", "r", OpType::LOAD, "c"}, station, "的 station_id");
  expect_command_difference(
    SendStationOp{"op", "s", "x", OpType::LOAD, "c"}, station, "的 amr_id");
  expect_command_difference(
    SendStationOp{"op", "s", "r", OpType::UNLOAD, "c"}, station, "的 op_type");
  expect_command_difference(
    SendStationOp{"op", "s", "r", OpType::LOAD, "x"}, station, "的 cargo_id");
  const StartTimer timer{"t", 2, 3};
  expect_command_difference(StartTimer{"x", 2, 3}, timer, "的 timer_id");
  expect_command_difference(StartTimer{"t", 9, 3}, timer, "的 duration_sec");
  expect_command_difference(StartTimer{"t", 2, 9}, timer, "的 generation");
  expect_command_difference(CancelTimer{"x"}, CancelTimer{"t"}, "的 timer_id");
}

TEST(ScenarioCompare, Alarm_MatchingPrefix_RestNotCompared)
{
  expect_no_difference(differences_of(alarm_sample("E4", "StationFinished：E4：任意后续文字")));
  expect_no_difference(differences_of(alarm_sample("E4", "StationFinished：E4：")));
}

TEST(ScenarioCompare, Alarm_OrderIdOrCauseWrong_Reported)
{
  Sample sample = alarm_sample("E4", "StationFinished：E4：说明");
  sample.step.commands = {ExpectedAlarm{"", "E4"}};
  expect_one_difference(differences_of(sample), {"的 order_id", "实际 \"o1\""});

  // cause 写错、触发源不是本事件、编号后缺少冒号、编号只是前缀的一部分
  expect_one_difference(
    differences_of(alarm_sample("T24", "StationFinished：E4：说明")),
    {"的 cause", "StationFinished：T24：", "StationFinished：E4：说明"});
  expect_one_difference(
    differences_of(alarm_sample("E4", "NavFinished：E4：说明")), {"的 cause"});
  expect_one_difference(
    differences_of(alarm_sample("E4", "StationFinished：E4 说明")), {"的 cause"});
  expect_one_difference(
    differences_of(alarm_sample("E4", "E4：StationFinished：说明")), {"的 cause"});
  expect_one_difference(differences_of(alarm_sample("E4", "")), {"的 cause"});
}

// ---------- expect_logged ----------

TEST(ScenarioCompare, Logged_EachKindMatching_NoDifference)
{
  const std::vector<std::pair<std::string, LoggedKind>> cases = {
    {"E2：重复，说明", LoggedKind::DUPLICATE}, {"E1：过期，说明", LoggedKind::STALE},
    {"E3：过期，说明", LoggedKind::STALE}, {"E4：说明", LoggedKind::ABANDONED},
    {"E5：说明", LoggedKind::ENDED}};
  for (const auto & [reason, kind] : cases) {
    Sample sample = record_only_sample(reason);
    sample.step.logged = kind;
    expect_no_difference(differences_of(sample));
  }
  // 不关联订单的记录（找不到操作）同样算只记录
  Sample sample = record_only_sample("E1：过期，找不到对应的操作");
  sample.step.logged = LoggedKind::STALE;
  sample.result.changes.events[0].order_id.reset();
  sample.result.changes.events[0].from_state.reset();
  sample.result.changes.events[0].to_state.reset();
  expect_no_difference(differences_of(sample));
}

TEST(ScenarioCompare, Logged_WrittenButNotRecordOnly_Reported)
{
  const auto reported = [](const std::function<void(Sample &)> & change,
      const std::string & part) {
      Sample sample = record_only_sample("E2：重复，说明");
      sample.step.logged = LoggedKind::DUPLICATE;
      change(sample);
      expect_one_difference(
        differences_of(sample), {"expect_logged 重复", "不是只记录", part});
    };
  reported([](Sample & s) {s.result.changes.events.clear();}, "实际没有事件记录");
  reported(
    [](Sample & s) {s.result.changes.events.push_back(s.result.changes.events[0]);},
    "事件记录有 2 条");
  reported(
    [](Sample & s) {s.result.changes.events[0].trigger = "NavFinished";}, "触发源是 NavFinished");
  reported(
    [](Sample & s) {s.result.changes.events[0].to_state = OrderState::LOADING;}, "状态有变化");
  const std::string changed = "有状态变更";
  reported(
    [](Sample & s) {s.result.changes.orders.emplace("o1", Order{});}, changed);
  reported(
    [](Sample & s) {s.result.changes.operations.emplace("op1", Operation{});}, changed);
  reported(
    [](Sample & s) {s.result.changes.holdings.emplace("o1", HeldResources{});}, changed);
  reported(
    [](Sample & s) {s.result.changes.vehicles.emplace("r1", Vehicle{});}, changed);
  reported([](Sample & s) {s.result.changes.next_order_seq = 2;}, changed);
}

TEST(ScenarioCompare, Logged_WrittenButReasonDiffers_ShowsActualReason)
{
  // 没有匹配上任何一种，或匹配到别的一种，都要报，并给出实际的原因文字
  for (const std::string reason : {"E1：过期，旧结果", "T29：正在取消", ""}) {
    Sample sample = record_only_sample(reason);
    sample.step.logged = LoggedKind::DUPLICATE;
    expect_one_difference(
      differences_of(sample), {"expect_logged 重复", "原因不相符", "\"" + reason + "\""});
  }
}

TEST(ScenarioCompare, Logged_NotWrittenButRecordOnly_Reported)
{
  const std::vector<std::pair<std::string, std::string>> cases = {
    {"E2：重复，说明", "重复"}, {"E1：过期，说明", "过期"}, {"E3：过期，说明", "过期"},
    {"E4：说明", "已放弃"}, {"E5：说明", "已结束"}};
  for (const auto & [reason, kind] : cases) {
    expect_one_difference(
      differences_of(record_only_sample(reason)), {"只被记录（" + kind + "）", reason});
  }
}

TEST(ScenarioCompare, Logged_NotWrittenOtherRecord_NoDifference)
{
  // 只记录但不属于 E1–E5 的情形（例如重复取消、拒绝取消、设备状态事件）不要求写 expect_logged
  for (const std::string reason : {"T29：正在取消", "T23：装货已下发，拒绝取消", "E6：设备上线"}) {
    expect_no_difference(differences_of(record_only_sample(reason)));
  }
}

// ---------- 车辆、持有者 ----------

TEST(ScenarioCompare, VehiclesAndHeld_NotWritten_NotCompared)
{
  Sample sample = submit_sample();
  sample.after.vehicles.at("r1").state = VehicleState::QUARANTINED;
  sample.after.amr_owners.clear();
  expect_no_difference(differences_of(sample));
}

TEST(ScenarioCompare, VehiclesAndHeld_WrittenAndWrong_Reported)
{
  const auto reported = [](const std::function<void(Sample &)> & change,
      const std::vector<std::string> & parts) {
      Sample sample = submit_sample();
      sample.step.vehicle_states = {{"r1", VehicleState::ASSIGNED}};
      sample.step.held = {{"r1", "o1"}, {"A", "o1"}};
      change(sample);
      expect_one_difference(differences_of(sample), parts);
    };
  reported(
    [](Sample & s) {s.step.vehicle_states->at("r1") = VehicleState::QUARANTINED;},
    {"车辆状态 r1", "期望 QUARANTINED", "实际 ASSIGNED"});
  reported(
    [](Sample & s) {s.step.vehicle_states->clear();}, {"车辆状态 r1", "期望中没有列出"});
  reported(
    [](Sample & s) {s.step.vehicle_states->emplace("r2", VehicleState::AVAILABLE);},
    {"车辆状态 r2", "实际没有"});
  reported(
    [](Sample & s) {s.step.held->at("A") = "o2";}, {"持有者 A", "期望 o2", "实际 o1"});
  reported([](Sample & s) {s.step.held->erase("r1");}, {"持有者 r1", "期望中没有列出"});
  reported([](Sample & s) {s.step.held->erase("A");}, {"持有者 A", "期望中没有列出"});
  reported([](Sample & s) {s.step.held->emplace("B", "o1");}, {"持有者 B", "实际没有"});
}

TEST(ScenarioCompare, Step_SeveralDifferences_AllListed)
{
  Sample sample = submit_sample();
  sample.step.reply->accepted = false;
  sample.step.order_states["o1"] = OrderState::QUEUED;
  sample.step.commands = {SendNav{"x", "y", "A"}};
  sample.step.logged = LoggedKind::STALE;
  sample.step.vehicle_states = {{"r1", VehicleState::AVAILABLE}};
  sample.step.held = std::map<std::string, std::string>{};
  const std::vector<std::string> differences = differences_of(sample);
  // 应答 1、订单 1、命令字段 2、expect_logged 1、车辆 1、持有者 2
  EXPECT_EQ(differences.size(), 8u) << joined(differences);
}

// ---------- 最终状态 ----------

TEST(ScenarioCompare, Final_Matching_NoDifference)
{
  ExpectedFinal expected;
  expected.orders["o1"] = {OrderState::TO_SOURCE, CargoLocation::SOURCE};
  expected.vehicle_states = {{"r1", VehicleState::ASSIGNED}};
  expected.held = {{"r1", "o1"}, {"A", "o1"}};
  expect_no_difference(wcs_test::compare_final(expected, assigned_state()));
  expect_no_difference(wcs_test::compare_final(ExpectedFinal{}, CoreStateCopy{}));
}

TEST(ScenarioCompare, Final_AnyPartWrong_Reported)
{
  const auto reported = [](const std::function<void(ExpectedFinal &)> & change,
      const std::vector<std::string> & parts) {
      ExpectedFinal expected;
      expected.orders["o1"] = {OrderState::TO_SOURCE, CargoLocation::SOURCE};
      expected.vehicle_states = {{"r1", VehicleState::ASSIGNED}};
      expected.held = {{"r1", "o1"}, {"A", "o1"}};
      change(expected);
      expect_one_difference(wcs_test::compare_final(expected, assigned_state()), parts);
    };
  reported(
    [](ExpectedFinal & e) {e.orders["o1"].state = OrderState::COMPLETED;},
    {"最终订单 o1", "期望 state=COMPLETED", "实际 state=TO_SOURCE"});
  reported(
    [](ExpectedFinal & e) {e.orders["o1"].cargo_location = CargoLocation::DEST;},
    {"最终订单 o1", "cargo_location=DEST", "cargo_location=SOURCE"});
  reported([](ExpectedFinal & e) {e.orders.clear();}, {"最终订单 o1", "期望中没有列出"});
  reported(
    [](ExpectedFinal & e) {e.orders["o2"] = {};}, {"最终订单 o2", "实际没有"});
  reported(
    [](ExpectedFinal & e) {e.vehicle_states["r1"] = VehicleState::AVAILABLE;},
    {"最终车辆状态 r1"});
  reported([](ExpectedFinal & e) {e.vehicle_states.clear();}, {"最终车辆状态 r1"});
  reported([](ExpectedFinal & e) {e.held["A"] = "o2";}, {"最终持有者 A"});
  reported([](ExpectedFinal & e) {e.held.erase("A");}, {"最终持有者 A", "期望中没有列出"});
}

TEST(ScenarioCompare, Held_SameIdInBothOwnerTables_Reported)
{
  Sample sample = submit_sample();
  sample.step.held = {{"r1", "o1"}, {"A", "o1"}};
  // 工作站持有者表里也出现 r1，订单号不同
  sample.after.station_owners.emplace("r1", "o2");
  expect_one_difference(differences_of(sample), {"持有者 r1", "都有这个编号", "o1、o2"});

  ExpectedFinal expected;
  expected.orders["o1"] = {OrderState::TO_SOURCE, CargoLocation::SOURCE};
  expected.vehicle_states = {{"r1", VehicleState::ASSIGNED}};
  expected.held = {{"r1", "o1"}, {"A", "o1"}};
  expect_one_difference(
    wcs_test::compare_final(expected, sample.after), {"最终持有者 r1", "都有这个编号"});
}

TEST(ScenarioCompare, Logged_NotWrittenButIgnoredEventChangedState_Reported)
{
  const std::vector<std::pair<std::string, std::string>> cases = {
    {"E2：重复，说明", "重复"}, {"E1：过期，说明", "过期"}, {"E3：过期，说明", "过期"},
    {"E4：说明", "已放弃"}};
  for (const auto & [reason, kind] : cases) {
    // 有状态变更
    Sample changed = record_only_sample(reason);
    changed.result.changes.vehicles.emplace("r1", Vehicle{});
    expect_one_difference(
      differences_of(changed), {"属于“" + kind + "”", "有状态变更", reason});
    // 之后又多了一条记录
    Sample extra = record_only_sample(reason);
    extra.result.changes.events.push_back(extra.result.changes.events[0]);
    expect_one_difference(differences_of(extra), {"属于“" + kind + "”", "事件记录有 2 条"});
  }
  // 已结束的结果可以带状态变更：按 V04 解除隔离
  Sample released = record_only_sample("E5：订单已是终态，只记录；V04：解除隔离");
  released.result.changes.vehicles.emplace("r1", Vehicle{});
  expect_no_difference(differences_of(released));
}
