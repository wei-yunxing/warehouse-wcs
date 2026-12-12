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
#include "wcs_core/events.hpp"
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

// 属于订单 o1 的装卸操作 op1，设备是工作站 A。
Operation make_station_operation(
  OpType type, OperationStatus status, const std::optional<TerminalResult> & terminal_result)
{
  Operation operation = make_operation("op1", "o1", "A");
  operation.op_type = type;
  operation.status = status;
  operation.terminal_result = terminal_result;
  return operation;
}

// 操作 op1 的装卸结果只被记录，没有任何状态变更。处理前订单 o1 处于 state、
// 当前操作为 active_op_id，另有排队的 o2；reason 为记录的原因。
// 处理前的状态是否真的应当只记录，由下面各种样本保证。
Sample record_only_sample(
  OrderState state, const std::optional<std::string> & active_op_id, const Operation & operation,
  const std::string & reason)
{
  Sample sample;
  sample.step.event = StationFinished{"op1", StationResultCode::FAILED};
  sample.step.order_states = {{"o1", state}, {"o2", OrderState::QUEUED}};
  sample.result.changes.events = {
    EventRecord{"o1", state, state, "StationFinished", std::nullopt, reason}};
  Order order = make_order("o1", state);
  order.active_op_id = active_op_id;
  sample.before.orders.emplace("o1", order);
  sample.before.orders.emplace("o2", make_order("o2", OrderState::QUEUED));
  sample.before.operations.emplace("op1", operation);
  sample.after = sample.before;
  return sample;
}

// 重复：装货被拒后等待重试，op1 已有终结结果（T11 之后）。
Sample duplicate_sample(const std::string & reason = "E2：重复，说明")
{
  return record_only_sample(
    OrderState::LOADING, "op1",
    make_station_operation(OpType::LOAD, OperationStatus::FAILED, TerminalResult::REJECTED),
    reason);
}

// 过期的设备结果：op1 不是当前操作。
Sample stale_sample(const std::string & reason = "E1：过期，说明")
{
  return record_only_sample(
    OrderState::LOADING, "op2",
    make_station_operation(OpType::LOAD, OperationStatus::ISSUED, std::nullopt), reason);
}

// 过期的设备结果：op1 是当前操作，但已不处于 ISSUED，也没有终结结果（例如 M4 的硬超时转人工）。
Sample undetermined_sample(const std::string & reason = "E1：过期，说明")
{
  return record_only_sample(
    OrderState::NEEDS_RECONCILIATION, "op1",
    make_station_operation(OpType::LOAD, OperationStatus::UNDETERMINED, std::nullopt), reason);
}

// 过期的设备结果：查不到操作，记录不关联订单。
Sample unknown_operation_sample(const std::string & reason = "E1：过期，说明")
{
  Sample sample = duplicate_sample(reason);
  sample.step.event = StationFinished{"unknown", StationResultCode::FAILED};
  EventRecord & record = sample.result.changes.events[0];
  record.order_id.reset();
  record.from_state.reset();
  record.to_state.reset();
  return sample;
}

// 过期的定时器：订单 o1 的代次是 2，定时器带的是 1。
Sample stale_timer_sample(const std::string & reason = "E3：过期，说明")
{
  Sample sample = duplicate_sample(reason);
  sample.step.event = TimerFired{"backoff-o1", 1};
  sample.result.changes.events[0].trigger = "TimerFired";
  sample.before.orders.at("o1").timer_generation = 2;
  sample.after = sample.before;
  return sample;
}

// 已放弃：装货 FAULT 后核验货在车上，op1 已放弃，当前操作是 op2（T21 之后）。
Sample abandoned_sample(const std::string & reason = "E4：说明")
{
  return record_only_sample(
    OrderState::TO_DEST, "op2",
    make_station_operation(OpType::LOAD, OperationStatus::ABANDONED, TerminalResult::FAULT),
    reason);
}

// 已结束：卸货成功后订单完成，同一结果再次到达。
Sample ended_sample(const std::string & reason = "E5：说明")
{
  return record_only_sample(
    OrderState::COMPLETED, "op1",
    make_station_operation(OpType::UNLOAD, OperationStatus::SUCCEEDED, TerminalResult::SUCCEEDED),
    reason);
}

