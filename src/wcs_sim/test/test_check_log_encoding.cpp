// station_sim 核对日志记录编码的测试：输出一律与 06 第 7.2、7.3 节逐字节比对。

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "wcs_sim/check_log_encoding.hpp"

using wcs::sim::CleanedText;
using wcs::sim::encode_failure;
using wcs::sim::encode_record;
using wcs::sim::LogFailure;
using wcs::sim::RecordField;
using wcs::sim::replace_invalid_utf8;

namespace
{

struct Utf8Case
{
  std::string input;
  std::string expected;
};

// 由字节数组构造，长度来自数组本身：0x00 不会截断，\x 转义也不会吞掉后面的字符。
std::string make_bytes(std::initializer_list<unsigned char> values)
{
  return std::string(values.begin(), values.end());
}

// count 个 U+FFFD。
std::string make_replacements(int count)
{
  std::string text;
  for (int i = 0; i < count; ++i) {
    text += make_bytes({0xEF, 0xBF, 0xBD});
  }
  return text;
}

// 只有一个字段 text 的记录，其余内容固定。
std::string encode_text_field(const std::string & text)
{
  return encode_record(1, 2, std::nullopt, "START", {{"text", text}});
}

// encode_text_field 没有发生替换时应得的整行；quoted 包括两边的引号。
std::string make_text_line(const std::string & quoted)
{
  return R"({"seq":1,"mono_ns":2,"run_id":null,"kind":"START","replaced":[],"text":)" +
         quoted + "}\n";
}

}  // namespace

TEST(CheckLogEncoding, SharedEncodingBytes_MatchSpec)
{
  const std::string input = make_bytes(
    {0x5C, 0x22, 0x08, 0x0C, 0x0A, 0x0D, 0x09, 0x00, 0x1F, 0x7F,
      0xE4, 0xB8, 0xAD, 0xEF, 0xBF, 0xBD, 0xFF, 0x41});
  const std::string expected_text = make_bytes(
    {0x22, 0x5C, 0x5C, 0x5C, 0x22, 0x5C, 0x62, 0x5C, 0x66, 0x5C, 0x6E, 0x5C, 0x72, 0x5C, 0x74,
      0x5C, 0x75, 0x30, 0x30, 0x30, 0x30, 0x5C, 0x75, 0x30, 0x30, 0x31, 0x66, 0x7F,
      0xE4, 0xB8, 0xAD, 0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD, 0x41, 0x22});
  EXPECT_EQ(
    encode_text_field(input),
    R"({"seq":1,"mono_ns":2,"run_id":null,"kind":"START","replaced":["text"],"text":)" +
    expected_text + "}\n");
}

TEST(CheckLogEncoding, StartExample_MatchesSpec)
{
  EXPECT_EQ(
    encode_record(
      1, 5000000000, std::nullopt, "START",
      {{"process", "station_sim"}, {"station_id", "STATION_A"}}),
    R"({"seq":1,"mono_ns":5000000000,"run_id":null,"kind":"START","replaced":[],)"
    R"("process":"station_sim","station_id":"STATION_A"})"
    "\n");
}

TEST(CheckLogEncoding, GoalReceivedExample_MatchesSpec)
{
  const std::string request_run_id = make_bytes({0x61, 0x62, 0x09, 0x01, 0xFF});
  EXPECT_EQ(
    encode_record(
      2, 5000000100, std::nullopt, "GOAL_RECEIVED",
      {{"op_id", "ORD-000001-02-LOAD"}, {"request_run_id", request_run_id},
        {"order_id", "ORD-000001"}, {"op_type", "LOAD"}, {"cargo_id", "CARGO-01"},
        {"amr_id", "robot1"}}),
    R"({"seq":2,"mono_ns":5000000100,"run_id":null,"kind":"GOAL_RECEIVED",)"
    R"("replaced":["request_run_id"],"op_id":"ORD-000001-02-LOAD",)"
    R"("request_run_id":"ab\t\u0001)" + make_replacements(1) +
    R"(","order_id":"ORD-000001","op_type":"LOAD","cargo_id":"CARGO-01","amr_id":"robot1"})"
    "\n");
}

