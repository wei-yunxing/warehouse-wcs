// 核对日志记录编码的实现（06 第 7.2–7.4 节）。
// 仿真设备另有自己的实现，两边按 06 分别编写，不共享代码（03 第 3 节）。

#include "wcs_server/check_log_encoding.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{
namespace
{

constexpr char REPLACEMENT_CHARACTER[] = "\xEF\xBF\xBD";  // U+FFFD
constexpr char HEX_DIGITS[] = "0123456789abcdef";

/// 一类多字节字符：首字节和第二字节的范围（两端都算在内），以及总字节数。
/// 第三、四字节的范围都是 80–BF，不列出。
struct Utf8Range
{
  unsigned char first_low;
  unsigned char first_high;
  unsigned char second_low;
  unsigned char second_high;
  std::size_t length;
};

// 不在表中的首字节都不合法：80–BF 只能作后续字节，C0、C1 是过长编码，F5 以上超出 U+10FFFF。
constexpr Utf8Range UTF8_RANGES[] = {
  {0xC2, 0xDF, 0x80, 0xBF, 2},
  {0xE0, 0xE0, 0xA0, 0xBF, 3},  // 第二字节更小的是过长编码
  {0xE1, 0xEC, 0x80, 0xBF, 3},
  {0xED, 0xED, 0x80, 0x9F, 3},  // 更大的是代理码位 U+D800–U+DFFF
  {0xEE, 0xEF, 0x80, 0xBF, 3},
  {0xF0, 0xF0, 0x90, 0xBF, 4},  // 更小的是过长编码
  {0xF1, 0xF3, 0x80, 0xBF, 4},
  {0xF4, 0xF4, 0x80, 0x8F, 4},  // 更大的超出 U+10FFFF
};

/// 位置超出末尾时返回 false：字符在末尾被截断，与后续字节不合法同样处理。
bool is_byte_between(
  const std::string & bytes, std::size_t index, unsigned char low, unsigned char high)
{
  if (index >= bytes.size()) {
    return false;
  }
  // char 可能有符号，不先转换，0x80 以上的字节会变成负数。
  const unsigned char byte = static_cast<unsigned char>(bytes[index]);
  return low <= byte && byte <= high;
}

/// 从 start 起的合法字符占几个字节；组不成合法字符时返回 0。
std::size_t find_character_length(const std::string & bytes, std::size_t start)
{
  if (is_byte_between(bytes, start, 0x00, 0x7F)) {
    return 1;
  }
  for (const Utf8Range & range : UTF8_RANGES) {
    if (!is_byte_between(bytes, start, range.first_low, range.first_high)) {
      continue;
    }
    // 各行的首字节范围互不重叠，找到这一行就可以下结论。
    if (!is_byte_between(bytes, start + 1, range.second_low, range.second_high)) {
      return 0;
    }
    for (std::size_t offset = 2; offset < range.length; ++offset) {
      if (!is_byte_between(bytes, start + offset, 0x80, 0xBF)) {
        return 0;
      }
    }
    return range.length;
  }
  return 0;
}

/// 转义并加上两边的引号。text 必须已经是合法 UTF-8。
std::string quote_text(const std::string & text)
{
  std::string quoted = "\"";
  for (const char character : text) {
    // 同样要先转换：负数会小于 0x20，被当成控制字符。
    const unsigned char byte = static_cast<unsigned char>(character);
    switch (byte) {
      case '"': quoted += "\\\""; break;
      case '\\': quoted += "\\\\"; break;
      case '\b': quoted += "\\b"; break;
      case '\f': quoted += "\\f"; break;
      case '\n': quoted += "\\n"; break;
      case '\r': quoted += "\\r"; break;
      case '\t': quoted += "\\t"; break;
      default:
        if (byte < 0x20) {
          quoted += "\\u00";
          quoted += HEX_DIGITS[byte / 16];
          quoted += HEX_DIGITS[byte % 16];
        } else {
          quoted += character;
        }
    }
  }
  return quoted + "\"";
}

/// 编码好的值，以及要不要把字段名列进所在对象的 replaced。
struct EncodedValue
{
  std::string text;
  bool was_replaced = false;
};

/// 逐个收集一个对象的字段。replaced 写在各字段之前，但编码完全部字段才知道内容，
/// 所以两部分分开拼。
class FieldCollector
{
public:
  void add(const std::string & name, const EncodedValue & value)
  {
    const std::string quoted_name = quote_text(name);
    if (value.was_replaced) {
      replaced_names_ += (replaced_names_.empty() ? "" : ",") + quoted_name;
    }
    fields_ += "," + quoted_name + ":" + value.text;
  }

