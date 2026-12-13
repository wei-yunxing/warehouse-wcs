// 场景文件解析器的测试：initial、事件、各项期望和整个文件的解析，以及各种不合格式的输入被拒绝。
// 每个“应当拒绝”的用例都检查失败信息里有相应的位置或原因，避免因为别的错误而“碰巧失败”。

#include <gtest/gtest.h>

#include <cstddef>
#include <istream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "scenario_model.hpp"
#include "scenario_parser.hpp"
#include "wcs_core/events.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀
using wcs_test::ExpectedAlarm;
using wcs_test::LoggedKind;
using wcs_test::Scenario;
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

// 一个合法的完整场景。下面的测试替换其中一段文字来构造各种错误。
const char FULL_SCENARIO[] =
  R"(name: 示例场景
covers: [T01, T03, V01]
initial:
  amrs: [{id: robot1}]
  stations: [{id: A, role: LOAD}, {id: B, role: UNLOAD}]
steps:
  - event: OrderSubmitted
    args: {client_request_id: r1, source_station: A, dest_station: B, cargo_id: C1}
    expect_reply: {accepted: true, reason: NONE, order_id: ORD-000001}
    expect_state: {ORD-000001: TO_SOURCE}
    expect_commands:
      - {type: SendNav, op_id: ORD-000001-01-NAV_SOURCE, amr_id: robot1, target: A}
    expect_vehicles: {robot1: ASSIGNED}
    expect_held: {robot1: ORD-000001, A: ORD-000001, B: ORD-000001}
  - event: NavFinished
    args: {op_id: unknown, result: SUCCEEDED}
    expect_state: {ORD-000001: TO_SOURCE}
    expect_commands: []
    expect_logged: 过期
expect_final:
  orders: {ORD-000001: {state: TO_SOURCE, cargo_location: SOURCE}}
  vehicles: {robot1: ASSIGNED}
  held: {robot1: ORD-000001, A: ORD-000001, B: ORD-000001}
)";

// 把 FULL_SCENARIO 中恰好出现一次的 from 换成 to；找不到或不唯一时让测试失败。
std::string full_scenario_with(const std::string & from, const std::string & to)
{
  std::string text = FULL_SCENARIO;
  const std::size_t position = text.find(from);
  if (position == std::string::npos || text.find(from, position + 1) != std::string::npos) {
    ADD_FAILURE() << "要替换的文字应当恰好出现一次：" << from;
    return text;
  }
  return text.replace(position, from.size(), to);
}

// 只含给定一步的场景。
std::string scenario_with_step(const std::string & step)
{
  return "name: n\ncovers: [T01]\ninitial: {amrs: [], stations: []}\nsteps:\n  - " + step +
         "\nexpect_final: {orders: {}, vehicles: {}, held: {}}\n";
}

// 一个设备结果事件的步骤，extra 追加在末尾（以逗号开头）。
std::string device_step(const std::string & extra, const std::string & commands = "[]")
{
  return scenario_with_step(
    "{event: StationFinished, args: {op_id: o, code: FAULT}, expect_state: {}, "
    "expect_commands: " + commands + extra + "}");
}

// 一个取消请求的步骤，extra 追加在末尾（以逗号开头）。
std::string cancel_step(const std::string & extra)
{
  return scenario_with_step(
    "{event: CancelRequested, args: {order_id: o}, expect_state: {}, expect_commands: []" +
    extra + "}");
}

Scenario scenario_or_fail(const std::string & text)
{
  Scenario scenario;
  std::string error;
  EXPECT_TRUE(wcs_test::parse_scenario_text(text, "sample.yaml", scenario, error)) << error;
  return scenario;
}

void expect_scenario_rejected(const std::string & text, const std::string & expected_part)
{
  Scenario scenario;
  std::string error;
  EXPECT_FALSE(wcs_test::parse_scenario_text(text, "sample.yaml", scenario, error))
    << "应当拒绝：" << text;
  EXPECT_NE(error.find(expected_part), std::string::npos)
    << "输入：" << text << "\n失败信息：" << error;
  EXPECT_EQ(error.find("sample.yaml："), 0u) << "失败信息应以文件名开头：" << error;
  EXPECT_TRUE(scenario.name.empty() && scenario.steps.empty()) << "失败时不应写入结果";
}

// 解析应当失败，且失败信息与 expected 完全相同。
void expect_scenario_error(const std::string & text, const std::string & expected)
{
  Scenario scenario;
  std::string error;
  EXPECT_FALSE(wcs_test::parse_scenario_text(text, "sample.yaml", scenario, error)) << text;
  EXPECT_EQ(error, expected);
}

std::string with_crlf(const std::string & text)
{
  std::string result;
  for (const char c : text) {
    result += c == '\n' ? "\r\n" : std::string(1, c);
  }
  return result;
}

// 先给出一段内容，再取下一段时出错的流缓冲，模拟文件读到一半失败。
class FailingBuffer : public std::streambuf
{
public:
  explicit FailingBuffer(const std::string & text)
  : text_(text)
  {
  }

protected:
  int_type underflow() override
  {
    if (has_given_text_) {
      throw std::runtime_error("read failed");
    }
    has_given_text_ = true;
    setg(&text_[0], &text_[0], &text_[0] + text_.size());
    return traits_type::to_int_type(text_[0]);
  }

private:
  std::string text_;
  bool has_given_text_ = false;
};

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
    "yes", "no", "on", "off", "y", "True", "TRUE", "1", "0", "\"true\"", "'false'"};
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
    "010", "00", "0x10", "2.0", "-1", "+1", "1e3", "two", "\"2\"", "'2'"};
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
  expect_initial_rejected(
    "{amrs: [], stations: []}\n---\n{amrs: []}\n", "实际有 2 个，第二个从第 2 行开始");
  expect_event_rejected("CancelRequested", "{order_id: \"x}", "YAML 错误");
}

