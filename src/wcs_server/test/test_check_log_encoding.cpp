// wcs_server 核对日志记录编码的测试：输出一律逐字节比对（06 第 7.2–7.4 节）。

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "wcs_server/check_log_encoding.hpp"

using wcs::server::CleanedText;
using wcs::server::encode_failure;
using wcs::server::encode_record;
using wcs::server::FieldValue;
using wcs::server::LogFailure;
using wcs::server::RecordObject;
using wcs::server::replace_invalid_utf8;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

// 由字节数组构造：0x00 不会截断，\x 转义也不会吞掉后面的字符。
std::string make_bytes(std::initializer_list<unsigned char> values)
{
  return std::string(values.begin(), values.end());
}

// count 个 U+FFFD。
std::string make_replacements(int count)
{
  std::string text;
  for (int index = 0; index < count; ++index) {
    text += "\xEF\xBF\xBD";
  }
  return text;
}

// 只有一个字段 f 的记录，公共字段固定。
std::string encode_field(const FieldValue & value)
{
  return encode_record(1, 2, RUN_ID, "K", {{"f", value}});
}

// encode_field 应得的整行。replaced 是方括号里的内容，value 是字段值的编码。
std::string make_line(const std::string & replaced, const std::string & value)
{
  return std::string(R"({"seq":1,"mono_ns":2,"run_id":")") + RUN_ID +
         R"(","kind":"K","replaced":[)" + replaced + R"(],"f":)" + value + "}\n";
}

LogFailure make_failure()
{
  LogFailure failure;
  failure.call = "write";
  failure.error_number = 28;
  failure.error = "No space left on device";
  failure.failed_seq = 7;
  return failure;
}

}  // namespace

TEST(CheckLogEncoding, SharedEncodingBytes_MatchSpec)
{
  const std::string input = make_bytes(
    {0x5C, 0x22, 0x08, 0x0C, 0x0A, 0x0D, 0x09, 0x00, 0x1F, 0x7F,
      0xE4, 0xB8, 0xAD, 0xEF, 0xBF, 0xBD, 0xFF, 0x41});
  ASSERT_EQ(input.size(), 18u);
  const std::string expected = make_bytes(
    {0x22, 0x5C, 0x5C, 0x5C, 0x22, 0x5C, 0x62, 0x5C, 0x66, 0x5C, 0x6E, 0x5C, 0x72, 0x5C, 0x74,
      0x5C, 0x75, 0x30, 0x30, 0x30, 0x30, 0x5C, 0x75, 0x30, 0x30, 0x31, 0x66, 0x7F,
      0xE4, 0xB8, 0xAD, 0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD, 0x41, 0x22});
  EXPECT_EQ(encode_field(input), make_line(R"("f")", expected));
}

TEST(CheckLogEncoding, RawResultExample_MatchesSpec)
{
  EXPECT_EQ(
    encode_record(
      12, 9000000500, RUN_ID, "RAW_RESULT",
      {{"op_id", "ORD-000002-02-LOAD"}, {"action", "STATION"}, {"status", -1},
        {"has_result", false}, {"code", nullptr}, {"detail", nullptr}}),
    R"({"seq":12,"mono_ns":9000000500,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"RAW_RESULT","replaced":[],"op_id":"ORD-000002-02-LOAD","action":"STATION",)"
    R"("status":-1,"has_result":false,"code":null,"detail":null})"
    "\n");
}

TEST(CheckLogEncoding, SnapshotExample_MatchesSpec)
{
  const RecordObject order = {
    {"order_id", "ORD-000001"}, {"state", "TO_DEST"}, {"cargo_id", "CARGO-01"},
    {"cargo_location", "AMR"}, {"source_station", "STATION_A"}, {"dest_station", "STATION_B"},
    {"amr_id", "robot1"}, {"active_op_id", "ORD-000001-03-NAV_DEST"},
    {"active_op_type", "NAV_DEST"}, {"active_op_status", "ISSUED"}};
  EXPECT_EQ(
    encode_record(
      20, 9000000900, RUN_ID, "SNAPSHOT",
      {{"event", "StationFinished"}, {"event_op_id", "ORD-000001-02-LOAD"},
        {"orders", std::vector<RecordObject>{order}},
        {"quarantined", std::vector<RecordObject>()}}),
    R"({"seq":20,"mono_ns":9000000900,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"SNAPSHOT","replaced":[],"event":"StationFinished",)"
    R"("event_op_id":"ORD-000001-02-LOAD","orders":[{"replaced":[],"order_id":"ORD-000001",)"
    R"("state":"TO_DEST","cargo_id":"CARGO-01","cargo_location":"AMR",)"
    R"("source_station":"STATION_A","dest_station":"STATION_B","amr_id":"robot1",)"
    R"("active_op_id":"ORD-000001-03-NAV_DEST","active_op_type":"NAV_DEST",)"
    R"("active_op_status":"ISSUED"}],"quarantined":[]})"
    "\n");
}

