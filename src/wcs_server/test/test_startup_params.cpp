// 启动参数校验层和交给内核这一步的测试（07 第 1 节“启动参数”，Q36）。

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_server/startup_params.hpp"

using wcs::server::ParamsError;
using wcs::server::ParamsErrorKind;
using wcs::server::StartupConfig;
using wcs::server::apply_kernel_params;
using wcs::server::parse_startup_params;

namespace
{

const char * const PATH = "params.yaml";

using Lines = std::vector<std::pair<std::string, std::string>>;

// 七项的初值。第 i 项写在第 i+1 行，键在第 1 列，测试据此核对错误位置。
const Lines DEFAULT_LINES = {
  {"nav_max_attempts", "3"},
  {"nav_backoff_sec", "2"},
  {"station_max_attempts", "3"},
  {"station_backoff_sec", "2"},
  {"cancel_timeout_sec", "10"},
  {"goal_response_timeout_sec", "5"},
  {"device_poll_period_sec", "1"},
};

std::string join(const Lines & lines)
{
  std::string text;
  for (const auto & [name, value] : lines) {
    text += name + ": " + value + "\n";
  }
  return text;
}

std::string valid_text()
{
  return join(DEFAULT_LINES);
}

/// 把一项的取值换成 value，其余是初值。
std::string text_with(const std::string & name, const std::string & value)
{
  Lines lines = DEFAULT_LINES;
  bool is_found = false;
  for (auto & line : lines) {
    if (line.first == name) {
      line.second = value;
      is_found = true;
    }
  }
  EXPECT_TRUE(is_found) << "测试写错了参数名：" << name;
  return join(lines);
}

std::string text_without(const std::string & name)
{
  Lines lines;
  for (const auto & line : DEFAULT_LINES) {
    if (line.first != name) {
      lines.push_back(line);
    }
  }
  EXPECT_EQ(lines.size(), DEFAULT_LINES.size() - 1) << "测试写错了参数名：" << name;
  return join(lines);
}

/// 期望校验失败，返回错误列表。得到配置时记一条失败并返回空列表。
std::vector<ParamsError> errors_of(const std::string & text)
{
  const auto result = parse_startup_params(text, PATH);
  const auto * errors = std::get_if<std::vector<ParamsError>>(&result);
  if (errors == nullptr) {
    ADD_FAILURE() << "应当失败，却得到了配置。输入：\n" << text;
    return {};
  }
  EXPECT_FALSE(errors->empty()) << "失败时错误列表不能为空";
  return *errors;
}

/// 期望校验通过。失败时记一条失败并返回默认构造的配置。
StartupConfig config_of(const std::string & text)
{
  const auto result = parse_startup_params(text, PATH);
  if (const auto * errors = std::get_if<std::vector<ParamsError>>(&result)) {
    for (const ParamsError & error : *errors) {
      ADD_FAILURE() << "不应出错：" << error.name << " " << error.reason << "\n" << text;
    }
    return StartupConfig{};
  }
  return std::get<StartupConfig>(result);
}

/// 只有一条错误，并核对它的全部内容。原因只核对包含 reason_part。
void expect_single_error(
  const std::string & text, ParamsErrorKind kind, const std::string & name,
  const std::string & reason_part, std::optional<int> line, std::optional<int> column)
{
  SCOPED_TRACE(text);
  const std::vector<ParamsError> errors = errors_of(text);
  ASSERT_EQ(errors.size(), 1u);
  EXPECT_EQ(errors[0].kind, kind);
  EXPECT_EQ(errors[0].path, PATH);
  EXPECT_EQ(errors[0].name, name);
  EXPECT_NE(errors[0].reason.find(reason_part), std::string::npos) << errors[0].reason;
  EXPECT_EQ(errors[0].line, line);
  EXPECT_EQ(errors[0].column, column);
}

}  // namespace

TEST(StartupParams, EmptyContent_ReportsEmptyFile)
{
  for (const std::string text : {"", "\n\n"}) {
    expect_single_error(
      text, ParamsErrorKind::EMPTY_FILE, "", "空", std::nullopt, std::nullopt);
  }
}

TEST(StartupParams, CommentsOnly_ReportsEmptyFile)
{
  expect_single_error(
    "# 只有注释\n\n# 另一行\n", ParamsErrorKind::EMPTY_FILE, "", "空",
    std::nullopt, std::nullopt);
}

TEST(StartupParams, SingleNullDocument_ReportsEmptyFile)
{
  for (const std::string text : {"---\n", "--- # 注释\n", "...\n"}) {
    expect_single_error(
      text, ParamsErrorKind::EMPTY_FILE, "", "空", std::nullopt, std::nullopt);
  }
}