// 当前操作 op1 处于 ISSUED，结果应当正常处理：不属于任何一种只记录。
Sample current_operation_sample(const std::string & reason)
{
  return record_only_sample(
    OrderState::LOADING, "op1",
    make_station_operation(OpType::LOAD, OperationStatus::ISSUED, std::nullopt), reason);
}

// 把装卸结果的样本换成导航结果，其余不变。
Sample as_nav_result(Sample sample)
{
  Operation & operation = sample.before.operations.at("op1");
  operation.op_type = OpType::NAV_DEST;
  operation.device_id = "r1";
  sample.after = sample.before;
  sample.step.event = NavFinished{"op1", NavResult::FAILED, ""};
  sample.result.changes.events[0].trigger = "NavFinished";
  return sample;
}

// 一种“只记录”：种类、名字、前提成立且记录正确的样本（没写 expect_logged）。
struct LoggedCase
{
  LoggedKind kind;
  std::string name;
  Sample sample;
};

std::vector<LoggedCase> logged_cases()
{
  return {
    {LoggedKind::DUPLICATE, "重复", duplicate_sample()},
    {LoggedKind::STALE, "过期", stale_sample()},
    {LoggedKind::STALE, "过期", undetermined_sample()},
    {LoggedKind::STALE, "过期", unknown_operation_sample()},
    {LoggedKind::STALE, "过期", stale_timer_sample()},
    {LoggedKind::ABANDONED, "已放弃", abandoned_sample()},
    {LoggedKind::ENDED, "已结束", ended_sample()}};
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
  Sample sample = abandoned_sample("E4：操作已放弃");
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
  Sample sample = stale_sample();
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
  for (LoggedCase & logged : logged_cases()) {
    logged.sample.step.logged = logged.kind;
    expect_no_difference(differences_of(logged.sample));
  }
  // 导航结果同样适用
  Sample sample = as_nav_result(stale_sample());
  sample.step.logged = LoggedKind::STALE;
  expect_no_difference(differences_of(sample));
}

TEST(ScenarioCompare, Logged_StalePrefixOfOtherEvent_Reported)
{
  const std::vector<Sample> samples = {
    stale_timer_sample("E1：过期，说明"), as_nav_result(stale_sample("E3：过期，说明")),
    stale_sample("E3：过期，说明")};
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
  Sample sample = duplicate_sample();
  sample.step.logged = LoggedKind::DUPLICATE;
  change(sample.result.changes.events[0]);
  expect_one_difference(differences_of(sample), parts);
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
    {"expect_logged 重复", "记录应关联订单 o1，状态 LOADING", "order_id 无，状态 无 -> 无"});
  // 导航结果同样核对
  Sample nav = as_nav_result(abandoned_sample());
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
      record.from_state = OrderState::TO_SOURCE;
      record.to_state = OrderState::TO_SOURCE;
    },
    {"状态 LOADING，实际", "TO_SOURCE -> TO_SOURCE"});
  expect_association_reported(
    [](EventRecord & record) {
      record.from_state.reset();
      record.to_state.reset();
    },
    {"状态 LOADING，实际", "无 -> 无"});
}

TEST(ScenarioCompare, LoggedOrder_UnknownOperation_MustBeEmpty)
{
  const auto written_sample = []() {
      Sample sample = unknown_operation_sample();
      sample.step.logged = LoggedKind::STALE;
      return sample;
    };
  expect_no_difference(differences_of(written_sample()));
  Sample with_order = written_sample();
  with_order.result.changes.events[0].order_id = "o1";
  expect_one_difference(differences_of(with_order), {"查不到这个操作", "order_id \"o1\""});
  Sample with_state = written_sample();
  with_state.result.changes.events[0].from_state = OrderState::TO_SOURCE;
  with_state.result.changes.events[0].to_state = OrderState::TO_SOURCE;
  expect_one_difference(differences_of(with_state), {"查不到这个操作", "TO_SOURCE -> TO_SOURCE"});
  // 操作查得到，它的订单却不存在
  Sample missing_order = duplicate_sample();
  missing_order.step.logged = LoggedKind::DUPLICATE;
  missing_order.before.orders.erase("o1");
  expect_one_difference(
    differences_of(missing_order), {"不属于任何一种只记录", "所属的订单 o1 不存在"});
  // 既不是设备结果也不是定时器（解析器不允许这样写）：没有可核对的订单，报差异
  Sample request = duplicate_sample();
  request.step.logged = LoggedKind::DUPLICATE;
  request.step.event = DeviceOnline{"A"};
  request.result.changes.events[0].trigger = "DeviceOnline";
  expect_one_difference(differences_of(request), {"不属于任何一种只记录", "不受 E1–E5 约束"});
}

