// 场景文件解析器的测试：initial 和事件的解析，以及各种不合格式的输入被拒绝。
// 每个“应当拒绝”的用例都检查失败信息里有相应的位置或原因，避免因为别的错误而“碰巧失败”。

#include <gtest/gtest.h>

#include <string>
#include <variant>
#include <vector>

#include "scenario_model.hpp"
#include "scenario_parser.hpp"
#include "wcs_core/events.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀
using wcs_test::ScenarioInitial;

namespace
{

// 解析应当成功时用；失败则让测试失败并给出原因。
ScenarioInitial initial_or_fail(const std::string & text)
{
  ScenarioInitial initial;
  std::string error;
  EXPECT_TRUE(wcs_test::parse_initial_text(text, initial, error)) << error;
  return initial;
}

// 解析应当失败，且失败信息里包含 expected_part。
void expect_initial_rejected(const std::string & text, const std::string & expected_part)
{
  ScenarioInitial initial;
  std::string error;
  EXPECT_FALSE(wcs_test::parse_initial_text(text, initial, error)) << "应当拒绝：" << text;
  EXPECT_NE(error.find(expected_part), std::string::npos)
    << "输入：" << text << "\n失败信息：" << error;
  EXPECT_TRUE(initial.vehicles.empty() && initial.stations.empty()) << "失败时不应写入结果";
}

// 解析一个事件并取出指定类型；失败或类型不对时让测试失败，返回默认值。
template<typename EventType>
EventType event_or_fail(const std::string & name, const std::string & args)
{
  Event event = DeviceOnline{};
  std::string error;
  EXPECT_TRUE(wcs_test::parse_event_text(name, args, event, error)) << error;
  if (!std::holds_alternative<EventType>(event)) {
    ADD_FAILURE() << "事件类型不对：" << name << " " << args;
    return EventType{};
  }
  return std::get<EventType>(event);
}

void expect_event_rejected(
  const std::string & name, const std::string & args, const std::string & expected_part)
{
  Event event = DeviceOnline{"unchanged"};
  std::string error;
  EXPECT_FALSE(wcs_test::parse_event_text(name, args, event, error))
    << "应当拒绝：" << name << " " << args;
  EXPECT_NE(error.find(expected_part), std::string::npos)
    << "输入：" << name << " " << args << "\n失败信息：" << error;
  const DeviceOnline * untouched = std::get_if<DeviceOnline>(&event);
  EXPECT_TRUE(untouched != nullptr && untouched->device_id == "unchanged") << "失败时不应写入结果";
}

// 只有一台车、一个站点的最小 initial，站点内容由参数给出。
std::string initial_with_station(const std::string & station)
{
  return "{amrs: [{id: robot1}], stations: [" + station + "]}";
}

}  // namespace

// ---------- initial ----------

TEST(ScenarioParser, Initial_MinimalDevices_DefaultsOnlineAndReady)
{
  const ScenarioInitial initial = initial_or_fail(
    R"(amrs:
  - {id: robot1}
stations:
  - {id: STATION_A, role: LOAD}
  - {id: STATION_B, role: UNLOAD}
  - {id: STATION_C, role: BOTH}
)");
  ASSERT_EQ(initial.vehicles.size(), 1u);
  EXPECT_EQ(initial.vehicles[0].id, "robot1");
  EXPECT_TRUE(initial.vehicles[0].online);
  EXPECT_TRUE(initial.vehicles[0].ready);
  ASSERT_EQ(initial.stations.size(), 3u);
  EXPECT_TRUE(initial.stations[0].role.can_load);
  EXPECT_FALSE(initial.stations[0].role.can_unload);
  EXPECT_FALSE(initial.stations[1].role.can_load);
  EXPECT_TRUE(initial.stations[1].role.can_unload);
  EXPECT_TRUE(initial.stations[2].role.can_load);
  EXPECT_TRUE(initial.stations[2].role.can_unload);
  EXPECT_TRUE(initial.stations[0].online && initial.stations[0].ready);
  EXPECT_FALSE(initial.params.has_value());
}

