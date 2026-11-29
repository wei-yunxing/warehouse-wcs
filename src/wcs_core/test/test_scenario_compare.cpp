// 场景比对函数的测试，数据全部手工构造。
// 基本做法：先有一份与结果完全相符的期望，每次只改一处，要求恰好报出对应的那一项差异。

#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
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
  CoreStateCopy before;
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

Operation make_operation(
  const std::string & op_id, const std::string & order_id, const std::string & device_id)
{
  Operation operation;
  operation.op_id = op_id;
  operation.order_id = order_id;
  operation.device_id = device_id;
  return operation;
}

// 一个只被记录的装卸结果，操作 op1 属于订单 o1，reason 为记录的原因。
Sample record_only_sample(const std::string & reason)
{
  Sample sample;
  sample.step.event = StationFinished{"op1", StationResultCode::FAILED};
  sample.step.order_states = {{"o1", OrderState::TO_SOURCE}};
  sample.result.changes.events = {EventRecord{
      "o1", OrderState::TO_SOURCE, OrderState::TO_SOURCE, "StationFinished", std::nullopt, reason}};
  sample.before = assigned_state();
  sample.before.orders.emplace("o2", make_order("o2", OrderState::QUEUED));
  sample.before.operations.emplace("op1", make_operation("op1", "o1", "A"));
  sample.after = sample.before;
  sample.step.order_states.emplace("o2", OrderState::QUEUED);
  return sample;
}

// 把只被记录的样本换成导航结果。
Sample nav_record_only_sample(const std::string & reason)
{
  Sample sample = record_only_sample(reason);
  sample.step.event = NavFinished{"op1", NavResult::FAILED, ""};
  sample.result.changes.events[0].trigger = "NavFinished";
  return sample;
}

// 把只被记录的样本换成订单 o1 的定时器。
Sample timer_record_only_sample(const std::string & reason)
{
  Sample sample = record_only_sample(reason);
  sample.step.event = TimerFired{"backoff-o1", 1};
  sample.result.changes.events[0].trigger = "TimerFired";
  return sample;
}

// 按原因选事件类型：E3 只用于定时器，其他用装卸结果（04 第 3.1 节）。
Sample logged_sample(const std::string & reason)
{
  return reason.compare(0, 2, "E3") == 0 ?
         timer_record_only_sample(reason) : record_only_sample(reason);
}

// 导航结果按 V04 解除 r1 的隔离：原订单 o1 已取消，隔离记下的操作是 op1。
// 样本中没有别的变更；o2 仍在排队。
Sample release_sample()
{
  Sample sample;
  sample.step.event = NavFinished{"op1", NavResult::CANCELED, ""};
  sample.step.order_states = {{"o1", OrderState::CANCELED}, {"o2", OrderState::QUEUED}};
  sample.before.orders.emplace("o1", make_order("o1", OrderState::CANCELED));
  sample.before.orders.emplace("o2", make_order("o2", OrderState::QUEUED));
  sample.before.operations.emplace("op1", make_operation("op1", "o1", "r1"));
  Vehicle quarantined = make_vehicle("r1", VehicleState::QUARANTINED);
  quarantined.quarantine_op_id = "op1";
  sample.before.vehicles.emplace("r1", quarantined);
  sample.before.vehicles.emplace("r2", make_vehicle("r2", VehicleState::AVAILABLE));

  sample.after = sample.before;
  sample.after.vehicles.at("r1") = make_vehicle("r1", VehicleState::AVAILABLE);
  sample.result.changes.vehicles.emplace("r1", sample.after.vehicles.at("r1"));
  sample.result.changes.events = {EventRecord{
      "o1", OrderState::CANCELED, OrderState::CANCELED, "NavFinished", std::nullopt,
      "E5：订单已是终态，只记录；V04：解除隔离"}};
  return sample;
}

