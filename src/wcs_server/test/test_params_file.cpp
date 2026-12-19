// 启动参数读取层的测试，以及仓库中参数文件的核对（07 第 1 节“启动参数”，Q36）。

#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <variant>
#include <vector>

#include "wcs_server/params_file.hpp"
#include "wcs_server/startup_params.hpp"

using wcs::server::ParamsError;
using wcs::server::ParamsErrorKind;
using wcs::server::StartupConfig;
using wcs::server::parse_startup_params;
using wcs::server::read_params_file;

namespace
{

const char * const TMP_DIR = WCS_TEST_TMP_DIR;

/// 在构建目录中写一个测试文件，返回它的路径。
std::string write_file(const std::string & name, const std::string & content)
{
  const std::string path = std::string(TMP_DIR) + "/" + name;
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
  output.close();
  EXPECT_TRUE(output.good()) << "写不了测试文件 " << path;
  return path;
}

}  // namespace

TEST(ParamsFile, ExistingFile_ReturnsContent)
{
  const std::string content = "a: 1\r\n# 中文注释\n末尾没有换行";
  const std::string path = write_file("params_file_content.yaml", content);

  const auto result = read_params_file(path);

  ASSERT_TRUE(std::holds_alternative<std::string>(result));
  EXPECT_EQ(std::get<std::string>(result), content);
}

TEST(ParamsFile, EmptyFile_ReturnsEmptyContent)
{
  const auto result = read_params_file(write_file("params_file_empty.yaml", ""));

  ASSERT_TRUE(std::holds_alternative<std::string>(result));
  EXPECT_EQ(std::get<std::string>(result), "");
}

TEST(ParamsFile, MissingFile_ReportsPathAndNotFound)
{
  for (const std::string & path : {std::string(TMP_DIR) + "/no_such_file.yaml", std::string()}) {
    const auto result = read_params_file(path);

    ASSERT_TRUE(std::holds_alternative<ParamsError>(result));
    const ParamsError & error = std::get<ParamsError>(result);
    EXPECT_EQ(error.kind, ParamsErrorKind::FILE_NOT_FOUND);
    EXPECT_EQ(error.path, path);
    EXPECT_EQ(error.name, "");
    EXPECT_NE(error.reason.find("不存在"), std::string::npos) << error.reason;
    EXPECT_FALSE(error.line.has_value());
    EXPECT_FALSE(error.column.has_value());
  }
}

TEST(ParamsFile, PathIsDirectory_ReportsPathAndReadFailure)
{
  const auto result = read_params_file(TMP_DIR);

  ASSERT_TRUE(std::holds_alternative<ParamsError>(result));
  const ParamsError & error = std::get<ParamsError>(result);
  EXPECT_EQ(error.kind, ParamsErrorKind::FILE_READ_FAILED);
  EXPECT_EQ(error.path, TMP_DIR);
  EXPECT_NE(error.reason.find("不是普通文件"), std::string::npos) << error.reason;
}

TEST(WcsParamsFile, RepositoryFile_HasInitialValues)
{
  const std::string path = std::string(WCS_CONFIG_DIR) + "/wcs_params.yaml";

  const auto content = read_params_file(path);
  ASSERT_TRUE(std::holds_alternative<std::string>(content));
  const auto parsed = parse_startup_params(std::get<std::string>(content), path);
  ASSERT_TRUE(std::holds_alternative<StartupConfig>(parsed));

  const StartupConfig & config = std::get<StartupConfig>(parsed);
  // 04 第 4.3、4.5 节的初值。
  EXPECT_EQ(config.kernel.nav_max_attempts, 3);
  EXPECT_EQ(config.kernel.nav_backoff_sec, 2);
  EXPECT_EQ(config.kernel.station_max_attempts, 3);
  EXPECT_EQ(config.kernel.station_backoff_sec, 2);
  EXPECT_EQ(config.kernel.cancel_timeout_sec, 10);
  EXPECT_EQ(config.goal_response_timeout_sec, 5);
  EXPECT_EQ(config.device_poll_period_sec, 1);
}