TEST(StartupParams, ExplicitNullDocument_ReportsEmptyFile)
{
  for (const std::string text : {"null\n", "~\n", "--- ~\n"}) {
    expect_single_error(
      text, ParamsErrorKind::EMPTY_FILE, "", "空", std::nullopt, std::nullopt);
  }
}

TEST(StartupParams, SyntaxError_ReportsLineAndColumn)
{
  expect_single_error(
    "nav_max_attempts: 3\n  nav_backoff_sec: 2\n", ParamsErrorKind::YAML_SYNTAX, "",
    "YAML 格式错误", 2, 18);
  expect_single_error(
    "nav_max_attempts: @3\n", ParamsErrorKind::YAML_SYNTAX, "", "YAML 格式错误", 1, 19);
}

TEST(StartupParams, MultipleDocuments_Rejected)
{
  // 由 --- 引入的第二个文档，位置指向 --- 所在的行（这里是第 8 行）。
  expect_single_error(
    valid_text() + "---\n" + valid_text(), ParamsErrorKind::MULTIPLE_DOCUMENTS, "",
    "多于一个文档，或文档结束后有多余内容", 8, 1);
  expect_single_error(
    valid_text() + "---\n", ParamsErrorKind::MULTIPLE_DOCUMENTS, "", "多于一个文档",
    8, 1);
}

// 下面的输入会让 yaml-cpp 0.7 不停地返回空文档。扫描去掉上限时本测试不返回，靠 ctest 超时失败。
TEST(StartupParams, TrailingCommaAfterDocument_ReportsMultipleDocuments)
{
  expect_single_error(
    "a: 1\n---\n,", ParamsErrorKind::MULTIPLE_DOCUMENTS, "", "多于一个文档", 2, 1);
  expect_single_error(
    "{a: 1},", ParamsErrorKind::MULTIPLE_DOCUMENTS, "", "多于一个文档", 1, 7);
  expect_single_error(
    ",", ParamsErrorKind::MULTIPLE_DOCUMENTS, "", "多于一个文档", 1, 1);
}

// 块写法的映射后面直接跟逗号：yaml-cpp 报语法错误，不会进入上面的情形。
TEST(StartupParams, TrailingCommaInBlockMap_ReportsSyntaxError)
{
  expect_single_error(
    "a: 1\n,", ParamsErrorKind::YAML_SYNTAX, "", "YAML 格式错误", 2, 1);
  expect_single_error(
    valid_text() + ",\n", ParamsErrorKind::YAML_SYNTAX, "", "YAML 格式错误", 8, 1);
}

TEST(StartupParams, TopLevelNotMap_Rejected)
{
  for (const std::string text : {"- 1\n- 2\n", "3\n", "\"nav_max_attempts\"\n"}) {
    expect_single_error(text, ParamsErrorKind::NOT_A_MAP, "", "映射", 1, 1);
  }
}

TEST(StartupParams, KeyNotScalar_Rejected)
{
  for (const std::string extra : {"[a, b]: 1\n", "~: 1\n"}) {
    expect_single_error(
      valid_text() + extra, ParamsErrorKind::KEY_NOT_SCALAR, "", "键", 8, 1);
  }
}

TEST(StartupParams, DuplicateKey_Rejected)
{
  expect_single_error(
    valid_text() + "nav_backoff_sec: 4\n", ParamsErrorKind::DUPLICATE_KEY, "nav_backoff_sec",
    "两次", 8, 1);
  // 写法不同但名字相同也算重复。
  expect_single_error(
    valid_text() + "\"nav_backoff_sec\": 2\n", ParamsErrorKind::DUPLICATE_KEY,
    "nav_backoff_sec", "两次", 8, 1);
}

TEST(StartupParams, UnknownKey_Rejected)
{
  expect_single_error(
    valid_text() + "nav_max_attempt: 3\n", ParamsErrorKind::UNKNOWN_KEY, "nav_max_attempt",
    "未定义", 8, 1);
}

TEST(StartupParams, EachTimeoutKey_ReportsNotSupportedYet)
{
  for (const std::string name : {
    "nav_soft_timeout_sec", "nav_hard_timeout_sec", "station_soft_timeout_sec",
    "station_hard_timeout_sec"})
  {
    expect_single_error(
      valid_text() + name + ": 30\n", ParamsErrorKind::NOT_SUPPORTED_YET, name,
      "本阶段不支持", 8, 1);
  }
}

