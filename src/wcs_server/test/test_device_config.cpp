// 设备配置读取、校验和登记的测试（06 第 8.2、8.3 节，07 第 1 节“配置文件的 L1”）。
// 用例名中的 J、X 编号是 06 第 8.3 节的表编号。

#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_server/device_config.hpp"

using wcs::core::Orchestrator;
using wcs::server::DeviceConfig;
using wcs::server::DeviceConfigError;
using wcs::server::DeviceConfigResult;
using wcs::server::load_device_config;
using wcs::server::parse_device_config;
using wcs::server::register_devices;

namespace
{

// 基线是 06 第 8.1 节的 devices.yaml 样例，分段写出是为了能整段替换。
const char * const STATION_A =
  R"(  - id: STATION_A
    role: LOAD                         # LOAD / UNLOAD / BOTH
    pose: {x: 1.0, y: 2.0, yaw: 0.0}   # map 坐标系，单位米、弧度
)";
const char * const STATION_B =
  R"(  - id: STATION_B
    role: UNLOAD
    pose: {x: 5.0, y: 2.0, yaw: 3.14}
)";
const char * const AMRS = R"(amrs:
  - id: robot1
)";
const char * const POSE_A = "{x: 1.0, y: 2.0, yaw: 0.0}";

std::string make_stations()
{
  return std::string("stations:\n") + STATION_A + STATION_B;
}

std::string make_base()
{
  return "# config/devices.yaml\n" + make_stations() + AMRS;
}

// 把恰好出现一次的文字换掉；次数不对时测试失败，避免改动没有生效。
std::string replace_once(const std::string & text, const std::string & from, const std::string & to)
{
  const std::size_t first = text.find(from);
  if (first == std::string::npos || text.find(from, first + 1) != std::string::npos) {
    ADD_FAILURE() << "应当恰好出现一次：" << from;
    return "";
  }
  return std::string(text).replace(first, from.size(), to);
}

std::string change(const std::string & from, const std::string & to)
{
  return replace_once(make_base(), from, to);
}

DeviceConfig make_base_config()
{
  return DeviceConfig{
    {{"STATION_A", {true, false}, {1.0, 2.0, 0.0}},
      {"STATION_B", {false, true}, {5.0, 2.0, 3.14}}},
    {"robot1"}};
}

struct AcceptCase
{
  std::string text;
  DeviceConfig expected;
};

struct RejectCase
{
  std::string text;
  std::vector<std::string> reasons;
};

std::vector<std::string> get_reasons(const DeviceConfigResult & result)
{
  std::vector<std::string> reasons;
  if (const auto * errors = std::get_if<std::vector<DeviceConfigError>>(&result)) {
    for (const DeviceConfigError & error : *errors) {
      reasons.push_back(error.reason);
    }
  }
  return reasons;
}

void expect_config(const DeviceConfigResult & result, const DeviceConfig & expected)
{
  ASSERT_TRUE(std::holds_alternative<DeviceConfig>(result))
    << ::testing::PrintToString(get_reasons(result));
  const DeviceConfig & config = std::get<DeviceConfig>(result);
  EXPECT_EQ(config.amr_ids, expected.amr_ids);
  ASSERT_EQ(config.stations.size(), expected.stations.size());
  for (std::size_t index = 0; index < expected.stations.size(); ++index) {
    SCOPED_TRACE(index);
    const auto & actual = config.stations[index];
    const auto & wanted = expected.stations[index];
    EXPECT_EQ(actual.id, wanted.id);
    EXPECT_EQ(actual.role.can_load, wanted.role.can_load);
    EXPECT_EQ(actual.role.can_unload, wanted.role.can_unload);
    EXPECT_EQ(actual.pose.x, wanted.pose.x);
    EXPECT_EQ(actual.pose.y, wanted.pose.y);
    EXPECT_EQ(actual.pose.yaw, wanted.pose.yaw);
  }
}

// 返回实际跑过的输入个数，由各用例断言。
std::size_t run_accept(const std::vector<AcceptCase> & cases)
{
  std::size_t count = 0;
  for (const AcceptCase & input : cases) {
    SCOPED_TRACE(input.text);
    expect_config(parse_device_config(input.text, "devices.yaml"), input.expected);
    ++count;
  }
  return count;
}

std::size_t run_reject(const std::vector<RejectCase> & cases)
{
  std::size_t count = 0;
  for (const RejectCase & input : cases) {
    SCOPED_TRACE(input.text);
    EXPECT_EQ(get_reasons(parse_device_config(input.text, "devices.yaml")), input.reasons);
    ++count;
  }
  return count;
}