// 在样本中加入同一次处理里的调度：把 order_id 分配给 amr_id。
void add_scheduled_order(
  Sample & sample, const std::string & order_id, const std::string & amr_id)
{
  const std::string op_id = order_id + "-nav";
  sample.step.order_states[order_id] = OrderState::TO_SOURCE;
  sample.step.commands.push_back(SendNav{op_id, amr_id, "A"});
  sample.after.orders[order_id] = make_order(order_id, OrderState::TO_SOURCE);
  sample.after.vehicles[amr_id] = make_vehicle(amr_id, VehicleState::ASSIGNED);
  sample.after.amr_owners[amr_id] = order_id;
  ChangeSet & changes = sample.result.changes;
  changes.orders[order_id] = sample.after.orders.at(order_id);
  changes.operations[op_id] = make_operation(op_id, order_id, amr_id);
  changes.holdings[order_id] = HeldResources{};
  changes.vehicles[amr_id] = sample.after.vehicles.at(amr_id);
  changes.events.push_back(
    EventRecord{
      order_id, OrderState::QUEUED, OrderState::TO_SOURCE, "SchedulePoll", std::nullopt,
      "T03：调度"});
  sample.result.commands.push_back(SendNav{op_id, amr_id, "A"});
}

// 解除隔离，并立即把 r1 分配给排队的 o2。
Sample release_and_schedule_sample()
{
  Sample sample = release_sample();
  add_scheduled_order(sample, "o2", "r1");
  return sample;
}

std::vector<std::string> differences_of(const Sample & sample)
{
  return wcs_test::compare_step(sample.step, sample.before, sample.result, sample.after);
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
    Sample sample = logged_sample(reason);
    sample.step.logged = kind;
    expect_no_difference(differences_of(sample));
  }
  // 导航结果同样适用
  Sample sample = nav_record_only_sample("E1：过期，说明");
  sample.step.logged = LoggedKind::STALE;
  expect_no_difference(differences_of(sample));
}

TEST(ScenarioCompare, Logged_StalePrefixOfOtherEvent_Reported)
{
  const std::vector<Sample> samples = {
    timer_record_only_sample("E1：过期，说明"), nav_record_only_sample("E3：过期，说明"),
    record_only_sample("E3：过期，说明")};
  for (Sample sample : samples) {
    // 没写 expect_logged：仍要认出是“过期”
    expect_one_difference(differences_of(sample), {"只被记录（过期）"});
    sample.step.logged = LoggedKind::STALE;
    expect_one_difference(differences_of(sample), {"expect_logged 过期", "原因不相符"});
  }
}

// ---------- 记录关联的订单 ----------

namespace
{

// 写了 expect_logged 的重复结果，改记录的一处后要求恰好报一项。
void expect_association_reported(
  const std::function<void(EventRecord &)> & change, const std::vector<std::string> & parts)
{
  Sample sample = record_only_sample("E2：重复，说明");
  sample.step.logged = LoggedKind::DUPLICATE;
  change(sample.result.changes.events[0]);
  expect_one_difference(differences_of(sample), parts);
}

// 操作查不到的过期结果，记录不关联订单。
Sample unknown_operation_sample()
{
  Sample sample = record_only_sample("E1：过期，找不到对应的操作");
  sample.step.logged = LoggedKind::STALE;
  sample.step.event = StationFinished{"unknown", StationResultCode::FAILED};
  EventRecord & record = sample.result.changes.events[0];
  record.order_id.reset();
  record.from_state.reset();
  record.to_state.reset();
  return sample;
}

}  // namespace

TEST(ScenarioCompare, LoggedOrder_AssociationLost_Reported)
{
  expect_association_reported(
    [](EventRecord & record) {
      record.order_id.reset();
      record.from_state.reset();
      record.to_state.reset();
    },
    {"expect_logged 重复", "记录应关联订单 o1，状态 TO_SOURCE", "order_id 无，状态 无 -> 无"});
  // 导航结果同样核对
  Sample nav = nav_record_only_sample("E4：说明");
  nav.step.logged = LoggedKind::ABANDONED;
  nav.result.changes.events[0].order_id.reset();
  expect_one_difference(differences_of(nav), {"记录应关联订单 o1"});
}

