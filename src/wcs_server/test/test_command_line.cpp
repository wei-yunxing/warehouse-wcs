// 命令行参数解析的测试（Q36，03 第 7 节，04 第 8 节）。

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

#include "wcs_server/command_line.hpp"

using wcs::server::CommandLineError;
using wcs::server::CommandLineErrorKind;
using wcs::server::parse_command_line;
using wcs::server::ServerArguments;

namespace
{

constexpr const char * OPTIONS[] = {"--wcs-params", "--wcs-devices", "--wcs-log-dir"};

// 当前用例专用的目录，开始前清空，可以重复运行。
std::filesystem::path make_case_dir()
{
  const std::filesystem::path directory = std::filesystem::path(WCS_TEST_TMP_DIR) /
    "command_line" / ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  return directory;
}

void expect_error(
  const std::vector<std::string> & arguments, CommandLineErrorKind kind,
  const std::string & argument, const std::string & reason)
{
  const auto result = parse_command_line(arguments);
  ASSERT_TRUE(std::holds_alternative<CommandLineError>(result));
  const CommandLineError & error = std::get<CommandLineError>(result);
  EXPECT_EQ(error.kind, kind);
  EXPECT_EQ(error.argument, argument);
  EXPECT_EQ(error.reason, reason);
}

}  // namespace

TEST(CommandLine, AllOptionsInAnyOrder_ValuesReturned)
{
  const std::string log_dir = make_case_dir().string();
  const std::string params = "config/wcs_params.yaml";
  const std::string devices = "带 空格/设备.yaml";
  const std::vector<std::vector<std::string>> command_lines = {
    {"--wcs-params", params, "--wcs-devices", devices, "--wcs-log-dir", log_dir},
    {"--wcs-log-dir", log_dir, "--wcs-devices", devices, "--wcs-params", params}};
  for (const std::vector<std::string> & arguments : command_lines) {
    const auto result = parse_command_line(arguments);
    ASSERT_TRUE(std::holds_alternative<ServerArguments>(result));
    const ServerArguments & parsed = std::get<ServerArguments>(result);
    EXPECT_EQ(parsed.params_path, params);
    EXPECT_EQ(parsed.devices_path, devices);
    EXPECT_EQ(parsed.log_dir, log_dir);
  }
}

TEST(CommandLine, EachOptionMissing_Rejected)
{
  const std::string log_dir = make_case_dir().string();
  for (const std::string missing : OPTIONS) {
    SCOPED_TRACE(missing);
    std::vector<std::string> arguments;
    for (const std::string option : OPTIONS) {
      if (option != missing) {
        arguments.push_back(option);
        arguments.push_back(option == "--wcs-log-dir" ? log_dir : "a.yaml");
      }
    }
    expect_error(arguments, CommandLineErrorKind::MISSING_OPTION, missing, "缺少 " + missing);
  }
}

TEST(CommandLine, SeveralOptionsMissing_FirstInFixedOrderReported)
{
  expect_error(
    {}, CommandLineErrorKind::MISSING_OPTION, "--wcs-params", "缺少 --wcs-params");
  expect_error(
    {"--wcs-params", "a.yaml"}, CommandLineErrorKind::MISSING_OPTION, "--wcs-devices",
    "缺少 --wcs-devices");
  // 缺选项先于检查运行目录的值。
  expect_error(
    {"--wcs-log-dir", "."}, CommandLineErrorKind::MISSING_OPTION, "--wcs-params",
    "缺少 --wcs-params");
}

TEST(CommandLine, EachOptionTwice_Rejected)
{
  for (const std::string option : OPTIONS) {
    SCOPED_TRACE(option);
    const std::string reason = option + " 只能给出一次";
    expect_error(
      {option, "a", option, "b"}, CommandLineErrorKind::DUPLICATE_OPTION, option, reason);
    // 第二次没有带值时，先报重复。
    expect_error(
      {option, "a", option}, CommandLineErrorKind::DUPLICATE_OPTION, option, reason);
  }
}

TEST(CommandLine, EachOptionWithoutValue_Rejected)
{
  for (const std::string option : OPTIONS) {
    SCOPED_TRACE(option);
    const std::string reason = option + " 后面缺少值";
    const std::string other = option == "--wcs-params" ? "--wcs-devices" : "--wcs-params";
    expect_error({option}, CommandLineErrorKind::MISSING_VALUE, option, reason);
    expect_error({option, other, "a"}, CommandLineErrorKind::MISSING_VALUE, option, reason);
  }
}

TEST(CommandLine, EachOptionWithEmptyValue_Rejected)
{
  for (const std::string option : OPTIONS) {
    SCOPED_TRACE(option);
    expect_error(
      {option, ""}, CommandLineErrorKind::EMPTY_VALUE, option, option + " 的值是空字符串");
  }
}

TEST(CommandLine, UnknownArgument_Rejected)
{
  // 只支持空格分隔，不支持等号写法。
  for (const std::string argument : {"--verbose", "--wcs-params=a.yaml", ""}) {
    SCOPED_TRACE(argument);
    expect_error(
      {argument}, CommandLineErrorKind::UNKNOWN_ARGUMENT, argument, "不认识的参数：" + argument);
  }
  expect_error(
    {"--wcs-params", "a.yaml", "extra"}, CommandLineErrorKind::UNKNOWN_ARGUMENT, "extra",
    "不认识的参数：extra");
}

TEST(CommandLine, LogDirRelative_RejectedEvenIfExists)
{
  expect_error(
    {"--wcs-params", "a", "--wcs-devices", "b", "--wcs-log-dir", "."},
    CommandLineErrorKind::NOT_ABSOLUTE_PATH, "--wcs-log-dir", "--wcs-log-dir 不是绝对路径：.");
}

TEST(CommandLine, LogDirNotExistingDirectory_Rejected)
{
  const std::filesystem::path directory = make_case_dir();
  std::ofstream(directory / "file") << "x";
  for (const char * name : {"missing", "file"}) {
    const std::string log_dir = (directory / name).string();
    SCOPED_TRACE(log_dir);
    expect_error(
      {"--wcs-params", "a", "--wcs-devices", "b", "--wcs-log-dir", log_dir},
      CommandLineErrorKind::NOT_A_DIRECTORY, "--wcs-log-dir",
      "--wcs-log-dir 不是已有的目录：" + log_dir);
  }
  // 检查时不顺手创建目录。
  EXPECT_FALSE(std::filesystem::exists(directory / "missing"));
}