// 字符串字段 order_id 写成 value 时应当因显式 tag 被拒绝。
TEST(ScenarioParser, Strict_ExplicitTag_Rejected)
{
  const std::string part = "第 1 行：不支持显式 tag";
  for (const std::string value : {
    "!!str x", "!!str", "!foo x", "!!null null", "!!null \"\"", "!!str \"\"",
    // 下面几种加载后的 Tag() 与不写 tag 一样
    "!<?> \"x\"", "!<?> x", "!<?>", "!<?> null", "!<!> x", "! x", "! \"x\""})
  {
    expect_event_rejected("CancelRequested", "{order_id: " + value + "}", part);
  }
  // 布尔、整数
  for (const std::string value : {"!<?> \"true\"", "!<?> true", "!!bool true", "!!str true"}) {
    expect_event_rejected("DeviceReadyChanged", "{device_id: d, ready: " + value + "}", part);
  }
  for (const std::string value : {"!<?> \"2\"", "!<?> 2", "!!int 2", "!!str 2"}) {
    expect_event_rejected("TimerFired", "{timer_id: t, generation: " + value + "}", part);
  }
  // 映射、列表、键
  for (const std::string args : {
    "!!map {order_id: x}", "!<?> {order_id: x}", "! {order_id: x}", "{!!str order_id: x}",
    "{!<?> order_id: x}", "!<?> order_id: x", "? !foo order_id\n: x"})
  {
    expect_event_rejected("CancelRequested", args, part);
  }
  expect_initial_rejected("{amrs: !!seq [], stations: []}", part);
  expect_initial_rejected("{amrs: [], stations: !<?> []}", part);
  expect_event_rejected(
    "CancelRequested", "%TAG ! tag:x,2000:\n---\norder_id: !foo x\n", "第 3 行：不支持显式 tag");
  // 内容里的感叹号不是 tag
  for (const std::string value : {"\"!x\"", "'!x'", "|-\n  !x"}) {
    const std::string args = "order_id: " + value + "\n";
    EXPECT_EQ(event_or_fail<CancelRequested>("CancelRequested", args).order_id, "!x");
  }
  EXPECT_EQ(
    event_or_fail<CancelRequested>("CancelRequested", "order_id: x!y # !z\n").order_id, "x!y");
}

TEST(ScenarioParser, Strict_ExplicitTag_LineAndTextPosition)
{
  // 前面有中文（多字节）和 CRLF 换行时，位置仍与原文对应
  const std::string tagged = full_scenario_with("op_id: unknown", "op_id: !<?> \"unknown\"");
  expect_scenario_rejected(tagged, "sample.yaml：第 16 行：不支持显式 tag（!）");
  expect_scenario_rejected(with_crlf(tagged), "sample.yaml：第 16 行：不支持显式 tag（!）");
  EXPECT_EQ(scenario_or_fail(with_crlf(FULL_SCENARIO)).steps.size(), 2u);
  // 第一个键带 tag 时，映射和键在同一位置，只报一条
  expect_scenario_error(
    "!!str name: n\n", "sample.yaml：第 1 行：不支持显式 tag（!）");
}

TEST(ScenarioParser, Strict_AnchorOrAlias_RejectedAtItsLine)
{
  // alias 报使用处的行，不是 anchor 的行
  expect_scenario_error(
    full_scenario_with("covers: [T01, T03, V01]", "covers:\n  - &c T01\n  - T03\n  - *c"),
    "sample.yaml：第 3 行：不支持 anchor（&）；第 5 行：不支持 alias（*）");
  // 没有被引用的 anchor 也不行：标量、映射、列表、空值、键
  for (const std::string args : {
    "{order_id: &a x}", "&a {order_id: x}", "{order_id: &a [x]}", "{order_id: &a }",
    "{&a order_id: x}", "{order_id: &a !!str x}"})
  {
    expect_event_rejected("CancelRequested", args, "第 1 行：不支持 anchor");
  }
  expect_event_rejected(
    "CancelRequested", "{order_id: !<?> &a x}", "不支持 anchor（&）；第 1 行：不支持显式 tag");
  // 没有定义的 alias 由 yaml-cpp 报语法错误
  expect_event_rejected("CancelRequested", "order_id: *missing\n", "line 1, column 11");
  // 内容里的 & 和 * 不是 anchor、alias
  EXPECT_EQ(
    event_or_fail<CancelRequested>("CancelRequested", "{order_id: \"&a *b\"}").order_id, "&a *b");
}

TEST(ScenarioParser, Strict_MergeKey_Rejected)
{
  const std::string part = "不支持合并键 \"<<\"";
  for (const std::string key : {"<<", "\"<<\"", "'<<'"}) {
    // 键固定的映射
    expect_event_rejected("CancelRequested", "{order_id: x, " + key + ": {a: b}}", part);
    // 键是编号的映射
    expect_scenario_rejected(
      full_scenario_with("expect_held: {robot1", "expect_held: {" + key + ": o, robot1"), part);
    expect_scenario_rejected(
      full_scenario_with("expect_vehicles: {", "expect_vehicles: {" + key + ": ASSIGNED, "), part);
    expect_scenario_rejected(
      full_scenario_with("  orders: {", "  orders: {" + key + ": {state: FAILED}, "), part);
  }
  expect_scenario_rejected(
    full_scenario_with("  held: {robot1", "  held:\n    <<: o\n    robot1: ORD-000001\n#"),
    "expect_final.held（第 24 行）：" + part);
}

TEST(ScenarioParser, Strict_ByteOrderMarkOrNul_Rejected)
{
  const std::string part = "文件必须是不带 BOM 的 UTF-8";
  for (const std::string bom : {"\xEF\xBB\xBF", "\xFE\xFF", "\xFF\xFE"}) {
    expect_scenario_rejected(bom + FULL_SCENARIO, part);
  }
  // 没有 BOM 的 UTF-16，yaml-cpp 会自动识别
  std::string utf16;
  for (const char c : std::string("{order_id: x}")) {
    utf16 += c;
    utf16 += '\0';
  }
  expect_event_rejected("CancelRequested", utf16, part);
  std::string with_nul = FULL_SCENARIO;
  with_nul += '\0';
  expect_scenario_rejected(with_nul, part);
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
    "{order_id: o1, active_op_id: op1, cargo_location: AMR, device_stopped: true, abort: true, "
    "note: 已复位}");
  EXPECT_EQ(resolve.order_id, "o1");
  EXPECT_EQ(resolve.active_op_id, "op1");
  EXPECT_EQ(resolve.cargo_location, CargoLocation::AMR);
  EXPECT_TRUE(resolve.device_stopped);
  EXPECT_TRUE(resolve.abort);
  EXPECT_EQ(resolve.note, "已复位");

  const ReleaseAmrRequested release = event_or_fail<ReleaseAmrRequested>(
    "ReleaseAmrRequested", "{amr_id: robot1, quarantine_op_id: op1, note: 已确认停止}");
  EXPECT_EQ(release.amr_id, "robot1");
  EXPECT_EQ(release.quarantine_op_id, "op1");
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
      "{order_id: o, active_op_id: op, cargo_location: SOURCE, device_stopped: false, "
      "abort: false}").note, "");
  EXPECT_EQ(
    event_or_fail<ReleaseAmrRequested>(
      "ReleaseAmrRequested", "{amr_id: r, quarantine_op_id: op}").note, "");
  EXPECT_EQ(
    event_or_fail<NavFinished>("NavFinished", "{op_id: o, result: SUCCEEDED}").reason, "");
}