TEST(ScenarioCompare, LoggedOrder_Timer_CheckedByTimerId)
{
  // 两个订单的代次都是 2，定时器带的是 1：只要对应得到订单就是过期
  const auto with_timer = [](const std::string & timer_id) {
      Sample sample = stale_timer_sample();
      sample.step.logged = LoggedKind::STALE;
      sample.step.event = TimerFired{timer_id, 1};
      sample.before.orders.at("o2").timer_generation = 2;
      sample.after = sample.before;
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
      Sample sample = duplicate_sample();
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
    [](Sample & s) {s.result.changes.events[0].to_state = OrderState::TO_DEST;}, "状态有变化");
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
    Sample sample = duplicate_sample(reason);
    sample.step.logged = LoggedKind::DUPLICATE;
    expect_one_difference(
      differences_of(sample), {"expect_logged 重复", "原因不相符", "\"" + reason + "\""});
  }
}

TEST(ScenarioCompare, Logged_NotWrittenButRecordOnly_Reported)
{
  for (const LoggedCase & logged : logged_cases()) {
    expect_one_difference(
      differences_of(logged.sample),
      {"只被记录（" + logged.name + "）", logged.sample.result.changes.events[0].reason});
  }
}

TEST(ScenarioCompare, Logged_NotWrittenOtherRecord_NoDifference)
{
  // 只记录但不属于 E1–E5 的情形（例如重复取消、拒绝取消、设备状态事件）不要求写 expect_logged
  const auto with_event = [](OrderState state, const Event & event, const std::string & reason) {
      Sample sample = record_only_sample(
        state, "op1",
        make_station_operation(OpType::LOAD, OperationStatus::ISSUED, std::nullopt), reason);
      sample.step.event = event;
      sample.result.changes.events[0].trigger = event_type_name(event);
      return sample;
    };
  Sample canceling =
    with_event(OrderState::CANCELING, CancelRequested{"o1"}, "T29：正在取消");
  canceling.before.operations.at("op1").op_type = OpType::NAV_SOURCE;  // 取消中的是导航
  canceling.after = canceling.before;
  expect_no_difference(differences_of(canceling));
  expect_no_difference(
    differences_of(
      with_event(OrderState::LOADING, CancelRequested{"o1"}, "T23：当前订单状态不允许取消")));
  expect_no_difference(
    differences_of(with_event(OrderState::LOADING, DeviceOnline{"A"}, "E6：设备上线")));
}

// ---------- 与处理前的状态是否相符 ----------

namespace
{

// 期望和记录原因一起写成 kind，按处理前的状态却不是：恰好报一项，说明应当是什么。
void expect_contradiction_reported(
  Sample sample, LoggedKind kind, const std::string & reason,
  const std::vector<std::string> & parts)
{
  sample.step.logged = kind;
  sample.result.changes.events[0].reason = reason;
  std::vector<std::string> all = parts;
  all.push_back("expect_logged " + wcs_test::logged_kind_name(kind));
  expect_one_difference(differences_of(sample), all);
}

// 同一份样本按应当的种类写，没有差异：说明上面报的只是种类不符。
void expect_kind_accepted(Sample sample, LoggedKind kind, const std::string & reason)
{
  sample.step.logged = kind;
  sample.result.changes.events[0].reason = reason;
  expect_no_difference(differences_of(sample));
}

// 操作已放弃，订单也已是终态。
Sample abandoned_and_ended_sample()
{
  return record_only_sample(
    OrderState::COMPLETED, "op1",
    make_station_operation(OpType::UNLOAD, OperationStatus::ABANDONED, TerminalResult::FAULT), "");
}

// 操作已有终结结果，也不再是当前操作。
Sample duplicate_and_replaced_sample()
{
  return record_only_sample(
    OrderState::LOADING, "op2",
    make_station_operation(OpType::LOAD, OperationStatus::FAILED, TerminalResult::REJECTED), "");
}

}  // namespace

