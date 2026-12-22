// station_sim 核对日志的记录编码（06 第 7.2、7.3 节）：把一条记录变成一行字节。
// 只做编码，不打开文件、不读时钟，可以直接用构造的数据逐字节测试。

#ifndef WCS_SIM__CHECK_LOG_ENCODING_HPP_
#define WCS_SIM__CHECK_LOG_ENCODING_HPP_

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

/// 字段的值：null、整数或字符串。
///
/// 不要传布尔值：编译器会把它悄悄转成整数 1 或 0，不报错，写出的就不是 true、false。
using FieldValue = std::variant<std::nullptr_t, std::int64_t, std::string>;

/// 一个字段。名字由调用方保证是合法 ASCII，同一条记录中不重复。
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
  int error_number = 0;                    // 不能命名为 errno，它是宏；write 返回 0 时为 0
  std::string error;                       // 系统给出的说明，不保证是合法 UTF-8
  std::optional<std::int64_t> failed_seq;  // 正在写的记录序号，没有时写 null
};

/// 把不合法的 UTF-8 字节换成 U+FFFD（06 第 7.2 节“不合法字符”）。
///
/// @param bytes 任意字节，可以为空，可以含 0x00
/// @return 合法的 UTF-8 文本，以及是否发生过替换
CleanedText replace_invalid_utf8(const std::string & bytes);

/// 编码核对日志中的一条记录。
///
/// 前置条件由调用方保证，这里不检查：run_id、kind 和字段名是合法 ASCII，字段名不重复，
/// 字段的种类和顺序与 06 第 7.4 节的表一致。
///
/// @param seq 本文件内的记录序号
/// @param mono_ns 单调时钟的整数纳秒
/// @param run_id 已绑定的运行编号；还没有绑定时不带值，写 null
/// @param kind 记录种类
/// @param fields 公共字段之后的字段，按传入的顺序写出
/// @return 完整的一行，包括末尾的换行；发生过替换的字段名列在 replaced 中
std::string encode_record(
  std::int64_t seq, std::int64_t mono_ns, const std::optional<std::string> & run_id,
  const std::string & kind, const std::vector<RecordField> & fields);

/// 编码错误文件中的 LOG_FAILURE 记录（06 第 7.4 节）。
///
/// 它不属于核对日志，不带 seq 和 replaced，所以 error 中的不合法字节照样替换，
/// 但没有地方记下替换过。run_id 和 failure.call 由调用方保证是合法 ASCII，这里不检查。
///
/// @param mono_ns 单调时钟的整数纳秒
/// @param run_id 已绑定的运行编号；还没有绑定时不带值，写 null
/// @param failure 失败的内容
/// @return 完整的一行，包括末尾的换行；verify_list 固定为 null，只有 wcs_server 才有核实清单
std::string encode_failure(
  std::int64_t mono_ns, const std::optional<std::string> & run_id,
  const LogFailure & failure);

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__CHECK_LOG_ENCODING_HPP_
