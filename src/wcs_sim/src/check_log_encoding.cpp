// station_sim 核对日志记录编码的实现（06 第 7.2、7.3 节）。

#include "wcs_sim/check_log_encoding.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace wcs
{
namespace sim
{

namespace
{

// U+FFFD 的 UTF-8 编码。
constexpr char REPLACEMENT_CHARACTER[] = "\xEF\xBF\xBD";

constexpr char HEX_DIGITS[] = "0123456789abcdef";

// 编码好的字段值，以及写出前是否替换过不合法字节。
struct EncodedValue
{
  std::string text;
  bool was_replaced = false;
};

// 位置超出末尾时返回 false：序列在字符串末尾被截断，与后续字节不合法同样处理。
bool is_byte_between(
  const std::string & bytes, std::size_t index, unsigned char low, unsigned char high)
{
  if (index >= bytes.size()) {
    return false;
  }
  const unsigned char byte = static_cast<unsigned char>(bytes[index]);
  return low <= byte && byte <= high;
}

// 从 start 开始的合法 UTF-8 字符占几个字节；组不成合法字符时返回 0。start 必须在范围内。
std::size_t valid_character_length(const std::string & bytes, std::size_t start)
{
  const unsigned char first = static_cast<unsigned char>(bytes[start]);
  if (first <= 0x7F) {
    return 1;
  }
  // 80–BF 只能作后续字节；C0、C1 只会写出过长编码；F5 以上超出 U+10FFFF。
  if (first < 0xC2 || first > 0xF4) {
    return 0;
  }

  // 第二字节的范围通常是 80–BF，只有四种首字节例外。
  unsigned char second_low = 0x80;
  unsigned char second_high = 0xBF;
  if (first == 0xE0) {
    second_low = 0xA0;  // 更小的是过长编码
  } else if (first == 0xED) {
    second_high = 0x9F;  // 更大的是代理码位 U+D800–U+DFFF
  } else if (first == 0xF0) {
    second_low = 0x90;  // 更小的是过长编码
  } else if (first == 0xF4) {
    second_high = 0x8F;  // 更大的超出 U+10FFFF
  }
  if (!is_byte_between(bytes, start + 1, second_low, second_high)) {
    return 0;
  }
  if (first <= 0xDF) {
    return 2;
  }
  if (!is_byte_between(bytes, start + 2, 0x80, 0xBF)) {
    return 0;
  }
  if (first <= 0xEF) {
    return 3;
  }
  if (!is_byte_between(bytes, start + 3, 0x80, 0xBF)) {
    return 0;
  }
  return 4;
}

// 加上两边的引号并转义。text 必须已经是合法 UTF-8。
std::string quote_text(const std::string & text)
{
  std::string quoted = "\"";
  for (const char character : text) {
    // char 可能是有符号的：不先转换，0x80 以上的字节是负数，会被当成控制字符。
    const unsigned char byte = static_cast<unsigned char>(character);
    if (byte == '"') {
      quoted += "\\\"";
    } else if (byte == '\\') {
      quoted += "\\\\";
    } else if (byte == '\b') {
      quoted += "\\b";
    } else if (byte == '\f') {
      quoted += "\\f";
    } else if (byte == '\n') {
      quoted += "\\n";
    } else if (byte == '\r') {
      quoted += "\\r";
    } else if (byte == '\t') {
      quoted += "\\t";
    } else if (byte < 0x20) {
      quoted += "\\u00";
      quoted += HEX_DIGITS[byte / 16];
      quoted += HEX_DIGITS[byte % 16];
    } else {
      quoted += character;
    }
  }
  quoted += "\"";
  return quoted;
}

// 每种字段值一个同名重载，std::visit 分派。FieldValue 里新增一种类型而这里没有对应的重载时，
// 会编译失败，或因隐式转换选中别的重载，所以新增类型时必须同时补上。
EncodedValue encode_value(std::nullptr_t)
{
  return {"null", false};
}

EncodedValue encode_value(std::int64_t number)
{
  return {std::to_string(number), false};
}

EncodedValue encode_value(const std::string & bytes)
{
  const CleanedText cleaned = replace_invalid_utf8(bytes);
  return {quote_text(cleaned.text), cleaned.was_replaced};
}

std::string encode_run_id(const std::optional<std::string> & run_id)
{
  if (!run_id.has_value()) {
    return "null";
  }
  return quote_text(run_id.value());
}

}  // namespace

CleanedText replace_invalid_utf8(const std::string & bytes)
{
  CleanedText cleaned;
  std::size_t index = 0;
  while (index < bytes.size()) {
    const std::size_t length = valid_character_length(bytes, index);
    if (length == 0) {
      // 只跳过当前这一个字节：它后面的字节可能是另一个合法字符的开头。
      cleaned.text += REPLACEMENT_CHARACTER;
      cleaned.was_replaced = true;
      index += 1;
    } else {
      cleaned.text.append(bytes, index, length);
      index += length;
    }
  }
  return cleaned;
}

std::string encode_record(
  std::int64_t seq, std::int64_t mono_ns, const std::optional<std::string> & run_id,
  const std::string & kind, const std::vector<RecordField> & fields)
{
  // replaced 写在各字段之前，但要编码完全部字段才知道内容，所以两部分分开拼。
  std::string replaced_names;
  std::string encoded_fields;
  for (const RecordField & field : fields) {
    const EncodedValue value = std::visit(
      [](const auto & concrete_value) {return encode_value(concrete_value);}, field.value);
    const std::string name = quote_text(field.name);
    if (value.was_replaced) {
      if (!replaced_names.empty()) {
        replaced_names += ",";
      }
      replaced_names += name;
    }
    encoded_fields += "," + name + ":" + value.text;
  }

  return "{\"seq\":" + std::to_string(seq) +
         ",\"mono_ns\":" + std::to_string(mono_ns) +
         ",\"run_id\":" + encode_run_id(run_id) +
         ",\"kind\":" + quote_text(kind) +
         ",\"replaced\":[" + replaced_names + "]" +
         encoded_fields + "}\n";
}

std::string encode_failure(
  std::int64_t mono_ns, const std::optional<std::string> & run_id,
  const LogFailure & failure)
{
  std::string failed_seq = "null";
  if (failure.failed_seq.has_value()) {
    failed_seq = std::to_string(failure.failed_seq.value());
  }

  return "{\"mono_ns\":" + std::to_string(mono_ns) +
         ",\"run_id\":" + encode_run_id(run_id) +
         ",\"kind\":\"LOG_FAILURE\"" +
         ",\"call\":" + quote_text(failure.call) +
         ",\"errno\":" + std::to_string(failure.error_number) +
         ",\"error\":" + encode_value(failure.error).text +
         ",\"failed_seq\":" + failed_seq +
         ",\"verify_list\":null}\n";
}

}  // namespace sim
}  // namespace wcs