TEST(ScenarioParser, Event_StationFinishedWithDetailKey_RejectedAsUnknownKey)
{
  // 07 第 3.1 节：场景中的 StationFinished 只接受 op_id、code，不接受 detail
  expect_event_rejected(
    "StationFinished", "{op_id: o, code: FAULT, detail: 夹爪卡住}", "未知的键 \"detail\"");
  expect_event_rejected(
    "StationFinished", "{op_id: o, code: FAULT, detail: \"\"}", "未知的键 \"detail\"");
}

TEST(ScenarioParser, Event_StationFinishedWithoutDetail_DetailEmpty)
{
  // 回放时设备说明为空
  const StationFinished station = event_or_fail<StationFinished>(
    "StationFinished", "{op_id: op2, code: FAILED}");
  EXPECT_EQ(station.op_id, "op2");
  EXPECT_EQ(station.code, StationResultCode::FAILED);
  EXPECT_EQ(station.detail, "");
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
    "{order_id: o, active_op_id: op, cargo_location: TRUCK, device_stopped: true, abort: false}",
    "不认识的取值 \"TRUCK\"");
}

TEST(ScenarioParser, Event_MissingOrWrongShapeField_Rejected)
{
  expect_event_rejected(
    "OrderSubmitted", "{client_request_id: r, source_station: A, dest_station: B}",
    "缺少字段 \"cargo_id\"");
  expect_event_rejected(
    "ResolveRequested", "{order_id: o, active_op_id: op, cargo_location: AMR, abort: false}",
    "缺少字段 \"device_stopped\"");
  expect_event_rejected("NavFinished", "{op_id: o}", "缺少字段 \"result\"");
  expect_event_rejected("TimerFired", "{timer_id: t}", "缺少字段 \"generation\"");
  expect_event_rejected("DeviceReadyChanged", "{device_id: d}", "缺少字段 \"ready\"");
  expect_event_rejected("CancelRequested", "o1", "应当是映射");
  expect_event_rejected("CancelRequested", "{order_id: [o1]}", "应当是单个值");
}

TEST(ScenarioParser, Event_ResolveActiveOpIdMissingOrNull_Rejected)
{
  // 07 第 3.1 节：除 note、reason 外的字段全部必填。其余字段都合格，只有 active_op_id 有问题
  const std::string others = "cargo_location: AMR, device_stopped: true, abort: false}";
  expect_event_rejected(
    "ResolveRequested", "{order_id: o, " + others, "缺少字段 \"active_op_id\"");
  for (const std::string null_text : {"", "null", "~"}) {
    SCOPED_TRACE("active_op_id 写作“" + null_text + "”");
    expect_event_rejected(
      "ResolveRequested", "{order_id: o, active_op_id: " + null_text + ", " + others,
      "不能为空值");
  }
}

TEST(ScenarioParser, Event_ResolveActiveOpIdEmptyString_ParsedAsEmpty)
{
  // 显式空串不是格式错误：它进入内核，由内核拒绝
  const ResolveRequested resolve = event_or_fail<ResolveRequested>(
    "ResolveRequested",
    "{order_id: o, active_op_id: \"\", cargo_location: AMR, device_stopped: true, abort: false}");
  EXPECT_EQ(resolve.order_id, "o");
  EXPECT_EQ(resolve.active_op_id, "");
  EXPECT_EQ(resolve.cargo_location, CargoLocation::AMR);
}

TEST(ScenarioParser, Event_ReleaseQuarantineOpIdMissingOrNull_Rejected)
{
  // 07 第 3.1 节：除 note、reason 外的字段全部必填。其余字段都合格，只有 quarantine_op_id 有问题
  expect_event_rejected(
    "ReleaseAmrRequested", "{amr_id: r, note: 已确认}", "缺少字段 \"quarantine_op_id\"");
  for (const std::string null_text : {"", "null", "~"}) {
    SCOPED_TRACE("quarantine_op_id 写作“" + null_text + "”");
    expect_event_rejected(
      "ReleaseAmrRequested", "{amr_id: r, quarantine_op_id: " + null_text + "}", "不能为空值");
  }
}

TEST(ScenarioParser, Event_ReleaseQuarantineOpIdEmptyString_ParsedAsEmpty)
{
  // 显式空串不是格式错误：它进入内核，由内核按操作号不一致拒绝
  const ReleaseAmrRequested release = event_or_fail<ReleaseAmrRequested>(
    "ReleaseAmrRequested", "{amr_id: r, quarantine_op_id: \"\"}");
  EXPECT_EQ(release.amr_id, "r");
  EXPECT_EQ(release.quarantine_op_id, "");
}

// ---------- 名字对照 ----------

namespace
{

template<typename Value>
using NameTable = std::vector<std::pair<std::string, Value>>;  // 文字 -> 预期的枚举值

// 文字 -> 枚举值，逐项核对。
template<typename Value>
void expect_values(
  const NameTable<Value> & table, std::optional<Value>(*from_name)(const std::string &))
{
  for (const auto & [name, value] : table) {
    EXPECT_EQ(from_name(name), std::optional<Value>(value)) << name;
  }
}

// 枚举值 -> 文字，逐项核对。
template<typename Value>
void expect_names(const NameTable<Value> & table, std::string (* name_of)(Value))
{
  for (const auto & [name, value] : table) {
    EXPECT_EQ(name_of(value), name);
  }
}

// 两个方向都核对。预期值逐项写死：先查值再查名字的来回转换，两项对调了也能通过。
template<typename Value>
void expect_both(
  const NameTable<Value> & table, std::optional<Value>(*from_name)(const std::string &),
  std::string (* name_of)(Value))
{
  expect_values(table, from_name);
  expect_names(table, name_of);
}

}  // namespace