TEST(StartupParams, QuotedKeyName_Accepted)
{
  std::string text = text_without("nav_max_attempts");
  text += "\"nav_max_attempts\": 3\n";
  EXPECT_EQ(config_of(text).kernel.nav_max_attempts, 3);
}

TEST(StartupParams, EachMissingKey_ReportsThatName)
{
  for (const auto & line : DEFAULT_LINES) {
    expect_single_error(
      text_without(line.first), ParamsErrorKind::MISSING_KEY, line.first, "缺少",
      std::nullopt, std::nullopt);
  }
}

TEST(StartupParams, EachKeyWrongType_ReportsThatName)
{
  int line_number = 0;
  for (const auto & line : DEFAULT_LINES) {
    ++line_number;
    expect_single_error(
      text_with(line.first, "\"3\""), ParamsErrorKind::WRONG_TYPE, line.first, "类型不对",
      line_number, 1);
  }
}

TEST(StartupParams, NonDecimalForms_ReportWrongType)
{
  const std::vector<std::string> values = {
    "\"3\"", "'3'", "\"\"", "|\n  3", ">-\n  3", "true", "false", "3.0", "1e3", "0x10",
    "010", "00", "-01", "+3", "--1", "1 2", "three", "", "null", "~", "[3]", "{a: 3}"};
  for (const std::string & value : values) {
    expect_single_error(
      text_with("nav_backoff_sec", value), ParamsErrorKind::WRONG_TYPE, "nav_backoff_sec",
      "类型不对", 2, 1);
  }
}

TEST(StartupParams, ExplicitlyTaggedValue_ReportsWrongType)
{
  for (const std::string value : {"!!int 3", "!!str 3", "! 3", "!custom 3"}) {
    expect_single_error(
      text_with("nav_backoff_sec", value), ParamsErrorKind::WRONG_TYPE, "nav_backoff_sec",
      "类型不对", 2, 1);
  }
}

TEST(StartupParams, OneWrongField_ReportsKindNamePositionAndReason)
{
  expect_single_error(
    text_with("station_max_attempts", "0"), ParamsErrorKind::OUT_OF_RANGE,
    "station_max_attempts", "取值 0 超出范围，应在 1 到 2147483647 之间", 3, 1);
}

TEST(StartupParams, AttemptsLowerBound_OneAcceptedZeroRejected)
{
  EXPECT_EQ(config_of(text_with("nav_max_attempts", "1")).kernel.nav_max_attempts, 1);
  EXPECT_EQ(config_of(text_with("station_max_attempts", "1")).kernel.station_max_attempts, 1);
  expect_single_error(
    text_with("nav_max_attempts", "0"), ParamsErrorKind::OUT_OF_RANGE, "nav_max_attempts",
    "超出范围", 1, 1);
  expect_single_error(
    text_with("station_max_attempts", "0"), ParamsErrorKind::OUT_OF_RANGE,
    "station_max_attempts", "超出范围", 3, 1);
}

TEST(StartupParams, KernelDurationLowerBound_ZeroAcceptedMinusOneRejected)
{
  EXPECT_EQ(config_of(text_with("nav_backoff_sec", "0")).kernel.nav_backoff_sec, 0);
  EXPECT_EQ(config_of(text_with("station_backoff_sec", "0")).kernel.station_backoff_sec, 0);
  EXPECT_EQ(config_of(text_with("cancel_timeout_sec", "0")).kernel.cancel_timeout_sec, 0);
  // -0 符合十进制整数的格式，值就是 0。
  EXPECT_EQ(config_of(text_with("cancel_timeout_sec", "-0")).kernel.cancel_timeout_sec, 0);
  expect_single_error(
    text_with("nav_backoff_sec", "-1"), ParamsErrorKind::OUT_OF_RANGE, "nav_backoff_sec",
    "超出范围", 2, 1);
  expect_single_error(
    text_with("station_backoff_sec", "-1"), ParamsErrorKind::OUT_OF_RANGE,
    "station_backoff_sec", "超出范围", 4, 1);
  expect_single_error(
    text_with("cancel_timeout_sec", "-1"), ParamsErrorKind::OUT_OF_RANGE, "cancel_timeout_sec",
    "超出范围", 5, 1);
}