std::vector<AcceptCase> make_j1()
{
  return {{make_base(), make_base_config()}};
}

std::vector<AcceptCase> make_j5()
{
  DeviceConfig expected = make_base_config();
  expected.stations[1].role = {true, true};
  return {{change("role: UNLOAD", "role: BOTH"), expected}};
}

std::vector<AcceptCase> make_j6()
{
  const std::string long_id(64, 'B');
  const std::vector<std::vector<std::string>> values = {
    {"\"STATION_B\"", "STATION_B"}, {"! STATION_B", "STATION_B"}, {"NO", "NO"}, {"on", "on"},
    {"\"NULL\"", "NULL"}, {"!!str NULL", "NULL"}, {"station_a", "station_a"}, {"_B1", "_B1"},
    {long_id, long_id}};
  std::vector<AcceptCase> cases;
  for (const auto & value : values) {
    DeviceConfig expected = make_base_config();
    expected.stations[1].id = value[1];
    cases.push_back({change("id: STATION_B", "id: " + value[0]), expected});
  }
  return cases;
}

std::vector<AcceptCase> make_j7()
{
  const std::vector<std::pair<std::string, double>> values = {
    {"1", 1.0}, {"01.5", 1.5}, {"-0.0", 0.0}, {"\"1.0\"", 1.0}, {"!!str 1.0", 1.0},
    {"0." + std::string(400, '0') + "1", 0.0}};
  std::vector<AcceptCase> cases;
  for (const auto & value : values) {
    DeviceConfig expected = make_base_config();
    expected.stations[0].pose.x = value.second;
    cases.push_back({change("x: 1.0", "x: " + value.first), expected});
  }
  return cases;
}

std::vector<AcceptCase> make_j8()
{
  return {{change("stations:", "stations: !!seq"), make_base_config()}};
}

std::vector<AcceptCase> make_j9()
{
  const std::string reordered = std::string("  - pose: ") + POSE_A +
    "\n    role: LOAD\n    id: STATION_A\n";
  return {{change(STATION_A, reordered), make_base_config()}};
}

std::vector<AcceptCase> make_j10()
{
  DeviceConfig expected = make_base_config();
  expected.stations[1].id = "STATION_C";
  return {{change("id: STATION_B", "id: STATION_C"), expected}};
}

std::vector<AcceptCase> make_x11()
{
  DeviceConfig expected = make_base_config();
  expected.stations[0].id = "STATION_C";
  return {{change("id: STATION_A", "id: STATION_C"), expected}};
}

std::vector<RejectCase> make_x1()
{
  return {
    {"", {"文件中没有内容"}},
    {"[]", {"应当是映射"}},
    {"STATION_A", {"应当是映射"}},
    {make_base() + "---\n{}\n", {"只能有一个 YAML 文档"}}};
}

std::vector<RejectCase> make_x2()
{
  return {
    {change(make_stations(), ""), {"缺少键：stations"}},
    {change(AMRS, ""), {"缺少键：amrs"}},
    {make_base() + "extra: 1\n", {"多余的键：extra"}},
    {make_base() + "amrs: [{id: robot1}]\n", {"重复的键：amrs"}},
    {make_base() + "\"amrs\": [{id: robot1}]\n", {"重复的键：amrs"}}};
}

std::vector<RejectCase> make_x3()
{
  return {
    {change("id: STATION_A\n", "id: STATION_A\n    extra: 1\n"), {"多余的键：extra"}},
    {change("role: LOAD", ""), {"缺少键：role"}},
    {change("role: LOAD", "role: LOAD\n    role: LOAD"), {"重复的键：role"}},
    {change("role: LOAD", "<<: {role: LOAD}"), {"多余的键：<<", "缺少键：role"}},
    {change("role: LOAD", "!!int role: LOAD"), {"不接受的标签：tag:yaml.org,2002:int"}}};
}

std::vector<RejectCase> make_x4()
{
  return {
    {change(", yaw: 0.0", ""), {"缺少键：yaw"}},
    {change("yaw: 0.0", "yaw: 0.0, z: 0.0"), {"多余的键：z"}},
    {change(POSE_A, "[1.0, 2.0, 0.0]"), {"应当是映射"}},
    {change(POSE_A, "1.0"), {"应当是映射"}},
    {change(POSE_A, std::string("!!str ") + POSE_A), {"不接受的标签：tag:yaml.org,2002:str"}}};
}