TEST(ScenarioParser, Names_EachTextMapsToExpectedValue)
{
  const NameTable<ReplyReason> reasons = {
    {"NONE", ReplyReason::NONE},
    {"A3_EMPTY_FIELD", ReplyReason::A3_EMPTY_FIELD},
    {"A5_REQUEST_ID_CONFLICT", ReplyReason::A5_REQUEST_ID_CONFLICT},
    {"A1_SOURCE_NOT_CONFIGURED", ReplyReason::A1_SOURCE_NOT_CONFIGURED},
    {"A1_SOURCE_CANNOT_LOAD", ReplyReason::A1_SOURCE_CANNOT_LOAD},
    {"A1_DEST_NOT_CONFIGURED", ReplyReason::A1_DEST_NOT_CONFIGURED},
    {"A1_DEST_CANNOT_UNLOAD", ReplyReason::A1_DEST_CANNOT_UNLOAD},
    {"A2_SAME_STATION", ReplyReason::A2_SAME_STATION},
    {"A4_CARGO_HAS_ACTIVE_ORDER", ReplyReason::A4_CARGO_HAS_ACTIVE_ORDER},
    {"ORDER_SEQ_EXHAUSTED", ReplyReason::ORDER_SEQ_EXHAUSTED},
    {"ORDER_NOT_FOUND", ReplyReason::ORDER_NOT_FOUND},
    {"ORDER_ALREADY_ENDED", ReplyReason::ORDER_ALREADY_ENDED},
    {"T29_CANCEL_IN_PROGRESS", ReplyReason::T29_CANCEL_IN_PROGRESS},
    {"T23_CANCEL_NOT_ALLOWED_IN_STATE", ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE},
    {"AMR_NOT_FOUND", ReplyReason::AMR_NOT_FOUND},
    {"AMR_NOT_QUARANTINED", ReplyReason::AMR_NOT_QUARANTINED},
    {"QUARANTINE_OP_MISMATCH", ReplyReason::QUARANTINE_OP_MISMATCH},
    {"INVALID_CARGO_LOCATION", ReplyReason::INVALID_CARGO_LOCATION},
    {"NOT_AWAITING_RECONCILIATION", ReplyReason::NOT_AWAITING_RECONCILIATION},
    {"T26_DEVICE_NOT_STOPPED", ReplyReason::T26_DEVICE_NOT_STOPPED},
    {"T26_CARGO_LOCATION_UNSPECIFIED", ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED},
    {"T26_ABORT_NOT_AT_SOURCE", ReplyReason::T26_ABORT_NOT_AT_SOURCE},
    {"T26_CARGO_CONFLICTS_WITH_RECORD", ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD},
    {"T26_ACTIVE_OP_MISMATCH", ReplyReason::T26_ACTIVE_OP_MISMATCH},
    {"INTERNAL_ERROR", ReplyReason::INTERNAL_ERROR}};
  // INTERNAL_ERROR 是最后一个枚举值：在它之前增加应答原因而这里没有同步时，条数对不上
  EXPECT_EQ(reasons.size(), static_cast<std::size_t>(ReplyReason::INTERNAL_ERROR) + 1);
  expect_both(reasons, &wcs_test::reply_reason_from_name, &wcs_test::reply_reason_name);

  const NameTable<OrderState> order_states = {
    {"QUEUED", OrderState::QUEUED}, {"TO_SOURCE", OrderState::TO_SOURCE},
    {"LOADING", OrderState::LOADING}, {"TO_DEST", OrderState::TO_DEST},
    {"UNLOADING", OrderState::UNLOADING}, {"CANCELING", OrderState::CANCELING},
    {"NEEDS_RECONCILIATION", OrderState::NEEDS_RECONCILIATION},
    {"COMPLETED", OrderState::COMPLETED}, {"FAILED", OrderState::FAILED},
    {"CANCELED", OrderState::CANCELED}};
  expect_both(order_states, &wcs_test::order_state_from_name, &wcs_test::order_state_name);

  const NameTable<VehicleState> vehicle_states = {
    {"AVAILABLE", VehicleState::AVAILABLE}, {"ASSIGNED", VehicleState::ASSIGNED},
    {"QUARANTINED", VehicleState::QUARANTINED}};
  expect_both(vehicle_states, &wcs_test::vehicle_state_from_name, &wcs_test::vehicle_state_name);

  const NameTable<CargoLocation> locations = {
    {"SOURCE", CargoLocation::SOURCE}, {"AMR", CargoLocation::AMR},
    {"DEST", CargoLocation::DEST}, {"UNKNOWN", CargoLocation::UNKNOWN}};
  expect_both(locations, &wcs_test::cargo_location_from_name, &wcs_test::cargo_location_name);

  const NameTable<LoggedKind> logged_kinds = {
    {"重复", LoggedKind::DUPLICATE}, {"过期", LoggedKind::STALE},
    {"已放弃", LoggedKind::ABANDONED}, {"已结束", LoggedKind::ENDED}};
  expect_both(logged_kinds, &wcs_test::logged_kind_from_name, &wcs_test::logged_kind_name);

  // 下面几种只有“文字 -> 值”一个方向
  expect_values<NavResult>(
    {{"SUCCEEDED", NavResult::SUCCEEDED}, {"FAILED", NavResult::FAILED},
      {"CANCELED", NavResult::CANCELED}},
    &wcs_test::nav_result_from_name);
  expect_values<StationResultCode>(
    {{"SUCCEEDED", StationResultCode::SUCCEEDED}, {"REJECTED", StationResultCode::REJECTED},
      {"FAILED", StationResultCode::FAILED}, {"FAULT", StationResultCode::FAULT}},
    &wcs_test::station_result_from_name);
  expect_values<OpType>(
    {{"LOAD", OpType::LOAD}, {"UNLOAD", OpType::UNLOAD}}, &wcs_test::station_op_type_from_name);
  const std::vector<std::pair<std::string, std::pair<bool, bool>>> roles = {
    {"LOAD", {true, false}}, {"UNLOAD", {false, true}}, {"BOTH", {true, true}}};
  for (const auto & [name, expected] : roles) {
    const std::optional<StationRole> role = wcs_test::station_role_from_name(name);
    ASSERT_TRUE(role.has_value()) << name;
    EXPECT_EQ(role->can_load, expected.first) << name;
    EXPECT_EQ(role->can_unload, expected.second) << name;
  }
}

TEST(ScenarioParser, Names_UnknownRejected)
{
  for (const std::string name : {"", "none", "DONE", "LOADING "}) {
    EXPECT_FALSE(wcs_test::reply_reason_from_name(name).has_value()) << name;
    EXPECT_FALSE(wcs_test::order_state_from_name(name).has_value()) << name;
    EXPECT_FALSE(wcs_test::vehicle_state_from_name(name).has_value()) << name;
    EXPECT_FALSE(wcs_test::cargo_location_from_name(name).has_value()) << name;
    EXPECT_FALSE(wcs_test::logged_kind_from_name(name).has_value()) << name;
    EXPECT_FALSE(wcs_test::nav_result_from_name(name).has_value()) << name;
    EXPECT_FALSE(wcs_test::station_result_from_name(name).has_value()) << name;
    EXPECT_FALSE(wcs_test::station_op_type_from_name(name).has_value()) << name;
    EXPECT_FALSE(wcs_test::station_role_from_name(name).has_value()) << name;
  }
  EXPECT_FALSE(wcs_test::station_op_type_from_name("NAV_SOURCE").has_value());
  EXPECT_FALSE(wcs_test::station_op_type_from_name("NAV_DEST").has_value());
  EXPECT_FALSE(wcs_test::logged_kind_from_name("报警").has_value());
  // 不是合法枚举值
  EXPECT_EQ(wcs_test::order_state_name(static_cast<OrderState>(99)), "未知取值 99");
  EXPECT_EQ(wcs_test::vehicle_state_name(static_cast<VehicleState>(99)), "未知取值 99");
  EXPECT_EQ(wcs_test::cargo_location_name(static_cast<CargoLocation>(99)), "未知取值 99");
  EXPECT_EQ(wcs_test::reply_reason_name(static_cast<ReplyReason>(99)), "未知取值 99");
  EXPECT_EQ(wcs_test::logged_kind_name(static_cast<LoggedKind>(99)), "未知取值 99");
}