TEST(ScenarioParser, Initial_ExplicitFlagsAndParams_Applied)
{
  const ScenarioInitial initial = initial_or_fail(
    R"(amrs:
  - {id: robot1, online: false, ready: false}
stations:
  - {id: STATION_A, role: LOAD, ready: false}
params: {station_max_attempts: 2, nav_backoff_sec: 0}
)");
  ASSERT_EQ(initial.vehicles.size(), 1u);
  EXPECT_FALSE(initial.vehicles[0].online);
  EXPECT_FALSE(initial.vehicles[0].ready);
  ASSERT_EQ(initial.stations.size(), 1u);
  EXPECT_TRUE(initial.stations[0].online);
  EXPECT_FALSE(initial.stations[0].ready);
  ASSERT_TRUE(initial.params.has_value());
  EXPECT_EQ(initial.params->station_max_attempts, 2);
  EXPECT_EQ(initial.params->nav_backoff_sec, 0);
  EXPECT_EQ(initial.params->nav_max_attempts, CoreParams{}.nav_max_attempts);
  EXPECT_EQ(initial.params->cancel_timeout_sec, CoreParams{}.cancel_timeout_sec);
  // 空的设备列表是合法的
  const ScenarioInitial empty = initial_or_fail("{amrs: [], stations: []}");
  EXPECT_TRUE(empty.vehicles.empty());
  EXPECT_TRUE(empty.stations.empty());
}

TEST(ScenarioParser, Initial_OfflineButReady_Rejected)
{
  expect_initial_rejected(
    "{amrs: [{id: robot1, online: false}], stations: []}", "ready: false");
  expect_initial_rejected(
    initial_with_station("{id: S, role: LOAD, online: false, ready: true}"), "ready: false");
}

TEST(ScenarioParser, Initial_MissingOrUnknownKeys_Rejected)
{
  expect_initial_rejected("{stations: []}", "缺少字段 \"amrs\"");
  expect_initial_rejected("{amrs: []}", "缺少字段 \"stations\"");
  expect_initial_rejected("{amrs: [{online: true}], stations: []}", "缺少字段 \"id\"");
  expect_initial_rejected(initial_with_station("{id: S}"), "缺少字段 \"role\"");
  expect_initial_rejected("{amrs: [], stations: [], extra: 1}", "未知的键 \"extra\"");
  expect_initial_rejected("{amrs: [{id: r, role: LOAD}], stations: []}", "未知的键 \"role\"");
  expect_initial_rejected(
    initial_with_station("{id: S, role: LOAD, redy: true}"), "未知的键 \"redy\"");
  expect_initial_rejected(
    "{amrs: [], stations: [], params: {soft_timeout_sec: 1}}", "未知的键 \"soft_timeout_sec\"");
}

TEST(ScenarioParser, Initial_WrongShapeOrValue_Rejected)
{
  expect_initial_rejected("[1, 2]", "应当是映射");
  expect_initial_rejected("{amrs: robot1, stations: []}", "应当是列表");
  expect_initial_rejected("{amrs: [robot1], stations: []}", "应当是映射");
  expect_initial_rejected("{amrs: [{id: [a]}], stations: []}", "应当是单个值");
  expect_initial_rejected("{amrs: [{id: ~}], stations: []}", "不能为空值");
  expect_initial_rejected("{amrs: [], stations: [], params: 3}", "应当是映射");
  expect_initial_rejected(initial_with_station("{id: S, role: load}"), "不认识的取值 \"load\"");
  // 失败信息要能定位到字段和行
  expect_initial_rejected(
    "amrs:\n  - id: robot1\n    online: maybe\nstations: []\n",
    "initial.amrs[0].online（第 3 行）");
}

// ---------- 比 YAML 本身更严的读取规则 ----------

TEST(ScenarioParser, Strict_DuplicateKey_Rejected)
{
  // yaml-cpp 不拒绝重复的键，按名字取值时只拿到第一个，所以由解析器检查
  expect_initial_rejected("{amrs: [], stations: [], amrs: []}", "重复的键 \"amrs\"");
  expect_initial_rejected("{amrs: [{id: a, id: b}], stations: []}", "重复的键 \"id\"");
  expect_event_rejected(
    "StationFinished", "{op_id: x, code: FAULT, code: SUCCEEDED}", "重复的键 \"code\"");
  expect_initial_rejected("{amrs: [], stations: [], [a]: 1}", "键应当是单个值");
}