TEST(ScenarioCompare, Facts_SeveralKindsApply_FirstInOrderWins)
{
  const Sample abandoned_and_ended = abandoned_and_ended_sample();
  expect_kind_accepted(abandoned_and_ended, LoggedKind::ABANDONED, "E4：说明");
  expect_contradiction_reported(
    abandoned_and_ended, LoggedKind::ENDED, "E5：说明", {"应当属于“已放弃”（操作 op1 已放弃）"});
  // 已放弃的操作留有终结结果
  expect_contradiction_reported(
    abandoned_sample(), LoggedKind::DUPLICATE, "E2：重复，说明", {"应当属于“已放弃”"});
  // 终态订单的操作留有终结结果
  expect_contradiction_reported(
    ended_sample(), LoggedKind::DUPLICATE, "E2：重复，说明",
    {"应当属于“已结束”（订单 o1 已是终态 COMPLETED）"});
  const Sample duplicate_and_replaced = duplicate_and_replaced_sample();
  expect_kind_accepted(duplicate_and_replaced, LoggedKind::DUPLICATE, "E2：重复，说明");
  expect_contradiction_reported(
    duplicate_and_replaced, LoggedKind::STALE, "E1：过期，说明",
    {"应当属于“重复”（操作 op1 已有终结结果）"});
}

TEST(ScenarioCompare, Facts_OnlyTerminalStates_Ended)
{
  const Operation issued =
    make_station_operation(OpType::LOAD, OperationStatus::ISSUED, std::nullopt);
  for (const OrderState state :
    {OrderState::COMPLETED, OrderState::FAILED, OrderState::CANCELED})
  {
    expect_kind_accepted(
      record_only_sample(state, "op1", issued, ""), LoggedKind::ENDED, "E5：说明");
  }
  for (const OrderState state :
    {OrderState::QUEUED, OrderState::TO_SOURCE, OrderState::LOADING, OrderState::TO_DEST,
      OrderState::UNLOADING, OrderState::CANCELING, OrderState::NEEDS_RECONCILIATION})
  {
    expect_contradiction_reported(
      record_only_sample(state, "op1", issued, ""), LoggedKind::ENDED, "E5：说明",
      {"不属于任何一种只记录"});
  }
}

TEST(ScenarioCompare, Facts_StaleRecordedAsDuplicate_Reported)
{
  const std::string reason = "E2：重复，说明";
  expect_contradiction_reported(
    stale_sample(), LoggedKind::DUPLICATE, reason,
    {"应当属于“过期”（操作 op1 不是订单 o1 的当前操作）"});
  // 状态为 UNDETERMINED 不等于已有终结结果
  expect_contradiction_reported(
    undetermined_sample(), LoggedKind::DUPLICATE, reason,
    {"应当属于“过期”（操作 op1 不处于 ISSUED）"});
  expect_contradiction_reported(
    unknown_operation_sample(), LoggedKind::DUPLICATE, reason,
    {"应当属于“过期”（查不到操作 unknown）"});
}

TEST(ScenarioCompare, Facts_NotInterceptedButRecorded_Reported)
{
  // 当前操作处于 ISSUED：应当正常处理，写成哪一种都不对
  const std::vector<std::pair<LoggedKind, std::string>> kinds = {
    {LoggedKind::DUPLICATE, "E2：重复，说明"}, {LoggedKind::STALE, "E1：过期，说明"},
    {LoggedKind::ABANDONED, "E4：说明"}, {LoggedKind::ENDED, "E5：说明"}};
  for (const auto & [kind, reason] : kinds) {
    expect_contradiction_reported(
      current_operation_sample(""), kind, reason,
      {"不属于任何一种只记录（操作 op1 是订单 o1 的当前操作，处于 ISSUED）"});
    // 没写 expect_logged 同样要报
    expect_one_difference(
      differences_of(current_operation_sample(reason)),
      {"第 1 条记录属于", "不属于任何一种只记录", reason});
  }
  // 代次相同的定时器
  Sample timer = stale_timer_sample();
  timer.step.event = TimerFired{"backoff-o1", 2};
  expect_contradiction_reported(
    timer, LoggedKind::STALE, "E3：过期，说明",
    {"不属于任何一种只记录（定时器代次 2，订单 o1 代次 2）"});
  expect_one_difference(differences_of(timer), {"第 1 条记录属于“过期”"});
}

