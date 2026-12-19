// 命令行参数解析的实现。

#include "wcs_server/command_line.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{

std::variant<std::string, CommandLineError> parse_command_line(
  const std::vector<std::string> & arguments)
{
  const std::string option = "--wcs-params";
  std::optional<std::string> path;

  for (std::size_t index = 0; index < arguments.size(); ++index) {
    const std::string & argument = arguments[index];
    if (argument != option) {
      return CommandLineError{
        CommandLineErrorKind::UNKNOWN_ARGUMENT, argument, "不认识的参数：" + argument};
    }
    if (path.has_value()) {
      return CommandLineError{
        CommandLineErrorKind::DUPLICATE_OPTION, option, option + " 只能给出一次"};
    }
    if (index + 1 >= arguments.size() || arguments[index + 1].rfind("--", 0) == 0) {
      return CommandLineError{
        CommandLineErrorKind::MISSING_VALUE, option, option + " 后面缺少参数文件路径"};
    }
    ++index;
    if (arguments[index].empty()) {
      return CommandLineError{
        CommandLineErrorKind::EMPTY_VALUE, option, option + " 的参数文件路径是空字符串"};
    }
    path = arguments[index];
  }

  if (!path.has_value()) {
    return CommandLineError{
      CommandLineErrorKind::MISSING_OPTION, option, "缺少 " + option + " <参数文件路径>"};
  }
  return *path;
}

}  // namespace server
}  // namespace wcs