TEST(CheckLogEncoding, InvalidUtf8_EachInvalidByteReplaced)
{
  const std::string middle = make_bytes({0xE4, 0xB8, 0xAD});  // “中”
  const std::vector<Utf8Case> cases = {
    // 单独的后续字节、过长编码的首字节。
    {make_bytes({0x80}), make_replacements(1)},
    {make_bytes({0xC0, 0x80}), make_replacements(2)},
    {make_bytes({0xC1, 0xBF}), make_replacements(2)},
    // 两字节序列残缺：后面的合法字符要保留。
    {make_bytes({0xC2}), make_replacements(1)},
    {make_bytes({0xC2, 0x41}), make_replacements(1) + "A"},
    // 后续字节紧邻 80–BF 的两侧。
    {make_bytes({0xC2, 0x7F}), make_replacements(1) + make_bytes({0x7F})},
    {make_bytes({0xC2, 0xC0}), make_replacements(2)},
    // 三字节的过长编码、代理码位（取范围两端）、残缺。
    {make_bytes({0xE0, 0x80, 0x80}), make_replacements(3)},
    {make_bytes({0xE0, 0x9F, 0xBF}), make_replacements(3)},
    {make_bytes({0xED, 0xA0, 0x80}), make_replacements(3)},
    {make_bytes({0xED, 0xBF, 0xBF}), make_replacements(3)},
    {make_bytes({0xE4}), make_replacements(1)},
    {make_bytes({0xE4, 0xB8, 0x41}), make_replacements(2) + "A"},
    {make_bytes({0xE4, 0xB8, 0xE4, 0xB8, 0xAD}), make_replacements(2) + middle},
    // 四字节的残缺、过长编码、超出 U+10FFFF。
    {make_bytes({0xF0, 0x9F, 0x98}), make_replacements(3)},
    {make_bytes({0xF0, 0x9F, 0x98, 0x7F}), make_replacements(3) + make_bytes({0x7F})},
    {make_bytes({0xF0, 0x9F, 0x98, 0xC0}), make_replacements(4)},
    {make_bytes({0xF0, 0x80, 0x80, 0x80}), make_replacements(4)},
    {make_bytes({0xF0, 0x8F, 0xBF, 0xBF}), make_replacements(4)},
    {make_bytes({0xF4, 0x90, 0x80, 0x80}), make_replacements(4)},
    {make_bytes({0xF5, 0x80, 0x80, 0x80}), make_replacements(4)},
    {make_bytes({0xFF}), make_replacements(1)},
  };
  for (const Utf8Case & item : cases) {
    const CleanedText cleaned = replace_invalid_utf8(item.input);
    EXPECT_EQ(cleaned.text, item.expected) << testing::PrintToString(item.input);
    EXPECT_TRUE(cleaned.was_replaced) << testing::PrintToString(item.input);
  }
}

TEST(CheckLogEncoding, ValidUtf8_KeptUnchanged)
{
  const std::vector<std::string> cases = {
    "",
    "STATION_A 01",
    // 以下取各合法范围的两端。
    make_bytes({0x7F}),
    make_bytes({0xC2, 0x80}),
    make_bytes({0xDF, 0xBF}),
    make_bytes({0xE0, 0xA0, 0x80}),
    make_bytes({0xED, 0x9F, 0xBF}),
    make_bytes({0xEE, 0x80, 0x80}),
    make_bytes({0xEF, 0xBF, 0xBD}),  // 原文中本来就有的 U+FFFD 不算替换
    make_bytes({0xEF, 0xBF, 0xBF}),
    make_bytes({0xF0, 0x90, 0x80, 0x80}),
    make_bytes({0xF4, 0x8F, 0xBF, 0xBF}),
  };
  for (const std::string & text : cases) {
    const CleanedText cleaned = replace_invalid_utf8(text);
    EXPECT_EQ(cleaned.text, text) << testing::PrintToString(text);
    EXPECT_FALSE(cleaned.was_replaced) << testing::PrintToString(text);
  }
}

TEST(CheckLogEncoding, ControlCharacters_Escaped)
{
  // 下标就是字节值。
  const std::vector<std::string> escapes = {
    R"(\u0000)", R"(\u0001)", R"(\u0002)", R"(\u0003)",
    R"(\u0004)", R"(\u0005)", R"(\u0006)", R"(\u0007)",
    R"(\b)", R"(\t)", R"(\n)", R"(\u000b)",
    R"(\f)", R"(\r)", R"(\u000e)", R"(\u000f)",
    R"(\u0010)", R"(\u0011)", R"(\u0012)", R"(\u0013)",
    R"(\u0014)", R"(\u0015)", R"(\u0016)", R"(\u0017)",
    R"(\u0018)", R"(\u0019)", R"(\u001a)", R"(\u001b)",
    R"(\u001c)", R"(\u001d)", R"(\u001e)", R"(\u001f)",
  };
  ASSERT_EQ(escapes.size(), 32u);
  for (std::size_t value = 0; value < escapes.size(); ++value) {
    const std::string input = make_bytes({static_cast<unsigned char>(value)});
    EXPECT_EQ(encode_text_field(input), make_text_line("\"" + escapes.at(value) + "\"")) << value;
  }
}

TEST(CheckLogEncoding, SlashQuoteAndDelete_NotEscaped)
{
  const std::string input = "/'" + make_bytes({0x7F});
  EXPECT_EQ(encode_text_field(input), make_text_line("\"" + input + "\""));
}