TEST(CheckLogEncoding, InvalidUtf8_EachInvalidByteReplaced)
{
  const std::vector<std::pair<std::string, std::string>> cases = {
    // 单独的后续字节、过长编码的首字节。
    {make_bytes({0x80}), make_replacements(1)},
    {make_bytes({0xC0, 0x80}), make_replacements(2)},
    {make_bytes({0xC1, 0xBF}), make_replacements(2)},
    // 两字节字符残缺，后续字节紧邻 80–BF 的两侧；后面的合法字符要保留。
    {make_bytes({0xC2}), make_replacements(1)},
    {make_bytes({0xC2, 0x41}), make_replacements(1) + "A"},
    {make_bytes({0xC2, 0x7F}), make_replacements(1) + "\x7F"},
    {make_bytes({0xC2, 0xC0}), make_replacements(2)},
    // 三字节：过长编码、代理码位、残缺。
    {make_bytes({0xE0, 0x80, 0x80}), make_replacements(3)},
    {make_bytes({0xE0, 0x9F, 0xBF}), make_replacements(3)},
    {make_bytes({0xED, 0xA0, 0x80}), make_replacements(3)},
    {make_bytes({0xED, 0xBF, 0xBF}), make_replacements(3)},
    {make_bytes({0xE4}), make_replacements(1)},
    {make_bytes({0xE4, 0xB8, 0x41}), make_replacements(2) + "A"},
    {make_bytes({0xE4, 0xB8, 0xE4, 0xB8, 0xAD}), make_replacements(2) + "中"},
    // 四字节：残缺、过长编码、超出 U+10FFFF。
    {make_bytes({0xF0, 0x9F, 0x98}), make_replacements(3)},
    {make_bytes({0xF0, 0x9F, 0x98, 0x7F}), make_replacements(3) + "\x7F"},
    {make_bytes({0xF0, 0x9F, 0x98, 0xC0}), make_replacements(4)},
    {make_bytes({0xF0, 0x80, 0x80, 0x80}), make_replacements(4)},
    {make_bytes({0xF0, 0x8F, 0xBF, 0xBF}), make_replacements(4)},
    {make_bytes({0xF4, 0x90, 0x80, 0x80}), make_replacements(4)},
    {make_bytes({0xF5, 0x80, 0x80, 0x80}), make_replacements(4)},
    {make_bytes({0xFF}), make_replacements(1)}};
  for (const auto & item : cases) {
    SCOPED_TRACE(::testing::PrintToString(item.first));
    const CleanedText cleaned = replace_invalid_utf8(item.first);
    EXPECT_EQ(cleaned.text, item.second);
    EXPECT_TRUE(cleaned.was_replaced);
  }
}

TEST(CheckLogEncoding, ValidUtf8_KeptUnchanged)
{
  // 空串、各合法范围的两端，最后一个是原文中本来就有的 U+FFFD。
  const std::vector<std::string> cases = {
    "", make_bytes({0x00}), make_bytes({0x7F}),
    make_bytes({0xC2, 0x80}), make_bytes({0xDF, 0xBF}),
    make_bytes({0xE0, 0xA0, 0x80}), make_bytes({0xE0, 0xBF, 0xBF}),
    make_bytes({0xE1, 0x80, 0x80}), make_bytes({0xEC, 0xBF, 0xBF}),
    make_bytes({0xED, 0x80, 0x80}), make_bytes({0xED, 0x9F, 0xBF}),
    make_bytes({0xEE, 0x80, 0x80}), make_bytes({0xEF, 0xBF, 0xBF}),
    make_bytes({0xF0, 0x90, 0x80, 0x80}), make_bytes({0xF0, 0xBF, 0xBF, 0xBF}),
    make_bytes({0xF1, 0x80, 0x80, 0x80}), make_bytes({0xF3, 0xBF, 0xBF, 0xBF}),
    make_bytes({0xF4, 0x80, 0x80, 0x80}), make_bytes({0xF4, 0x8F, 0xBF, 0xBF}),
    make_bytes({0xEF, 0xBF, 0xBD})};
  for (const std::string & text : cases) {
    SCOPED_TRACE(::testing::PrintToString(text));
    const CleanedText cleaned = replace_invalid_utf8(text);
    EXPECT_EQ(cleaned.text, text);
    EXPECT_FALSE(cleaned.was_replaced);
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
    R"(\u001c)", R"(\u001d)", R"(\u001e)", R"(\u001f)"};
  ASSERT_EQ(escapes.size(), 32u);
  for (std::size_t value = 0; value < escapes.size(); ++value) {
    const std::string input(1, static_cast<char>(value));
    EXPECT_EQ(encode_field(input), make_line("", "\"" + escapes.at(value) + "\"")) << value;
  }
}

