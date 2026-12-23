// 编排节点命令行参数的解析：参数文件、设备配置和运行目录（Q36，03 第 7 节，06 第 8.2 节）。

#ifndef WCS_SERVER__COMMAND_LINE_HPP_
#define WCS_SERVER__COMMAND_LINE_HPP_

#include <string>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{

/// 编排节点的三个必需参数。
struct ServerArguments
{
  std::string params_path;   // --wcs-params
  std::string devices_path;  // --wcs-devices
  std::string log_dir;       // --wcs-log-dir，已有目录的绝对路径
};

/// 命令行错误的类别。
enum class CommandLineErrorKind
{
  MISSING_OPTION,     // 缺少某个必需的选项
  DUPLICATE_OPTION,   // 同一个选项出现两次
  MISSING_VALUE,      // 选项后面没有值
  EMPTY_VALUE,        // 值是空字符串
  UNKNOWN_ARGUMENT,   // 不认识的参数
  NOT_ABSOLUTE_PATH,  // 要求绝对路径的值不是绝对路径
  NOT_A_DIRECTORY     // 要求是已有目录的值不是已有目录
};

/// 一条命令行错误。
struct CommandLineError
{
  CommandLineErrorKind kind = CommandLineErrorKind::MISSING_OPTION;
  std::string argument;  // 不认识的参数时是它的原文，其他情况是出错的选项名
  std::string reason;    // 给人看的中文原因
};

/// 解析 `--wcs-params <路径>`、`--wcs-devices <路径>`、`--wcs-log-dir <路径>`。
///
/// 输入是去掉程序名和 ROS 参数（--ros-args 及其后续）之后的参数列表，去掉的动作由调用方完成。
/// 下一个参数以 "--" 开头时视为缺少值，避免把另一个选项当成值。
/// 两个配置文件的路径原样返回，之后按进程的当前目录解析；文件是否存在由读取层报告。
/// 运行目录必须是已有目录的绝对路径（04 第 8 节），本函数不创建目录。
///
/// @return 三个参数；失败时返回遇到的第一个错误
std::variant<ServerArguments, CommandLineError> parse_command_line(
  const std::vector<std::string> & arguments);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__COMMAND_LINE_HPP_