// ---------- 整个场景 ----------

TEST(ScenarioParser, Document_FullScenario_AllPartsParsed)
{
  const Scenario scenario = scenario_or_fail(FULL_SCENARIO);
  EXPECT_EQ(scenario.name, "示例场景");
  EXPECT_EQ(scenario.covers, (std::vector<std::string>{"T01", "T03", "V01"}));
  ASSERT_EQ(scenario.initial.vehicles.size(), 1u);
  ASSERT_EQ(scenario.initial.stations.size(), 2u);
  ASSERT_EQ(scenario.steps.size(), 2u);

  const wcs_test::ScenarioStep & first = scenario.steps[0];
  EXPECT_EQ(first.line, 7);
  EXPECT_TRUE(std::holds_alternative<OrderSubmitted>(first.event));
  ASSERT_TRUE(first.reply.has_value());
  EXPECT_TRUE(first.reply->accepted);
  EXPECT_EQ(first.reply->reason, ReplyReason::NONE);
  EXPECT_EQ(first.reply->order_id, "ORD-000001");
  EXPECT_EQ(first.order_states.at("ORD-000001"), OrderState::TO_SOURCE);
  ASSERT_EQ(first.commands.size(), 1u);
  EXPECT_TRUE(std::holds_alternative<SendNav>(first.commands[0]));
  EXPECT_FALSE(first.logged.has_value());
  ASSERT_TRUE(first.vehicle_states.has_value());
  EXPECT_EQ(first.vehicle_states->at("robot1"), VehicleState::ASSIGNED);
  ASSERT_TRUE(first.held.has_value());
  EXPECT_EQ(first.held->size(), 3u);
  EXPECT_EQ(first.held->at("B"), "ORD-000001");

  const wcs_test::ScenarioStep & second = scenario.steps[1];
  EXPECT_FALSE(second.reply.has_value());
  EXPECT_TRUE(second.commands.empty());
  EXPECT_EQ(second.logged, LoggedKind::STALE);
  // 没写 expect_vehicles、expect_held 表示这一步不比较，与“写了空表”不同
  EXPECT_FALSE(second.vehicle_states.has_value());
  EXPECT_FALSE(second.held.has_value());

  EXPECT_EQ(scenario.final_state.orders.at("ORD-000001").state, OrderState::TO_SOURCE);
  EXPECT_EQ(
    scenario.final_state.orders.at("ORD-000001").cargo_location, CargoLocation::SOURCE);
  EXPECT_EQ(scenario.final_state.vehicle_states.at("robot1"), VehicleState::ASSIGNED);
  EXPECT_EQ(scenario.final_state.held.size(), 3u);
}

TEST(ScenarioParser, Document_MissingOrUnknownKeys_Rejected)
{
  expect_scenario_rejected(
    full_scenario_with("name: 示例场景\n", ""), "缺少字段 \"name\"");
  expect_scenario_rejected(
    full_scenario_with("covers: [T01, T03, V01]\n", ""), "缺少字段 \"covers\"");
  expect_scenario_rejected(
    full_scenario_with("name: 示例场景", "name: 示例场景\nextra: 1"), "未知的键 \"extra\"");
  expect_scenario_rejected(
    full_scenario_with("name: 示例场景", "name: 示例场景\nname: x"), "重复的键 \"name\"");
  expect_scenario_rejected(
    full_scenario_with("    expect_logged: 过期", "    expect_loged: 过期"),
    "未知的键 \"expect_loged\"");
  expect_scenario_rejected(
    scenario_with_step("{args: {}, expect_state: {}, expect_commands: []}"),
    "缺少字段 \"event\"");
  expect_scenario_rejected(
    scenario_with_step("{event: DeviceOnline, expect_state: {}, expect_commands: []}"),
    "缺少字段 \"args\"");
  expect_scenario_rejected(
    scenario_with_step("{event: DeviceOnline, args: {device_id: d}, expect_commands: []}"),
    "缺少字段 \"expect_state\"");
  expect_scenario_rejected(
    scenario_with_step("{event: DeviceOnline, args: {device_id: d}, expect_state: {}}"),
    "缺少字段 \"expect_commands\"");
}

TEST(ScenarioParser, Document_EmptyOrWrongShape_Rejected)
{
  expect_scenario_rejected(
    full_scenario_with("name: 示例场景", "name: \"\""), "不能为空字符串");
  const std::string head = "name: n\ncovers: [T01]\ninitial: {amrs: [], stations: []}\n";
  const std::string tail = "expect_final: {orders: {}, vehicles: {}, held: {}}\n";
  expect_scenario_rejected(head + "steps: []\n" + tail, "不能是空列表");
  expect_scenario_rejected(head + "steps: {}\n" + tail, "应当是列表");
  expect_scenario_rejected(head + "steps: [abc]\n" + tail, "应当是映射");
  expect_scenario_rejected("[1]", "应当是映射");
  expect_scenario_rejected("name: [", "YAML 错误");
  expect_scenario_rejected("", "实际有 0 个");
  expect_scenario_rejected(
    std::string(FULL_SCENARIO) + "---\nname: second\n", "实际有 2 个");
}

TEST(ScenarioParser, Document_ErrorNamesFileStepAndField)
{
  Scenario scenario;
  std::string error;
  const std::string text = full_scenario_with(
    "args: {op_id: unknown, result: SUCCEEDED}", "args: {op_id: unknown, result: DONE}");
  ASSERT_FALSE(wcs_test::parse_scenario_text(text, "sample.yaml", scenario, error));
  EXPECT_EQ(error, "sample.yaml：第 2 步：args.result（第 16 行）：不认识的取值 \"DONE\"");
  // 步骤中的字段只写字段路径，步号写在前面
  ASSERT_FALSE(
    wcs_test::parse_scenario_text(
      full_scenario_with("expect_logged: 过期", "expect_logged: 报警"), "sample.yaml", scenario,
      error));
  EXPECT_EQ(error, "sample.yaml：第 2 步：expect_logged（第 19 行）：不认识的取值 \"报警\"");
  ASSERT_FALSE(
    wcs_test::parse_scenario_text(
      full_scenario_with("ORD-000001-01-NAV_SOURCE, amr_id: robot1,", "x,"), "sample.yaml",
      scenario, error));
  EXPECT_EQ(
    error, "sample.yaml：第 1 步：expect_commands[0]（第 12 行）：缺少字段 \"amr_id\"");
  // 缺少步骤自身的字段时只写行号
  ASSERT_FALSE(
    wcs_test::parse_scenario_text(
      full_scenario_with(
        "    expect_state: {ORD-000001: TO_SOURCE}\n    expect_commands: []",
        "    expect_commands: []"),
      "sample.yaml", scenario, error));
  EXPECT_EQ(error, "sample.yaml：第 2 步：第 15 行：缺少字段 \"expect_state\"");
  // initial 中的错误不带步号
  ASSERT_FALSE(
    wcs_test::parse_scenario_text(
      full_scenario_with("{id: robot1}", "{id: ~}"), "sample.yaml", scenario, error));
  EXPECT_EQ(error, "sample.yaml：initial.amrs[0].id（第 4 行）：不能为空值（空字符串请写 \"\"）");
}