TEST(ScenarioCompare, LoggedOrder_OtherOrder_Reported)
{
  expect_association_reported(
    [](EventRecord & record) {record.order_id = "o2";}, {"记录应关联订单 o1", "order_id \"o2\""});
  // 连状态也写成另一个订单的
  expect_association_reported(
    [](EventRecord & record) {
      record.order_id = "o2";
      record.from_state = OrderState::QUEUED;
      record.to_state = OrderState::QUEUED;
    },
    {"记录应关联订单 o1", "QUEUED -> QUEUED"});
}

TEST(ScenarioCompare, LoggedOrder_StateDiffers_Reported)
{
  expect_association_reported(
    [](EventRecord & record) {
      record.from_state = OrderState::LOADING;
      record.to_state = OrderState::LOADING;
    },
    {"状态 TO_SOURCE，实际", "LOADING -> LOADING"});
  expect_association_reported(
    [](EventRecord & record) {
      record.from_state.reset();
      record.to_state.reset();
    },
    {"状态 TO_SOURCE，实际", "无 -> 无"});
}

TEST(ScenarioCompare, LoggedOrder_UnknownOperation_MustBeEmpty)
{
  expect_no_difference(differences_of(unknown_operation_sample()));
  Sample with_order = unknown_operation_sample();
  with_order.result.changes.events[0].order_id = "o1";
  expect_one_difference(differences_of(with_order), {"查不到这个操作", "order_id \"o1\""});
  Sample with_state = unknown_operation_sample();
  with_state.result.changes.events[0].from_state = OrderState::TO_SOURCE;
  with_state.result.changes.events[0].to_state = OrderState::TO_SOURCE;
  expect_one_difference(differences_of(with_state), {"查不到这个操作", "TO_SOURCE -> TO_SOURCE"});
  // 操作查得到，它的订单却不存在
  Sample missing_order = record_only_sample("E2：重复，说明");
  missing_order.step.logged = LoggedKind::DUPLICATE;
  missing_order.before.orders.erase("o1");
  expect_one_difference(differences_of(missing_order), {"对应不到处理前的订单"});
  // 既不是设备结果也不是定时器（解析器不允许这样写）：没有可核对的订单，报差异
  Sample request = record_only_sample("E2：重复，说明");
  request.step.logged = LoggedKind::DUPLICATE;
  request.step.event = DeviceOnline{"A"};
  request.result.changes.events[0].trigger = "DeviceOnline";
  expect_one_difference(differences_of(request), {"对应不到处理前的订单"});
}

TEST(ScenarioCompare, LoggedOrder_Timer_CheckedByTimerId)
{
  const auto with_timer = [](const std::string & timer_id) {
      Sample sample = timer_record_only_sample("E3：过期，说明");
      sample.step.logged = LoggedKind::STALE;
      sample.step.event = TimerFired{timer_id, 1};
      return sample;
    };
  expect_no_difference(differences_of(with_timer("backoff-o1")));
  expect_no_difference(differences_of(with_timer("cancel-o1")));
  // 是另一个订单的定时器
  expect_one_difference(differences_of(with_timer("backoff-o2")), {"记录应关联订单 o2"});
  expect_one_difference(differences_of(with_timer("cancel-o2")), {"记录应关联订单 o2"});
  // 订单不存在、编号认不出：都不该记为过期，记录不关联订单也不行
  for (const std::string timer_id : {"backoff-o9", "cancel-", "o1", ""}) {
    Sample sample = with_timer(timer_id);
    expect_one_difference(differences_of(sample), {"对应不到处理前的订单"});
    sample.result.changes.events[0].order_id.reset();
    sample.result.changes.events[0].from_state.reset();
    sample.result.changes.events[0].to_state.reset();
    expect_one_difference(differences_of(sample), {"对应不到处理前的订单"});
  }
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
      differences_of(logged_sample(reason)), {"只被记录（" + kind + "）", reason});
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
    {"E4：说明", "已放弃"}, {"E5：说明", "已结束"}};
  for (const auto & [reason, kind] : cases) {
    // 有状态变更
    Sample changed = logged_sample(reason);
    changed.result.changes.vehicles.emplace("r1", Vehicle{});
    expect_one_difference(
      differences_of(changed), {"属于“" + kind + "”", "有状态变更", reason});
    // 之后又多了一条记录
    Sample extra = logged_sample(reason);
    extra.result.changes.events.push_back(extra.result.changes.events[0]);
    expect_one_difference(
      differences_of(extra), {"第 1 条记录属于“" + kind + "”", "事件记录有 2 条"});
    // 前面另有一条别的记录，也不能绕过
    Sample later = logged_sample("T29：正在取消");
    later.result.changes.events.push_back(later.result.changes.events[0]);
    later.result.changes.events[1].reason = reason;
    expect_one_difference(
      differences_of(later), {"第 2 条记录属于“" + kind + "”", "事件记录有 2 条"});
  }
}