TEST(ScenarioCompare, Facts_TimerOfEndedOrder_JudgedByGenerationOnly)
{
  // 订单已是终态，定时器仍只按代次判断
  Sample sample = ended_sample();
  sample.before.orders.at("o1").timer_generation = 2;
  sample.after = sample.before;
  sample.step.event = TimerFired{"backoff-o1", 1};
  sample.result.changes.events[0].trigger = "TimerFired";
  expect_kind_accepted(sample, LoggedKind::STALE, "E3：过期，说明");
  expect_contradiction_reported(
    sample, LoggedKind::ENDED, "E5：说明", {"应当属于“过期”（定时器代次 1，订单 o1 代次 2）"});
  sample.step.event = TimerFired{"backoff-o1", 2};
  expect_contradiction_reported(
    sample, LoggedKind::ENDED, "E5：说明", {"不属于任何一种只记录"});
}

TEST(ScenarioCompare, Facts_LaterRecordInterceptedKind_Reported)
{
  // 正常处理的事件，后面夹带一条“重复”记录
  Sample sample = current_operation_sample("T10：说明");
  sample.result.changes.events.push_back(sample.result.changes.events[0]);
  sample.result.changes.events[1].reason = "E2：重复，说明";
  expect_one_difference(
    differences_of(sample), {"第 2 条记录属于“重复”", "不属于任何一种只记录"});
}

TEST(ScenarioCompare, Facts_InterceptedButProcessed_Reported)
{
  // 处理前的状态要求只记录，内核却照常推进，记录里没有任何 E 编号
  for (const LoggedCase & logged : logged_cases()) {
    Sample sample = logged.sample;
    EventRecord & record = sample.result.changes.events[0];
    record.reason = "T10：照常推进";
    // 只写了一条别的记录
    expect_one_difference(
      differences_of(sample),
      {"应当属于“" + logged.name + "”", "记录的原因却不是这一种", "T10：照常推进"});
    // 还改了订单状态
    record.order_id = "o1";
    record.from_state = OrderState::LOADING;
    record.to_state = OrderState::TO_DEST;
    expect_one_difference(
      differences_of(sample), {"应当属于“" + logged.name + "”", "却不是只记录", "状态有变化"});
    // 什么都没留下
    sample.result.changes.events.clear();
    expect_one_difference(
      differences_of(sample), {"应当属于“" + logged.name + "”", "事件记录有 0 条"});
  }
}

TEST(ScenarioCompare, Facts_InvalidNavResult_NotIntercepted)
{
  // 非法取值不是终结结果，不能记成已结束，也不解除隔离
  Sample sample = release_sample();
  sample.step.event = NavFinished{"op1", static_cast<NavResult>(99), ""};
  expect_one_difference(
    differences_of(sample), {"第 1 条记录属于“已结束”", "导航结果不是合法取值"});
  sample.result.changes.events[0].reason = "导航结果不是合法取值，不处理，需要人工核查";
  expect_no_difference(differences_of(sample));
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
  for (const LoggedCase & logged : logged_cases()) {
    const std::string kind = "属于“" + logged.name + "”";
    const std::string reason = logged.sample.result.changes.events[0].reason;
    // 有状态变更
    Sample changed = logged.sample;
    changed.result.changes.vehicles.emplace("r1", Vehicle{});
    expect_one_difference(differences_of(changed), {kind, "有状态变更", reason});
    // 之后又多了一条记录
    Sample extra = logged.sample;
    extra.result.changes.events.push_back(extra.result.changes.events[0]);
    expect_one_difference(differences_of(extra), {kind, "事件记录有 2 条", reason});
    // 前面另有一条别的记录，也不能绕过
    Sample later = extra;
    later.result.changes.events[0].reason = "T29：正在取消";
    expect_one_difference(differences_of(later), {kind, "事件记录有 2 条", reason});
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
    differences_of(sample),
    {"应当按 V04 解除隔离（车辆 r1 因操作 op1 隔离）", "实际没有做到：" + part});
}