TEST(StartupParams, KernelUpperBound_IntMaxAcceptedNextRejected)
{
  const int int_max = std::numeric_limits<int>::max();
  EXPECT_EQ(
    config_of(text_with("nav_max_attempts", "2147483647")).kernel.nav_max_attempts, int_max);
  EXPECT_EQ(
    config_of(text_with("nav_backoff_sec", "2147483647")).kernel.nav_backoff_sec, int_max);
  EXPECT_EQ(
    config_of(text_with("station_max_attempts", "2147483647")).kernel.station_max_attempts,
    int_max);
  EXPECT_EQ(
    config_of(text_with("station_backoff_sec", "2147483647")).kernel.station_backoff_sec,
    int_max);
  EXPECT_EQ(
    config_of(text_with("cancel_timeout_sec", "2147483647")).kernel.cancel_timeout_sec, int_max);

  int line_number = 0;
  for (const std::string name : {
    "nav_max_attempts", "nav_backoff_sec", "station_max_attempts", "station_backoff_sec",
    "cancel_timeout_sec"})
  {
    ++line_number;
    expect_single_error(
      text_with(name, "2147483648"), ParamsErrorKind::OUT_OF_RANGE, name, "超出范围",
      line_number, 1);
  }
}

TEST(StartupParams, ShellDurationLowerBound_OneAcceptedZeroRejected)
{
  EXPECT_EQ(
    config_of(text_with("goal_response_timeout_sec", "1")).goal_response_timeout_sec, 1);
  EXPECT_EQ(config_of(text_with("device_poll_period_sec", "1")).device_poll_period_sec, 1);
  expect_single_error(
    text_with("goal_response_timeout_sec", "0"), ParamsErrorKind::OUT_OF_RANGE,
    "goal_response_timeout_sec", "超出范围", 6, 1);
  expect_single_error(
    text_with("device_poll_period_sec", "0"), ParamsErrorKind::OUT_OF_RANGE,
    "device_poll_period_sec", "超出范围", 7, 1);
}

TEST(StartupParams, ShellDurationUpperBound_LastAcceptedNextRejected)
{
  const std::int64_t last = 9223372036;
  EXPECT_EQ(
    config_of(text_with("goal_response_timeout_sec", "9223372036")).goal_response_timeout_sec,
    last);
  EXPECT_EQ(
    config_of(text_with("device_poll_period_sec", "9223372036")).device_poll_period_sec, last);
  expect_single_error(
    text_with("goal_response_timeout_sec", "9223372037"), ParamsErrorKind::OUT_OF_RANGE,
    "goal_response_timeout_sec", "超出范围", 6, 1);
  expect_single_error(
    text_with("device_poll_period_sec", "9223372037"), ParamsErrorKind::OUT_OF_RANGE,
    "device_poll_period_sec", "超出范围", 7, 1);
}

TEST(StartupParams, BeyondInt64_ReportsNotRepresentable)
{
  // int64 的最大值本身能表示，报的是超出参数范围。
  expect_single_error(
    text_with("device_poll_period_sec", "9223372036854775807"), ParamsErrorKind::OUT_OF_RANGE,
    "device_poll_period_sec", "超出范围", 7, 1);
  for (const std::string value : {
    "9223372036854775808", "-9223372036854775809", "99999999999999999999999"})
  {
    expect_single_error(
      text_with("device_poll_period_sec", value), ParamsErrorKind::NOT_REPRESENTABLE,
      "device_poll_period_sec", "超出可表示范围", 7, 1);
  }
}

TEST(StartupParams, DistinctValues_AllSevenStored)
{
  const std::string text =
    "nav_max_attempts: 4\n"
    "nav_backoff_sec: 6\n"
    "station_max_attempts: 7\n"
    "station_backoff_sec: 8\n"
    "cancel_timeout_sec: 9\n"
    "goal_response_timeout_sec: 11\n"
    "device_poll_period_sec: 12\n";
  const StartupConfig config = config_of(text);
  EXPECT_EQ(config.kernel.nav_max_attempts, 4);
  EXPECT_EQ(config.kernel.nav_backoff_sec, 6);
  EXPECT_EQ(config.kernel.station_max_attempts, 7);
  EXPECT_EQ(config.kernel.station_backoff_sec, 8);
  EXPECT_EQ(config.kernel.cancel_timeout_sec, 9);
  EXPECT_EQ(config.goal_response_timeout_sec, 11);
  EXPECT_EQ(config.device_poll_period_sec, 12);
}