TEST(CheckLogEncoding, SlashSingleQuoteAndDelete_NotEscaped)
{
  EXPECT_EQ(encode_field("/'\x7F"), make_line("", "\"/'\x7F\""));
}

TEST(CheckLogEncoding, Integers_WrittenInDecimal)
{
  EXPECT_EQ(
    encode_field(std::numeric_limits<std::int64_t>::min()), make_line("", "-9223372036854775808"));
  EXPECT_EQ(
    encode_field(std::numeric_limits<std::int64_t>::max()), make_line("", "9223372036854775807"));
  EXPECT_EQ(encode_field(0), make_line("", "0"));
  EXPECT_EQ(encode_field(-128), make_line("", "-128"));
}

TEST(CheckLogEncoding, BooleansAndIntegers_Distinguished)
{
  EXPECT_EQ(encode_field(true), make_line("", "true"));
  EXPECT_EQ(encode_field(false), make_line("", "false"));
  EXPECT_EQ(encode_field(1), make_line("", "1"));
  EXPECT_EQ(encode_field(0), make_line("", "0"));
}

TEST(CheckLogEncoding, NullAndStrings_Distinguished)
{
  EXPECT_EQ(encode_field(nullptr), make_line("", "null"));
  EXPECT_EQ(encode_field(""), make_line("", R"("")"));
  EXPECT_EQ(encode_field("null"), make_line("", R"("null")"));
}

TEST(CheckLogEncoding, CharPointer_WrittenAsStringNotTrue)
{
  // 指针可以隐式转成 bool；这里确认 variant 选中的是字符串，记录字段和对象字段都要查。
  const char * const text = "text";
  EXPECT_EQ(encode_field(text), make_line("", R"("text")"));
  EXPECT_EQ(
    encode_field(std::vector<RecordObject>{{{"a", text}}}),
    make_line("", R"([{"replaced":[],"a":"text"}])"));
}

TEST(CheckLogEncoding, StringArrays_Written)
{
  EXPECT_EQ(encode_field(std::vector<std::string>()), make_line("", "[]"));
  EXPECT_EQ(encode_field(std::vector<std::string>{"a"}), make_line("", R"(["a"])"));
  EXPECT_EQ(
    encode_field(std::vector<std::string>{"", "b\n", "c"}), make_line("", R"(["","b\n","c"])"));
}

TEST(CheckLogEncoding, StringArrayWithReplacement_NameListedOnce)
{
  const std::string mark = make_replacements(1);
  // 只有第一项发生替换。
  EXPECT_EQ(
    encode_field(std::vector<std::string>{"\xFF", "b"}),
    make_line(R"("f")", "[\"" + mark + "\",\"b\"]"));
  // 每一项都发生替换。
  EXPECT_EQ(
    encode_field(std::vector<std::string>{"\xFF", "\xFE"}),
    make_line(R"("f")", "[\"" + mark + "\",\"" + mark + "\"]"));
}

TEST(CheckLogEncoding, ReplacedFields_ListedInFieldOrder)
{
  const std::string mark = make_replacements(1);
  // 字段名故意不按字母次序；original 中是原有的 U+FFFD，不列入。
  EXPECT_EQ(
    encode_record(
      3, 4, RUN_ID, "K",
      {{"order_id", "\xFF"}, {"original", mark}, {"count", 1}, {"cargo_id", "\xFF"}}),
    std::string(R"({"seq":3,"mono_ns":4,"run_id":")") + RUN_ID +
    R"(","kind":"K","replaced":["order_id","cargo_id"],"order_id":")" + mark +
    R"(","original":")" + mark + R"(","count":1,"cargo_id":")" + mark + "\"}\n");
}