// ---------- 导航结果解除隔离 ----------

namespace
{

// 在“解除并立即分配”的样本上改一处，要求恰好报出一项差异，说明不成立的条件。
void expect_release_rejected(
  const std::function<void(Sample &)> & change, const std::string & part)
{
  Sample sample = release_and_schedule_sample();
  change(sample);
  expect_one_difference(
    differences_of(sample), {"第 1 条记录属于“已结束”", "不是导航结果解除隔离：" + part});
}

}  // namespace

TEST(ScenarioCompare, Released_ByNavResult_NoDifference)
{
  expect_no_difference(differences_of(release_sample()));
  expect_no_difference(differences_of(release_and_schedule_sample()));
  // 同一次处理中分配了两单，另一台车也有变更
  Sample two_orders = release_and_schedule_sample();
  add_scheduled_order(two_orders, "o3", "r2");
  expect_no_difference(differences_of(two_orders));
}

TEST(ScenarioCompare, Released_ExpectedButOnlyRecorded_Reported)
{
  // 车辆因 op1 隔离，op1 的导航结果到达，内核只记录，场景也写了“已结束”
  Sample sample = release_sample();
  sample.step.logged = LoggedKind::ENDED;
  sample.after = sample.before;
  sample.result.changes.vehicles.clear();
  sample.result.changes.events[0].reason = "E5：订单已是终态，只记录";
  expect_one_difference(
    differences_of(sample), {"expect_logged 已结束", "车辆 r1 因操作 op1 隔离", "应当按 V04 解除"});
  // 隔离记下的是另一个操作、车不在隔离中：只记录是对的
  Sample other_op = sample;
  other_op.before.vehicles.at("r1").quarantine_op_id = "op9";
  expect_no_difference(differences_of(other_op));
  Sample not_quarantined = sample;
  not_quarantined.before.vehicles.at("r1") = make_vehicle("r1", VehicleState::ASSIGNED);
  expect_no_difference(differences_of(not_quarantined));
  // 装卸结果不解除隔离
  Sample station = sample;
  station.step.event = StationFinished{"op1", StationResultCode::SUCCEEDED};
  station.result.changes.events[0].trigger = "StationFinished";
  expect_no_difference(differences_of(station));
}

TEST(ScenarioCompare, Released_ByStationResult_Reported)
{
  expect_release_rejected(
    [](Sample & s) {
      s.step.event = StationFinished{"op1", StationResultCode::SUCCEEDED};
      s.result.changes.events[0].trigger = "StationFinished";
    },
    "输入不是导航结果");
  Sample only_vehicle = release_sample();
  only_vehicle.step.event = StationFinished{"op1", StationResultCode::SUCCEEDED};
  only_vehicle.result.changes.events[0].trigger = "StationFinished";
  expect_one_difference(differences_of(only_vehicle), {"输入不是导航结果"});
}

TEST(ScenarioCompare, Released_AfterReassigned_Reported)
{
  // 车已分配给 o2，同一结果再次到达，却带着原订单的变更
  Sample sample = release_sample();
  add_scheduled_order(sample, "o2", "r1");
  sample.before = sample.after;
  sample.result = HandleResult{};
  sample.step.commands.clear();
  sample.result.changes.events = {EventRecord{
      "o1", OrderState::CANCELED, OrderState::CANCELED, "NavFinished", std::nullopt,
      "E5：订单已是终态，只记录"}};
  sample.result.changes.orders.emplace("o1", sample.before.orders.at("o1"));
  expect_one_difference(differences_of(sample), {"处理前没有车辆因操作 op1 隔离"});
}