TEST(StartupParams, SeveralErrors_AllReported)
{
  // 依次：未定义的键、M4 的键、取值类型错、取值越界，另缺一项。
  const std::string text =
    "typo: 1\n"
    "nav_soft_timeout_sec: 120\n"
    "nav_max_attempts: \"3\"\n"
    "nav_backoff_sec: -1\n"
    "station_max_attempts: 3\n"
    "station_backoff_sec: 2\n"
    "cancel_timeout_sec: 10\n"
    "goal_response_timeout_sec: 5\n";
  const std::vector<ParamsError> errors = errors_of(text);

  std::vector<std::pair<ParamsErrorKind, std::string>> actual;
  for (const ParamsError & error : errors) {
    actual.emplace_back(error.kind, error.name);
  }
  const std::vector<std::pair<ParamsErrorKind, std::string>> expected = {
    {ParamsErrorKind::UNKNOWN_KEY, "typo"},
    {ParamsErrorKind::NOT_SUPPORTED_YET, "nav_soft_timeout_sec"},
    {ParamsErrorKind::WRONG_TYPE, "nav_max_attempts"},
    {ParamsErrorKind::OUT_OF_RANGE, "nav_backoff_sec"},
    {ParamsErrorKind::MISSING_KEY, "device_poll_period_sec"},
  };
  EXPECT_EQ(actual, expected);
}

TEST(StartupParams, EachErrorKind_ReturnsNoConfig)
{
  const std::vector<std::pair<std::string, ParamsErrorKind>> cases = {
    {"", ParamsErrorKind::EMPTY_FILE},
    {valid_text() + "---\n", ParamsErrorKind::MULTIPLE_DOCUMENTS},
    {valid_text() + "  bad: 1\n", ParamsErrorKind::YAML_SYNTAX},
    {"- 1\n", ParamsErrorKind::NOT_A_MAP},
    {valid_text() + "[a]: 1\n", ParamsErrorKind::KEY_NOT_SCALAR},
    {valid_text() + "nav_backoff_sec: 2\n", ParamsErrorKind::DUPLICATE_KEY},
    {text_without("nav_backoff_sec"), ParamsErrorKind::MISSING_KEY},
    {text_with("nav_backoff_sec", "x"), ParamsErrorKind::WRONG_TYPE},
    {text_with("nav_backoff_sec", "99999999999999999999"), ParamsErrorKind::NOT_REPRESENTABLE},
    {text_with("nav_backoff_sec", "-1"), ParamsErrorKind::OUT_OF_RANGE},
    {valid_text() + "nav_hard_timeout_sec: 1\n", ParamsErrorKind::NOT_SUPPORTED_YET},
    {valid_text() + "typo: 1\n", ParamsErrorKind::UNKNOWN_KEY},
  };
  for (const auto & [text, kind] : cases) {
    SCOPED_TRACE(text);
    const auto result = parse_startup_params(text, PATH);
    ASSERT_TRUE(std::holds_alternative<std::vector<ParamsError>>(result));
    const auto & errors = std::get<std::vector<ParamsError>>(result);
    ASSERT_FALSE(errors.empty());
    EXPECT_EQ(errors[0].kind, kind);
  }
}

TEST(KernelParams, DistinctValues_ReachOrchestrator)
{
  StartupConfig config;
  config.kernel.nav_max_attempts = 4;
  config.kernel.nav_backoff_sec = 6;
  config.kernel.station_max_attempts = 7;
  config.kernel.station_backoff_sec = 8;
  config.kernel.cancel_timeout_sec = 9;
  wcs::core::Orchestrator orchestrator;

  EXPECT_FALSE(apply_kernel_params(orchestrator, config, PATH).has_value());

  EXPECT_EQ(orchestrator.params().nav_max_attempts, 4);
  EXPECT_EQ(orchestrator.params().nav_backoff_sec, 6);
  EXPECT_EQ(orchestrator.params().station_max_attempts, 7);
  EXPECT_EQ(orchestrator.params().station_backoff_sec, 8);
  EXPECT_EQ(orchestrator.params().cancel_timeout_sec, 9);
}

TEST(KernelParams, ConfigureAfterHandle_ReportsKernelRejected)
{
  wcs::core::Orchestrator orchestrator;
  // 处理过任何事件之后，内核就不再接受配置。
  orchestrator.handle(wcs::core::DeviceOnline{"robot1"});
  StartupConfig config;
  config.kernel.nav_max_attempts = 4;

  const std::optional<ParamsError> error = apply_kernel_params(orchestrator, config, PATH);

  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->kind, ParamsErrorKind::KERNEL_REJECTED);
  EXPECT_EQ(error->path, PATH);
  EXPECT_EQ(error->name, "");
  EXPECT_EQ(error->reason, "内核拒绝启动配置");
  EXPECT_FALSE(error->line.has_value());
  EXPECT_EQ(orchestrator.params().nav_max_attempts, 3);
}