// 在同一份样本上改一处，使它按处理前的状态应当是 requirement，而不是解除隔离。
void expect_release_not_required(
  const std::function<void(Sample &)> & change, const std::string & requirement)
{
  Sample sample = release_and_schedule_sample();
  change(sample);
  expect_one_difference(
    differences_of(sample), {requirement, "E5：订单已是终态，只记录；V04：解除隔离"});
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
  // 场景没写：内核没有解除隔离，同样要报
  Sample not_written = sample;
  not_written.step.logged.reset();
  expect_one_difference(
    differences_of(not_written), {"应当按 V04 解除隔离", "车辆 r1 没有解除隔离"});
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

TEST(ScenarioCompare, Released_ExpectLoggedWritten_Reported)
{
  // 应当解除隔离时，写哪一种都不对，内核真的解除了也一样
  for (const LoggedKind kind :
    {LoggedKind::DUPLICATE, LoggedKind::STALE, LoggedKind::ABANDONED, LoggedKind::ENDED})
  {
    Sample sample = release_sample();
    sample.step.logged = kind;
    expect_one_difference(
      differences_of(sample),
      {"expect_logged " + wcs_test::logged_kind_name(kind), "应当按 V04 解除隔离"});
  }
}

TEST(ScenarioCompare, Released_ByStationResult_Reported)
{
  expect_release_not_required(
    [](Sample & s) {
      s.step.event = StationFinished{"op1", StationResultCode::SUCCEEDED};
      s.result.changes.events[0].trigger = "StationFinished";
    },
    "应当属于“已结束”（订单 o1 已是终态 CANCELED）");
  Sample only_vehicle = release_sample();
  only_vehicle.step.event = StationFinished{"op1", StationResultCode::SUCCEEDED};
  only_vehicle.result.changes.events[0].trigger = "StationFinished";
  expect_one_difference(differences_of(only_vehicle), {"应当属于“已结束”", "有状态变更"});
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
  expect_one_difference(differences_of(sample), {"应当属于“已结束”", "有状态变更"});
}

TEST(ScenarioCompare, Released_OtherQuarantineOp_Reported)
{
  expect_release_not_required(
    [](Sample & s) {s.before.vehicles.at("r1").quarantine_op_id = "op9";},
    "应当属于“已结束”（订单 o1 已是终态 CANCELED）");
  // 操作号留着，但车并不在隔离中
  expect_release_not_required(
    [](Sample & s) {s.before.vehicles.at("r1").state = VehicleState::ASSIGNED;},
    "应当属于“已结束”（订单 o1 已是终态 CANCELED）");
}

TEST(ScenarioCompare, Released_OperationAbandoned_Reported)
{
  // 车因这个操作隔离，但操作已放弃：按已放弃处理，不解除隔离
  expect_release_not_required(
    [](Sample & s) {s.before.operations.at("op1").status = OperationStatus::ABANDONED;},
    "应当属于“已放弃”（操作 op1 已放弃）");
}

TEST(ScenarioCompare, Released_RecordMissing_Reported)
{
  expect_release_rejected(
    [](Sample & s) {s.result.changes.events.clear();}, "没有事件记录");
  expect_release_rejected(
    [](Sample & s) {
      s.result.changes.events.erase(s.result.changes.events.begin());
    },
    "第一条记录的原因不以 E5：开头");
  for (const std::string reason : {"正常处理", "V04：解除隔离", "E4：说明", ""}) {
    expect_release_rejected(
      [reason](Sample & s) {s.result.changes.events[0].reason = reason;},
      "第一条记录的原因不以 E5：开头");
  }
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
  // 以下三处按处理前的状态就不该解除隔离
  expect_release_not_required(
    [](Sample & s) {
      s.before.orders.at("o1").state = OrderState::CANCELING;
      s.before.orders.at("o1").active_op_id = "op1";
      s.result.changes.events[0].from_state = OrderState::CANCELING;
      s.result.changes.events[0].to_state = OrderState::CANCELING;
    },
    "不属于任何一种只记录（操作 op1 是订单 o1 的当前操作，处于 ISSUED）");
  expect_release_not_required(
    [](Sample & s) {s.before.operations.clear();}, "应当属于“过期”（查不到操作 op1）");
  expect_release_not_required(
    [](Sample & s) {s.before.orders.erase("o1");},
    "不属于任何一种只记录（操作 op1 所属的订单 o1 不存在）");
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
  // 调度记录的原因写成别的编号，包括又写成已结束
  for (const std::string reason : {"E5：说明", "T29：错误编号", "T03 调度", "V04：T03：", ""}) {
    expect_release_rejected(
      [reason](Sample & s) {s.result.changes.events[1].reason = reason;},
      "第 2 条记录的原因不以 T03：开头");
  }
  // 第二条调度记录正确，第三条不对
  Sample two_orders = release_and_schedule_sample();
  add_scheduled_order(two_orders, "o3", "r2");
  two_orders.result.changes.events[2].reason = "T01：错误编号";
  expect_one_difference(differences_of(two_orders), {"第 3 条记录的原因不以 T03：开头"});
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

// ---------- 解除隔离时的在线、就绪标志 ----------

namespace
{

// 解除 r1 的隔离，并把 r1、r2 分别分配给两单；两台车处理前后的标志都是给定的值。
Sample release_with_flags_sample(bool online, bool ready)
{
  Sample sample = release_and_schedule_sample();
  add_scheduled_order(sample, "o3", "r2");
  for (const std::string amr_id : {"r1", "r2"}) {
    for (CoreStateCopy * state : {&sample.before, &sample.after}) {
      state->vehicles.at(amr_id).online = online;
      state->vehicles.at(amr_id).ready = ready;
    }
    sample.result.changes.vehicles.at(amr_id) = sample.after.vehicles.at(amr_id);
  }
  return sample;
}

// 把车辆的一个标志改成 value，名字只有 online、ready 两种。
void set_flag(Vehicle & vehicle, const std::string & name, bool value)
{
  if (name == "online") {
    vehicle.online = value;
  } else {
    vehicle.ready = value;
  }
}

// 把处理后一台车的标志改成相反的值，变更集同步改，要求恰好报出这一项。
void expect_flag_change_reported(const std::string & amr_id, const std::string & name)
{
  for (const bool old_value : {false, true}) {
    Sample sample = release_with_flags_sample(old_value, old_value);
    set_flag(sample.after.vehicles.at(amr_id), name, !old_value);
    set_flag(sample.result.changes.vehicles.at(amr_id), name, !old_value);
    expect_one_difference(
      differences_of(sample),
      {"实际没有做到：车辆 " + amr_id + " 的 " + name + " 由 " +
        (old_value ? "true 变为 false" : "false 变为 true")});
  }
}

}  // namespace

TEST(ScenarioCompare, Released_FlagsKept_NoDifference)
{
  for (const bool online : {false, true}) {
    for (const bool ready : {false, true}) {
      expect_no_difference(differences_of(release_with_flags_sample(online, ready)));
    }
  }
}

TEST(ScenarioCompare, Released_FlagChanged_Reported)
{
  // 解除隔离的车
  expect_flag_change_reported("r1", "online");
  expect_flag_change_reported("r1", "ready");
  // 同一次调度中分配的另一台车
  expect_flag_change_reported("r2", "online");
  expect_flag_change_reported("r2", "ready");
  // 没有排队订单，车解除后保持空闲
  Sample idle = release_sample();
  idle.after.vehicles.at("r1").online = true;
  idle.result.changes.vehicles.at("r1").online = true;
  expect_one_difference(differences_of(idle), {"车辆 r1 的 online 由 false 变为 true"});
}

TEST(ScenarioCompare, Released_ScheduledVehicleUnknown_Reported)
{
  // 调度分配的车在处理前或处理后的车辆表中查不到，无从比较标志
  Sample unknown_before = release_with_flags_sample(true, true);
  unknown_before.before.vehicles.erase("r2");
  expect_one_difference(differences_of(unknown_before), {"车辆 r2 不在处理前或处理后的车辆表中"});
  Sample unknown_after = release_with_flags_sample(true, true);
  unknown_after.after.vehicles.erase("r2");
  expect_one_difference(differences_of(unknown_after), {"车辆 r2 不在处理前或处理后的车辆表中"});
}