TEST(ScenarioCompare, Released_OtherQuarantineOp_Reported)
{
  expect_release_rejected(
    [](Sample & s) {s.before.vehicles.at("r1").quarantine_op_id = "op9";},
    "处理前没有车辆因操作 op1 隔离");
  // 操作号留着，但车并不在隔离中
  expect_release_rejected(
    [](Sample & s) {s.before.vehicles.at("r1").state = VehicleState::ASSIGNED;},
    "处理前没有车辆因操作 op1 隔离");
}

TEST(ScenarioCompare, Released_StillQuarantined_Reported)
{
  expect_release_rejected(
    [](Sample & s) {s.after.vehicles.at("r1").state = VehicleState::QUARANTINED;},
    "车辆 r1 没有解除隔离");
  expect_release_rejected(
    [](Sample & s) {s.after.vehicles.erase("r1");}, "车辆 r1 没有解除隔离");
  expect_release_rejected(
    [](Sample & s) {s.result.changes.vehicles.erase("r1");}, "变更集中没有车辆 r1");
}

TEST(ScenarioCompare, Released_RecordNotMatching_Reported)
{
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events[0].trigger = "SchedulePoll";},
    "记录的触发源是 SchedulePoll");
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events[0].order_id.reset();}, "记录没有关联操作所属的订单");
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events[0].order_id = "o2";}, "记录没有关联操作所属的订单");
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events[0].from_state = OrderState::FAILED;},
    "记录没有关联操作所属的订单");
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events[0].to_state = OrderState::FAILED;},
    "记录没有关联操作所属的订单");
  expect_release_rejected(
    [](Sample & s) {
      s.before.orders.at("o1").state = OrderState::CANCELING;
      s.result.changes.events[0].from_state = OrderState::CANCELING;
      s.result.changes.events[0].to_state = OrderState::CANCELING;
    },
    "操作所属的订单不是终态");
  expect_release_rejected(
    [](Sample & s) {s.before.operations.clear();}, "处理前没有操作 op1");
  expect_release_rejected(
    [](Sample & s) {s.before.orders.erase("o1");}, "处理前没有操作所属的订单 o1");
}

TEST(ScenarioCompare, Released_OtherRecordNotScheduling_Reported)
{
  const std::string part = "第 2 条记录不是调度";
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events[1].trigger = "NavFinished";}, part);
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events[1].order_id.reset();}, part);
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events[1].from_state = OrderState::CANCELED;}, part);
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events[1].to_state = OrderState::LOADING;}, part);
  // 调度记录的原因又写成已结束
  Sample sample = release_and_schedule_sample();
  sample.result.changes.events[1].reason = "E5：说明";
  expect_one_difference(differences_of(sample), {"第 2 条记录属于“已结束”"});
}

TEST(ScenarioCompare, Released_UnrelatedChange_Reported)
{
  expect_release_rejected(
    [](Sample & s) {s.result.changes.orders.emplace("o1", s.before.orders.at("o1"));},
    "无关的订单变更 o1");
  expect_release_rejected(
    [](Sample & s) {s.result.changes.operations.emplace("op1", s.before.operations.at("op1"));},
    "无关的操作变更 op1");
  expect_release_rejected(
    [](Sample & s) {s.result.changes.holdings.emplace("o1", HeldResources{});},
    "无关的持有关系变更 o1");
  // 别的车：没有持有者，或持有者不是本次调度的订单
  expect_release_rejected(
    [](Sample & s) {s.result.changes.vehicles.emplace("r2", Vehicle{});}, "无关的车辆变更 r2");
  expect_release_rejected(
    [](Sample & s) {
      s.result.changes.vehicles.emplace("r2", Vehicle{});
      s.after.amr_owners.emplace("r2", "o1");
    },
    "无关的车辆变更 r2");
  expect_release_rejected(
    [](Sample & s) {s.result.changes.next_order_seq = 3;}, "订单序号有变更");
}