TEST(ScenarioParser, Document_ErrorLines_PointToTheField)
{
  // 事件名写错：报 event 的行（第 15 行），不是 args 的行
  expect_scenario_error(
    full_scenario_with("event: NavFinished", "event: NavDone"),
    "sample.yaml：第 2 步：event（第 15 行）：不认识的事件类型 \"NavDone\"");
  // 同时缺 args：先报事件名
  expect_scenario_error(
    full_scenario_with(
      "event: NavFinished\n    args: {op_id: unknown, result: SUCCEEDED}", "event: NavDone"),
    "sample.yaml：第 2 步：event（第 15 行）：不认识的事件类型 \"NavDone\"");
  // 参数写错：仍报参数的行
  expect_scenario_error(
    full_scenario_with("args: {op_id: unknown, result", "args:\n      {op_id: unknown, resul"),
    "sample.yaml：第 2 步：args（第 17 行）：未知的键 \"resul\"");
  // 离线却就绪：写了 ready 报 ready 的行，没写报 online 的行
  const std::string what = "：online 为 false 时必须同时写 ready: false";
  expect_scenario_error(
    full_scenario_with("[{id: robot1}]", "\n  - id: robot1\n    online: false"),
    "sample.yaml：initial.amrs[0].online（第 6 行）" + what);
  expect_scenario_error(
    full_scenario_with("[{id: robot1}]", "\n  - id: robot1\n    online: false\n    ready: true"),
    "sample.yaml：initial.amrs[0].ready（第 7 行）" + what);
  expect_scenario_error(
    full_scenario_with("[{id: robot1}]", "\n  - id: robot1\n    ready: true\n    online: false"),
    "sample.yaml：initial.amrs[0].ready（第 6 行）" + what);
  // 第二个文档的起始行：内容从第 24 行开始
  const std::string documents = "sample.yaml：应当恰好有一个 YAML 文档，实际有 ";
  expect_scenario_error(
    std::string(FULL_SCENARIO) + "---\nname: second\n", documents + "2 个，第二个从第 24 行开始");
  expect_scenario_error(
    std::string(FULL_SCENARIO) + "...\nname: second\n", documents + "2 个，第二个从第 25 行开始");
  // 空的第二个文档、第三个文档
  expect_scenario_error(
    std::string(FULL_SCENARIO) + "# 注释\n---\n", documents + "2 个，第二个从第 25 行开始");
  expect_scenario_error(
    std::string(FULL_SCENARIO) + "---\n---\nname: x\n", documents + "3 个，第二个从第 24 行开始");
  expect_scenario_error("", documents + "0 个");
}

TEST(ScenarioParser, Document_BlankName_Rejected)
{
  for (const std::string name : {"\" \"", "\"\\t\\n\\r\\v\\f\"", "\"　\"", "\" 　 \""}) {
    expect_scenario_rejected(
      full_scenario_with("name: 示例场景", "name: " + name), "不能全是空白字符");
  }
  const std::string text = full_scenario_with("name: 示例场景", "name: \"　一、二 \"");
  EXPECT_EQ(scenario_or_fail(text).name, "　一、二 ");
}

// ---------- covers ----------

TEST(ScenarioParser, Covers_EveryFirstStageId_Accepted)
{
  const std::string all =
    "[T01, T02, T03, T04, T05, T06, T07, T08, T09, T10, T11, T12, T13, T14, T15, T16, T17, "
    "T18, T19, T20, T21, T22, T23, T24, T25, T26, T29, T30, T31, V01, V02, V03, V04, V05, "
    "E1, E2, E3, E4, E5, E6, A1, A2, A3, A4, A5, I1, I2, I3, I4, I9]";
  const Scenario scenario =
    scenario_or_fail(full_scenario_with("[T01, T03, V01]", all));
  EXPECT_EQ(scenario.covers.size(), 50u);
}

TEST(ScenarioParser, Covers_BadOrOutOfScopeOrDuplicate_Rejected)
{
  const auto with_covers = [](const std::string & covers) {
      return full_scenario_with("[T01, T03, V01]", covers);
    };
  expect_scenario_rejected(with_covers("[]"), "不能是空列表");
  expect_scenario_rejected(with_covers("T01"), "应当是列表");
  expect_scenario_rejected(with_covers("[[T01]]"), "应当是单个值");
  for (const std::string bad : {"T1", "T001", "E01", "V1", "X1", "t01", "Q24", "T0A", "\"\""}) {
    expect_scenario_rejected(with_covers("[" + bad + "]"), "不是规格编号的写法");
  }
  // 写法正确但不属于 M1：超时转移、恢复相关规则、后续阶段的不变量、不存在的编号
  for (const std::string outside : {"T27", "T28", "T00", "T99", "A6", "I5", "I6", "I8", "V06"}) {
    expect_scenario_rejected(with_covers("[" + outside + "]"), "不在 04 第 9 节 M1 列中");
  }
  expect_scenario_rejected(with_covers("[T01, T03, T01]"), "重复的编号 T01");
}

// ---------- 应答与 expect_logged ----------

TEST(ScenarioParser, Reply_RequiredForRequestsOnly)
{
  const std::string reply = ", expect_reply: {accepted: false, reason: ORDER_NOT_FOUND}";
  const Scenario scenario = scenario_or_fail(cancel_step(reply));
  ASSERT_EQ(scenario.steps.size(), 1u);
  ASSERT_TRUE(scenario.steps[0].reply.has_value());
  EXPECT_FALSE(scenario.steps[0].reply->accepted);
  EXPECT_EQ(scenario.steps[0].reply->reason, ReplyReason::ORDER_NOT_FOUND);
  EXPECT_FALSE(scenario.steps[0].reply->order_id.has_value());

  expect_scenario_rejected(cancel_step(""), "服务请求必须写 expect_reply");
  const std::vector<std::string> other_requests = {
    "{event: OrderSubmitted, args: {client_request_id: r, source_station: A, dest_station: B, "
    "cargo_id: c}",
    "{event: ResolveRequested, args: {order_id: o, active_op_id: op, cargo_location: AMR, "
    "device_stopped: true, abort: false}",
    "{event: ReleaseAmrRequested, args: {amr_id: r, quarantine_op_id: op}"};
  for (const std::string & request : other_requests) {
    expect_scenario_rejected(
      scenario_with_step(request + ", expect_state: {}, expect_commands: []}"),
      "服务请求必须写 expect_reply");
  }
  expect_scenario_rejected(device_step(reply), "只有服务请求才有应答");
}