TEST(ScenarioParser, Strict_BooleanOnlyPlainTrueFalse)
{
  const std::vector<std::string> rejected = {
    "yes", "no", "on", "off", "y", "True", "TRUE", "1", "0", "\"true\"", "'false'",
    "!!str true"};
  for (const std::string & text : rejected) {
    expect_event_rejected(
      "DeviceReadyChanged", "{device_id: d, ready: " + text + "}", "true 或 false");
  }
  EXPECT_TRUE(
    event_or_fail<DeviceReadyChanged>("DeviceReadyChanged", "{device_id: d, ready: true}").ready);
  EXPECT_FALSE(
    event_or_fail<DeviceReadyChanged>("DeviceReadyChanged", "{device_id: d, ready: false}").ready);
}

TEST(ScenarioParser, Strict_IntegerOnlyPlainDecimal)
{
  const std::vector<std::string> rejected = {
    "010", "00", "0x10", "2.0", "-1", "+1", "1e3", "two", "\"2\"", "'2'", "!!str 2"};
  for (const std::string & text : rejected) {
    expect_event_rejected(
      "TimerFired", "{timer_id: t, generation: " + text + "}", "十进制非负整数");
  }
  expect_event_rejected(
    "TimerFired", "{timer_id: t, generation: 2147483648}", "超出整数范围");
  expect_event_rejected(
    "TimerFired", "{timer_id: t, generation: 99999999999999999999}", "超出整数范围");
  EXPECT_EQ(event_or_fail<TimerFired>("TimerFired", "{timer_id: t, generation: 0}").generation, 0);
  EXPECT_EQ(
    event_or_fail<TimerFired>("TimerFired", "{timer_id: t, generation: 2147483647}").generation,
    2147483647);
}

TEST(ScenarioParser, Strict_StringKeepsRawText_NullRejected)
{
  // 字符串字段不做类型转换：看起来像布尔或数字的内容按原样保留
  EXPECT_EQ(event_or_fail<CancelRequested>("CancelRequested", "{order_id: yes}").order_id, "yes");
  EXPECT_EQ(event_or_fail<CancelRequested>("CancelRequested", "{order_id: 010}").order_id, "010");
  EXPECT_EQ(event_or_fail<CancelRequested>("CancelRequested", "{order_id: \"\"}").order_id, "");
  EXPECT_EQ(
    event_or_fail<CancelRequested>("CancelRequested", "{order_id: \"null\"}").order_id, "null");
  expect_event_rejected("CancelRequested", "{order_id: ~}", "不能为空值");
  expect_event_rejected("CancelRequested", "{order_id: null}", "不能为空值");
  expect_event_rejected("CancelRequested", "order_id:\n", "不能为空值");
}

TEST(ScenarioParser, Strict_BrokenYaml_ReportedNotThrown)
{
  expect_initial_rejected("{amrs: [", "YAML 错误");
  expect_initial_rejected("", "实际有 0 个");
  expect_initial_rejected("{amrs: [], stations: []}\n---\n{amrs: []}\n", "实际有 2 个");
  expect_event_rejected("CancelRequested", "{order_id: \"x}", "YAML 错误");
}

// ---------- 事件 ----------

