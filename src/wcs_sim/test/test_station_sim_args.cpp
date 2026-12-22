// station_sim 命令行参数的测试：原因文字逐字比对。

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

#include "wcs_sim/station_sim_args.hpp"

using wcs::sim::ArgumentError;
using wcs::sim::is_valid_station_id;
using wcs::sim::parse_station_sim_args;

namespace
{

// 构建目录，一定存在，所以也用作合法的日志目录。
const char EXISTING_DIR[] = WCS_TEST_TMP_DIR;

// 被拒绝的原因；被接受时返回一段不会与任何原因相同的文字。
std::string reason_of(const std::vector<std::string> & arguments)
{
  const auto parsed = parse_station_sim_args(arguments);
  const ArgumentError * error = std::get_if<ArgumentError>(&parsed);
  if (error == nullptr) {
    return "（已接受）";
  }
  return error->reason;
}

// 编号合法、只有目录不同时的原因。
std::string reason_of_log_dir(const std::string & log_dir)
{
  return reason_of({"--wcs-station-id", "STATION_A", "--wcs-log-dir", log_dir});
}

}  // namespace

TEST(StationSimArgs, EitherOptionOrder_Accepted)
{
  const std::vector<std::vector<std::string>> cases = {
    {"--wcs-station-id", "STATION_A", "--wcs-log-dir", EXISTING_DIR},
    {"--wcs-log-dir", EXISTING_DIR, "--wcs-station-id", "STATION_A"},
  };
  for (const std::vector<std::string> & arguments : cases) {
    const auto parsed = parse_station_sim_args(arguments);
    const auto * accepted = std::get_if<wcs::sim::StationSimArgs>(&parsed);
    ASSERT_NE(accepted, nullptr) << reason_of(arguments);
    EXPECT_EQ(accepted->station_id, "STATION_A");
    EXPECT_EQ(accepted->log_dir, EXISTING_DIR);
  }
}

TEST(StationSimArgs, UnknownArgument_Rejected)
{
  EXPECT_EQ(reason_of({"extra"}), "不认识的参数: extra");
  EXPECT_EQ(reason_of({"--wcs-devices", "a.yaml"}), "不认识的参数: --wcs-devices");
  EXPECT_EQ(
    reason_of({"--wcs-station-id=STATION_A", "--wcs-log-dir", EXISTING_DIR}),
    "不认识的参数: --wcs-station-id=STATION_A");
}

TEST(StationSimArgs, RepeatedOption_Rejected)
{
  EXPECT_EQ(
    reason_of(
      {"--wcs-station-id", "STATION_A", "--wcs-station-id", "STATION_B",
        "--wcs-log-dir", EXISTING_DIR}),
    "重复的选项: --wcs-station-id");
  // 第二次出现且没有值：报重复，不报缺少值。
  EXPECT_EQ(
    reason_of(
      {"--wcs-log-dir", EXISTING_DIR, "--wcs-station-id", "STATION_A", "--wcs-log-dir"}),
    "重复的选项: --wcs-log-dir");
}

TEST(StationSimArgs, MissingValue_Rejected)
{
  EXPECT_EQ(reason_of({"--wcs-station-id"}), "缺少值: --wcs-station-id");
  EXPECT_EQ(
    reason_of({"--wcs-station-id", "STATION_A", "--wcs-log-dir"}), "缺少值: --wcs-log-dir");
  EXPECT_EQ(
    reason_of({"--wcs-station-id", "--wcs-log-dir", EXISTING_DIR}), "缺少值: --wcs-station-id");
}

TEST(StationSimArgs, EmptyValue_Rejected)
{
  EXPECT_EQ(
    reason_of({"--wcs-station-id", "", "--wcs-log-dir", EXISTING_DIR}),
    "值为空字符串: --wcs-station-id");
  EXPECT_EQ(reason_of_log_dir(""), "值为空字符串: --wcs-log-dir");
}

TEST(StationSimArgs, SeveralErrors_LeftmostReported)
{
  EXPECT_EQ(reason_of({"--wcs-station-id", "", "extra"}), "值为空字符串: --wcs-station-id");
  // 编号的内容要等全部参数读完才检查。
  EXPECT_EQ(reason_of({"--wcs-station-id", "1A", "extra"}), "不认识的参数: extra");
}

TEST(StationSimArgs, MissingOption_StationIdReportedFirst)
{
  EXPECT_EQ(reason_of({}), "缺少选项: --wcs-station-id");
  EXPECT_EQ(reason_of({"--wcs-log-dir", EXISTING_DIR}), "缺少选项: --wcs-station-id");
  EXPECT_EQ(reason_of({"--wcs-station-id", "STATION_A"}), "缺少选项: --wcs-log-dir");
}

TEST(StationSimArgs, InvalidStationId_ReportedBeforeLogDir)
{
  EXPECT_EQ(
    reason_of({"--wcs-log-dir", EXISTING_DIR, "--wcs-station-id", "1A"}),
    "工作站编号不合规: 1A");
  EXPECT_EQ(
    reason_of({"--wcs-log-dir", ".", "--wcs-station-id", "STATION-A"}),
    "工作站编号不合规: STATION-A");
}

TEST(StationSimArgs, RelativeLogDir_Rejected)
{
  // . 一定存在，仍然不接受。
  EXPECT_EQ(reason_of_log_dir("."), "--wcs-log-dir 不是绝对路径: .");
}

TEST(StationSimArgs, LogDirNotExistingDirectory_Rejected)
{
  const std::string base = EXISTING_DIR;

  const std::string missing = base + "/station_sim_args_missing";
  EXPECT_EQ(reason_of_log_dir(missing), "--wcs-log-dir 不是已有的目录: " + missing);
  EXPECT_FALSE(std::filesystem::exists(missing));  // 只检查，不能顺手建出来

  const std::string plain_file = base + "/station_sim_args_plain_file";
  std::ofstream(plain_file) << "x";
  ASSERT_TRUE(std::filesystem::is_regular_file(plain_file));
  EXPECT_EQ(reason_of_log_dir(plain_file), "--wcs-log-dir 不是已有的目录: " + plain_file);
  EXPECT_TRUE(std::filesystem::remove(plain_file));

  // 单级名字超过文件系统上限：系统调用报错，无法确认，也不能抛异常。
  const std::string too_long = base + "/" + std::string(300, 'a');
  EXPECT_EQ(reason_of_log_dir(too_long), "--wcs-log-dir 不是已有的目录: " + too_long);
}

TEST(StationSimArgs, ValidStationIds_Accepted)
{
  // 含各合法范围的两端。
  const std::vector<std::string> cases = {"A", std::string(64, 'a'), "_", "azAZ_09"};
  for (const std::string & text : cases) {
    EXPECT_TRUE(is_valid_station_id(text)) << text;
  }
}

TEST(StationSimArgs, InvalidStationIds_Rejected)
{
  const std::vector<std::string> cases = {
    "", std::string(65, 'a'), "0A", "9A",
    // ASCII 中紧邻数字、大写字母、小写字母范围的字符。
    "A/", "A:", "A@", "A[", "A`", "A{",
    "A B", "A-B", "A\n", "工作站",
    std::string("A") + '\0' + "B",
  };
  for (const std::string & text : cases) {
    EXPECT_FALSE(is_valid_station_id(text)) << testing::PrintToString(text);
  }
}
