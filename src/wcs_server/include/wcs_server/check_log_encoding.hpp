// wcs_server 核对日志的记录编码（06 第 7.2、7.3 节）：把一条记录变成完整的一行字节。
// 只做编码：不打开文件、不读时钟、不依赖 ROS。

#ifndef WCS_SERVER__CHECK_LOG_ENCODING_HPP_
#define WCS_SERVER__CHECK_LOG_ENCODING_HPP_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{

/// 单个值：null、布尔、整数或字符串。
using ScalarValue = std::variant<std::nullptr_t, bool, std::int64_t, std::string>;

/// 对象中的一个字段。
struct ObjectField
{
  std::string name;
  ScalarValue value;
};

/// 对象数组中的一项。不含 replaced，它由编码函数加在最前面。
using RecordObject = std::vector<ObjectField>;

/// 记录中一个字段的值。06 的对象数组只有一层，对象里只有单个值，所以不设通用的嵌套层次。
using FieldValue = std::variant<
  std::nullptr_t, bool, std::int64_t, std::string,
  std::vector<std::string>, std::vector<RecordObject>>;

/// 记录中的一个字段。
struct RecordField
{
  std::string name;
  FieldValue value;
};

/// 处理过不合法字节的字符串。
struct CleanedText
{
  std::string text;
  bool was_replaced = false;  // 原文中本来就有的 U+FFFD 不算替换
};

/// 错误文件中 LOG_FAILURE 记录的内容（06 第 7.4 节）。
struct LogFailure
{
  std::string call;                        // write / fsync / close / commit
  int error_number = 0;                    // errno 是宏，不能用作名字；write 返回 0 时为 0
  std::string error;                       // 系统给出的说明，不保证是合法 UTF-8
  std::optional<std::int64_t> failed_seq;  // 正在写的记录序号，没有时写 null
  bool is_verify_list_written = false;     // 核实清单是否已经写完
};

/// 把不合法的 UTF-8 字节逐个换成 U+FFFD（06 第 7.2 节“不合法字符”）。
///
/// @param bytes 任意字节，可以为空，可以含 0x00
/// @return 合法的 UTF-8 文本，以及是否发生过替换
CleanedText replace_invalid_utf8(const std::string & bytes);

/// 编码核对日志中的一条记录。
///
/// 前置条件由调用方保证，这里不检查：run_id、kind 和字段名是合法 ASCII，
/// 同一对象中的字段名不重复，字段的种类和次序与 06 第 7.4 节的表一致。
///
/// @param seq     本文件内的记录序号
/// @param mono_ns 单调时钟的整数纳秒
/// @param run_id  运行编号。wcs_server 先生成编号再打开日志，所以总有值（06 第 7.3 节）
/// @param kind    记录种类
/// @param fields  公共字段之后的字段，按传入的次序写出
/// @return 完整的一行，包括末尾的换行
std::string encode_record(
  std::int64_t seq, std::int64_t mono_ns, const std::string & run_id,
  const std::string & kind, const std::vector<RecordField> & fields);

/// 编码错误文件中的 LOG_FAILURE 记录（06 第 7.4 节）。
///
/// 它不属于核对日志，不带 seq 和 replaced：error 中的不合法字节照样替换，但不留标记。
///
/// @return 完整的一行，包括末尾的换行
std::string encode_failure(
  std::int64_t mono_ns, const std::string & run_id, const LogFailure & failure);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__CHECK_LOG_ENCODING_HPP_