TEST(ScenarioParser, Event_EveryType_ParsedWithAllFields)
{
  const OrderSubmitted submit = event_or_fail<OrderSubmitted>(
    "OrderSubmitted",
    "{client_request_id: req-1, source_station: A, dest_station: B, cargo_id: C1}");
  EXPECT_EQ(submit.client_request_id, "req-1");
  EXPECT_EQ(submit.source_station, "A");
  EXPECT_EQ(submit.dest_station, "B");
  EXPECT_EQ(submit.cargo_id, "C1");

  EXPECT_EQ(event_or_fail<CancelRequested>("CancelRequested", "{order_id: o1}").order_id, "o1");

  const ResolveRequested resolve = event_or_fail<ResolveRequested>(
    "ResolveRequested",
    "{order_id: o1, cargo_location: AMR, device_stopped: true, abort: true, note: 已复位}");
  EXPECT_EQ(resolve.order_id, "o1");
  EXPECT_EQ(resolve.cargo_location, CargoLocation::AMR);
  EXPECT_TRUE(resolve.device_stopped);
  EXPECT_TRUE(resolve.abort);
  EXPECT_EQ(resolve.note, "已复位");

  const ReleaseAmrRequested release = event_or_fail<ReleaseAmrRequested>(
    "ReleaseAmrRequested", "{amr_id: robot1, note: 已确认停止}");
  EXPECT_EQ(release.amr_id, "robot1");
  EXPECT_EQ(release.note, "已确认停止");

  const NavFinished nav = event_or_fail<NavFinished>(
    "NavFinished", "{op_id: op1, result: CANCELED, reason: 路径被堵}");
  EXPECT_EQ(nav.op_id, "op1");
  EXPECT_EQ(nav.result, NavResult::CANCELED);
  EXPECT_EQ(nav.reason, "路径被堵");

  const StationFinished station = event_or_fail<StationFinished>(
    "StationFinished", "{op_id: op2, code: REJECTED}");
  EXPECT_EQ(station.op_id, "op2");
  EXPECT_EQ(station.code, StationResultCode::REJECTED);

  const TimerFired timer = event_or_fail<TimerFired>(
    "TimerFired", "{timer_id: backoff-o1, generation: 3}");
  EXPECT_EQ(timer.timer_id, "backoff-o1");
  EXPECT_EQ(timer.generation, 3);

  EXPECT_EQ(event_or_fail<DeviceOnline>("DeviceOnline", "{device_id: d1}").device_id, "d1");
  EXPECT_EQ(event_or_fail<DeviceOffline>("DeviceOffline", "{device_id: d2}").device_id, "d2");
  const DeviceReadyChanged ready = event_or_fail<DeviceReadyChanged>(
    "DeviceReadyChanged", "{device_id: d3, ready: true}");
  EXPECT_EQ(ready.device_id, "d3");
  EXPECT_TRUE(ready.ready);
}

TEST(ScenarioParser, Event_OptionalNoteAndReason_DefaultEmpty)
{
  EXPECT_EQ(
    event_or_fail<ResolveRequested>(
      "ResolveRequested",
      "{order_id: o, cargo_location: SOURCE, device_stopped: false, abort: false}").note, "");
  EXPECT_EQ(
    event_or_fail<ReleaseAmrRequested>("ReleaseAmrRequested", "{amr_id: r}").note, "");
  EXPECT_EQ(
    event_or_fail<NavFinished>("NavFinished", "{op_id: o, result: SUCCEEDED}").reason, "");
}

TEST(ScenarioParser, Event_UnknownTypeKeyOrValue_Rejected)
{
  expect_event_rejected("NavDone", "{op_id: o}", "不认识的事件类型 \"NavDone\"");
  expect_event_rejected("CancelRequested", "{order_id: o, force: true}", "未知的键 \"force\"");
  expect_event_rejected("NavFinished", "{op_id: o, result: DONE}", "不认识的取值 \"DONE\"");
  // 导航没有 REJECTED、FAULT；装卸没有 CANCELED
  expect_event_rejected("NavFinished", "{op_id: o, result: FAULT}", "不认识的取值");
  expect_event_rejected("StationFinished", "{op_id: o, code: CANCELED}", "不认识的取值");
  expect_event_rejected(
    "ResolveRequested",
    "{order_id: o, cargo_location: TRUCK, device_stopped: true, abort: false}",
    "不认识的取值 \"TRUCK\"");
}