  /// 从 "replaced" 开始到最后一个字段，不含两边的花括号。
  std::string finish() const
  {
    return "\"replaced\":[" + replaced_names_ + "]" + fields_;
  }

private:
  std::string replaced_names_;
  std::string fields_;
};

// 每种值一个同名重载，由 std::visit 按实际类型选择。
EncodedValue encode_value(std::nullptr_t)
{
  return {"null", false};
}

EncodedValue encode_value(bool value)
{
  return {value ? "true" : "false", false};
}

EncodedValue encode_value(std::int64_t value)
{
  return {std::to_string(value), false};
}

EncodedValue encode_value(const std::string & value)
{
  const CleanedText cleaned = replace_invalid_utf8(value);
  return {quote_text(cleaned.text), cleaned.was_replaced};
}

EncodedValue encode_value(const std::vector<std::string> & items)
{
  EncodedValue result;
  for (const std::string & item : items) {
    const EncodedValue encoded = encode_value(item);
    result.text += (result.text.empty() ? "" : ",") + encoded.text;
    result.was_replaced = result.was_replaced || encoded.was_replaced;
  }
  result.text = "[" + result.text + "]";
  return result;
}

EncodedValue encode_value(const std::vector<RecordObject> & objects)
{
  std::string text;
  for (const RecordObject & object : objects) {
    FieldCollector collector;
    for (const ObjectField & field : object) {
      collector.add(
        field.name,
        std::visit([](const auto & value) {return encode_value(value);}, field.value));
    }
    text += (text.empty() ? "{" : ",{") + collector.finish() + "}";
  }
  // 对象内的替换已列在对象自己的 replaced 中，不再列进外层。
  return {"[" + text + "]", false};
}

}  // namespace

CleanedText replace_invalid_utf8(const std::string & bytes)
{
  CleanedText cleaned;
  std::size_t index = 0;
  while (index < bytes.size()) {
    const std::size_t length = find_character_length(bytes, index);
    if (length == 0) {
      // 只跳过这一个字节：下一个字节可能是另一个合法字符的开头。
      cleaned.text += REPLACEMENT_CHARACTER;
      cleaned.was_replaced = true;
      ++index;
    } else {
      cleaned.text.append(bytes, index, length);
      index += length;
    }
  }
  return cleaned;
}

std::string encode_record(
  std::int64_t seq, std::int64_t mono_ns, const std::string & run_id,
  const std::string & kind, const std::vector<RecordField> & fields)
{
  FieldCollector collector;
  for (const RecordField & field : fields) {
    collector.add(
      field.name,
      std::visit([](const auto & value) {return encode_value(value);}, field.value));
  }
  return "{\"seq\":" + std::to_string(seq) +
         ",\"mono_ns\":" + std::to_string(mono_ns) +
         ",\"run_id\":" + quote_text(run_id) +
         ",\"kind\":" + quote_text(kind) +
         "," + collector.finish() + "}\n";
}

std::string encode_failure(
  std::int64_t mono_ns, const std::string & run_id, const LogFailure & failure)
{
  const std::string failed_seq =
    failure.failed_seq.has_value() ? std::to_string(*failure.failed_seq) : "null";
  const std::string verify_list = failure.is_verify_list_written ? "WRITTEN" : "NOT_WRITTEN";
  return "{\"mono_ns\":" + std::to_string(mono_ns) +
         ",\"run_id\":" + quote_text(run_id) +
         ",\"kind\":\"LOG_FAILURE\"" +
         ",\"call\":" + quote_text(failure.call) +
         ",\"errno\":" + std::to_string(failure.error_number) +
         ",\"error\":" + encode_value(failure.error).text +
         ",\"failed_seq\":" + failed_seq +
         ",\"verify_list\":" + quote_text(verify_list) + "}\n";
}

}  // namespace server
}  // namespace wcs