std::vector<RejectCase> make_x5()
{
  return {
    {change(make_stations(), "stations: []\n"), {"stations 不能为空"}},
    {change(AMRS, "amrs: []\n"), {"amrs 不能为空"}},
    {change(make_stations(), "stations: {}\n"), {"应当是列表"}},
    {change(AMRS, "amrs: robot1\n"), {"应当是列表"}},
    {change(STATION_A, "  - STATION_A\n"), {"应当是映射"}}};
}

std::vector<RejectCase> make_x6()
{
  const std::string null_reason = "不接受空值写法，要用这样的字符串时加引号";
  const std::string long_id(65, 'B');
  const std::vector<std::vector<std::string>> values = {
    {"NULL", null_reason}, {"null", null_reason}, {"Null", null_reason}, {"~", null_reason},
    {"", null_reason}, {"\"\"", "编号不合规："}, {"[STATION_B]", "应当是标量"},
    {"STATION-B", "编号不合规：STATION-B"}, {"1STATION", "编号不合规：1STATION"},
    {"STATIÓN_B", "编号不合规：STATIÓN_B"}, {"\"STATION_B \"", "编号不合规：STATION_B "},
    {long_id, "编号不合规：" + long_id}, {"STATION_A", "编号重复：STATION_A"},
    {"!foo STATION_B", "不接受的标签：!foo"}, {"&s STATION_B", "不接受锚点"}};
  std::vector<RejectCase> cases;
  for (const auto & value : values) {
    cases.push_back({change("id: STATION_B", "id: " + value[0]), {value[1]}});
  }
  return cases;
}

std::vector<RejectCase> make_x7()
{
  return {
    {make_base() + "  - {id: robot1}\n", {"编号重复：robot1"}},
    {change("id: robot1", "id: STATION_A"), {"编号重复：STATION_A"}},
    {change("id: robot1", "id: robot-1"), {"编号不合规：robot-1"}}};
}

std::vector<RejectCase> make_x8()
{
  const std::string prefix = "role 只能是 LOAD、UNLOAD、BOTH：";
  return {
    {change("role: LOAD", "role: load"), {prefix + "load"}},
    {change("role: LOAD", "role: \"\""), {prefix}},
    {change("role: LOAD", "role: LOAD_UNLOAD"), {prefix + "LOAD_UNLOAD"}}};
}

std::vector<RejectCase> make_x9()
{
  const std::string prefix = "不是十进制数：";
  const std::string huge(400, '9');
  const std::vector<std::vector<std::string>> values = {
    {"1e3", prefix + "1e3"}, {".5", prefix + ".5"}, {"1.", prefix + "1."},
    {"+1.0", prefix + "+1.0"}, {"inf", prefix + "inf"}, {"nan", prefix + "nan"},
    {"abc", prefix + "abc"}, {"", "不接受空值写法，要用这样的字符串时加引号"},
    {"\" 1.0\"", prefix + " 1.0"}, {"\"1.0\\n\"", prefix + "1.0\n"},
    {"!!int 1", "不接受的标签：tag:yaml.org,2002:int"}, {huge, "数值超出范围：" + huge}};
  std::vector<RejectCase> cases;
  for (const auto & value : values) {
    cases.push_back({change("x: 1.0", "x: " + value[0]), {value[1]}});
  }
  return cases;
}

std::vector<RejectCase> make_x10()
{
  const std::string anchored = change(POSE_A, std::string("&p ") + POSE_A);
  return {{replace_once(anchored, "{x: 5.0, y: 2.0, yaw: 3.14}", "*p"), {"不接受锚点"}}};
}

// 当前用例专用的目录，开始前清空，可以重复运行。
std::filesystem::path make_case_dir()
{
  const std::filesystem::path directory = std::filesystem::path(WCS_TEST_TMP_DIR) /
    "device_config" / ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  return directory;
}

void expect_read_error(const std::string & path, const std::string & reason)
{
  const DeviceConfigResult result = load_device_config(path);
  ASSERT_TRUE(std::holds_alternative<std::vector<DeviceConfigError>>(result));
  const auto & errors = std::get<std::vector<DeviceConfigError>>(result);
  ASSERT_EQ(errors.size(), 1u);
  EXPECT_EQ(errors[0].path, path);
  EXPECT_FALSE(errors[0].line.has_value());
  EXPECT_EQ(errors[0].reason, reason);
}

}  // namespace