TEST(ScenarioParser, Reply_BadFields_Rejected)
{
  expect_scenario_rejected(
    cancel_step(", expect_reply: {accepted: true}"), "缺少字段 \"reason\"");
  expect_scenario_rejected(
    cancel_step(", expect_reply: {reason: NONE}"), "缺少字段 \"accepted\"");
  expect_scenario_rejected(
    cancel_step(", expect_reply: {accepted: yes, reason: NONE}"), "true 或 false");
  expect_scenario_rejected(
    cancel_step(", expect_reply: {accepted: true, reason: OK}"), "不认识的取值 \"OK\"");
  expect_scenario_rejected(
    cancel_step(", expect_reply: {accepted: true, reason: NONE, note: x}"), "未知的键 \"note\"");
  expect_scenario_rejected(
    cancel_step(", expect_reply: {accepted: true, reason: NONE, order_id: ~}"), "不能为空值");
  expect_scenario_rejected(cancel_step(", expect_reply: accepted"), "应当是映射");
}

TEST(ScenarioParser, Logged_OnlyForMatchingEvents)
{
  for (const std::string kind : {"重复", "过期", "已放弃", "已结束"}) {
    const Scenario scenario = scenario_or_fail(device_step(", expect_logged: " + kind));
    ASSERT_EQ(scenario.steps.size(), 1u);
    ASSERT_TRUE(scenario.steps[0].logged.has_value());
    EXPECT_EQ(wcs_test::logged_kind_name(*scenario.steps[0].logged), kind);
  }
  const std::string timer =
    "{event: TimerFired, args: {timer_id: t, generation: 1}, expect_state: {}, "
    "expect_commands: [], expect_logged: ";
  EXPECT_EQ(
    scenario_or_fail(scenario_with_step(timer + "过期}")).steps.at(0).logged, LoggedKind::STALE);
  for (const std::string kind : {"重复", "已放弃", "已结束"}) {
    expect_scenario_rejected(scenario_with_step(timer + kind + "}"), "这种事件不能写 " + kind);
  }
  expect_scenario_rejected(
    cancel_step(", expect_reply: {accepted: true, reason: NONE}, expect_logged: 过期"),
    "这种事件不能写 过期");
  expect_scenario_rejected(
    scenario_with_step(
      "{event: DeviceOnline, args: {device_id: d}, expect_state: {}, expect_commands: [], "
      "expect_logged: 过期}"),
    "这种事件不能写 过期");
  expect_scenario_rejected(device_step(", expect_logged: 报警"), "不认识的取值 \"报警\"");
}

// ---------- 命令 ----------

TEST(ScenarioParser, Commands_EveryType_Parsed)
{
  const Scenario scenario = scenario_or_fail(
    device_step(
      "",
      "[{type: SendNav, op_id: o1, amr_id: r1, target: A}, "
      "{type: CancelNav, op_id: o2}, "
      "{type: SendStationOp, op_id: o3, station_id: B, amr_id: r2, op_type: UNLOAD, "
      "cargo_id: C9}, "
      "{type: StartTimer, timer_id: t1, duration_sec: 7, generation: 3}, "
      "{type: CancelTimer, timer_id: t2}, "
      "{type: RaiseAlarm, order_id: \"\", cause: E4}]"));
  ASSERT_EQ(scenario.steps.size(), 1u);
  const std::vector<wcs_test::ExpectedCommand> & commands = scenario.steps[0].commands;
  ASSERT_EQ(commands.size(), 6u);
  const SendNav * send_nav = std::get_if<SendNav>(&commands[0]);
  const CancelNav * cancel_nav = std::get_if<CancelNav>(&commands[1]);
  const SendStationOp * station_op = std::get_if<SendStationOp>(&commands[2]);
  const StartTimer * start_timer = std::get_if<StartTimer>(&commands[3]);
  const CancelTimer * cancel_timer = std::get_if<CancelTimer>(&commands[4]);
  const ExpectedAlarm * alarm = std::get_if<ExpectedAlarm>(&commands[5]);
  ASSERT_TRUE(send_nav && cancel_nav && station_op && start_timer && cancel_timer && alarm);
  EXPECT_EQ(send_nav->op_id, "o1");
  EXPECT_EQ(send_nav->amr_id, "r1");
  EXPECT_EQ(send_nav->target, "A");
  EXPECT_EQ(cancel_nav->op_id, "o2");
  EXPECT_EQ(station_op->op_id, "o3");
  EXPECT_EQ(station_op->station_id, "B");
  EXPECT_EQ(station_op->amr_id, "r2");
  EXPECT_EQ(station_op->op_type, OpType::UNLOAD);
  EXPECT_EQ(station_op->cargo_id, "C9");
  EXPECT_EQ(start_timer->timer_id, "t1");
  EXPECT_EQ(start_timer->duration_sec, 7);
  EXPECT_EQ(start_timer->generation, 3);
  EXPECT_EQ(cancel_timer->timer_id, "t2");
  EXPECT_EQ(alarm->order_id, "");
  EXPECT_EQ(alarm->cause, "E4");
}

TEST(ScenarioParser, Commands_MissingUnknownOrWrongField_Rejected)
{
  const auto rejected = [](const std::string & command, const std::string & expected_part) {
      expect_scenario_rejected(device_step("", "[" + command + "]"), expected_part);
    };
  rejected("{op_id: o}", "缺少字段 \"type\"");
  rejected("{type: Send, op_id: o}", "不认识的命令类型 \"Send\"");
  rejected("SendNav", "应当是映射");
  rejected("{type: SendNav, op_id: o, amr_id: r}", "缺少字段 \"target\"");
  rejected("{type: CancelNav}", "缺少字段 \"op_id\"");
  rejected(
    "{type: SendStationOp, op_id: o, station_id: s, amr_id: r, op_type: LOAD}",
    "缺少字段 \"cargo_id\"");
  rejected(
    "{type: SendStationOp, op_id: o, station_id: s, amr_id: r, op_type: NAV_DEST, cargo_id: c}",
    "不认识的取值 \"NAV_DEST\"");
  rejected("{type: StartTimer, timer_id: t, duration_sec: 2}", "缺少字段 \"generation\"");
  rejected(
    "{type: StartTimer, timer_id: t, duration_sec: 2.5, generation: 1}", "十进制非负整数");
  rejected("{type: CancelTimer, timer_id: t, generation: 1}", "未知的键 \"generation\"");
  rejected("{type: CancelNav, op_id: o, type: CancelNav}", "重复的键 \"type\"");
  expect_scenario_rejected(
    device_step("", "{type: CancelNav, op_id: o}"), "应当是列表");
}

