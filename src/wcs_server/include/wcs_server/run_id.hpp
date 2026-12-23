// 运行编号：一次运行的标识，写进日志、对外发布并填进装卸目标（04 第 1.1、4.7 节）。

#ifndef WCS_SERVER__RUN_ID_HPP_
#define WCS_SERVER__RUN_ID_HPP_

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <variant>

namespace wcs
{
namespace server
{

/// 运行编号取自随机源的字节数，写成十六进制后是两倍长度（04 第 1.1 节）。
constexpr std::size_t RUN_ID_BYTE_COUNT = 16;

/// 随机源：填满数组后返回 0，失败时返回错误号。做成可替换的，测试才能给出固定字节和失败。
using RandomSource = std::function<int (std::array<std::uint8_t, RUN_ID_BYTE_COUNT> &)>;

/// 操作系统的随机源（getentropy）：一次取满，或整体失败。
int read_system_random(std::array<std::uint8_t, RUN_ID_BYTE_COUNT> & bytes);

/// 生成运行编号失败的原因。
struct RunIdError
{
  std::string reason;  // 给人看的中文原因
};

/// 从随机源取 16 字节，按小写十六进制写出。
///
/// @return 32 个字符的运行编号；取不到随机数时返回错误，不返回任何编号
std::variant<std::string, RunIdError> generate_run_id(const RandomSource & source);

/// 运行编号是否合规：长度恰好 32，只含 0–9 和小写 a–f（04 第 1.1 节）。
bool is_valid_run_id(const std::string & text);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__RUN_ID_HPP_