TEST(DeviceConfigCases, J1_Baseline_Accepted)
{
  EXPECT_EQ(run_accept(make_j1()), 1u);
}
TEST(DeviceConfigCases, J5_RoleBoth_Accepted)
{
  EXPECT_EQ(run_accept(make_j5()), 1u);
}
TEST(DeviceConfigCases, J6_StationIdSpellings_Accepted)
{
  EXPECT_EQ(run_accept(make_j6()), 9u);
}
TEST(DeviceConfigCases, J7_PoseNumbers_Accepted)
{
  EXPECT_EQ(run_accept(make_j7()), 6u);
}
TEST(DeviceConfigCases, J8_SequenceTag_Accepted)
{
  EXPECT_EQ(run_accept(make_j8()), 1u);
}
TEST(DeviceConfigCases, J9_KeyOrder_Accepted)
{
  EXPECT_EQ(run_accept(make_j9()), 1u);
}
TEST(DeviceConfigCases, J10_RenamedStation_Accepted)
{
  EXPECT_EQ(run_accept(make_j10()), 1u);
}
TEST(DeviceConfigCases, X11_DanglingCargoStation_Accepted)
{
  EXPECT_EQ(run_accept(make_x11()), 1u);
}

TEST(DeviceConfigCases, X1_WholeFile_Rejected)
{
  EXPECT_EQ(run_reject(make_x1()), 4u);
}
TEST(DeviceConfigCases, X2_TopLevelKeys_Rejected)
{
  EXPECT_EQ(run_reject(make_x2()), 5u);
}
TEST(DeviceConfigCases, X3_StationKeys_Rejected)
{
  EXPECT_EQ(run_reject(make_x3()), 5u);
}
TEST(DeviceConfigCases, X4_Pose_Rejected)
{
  EXPECT_EQ(run_reject(make_x4()), 5u);
}
TEST(DeviceConfigCases, X5_Lists_Rejected)
{
  EXPECT_EQ(run_reject(make_x5()), 5u);
}
TEST(DeviceConfigCases, X6_StationId_Rejected)
{
  EXPECT_EQ(run_reject(make_x6()), 15u);
}
TEST(DeviceConfigCases, X7_AmrId_Rejected)
{
  EXPECT_EQ(run_reject(make_x7()), 3u);
}
TEST(DeviceConfigCases, X8_Role_Rejected)
{
  EXPECT_EQ(run_reject(make_x8()), 3u);
}
TEST(DeviceConfigCases, X9_PoseNumber_Rejected)
{
  EXPECT_EQ(run_reject(make_x9()), 12u);
}
TEST(DeviceConfigCases, X10_Alias_Rejected)
{
  EXPECT_EQ(run_reject(make_x10()), 1u);
}

TEST(DeviceConfigCases, AllTables_CoverEveryInput)
{
  std::size_t accepted = 0;
  for (const auto & make : {make_j1, make_j5, make_j6, make_j7, make_j8, make_j9, make_j10,
      make_x11})
  {
    accepted += make().size();
  }
  std::size_t rejected = 0;
  for (const auto & make : {make_x1, make_x2, make_x3, make_x4, make_x5, make_x6, make_x7, make_x8,
      make_x9, make_x10})
  {
    rejected += make().size();
  }
  EXPECT_EQ(accepted, 21u);
  EXPECT_EQ(rejected, 58u);
}

TEST(DeviceConfig, TwoFieldErrors_BothReportedWithPathAndLine)
{
  const std::string text =
    replace_once(change("x: 1.0", "x: abc"), "id: robot1", "id: robot-1");

  const DeviceConfigResult result = parse_device_config(text, "some/devices.yaml");

  ASSERT_TRUE(std::holds_alternative<std::vector<DeviceConfigError>>(result));
  const auto & errors = std::get<std::vector<DeviceConfigError>>(result);
  ASSERT_EQ(errors.size(), 2u);
  EXPECT_EQ(errors[0].reason, "不是十进制数：abc");
  EXPECT_EQ(errors[0].line, 5);
  EXPECT_EQ(errors[1].reason, "编号不合规：robot-1");
  EXPECT_EQ(errors[1].line, 10);
  for (const DeviceConfigError & error : errors) {
    EXPECT_EQ(error.path, "some/devices.yaml");
  }
}

