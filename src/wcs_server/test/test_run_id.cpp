// 运行编号生成和格式检查的测试（04 第 1.1 节）。

#include <gtest/gtest.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <string>
#include <variant>

#include "wcs_server/run_id.hpp"

using wcs::server::generate_run_id;
using wcs::server::is_valid_run_id;
using wcs::server::read_system_random;
using wcs::server::RUN_ID_BYTE_COUNT;
using wcs::server::RunIdError;

using Bytes = std::array<std::uint8_t, RUN_ID_BYTE_COUNT>;

TEST(RunId, FixedBytes_WrittenAsLowercaseHex)
{
  const auto result = generate_run_id(
    [](Bytes & bytes) {
      bytes = {0x00, 0x0a, 0x0f, 0xff, 0x10, 0x9a, 0xa0, 0xf0,
        0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
      return 0;
    });
  ASSERT_TRUE(std::holds_alternative<std::string>(result));
  EXPECT_EQ(std::get<std::string>(result), "000a0fff109aa0f00123456789abcdef");
}

TEST(RunId, SourceFails_ErrorInsteadOfRunId)
{
  // 失败前已经写了一部分，也不能拿它拼编号。
  const auto result = generate_run_id(
    [](Bytes & bytes) {
      bytes.front() = 0x5a;
      return EIO;
    });
  ASSERT_TRUE(std::holds_alternative<RunIdError>(result));
  const std::string prefix = "不能从操作系统取得随机数：";
  const std::string & reason = std::get<RunIdError>(result).reason;
  EXPECT_EQ(reason.rfind(prefix, 0), 0u) << reason;
  EXPECT_GT(reason.size(), prefix.size());
}

TEST(RunId, SystemSource_TwoValidDistinctIds)
{
  const auto first = generate_run_id(read_system_random);
  const auto second = generate_run_id(read_system_random);
  ASSERT_TRUE(std::holds_alternative<std::string>(first));
  ASSERT_TRUE(std::holds_alternative<std::string>(second));
  EXPECT_TRUE(is_valid_run_id(std::get<std::string>(first)));
  EXPECT_TRUE(is_valid_run_id(std::get<std::string>(second)));
  EXPECT_NE(std::get<std::string>(first), std::get<std::string>(second));
}

TEST(RunId, ThirtyTwoLowercaseHex_Valid)
{
  EXPECT_TRUE(is_valid_run_id("3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b"));
}

TEST(RunId, WrongLengthOrCharacter_Invalid)
{
  const std::string head(31, 'a');
  EXPECT_FALSE(is_valid_run_id(""));
  EXPECT_FALSE(is_valid_run_id(head));
  EXPECT_FALSE(is_valid_run_id(head + "aa"));
  // 长度都是 32，只有最后一个字符不合规。
  for (const char last : {'A', 'g', ' ', '\n'}) {
    EXPECT_FALSE(is_valid_run_id(head + last)) << static_cast<int>(last);
  }
}