TEST(CheckLogEncoding, ObjectArrays_ScalarsWritten)
{
  EXPECT_EQ(encode_field(std::vector<RecordObject>()), make_line("", "[]"));
  const RecordObject first = {{"flag", true}, {"nothing", nullptr}, {"count", -1}};
  const RecordObject second = {{"flag", false}, {"text", "a\"b"}};
  EXPECT_EQ(
    encode_field(std::vector<RecordObject>{first, second}),
    make_line(
      "", R"([{"replaced":[],"flag":true,"nothing":null,"count":-1},)"
      R"({"replaced":[],"flag":false,"text":"a\"b"}])"));
}

TEST(CheckLogEncoding, ReplacementInOneObject_ListedOnlyInThatObject)
{
  const RecordObject clean = {{"a", "x"}, {"b", "y"}};
  const RecordObject dirty = {{"a", "x"}, {"b", "\xFF"}};
  EXPECT_EQ(
    encode_field(std::vector<RecordObject>{clean, dirty, clean}),
    make_line(
      "", R"([{"replaced":[],"a":"x","b":"y"},{"replaced":["b"],"a":"x","b":")" +
      make_replacements(1) + R"("},{"replaced":[],"a":"x","b":"y"}])"));
}

TEST(CheckLogEncoding, ReplacementInFieldAndObject_ListedSeparately)
{
  const std::string mark = make_replacements(1);
  const RecordObject object = {{"a", "\xFF"}, {"b", "\xFF"}};
  EXPECT_EQ(
    encode_record(
      5, 6, RUN_ID, "K", {{"outer", "\xFF"}, {"items", std::vector<RecordObject>{object}}}),
    std::string(R"({"seq":5,"mono_ns":6,"run_id":")") + RUN_ID +
    R"(","kind":"K","replaced":["outer"],"outer":")" + mark +
    R"(","items":[{"replaced":["a","b"],"a":")" + mark + R"(","b":")" + mark + "\"}]}\n");
}

TEST(CheckLogEncoding, NoFields_EndsAfterReplaced)
{
  EXPECT_EQ(
    encode_record(9, 10, RUN_ID, "END", {}),
    std::string(R"({"seq":9,"mono_ns":10,"run_id":")") + RUN_ID +
    R"(","kind":"END","replaced":[]})" + "\n");
}

TEST(CheckLogFailureEncoding, VerifyListNotWritten_AllFieldsInOrder)
{
  EXPECT_EQ(
    encode_failure(9000000000, RUN_ID, make_failure()),
    R"({"mono_ns":9000000000,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"LOG_FAILURE","call":"write","errno":28,"error":"No space left on device",)"
    R"("failed_seq":7,"verify_list":"NOT_WRITTEN"})"
    "\n");
}

TEST(CheckLogFailureEncoding, VerifyListWrittenWithoutSeq_SeqIsNull)
{
  LogFailure failure;
  failure.call = "commit";
  failure.error_number = 17;
  failure.error = "File exists";
  failure.is_verify_list_written = true;
  EXPECT_EQ(
    encode_failure(13, RUN_ID, failure),
    R"({"mono_ns":13,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b","kind":"LOG_FAILURE",)"
    R"("call":"commit","errno":17,"error":"File exists","failed_seq":null,)"
    R"("verify_list":"WRITTEN"})"
    "\n");
}

TEST(CheckLogFailureEncoding, WriteReturnedZero_ErrnoIsZero)
{
  LogFailure failure = make_failure();
  failure.error_number = 0;
  failure.error = "write 返回 0";
  EXPECT_EQ(
    encode_failure(14, RUN_ID, failure),
    R"({"mono_ns":14,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b","kind":"LOG_FAILURE",)"
    R"("call":"write","errno":0,"error":"write 返回 0","failed_seq":7,)"
    R"("verify_list":"NOT_WRITTEN"})"
    "\n");
}

TEST(CheckLogFailureEncoding, InvalidByteInError_ReplacedWithoutMark)
{
  LogFailure failure = make_failure();
  failure.error = "io\xFF";
  EXPECT_EQ(
    encode_failure(15, RUN_ID, failure),
    R"({"mono_ns":15,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b","kind":"LOG_FAILURE",)"
    R"("call":"write","errno":28,"error":"io)" + make_replacements(1) +
    R"(","failed_seq":7,"verify_list":"NOT_WRITTEN"})"
    "\n");
}