TEST(DeviceConfig, SyntaxError_OnlyOneErrorEvenAfterAnchor)
{
  const std::string broken = change("yaw: 3.14}", "yaw: 3.14");
  const std::string with_anchor = replace_once(broken, POSE_A, std::string("&p ") + POSE_A);
  for (const std::string & text : {broken, with_anchor}) {
    SCOPED_TRACE(text);
    const DeviceConfigResult result = parse_device_config(text, "devices.yaml");

    ASSERT_TRUE(std::holds_alternative<std::vector<DeviceConfigError>>(result));
    const auto & errors = std::get<std::vector<DeviceConfigError>>(result);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors[0].reason.rfind("YAML 格式错误：", 0), 0u) << errors[0].reason;
    EXPECT_TRUE(errors[0].line.has_value());
  }
}

TEST(DeviceConfig, CommentOnlyOrNullFile_Rejected)
{
  EXPECT_EQ(
    get_reasons(parse_device_config("# 只有注释\n", "devices.yaml")),
    std::vector<std::string>{"文件中没有内容"});
  EXPECT_EQ(
    get_reasons(parse_device_config("null\n", "devices.yaml")),
    std::vector<std::string>{"不接受空值写法，要用这样的字符串时加引号"});
}

TEST(DeviceConfig, ExtraCommaAfterDocument_Rejected)
{
  // 解析循环没有上限时，yaml-cpp 0.7 对这个输入一直返回空文档，靠 CTest 的超时查出。
  EXPECT_EQ(
    get_reasons(parse_device_config("{},\n", "devices.yaml")),
    std::vector<std::string>{"只能有一个 YAML 文档"});
}

TEST(DeviceConfig, ListAsKey_Rejected)
{
  EXPECT_EQ(
    get_reasons(parse_device_config(make_base() + "? [a]\n: 1\n", "devices.yaml")),
    std::vector<std::string>{"键应当是标量"});
}

TEST(DeviceConfig, CrlfLineEndings_Accepted)
{
  std::string text;
  for (const char character : make_base()) {
    if (character == '\n') {
      text += '\r';
    }
    text += character;
  }
  expect_config(parse_device_config(text, "devices.yaml"), make_base_config());
}

TEST(DeviceConfig, LoadExistingFile_ReturnsConfig)
{
  const std::filesystem::path file = make_case_dir() / "devices.yaml";
  std::ofstream(file, std::ios::binary) << make_base();

  expect_config(load_device_config(file.string()), make_base_config());
}

TEST(DeviceConfig, LoadMissingFileOrDirectory_OneErrorWithoutLine)
{
  const std::filesystem::path directory = make_case_dir();
  expect_read_error((directory / "missing.yaml").string(), "文件不存在");
  expect_read_error(directory.string(), "不是普通文件（例如是目录），无法读取");
}

TEST(DeviceRegistration, ValidConfig_DevicesAndRolesRegistered)
{
  Orchestrator orchestrator;
  const DeviceConfig config = make_base_config();

  EXPECT_FALSE(register_devices(orchestrator, config).has_value());

  EXPECT_EQ(orchestrator.resources().stations().size(), 2u);
  for (const auto & station : config.stations) {
    SCOPED_TRACE(station.id);
    EXPECT_EQ(orchestrator.resources().stations().count(station.id), 1u);
    const auto role = orchestrator.find_station_role(station.id);
    ASSERT_TRUE(role.has_value());
    EXPECT_EQ(role->can_load, station.role.can_load);
    EXPECT_EQ(role->can_unload, station.role.can_unload);
  }
  EXPECT_EQ(orchestrator.resources().vehicles().size(), 1u);
  EXPECT_EQ(orchestrator.resources().vehicles().count("robot1"), 1u);
}

TEST(DeviceRegistration, VehicleAlreadyRegistered_ReasonNamesIt)
{
  Orchestrator orchestrator;
  orchestrator.add_vehicle("robot1");

  EXPECT_EQ(
    register_devices(orchestrator, make_base_config()), "内核拒绝登记 robot1：编号已登记过");
}

TEST(DeviceRegistration, RoleWithoutLoadOrUnload_StopsAtFirstFailure)
{
  Orchestrator orchestrator;
  // 车辆也会失败，但工作站排在前面，只报第一个。
  orchestrator.add_vehicle("robot1");
  DeviceConfig config = make_base_config();
  config.stations[0].role = {false, false};

  EXPECT_EQ(register_devices(orchestrator, config), "内核拒绝登记 STATION_A：参数不合规");
  EXPECT_TRUE(orchestrator.resources().stations().empty());
}
