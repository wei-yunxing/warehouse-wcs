// 命令行参数解析的测试（Q36）。

#include <gtest/gtest.h>

#include <string>
#include <variant>
#include <vector>

#include "wcs_server/command_line.hpp"

using wcs::server::CommandLineError;
using wcs::server::CommandLineErrorKind;
using wcs::server::parse_command_line;

namespace
{

void expect_error(
  const std::vector<std::string> & arguments, CommandLineErrorKind kind,
  const std::string & argument, const std::string & reason_part)
{
  const auto result = parse_command_line(arguments);
  ASSERT_TRUE(std::holds_alternative<CommandLineError>(result));
  const CommandLineError & error = std::get<CommandLineError>(result);
  EXPECT_EQ(error.kind, kind);
  EXPECT_EQ(error.argument, argument);
  EXPECT_NE(error.reason.find(reason_part), std::string::npos) << error.reason;
}

}  // namespace

TEST(CommandLine, ValidPath_Returned)
{
  for (const std::string path : {"/tmp/params.yaml", "config/wcs_params.yaml", "带 空格.yaml"}) {
    const auto result = parse_command_line({"--wcs-params", path});
    ASSERT_TRUE(std::holds_alternative<std::string>(result));
    EXPECT_EQ(std::get<std::string>(result), path);
  }
}

TEST(CommandLine, OptionMissing_Rejected)
{
  expect_error({}, CommandLineErrorKind::MISSING_OPTION, "--wcs-params", "缺少");
}

TEST(CommandLine, OptionTwice_Rejected)
{
  expect_error(
    {"--wcs-params", "a.yaml", "--wcs-params", "b.yaml"},
    CommandLineErrorKind::DUPLICATE_OPTION, "--wcs-params", "一次");
  // 第二次没有带值时，先报重复。
  expect_error(
    {"--wcs-params", "a.yaml", "--wcs-params"},
    CommandLineErrorKind::DUPLICATE_OPTION, "--wcs-params", "一次");
}

TEST(CommandLine, ValueMissing_Rejected)
{
  expect_error(
    {"--wcs-params"}, CommandLineErrorKind::MISSING_VALUE, "--wcs-params", "缺少");
  expect_error(
    {"--wcs-params", "--verbose"}, CommandLineErrorKind::MISSING_VALUE, "--wcs-params",
    "缺少");
}

TEST(CommandLine, ValueEmpty_Rejected)
{
  expect_error(
    {"--wcs-params", ""}, CommandLineErrorKind::EMPTY_VALUE, "--wcs-params", "空字符串");
}

TEST(CommandLine, UnknownArgument_Rejected)
{
  expect_error(
    {"--verbose"}, CommandLineErrorKind::UNKNOWN_ARGUMENT, "--verbose", "不认识");
  expect_error(
    {"--wcs-params", "a.yaml", "extra"}, CommandLineErrorKind::UNKNOWN_ARGUMENT, "extra",
    "不认识");
  // 只支持空格分隔，不支持等号写法。
  expect_error(
    {"--wcs-params=a.yaml"}, CommandLineErrorKind::UNKNOWN_ARGUMENT, "--wcs-params=a.yaml",
    "不认识");
  expect_error({""}, CommandLineErrorKind::UNKNOWN_ARGUMENT, "", "不认识");
}