TEST(ScenarioParser, Commands_AlarmCauseMustBeSpecNumber)
{
  const auto alarm = [](const std::string & fields) {
      return device_step("", "[{type: RaiseAlarm, " + fields + "}]");
    };
  expect_scenario_rejected(alarm("order_id: o"), "缺少字段 \"cause\"");
  expect_scenario_rejected(alarm("cause: E4"), "缺少字段 \"order_id\"");
  for (const std::string bad : {"操作已放弃", "E04", "T4", "E4：", "\"\""}) {
    expect_scenario_rejected(alarm("order_id: o, cause: " + bad), "应当是规格编号");
  }
  // 写法正确但不属于 M1，或不存在
  for (const std::string outside : {"T27", "T99", "A6", "V06", "I5"}) {
    expect_scenario_rejected(
      alarm("order_id: o, cause: " + outside),
      "expect_commands[0].cause（第 5 行）：" + outside + " 不在 04 第 9 节 M1 列中");
  }
  // 报警原因的长段文字不写进场景
  expect_scenario_rejected(
    alarm("order_id: o, cause: E4, reason: x"), "未知的键 \"reason\"");
}

// ---------- 状态表、最终状态、读文件 ----------

TEST(ScenarioParser, StateTables_BadShapeOrValue_Rejected)
{
  const std::string state = "    expect_state: {ORD-000001: TO_SOURCE}\n    expect_commands:\n";
  const auto with_state = [&state](const std::string & table) {
      return full_scenario_with(
        state, "    expect_state: " + table + "\n    expect_commands:\n");
    };
  expect_scenario_rejected(with_state("[ORD-000001]"), "应当是映射");
  expect_scenario_rejected(with_state("{ORD-000001: DONE}"), "不认识的取值 \"DONE\"");
  expect_scenario_rejected(with_state("{ORD-000001: ~}"), "不能为空值");
  expect_scenario_rejected(
    with_state("{ORD-000001: QUEUED, ORD-000001: FAILED}"), "重复的键");
  expect_scenario_rejected(with_state("~"), "不能为空值");
  expect_scenario_rejected(
    device_step(", expect_vehicles: {robot1: IDLE}"), "不认识的取值 \"IDLE\"");
  expect_scenario_rejected(device_step(", expect_vehicles: robot1"), "应当是映射");
  expect_scenario_rejected(device_step(", expect_held: {A: [o]}"), "应当是单个值");
  expect_scenario_rejected(device_step(", expect_held: "), "不能为空值");
  // 写了空表表示“应当没有任何车辆、任何持有关系”
  const Scenario empty = scenario_or_fail(
    device_step(", expect_vehicles: {}, expect_held: {}"));
  ASSERT_EQ(empty.steps.size(), 1u);
  ASSERT_TRUE(empty.steps[0].vehicle_states.has_value() && empty.steps[0].held.has_value());
  EXPECT_TRUE(empty.steps[0].vehicle_states->empty());
  EXPECT_TRUE(empty.steps[0].held->empty());
}

TEST(ScenarioParser, Final_MissingOrBadContent_Rejected)
{
  const std::string head =
    "name: n\ncovers: [T01]\ninitial: {amrs: [], stations: []}\n"
    "steps: [{event: DeviceOnline, args: {device_id: d}, expect_state: {}, "
    "expect_commands: []}]\n";
  expect_scenario_rejected(head, "缺少字段 \"expect_final\"");
  const auto final_text = [&head](const std::string & content) {
      return head + "expect_final: " + content + "\n";
    };
  expect_scenario_rejected(final_text("{vehicles: {}, held: {}}"), "缺少字段 \"orders\"");
  expect_scenario_rejected(final_text("{orders: {}, held: {}}"), "缺少字段 \"vehicles\"");
  expect_scenario_rejected(final_text("{orders: {}, vehicles: {}}"), "缺少字段 \"held\"");
  expect_scenario_rejected(
    final_text("{orders: {}, vehicles: {}, held: {}, ops: {}}"), "未知的键 \"ops\"");
  const auto with_order = [&final_text](const std::string & order) {
      return final_text("{orders: {o1: " + order + "}, vehicles: {}, held: {}}");
    };
  expect_scenario_rejected(with_order("COMPLETED"), "应当是映射");
  expect_scenario_rejected(with_order("{state: COMPLETED}"), "缺少字段 \"cargo_location\"");
  expect_scenario_rejected(with_order("{cargo_location: DEST}"), "缺少字段 \"state\"");
  expect_scenario_rejected(
    with_order("{state: COMPLETED, cargo_location: HERE}"), "不认识的取值 \"HERE\"");
  expect_scenario_rejected(
    with_order("{state: COMPLETED, cargo_location: DEST, amr_id: r}"), "未知的键 \"amr_id\"");
}

TEST(ScenarioParser, File_MissingOrUnreadable_Reported)
{
  Scenario scenario;
  std::string error;
  EXPECT_FALSE(wcs_test::load_scenario_file("no_such_directory/absent.yaml", scenario, error));
  EXPECT_EQ(error, "absent.yaml：无法打开文件");
  // 目录能“打开”但读不出内容
  EXPECT_FALSE(wcs_test::load_scenario_file(".", scenario, error));
  EXPECT_EQ(error, ".：无法读取文件");
  EXPECT_TRUE(scenario.name.empty());
}

TEST(ScenarioParser, File_ReadFailsHalfway_Reported)
{
  // 读到的前半段自己是一个完整、合法的场景，但后面没有读完，不能拿去解析
  FailingBuffer buffer(FULL_SCENARIO);
  std::istream broken(&buffer);
  std::string text = "unchanged";
  EXPECT_FALSE(wcs_test::read_all(broken, text));
  EXPECT_EQ(text, "unchanged");
  // 内容比一次读取的块大，同样要发现
  FailingBuffer long_buffer(std::string(10000, 'x'));
  std::istream long_broken(&long_buffer);
  EXPECT_FALSE(wcs_test::read_all(long_broken, text));

  // 正常读完：空、不足一块、正好一块、多块
  for (const std::size_t size : {0u, 5u, 4096u, 4097u, 10000u}) {
    const std::string content(size, 'x');
    std::istringstream input(content);
    ASSERT_TRUE(wcs_test::read_all(input, text));
    EXPECT_EQ(text, content);
  }
}