TEST(CheckLogEncoding, SomeFieldsReplaced_ListedInFieldOrder)
{
  const std::string invalid = make_bytes({0xFF});
  // 字段名故意不按字母顺序，original 中是原有的 U+FFFD。
  EXPECT_EQ(
    encode_record(
      3, 4, std::nullopt, "GOAL_RECEIVED",
      {{"order_id", invalid}, {"original", make_replacements(1)}, {"call_no", 1},
        {"amr_id", "robot1"}, {"cargo_id", invalid}}),
    R"({"seq":3,"mono_ns":4,"run_id":null,"kind":"GOAL_RECEIVED",)"
    R"("replaced":["order_id","cargo_id"],"order_id":")" + make_replacements(1) +
    R"(","original":")" + make_replacements(1) +
    R"(","call_no":1,"amr_id":"robot1","cargo_id":")" + make_replacements(1) + "\"}\n");
}

TEST(CheckLogEncoding, IntegerValues_WrittenInDecimal)
{
  EXPECT_EQ(
    encode_record(
      5, 6, std::nullopt, "END",
      {{"min", std::numeric_limits<std::int64_t>::min()},
        {"max", std::numeric_limits<std::int64_t>::max()}, {"zero", 0}, {"negative", -1}}),
    R"({"seq":5,"mono_ns":6,"run_id":null,"kind":"END","replaced":[],)"
    R"("min":-9223372036854775808,"max":9223372036854775807,"zero":0,"negative":-1})"
    "\n");
}

TEST(CheckLogEncoding, NullAndStrings_Distinguished)
{
  EXPECT_EQ(
    encode_record(
      7, 8, std::nullopt, "END", {{"nothing", nullptr}, {"empty", ""}, {"word", "null"}}),
    R"({"seq":7,"mono_ns":8,"run_id":null,"kind":"END","replaced":[],)"
    R"("nothing":null,"empty":"","word":"null"})"
    "\n");
}

TEST(CheckLogEncoding, NoFields_EndsAfterReplaced)
{
  EXPECT_EQ(
    encode_record(9, 10, std::nullopt, "BIND", {}),
    R"({"seq":9,"mono_ns":10,"run_id":null,"kind":"BIND","replaced":[]})"
    "\n");
}

TEST(CheckLogEncoding, BoundRunId_Written)
{
  EXPECT_EQ(
    encode_record(11, 12, "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b", "BIND", {}),
    R"({"seq":11,"mono_ns":12,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"BIND","replaced":[]})"
    "\n");
}

TEST(CheckLogEncoding, FailureWithRunIdAndSeq_ValuesWritten)
{
  LogFailure failure;
  failure.call = "write";
  failure.error_number = 28;
  failure.error = "No space left on device";
  failure.failed_seq = 7;
  EXPECT_EQ(
    encode_failure(9000000000, "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b", failure),
    R"({"mono_ns":9000000000,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"LOG_FAILURE","call":"write","errno":28,"error":"No space left on device",)"
    R"("failed_seq":7,"verify_list":null})"
    "\n");
}

TEST(CheckLogEncoding, FailureWithoutRunIdAndSeq_WrittenAsNull)
{
  LogFailure failure;
  failure.call = "commit";
  failure.error_number = 17;
  failure.error = "File exists";
  EXPECT_EQ(
    encode_failure(13, std::nullopt, failure),
    R"({"mono_ns":13,"run_id":null,"kind":"LOG_FAILURE","call":"commit","errno":17,)"
    R"("error":"File exists","failed_seq":null,"verify_list":null})"
    "\n");
}

TEST(CheckLogEncoding, FailureWriteReturnedZero_ErrnoIsZero)
{
  LogFailure failure;
  failure.call = "write";
  failure.error_number = 0;
  failure.error = "write 返回 0";
  failure.failed_seq = 1;
  EXPECT_EQ(
    encode_failure(14, std::nullopt, failure),
    R"({"mono_ns":14,"run_id":null,"kind":"LOG_FAILURE","call":"write","errno":0,)"
    R"("error":"write 返回 0","failed_seq":1,"verify_list":null})"
    "\n");
}

TEST(CheckLogEncoding, FailureErrorWithInvalidByte_ReplacedWithoutMark)
{
  LogFailure failure;
  failure.call = "fsync";
  failure.error_number = 5;
  failure.error = "io" + make_bytes({0xFF});
  failure.failed_seq = 2;
  EXPECT_EQ(
    encode_failure(15, std::nullopt, failure),
    R"({"mono_ns":15,"run_id":null,"kind":"LOG_FAILURE","call":"fsync","errno":5,"error":"io)" +
    make_replacements(1) + R"(","failed_seq":2,"verify_list":null})"
    "\n");
}