TEST(ScenarioParser, Event_MissingOrWrongShapeField_Rejected)
{
  expect_event_rejected(
    "OrderSubmitted", "{client_request_id: r, source_station: A, dest_station: B}",
    "缺少字段 \"cargo_id\"");
  expect_event_rejected(
    "ResolveRequested", "{order_id: o, cargo_location: AMR, abort: false}",
    "缺少字段 \"device_stopped\"");
  expect_event_rejected("NavFinished", "{op_id: o}", "缺少字段 \"result\"");
  expect_event_rejected("TimerFired", "{timer_id: t}", "缺少字段 \"generation\"");
  expect_event_rejected("DeviceReadyChanged", "{device_id: d}", "缺少字段 \"ready\"");
  expect_event_rejected("CancelRequested", "o1", "应当是映射");
  expect_event_rejected("CancelRequested", "{order_id: [o1]}", "应当是单个值");
}

// ---------- 名字对照 ----------

TEST(ScenarioParser, Names_RoundTripAndUnknownRejected)
{
  const std::vector<std::string> reasons = {
    "NONE", "A3_EMPTY_FIELD", "A5_REQUEST_ID_CONFLICT", "A1_SOURCE_NOT_CONFIGURED",
    "A1_SOURCE_CANNOT_LOAD", "A1_DEST_NOT_CONFIGURED", "A1_DEST_CANNOT_UNLOAD",
    "A2_SAME_STATION", "A4_CARGO_HAS_ACTIVE_ORDER", "ORDER_SEQ_EXHAUSTED", "ORDER_NOT_FOUND",
    "ORDER_ALREADY_ENDED", "T29_CANCEL_IN_PROGRESS", "T23_LOAD_ALREADY_ISSUED", "AMR_NOT_FOUND",
    "AMR_NOT_QUARANTINED", "INVALID_CARGO_LOCATION", "NOT_AWAITING_RECONCILIATION",
    "T26_DEVICE_NOT_STOPPED", "T26_CARGO_LOCATION_UNSPECIFIED", "T26_ABORT_NOT_AT_SOURCE",
    "T26_CARGO_CONFLICTS_WITH_RECORD", "INTERNAL_ERROR"};
  for (const std::string & name : reasons) {
    const auto value = wcs_test::reply_reason_from_name(name);
    ASSERT_TRUE(value.has_value()) << name;
    EXPECT_EQ(wcs_test::reply_reason_name(*value), name);
  }
  for (const std::string name : {
    "QUEUED", "TO_SOURCE", "LOADING", "TO_DEST", "UNLOADING", "CANCELING",
    "NEEDS_RECONCILIATION", "COMPLETED", "FAILED", "CANCELED"})
  {
    const auto value = wcs_test::order_state_from_name(name);
    ASSERT_TRUE(value.has_value()) << name;
    EXPECT_EQ(wcs_test::order_state_name(*value), name);
  }
  for (const std::string name : {"AVAILABLE", "ASSIGNED", "QUARANTINED"}) {
    const auto value = wcs_test::vehicle_state_from_name(name);
    ASSERT_TRUE(value.has_value()) << name;
    EXPECT_EQ(wcs_test::vehicle_state_name(*value), name);
  }
  for (const std::string name : {"SOURCE", "AMR", "DEST", "UNKNOWN"}) {
    const auto value = wcs_test::cargo_location_from_name(name);
    ASSERT_TRUE(value.has_value()) << name;
    EXPECT_EQ(wcs_test::cargo_location_name(*value), name);
  }
  for (const std::string name : {"重复", "过期", "已放弃", "已结束"}) {
    const auto value = wcs_test::logged_kind_from_name(name);
    ASSERT_TRUE(value.has_value()) << name;
    EXPECT_EQ(wcs_test::logged_kind_name(*value), name);
  }
  EXPECT_EQ(wcs_test::station_op_type_from_name("LOAD"), OpType::LOAD);
  EXPECT_EQ(wcs_test::station_op_type_from_name("UNLOAD"), OpType::UNLOAD);
  EXPECT_FALSE(wcs_test::station_op_type_from_name("NAV_SOURCE").has_value());
  EXPECT_FALSE(wcs_test::reply_reason_from_name("none").has_value());
  EXPECT_FALSE(wcs_test::order_state_from_name("DONE").has_value());
  EXPECT_FALSE(wcs_test::logged_kind_from_name("报警").has_value());
  EXPECT_EQ(wcs_test::order_state_name(static_cast<OrderState>(99)), "未知取值 99");
}
