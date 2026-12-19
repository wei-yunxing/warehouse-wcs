// 编排节点命令行参数的解析：取出参数文件路径（Q36）。

#ifndef WCS_SERVER__COMMAND_LINE_HPP_
#define WCS_SERVER__COMMAND_LINE_HPP_

#include <string>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{

/// 命令行错误的类别。
enum class CommandLineErrorKind
{
  MISSING_OPTION,    // 没有给出 --wcs-params
  DUPLICATE_OPTION,  // --wcs-params 出现两次
  MISSING_VALUE,     // --wcs-params 后面没有值
  EMPTY_VALUE,       // 值是空字符串
  UNKNOWN_ARGUMENT   // 不认识的参数
};

/// 一条命令行错误。
struct CommandLineError
{
  CommandLineErrorKind kind = CommandLineErrorKind::MISSING_OPTION;
  std::string argument;  // 出问题的参数；缺少 --wcs-params 时就是这个选项名
  std::string reason;    // 给人看的中文原因
};

/// 解析 `--wcs-params <路径>`。
///
/// 输入是去掉程序名和 ROS 参数（--ros-args 及其后续）之后的参数列表，去掉的动作由调用方完成。
/// 下一个参数以 "--" 开头时视为缺少值，避免把另一个选项当成文件名。
/// 相对路径原样返回，之后按进程的当前目录解析。
///
/// @return 参数文件路径；失败时返回遇到的第一个错误
std::variant<std::string, CommandLineError> parse_command_line(
  const std::vector<std::string> & arguments);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__COMMAND_LINE_HPP_
