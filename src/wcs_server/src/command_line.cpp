// 命令行参数解析的实现。

#include "wcs_server/command_line.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{
namespace
{

constexpr char PARAMS_OPTION[] = "--wcs-params";
constexpr char DEVICES_OPTION[] = "--wcs-devices";
constexpr char LOG_DIR_OPTION[] = "--wcs-log-dir";

}  // namespace

std::variant<ServerArguments, CommandLineError> parse_command_line(
  const std::vector<std::string> & arguments)
{
  std::optional<std::string> params_path;
  std::optional<std::string> devices_path;
  std::optional<std::string> log_dir;

  std::size_t index = 0;
  while (index < arguments.size()) {
    const std::string & option = arguments[index];
    std::optional<std::string> * target = nullptr;
    if (option == PARAMS_OPTION) {
      target = &params_path;
    } else if (option == DEVICES_OPTION) {
      target = &devices_path;
    } else if (option == LOG_DIR_OPTION) {
      target = &log_dir;
    } else {
      return CommandLineError{
        CommandLineErrorKind::UNKNOWN_ARGUMENT, option, "不认识的参数：" + option};
    }
    // 先查重复再查值：第二次出现本身就是错误，与后面有没有值无关。
    if (target->has_value()) {
      return CommandLineError{
        CommandLineErrorKind::DUPLICATE_OPTION, option, option + " 只能给出一次"};
    }
    if (index + 1 >= arguments.size() || arguments[index + 1].rfind("--", 0) == 0) {
      return CommandLineError{
        CommandLineErrorKind::MISSING_VALUE, option, option + " 后面缺少值"};
    }
    if (arguments[index + 1].empty()) {
      return CommandLineError{
        CommandLineErrorKind::EMPTY_VALUE, option, option + " 的值是空字符串"};
    }
    *target = arguments[index + 1];
    index += 2;
  }

  // 缺少多个时按固定次序只报第一个。
  const char * missing = nullptr;
  if (!params_path.has_value()) {
    missing = PARAMS_OPTION;
  } else if (!devices_path.has_value()) {
    missing = DEVICES_OPTION;
  } else if (!log_dir.has_value()) {
    missing = LOG_DIR_OPTION;
  }
  if (missing != nullptr) {
    return CommandLineError{
      CommandLineErrorKind::MISSING_OPTION, missing, std::string("缺少 ") + missing};
  }

  // 相对路径随当前目录变化，日志可能写到别处，所以目录存在也不接受（04 第 8 节）。
  if (!std::filesystem::path(*log_dir).is_absolute()) {
    return CommandLineError{
      CommandLineErrorKind::NOT_ABSOLUTE_PATH, LOG_DIR_OPTION,
      std::string(LOG_DIR_OPTION) + " 不是绝对路径：" + *log_dir};
  }
  // 带 error_code 的版本不抛异常：不存在、不是目录、无法确认，都得到 false。
  std::error_code error;
  if (!std::filesystem::is_directory(*log_dir, error)) {
    return CommandLineError{
      CommandLineErrorKind::NOT_A_DIRECTORY, LOG_DIR_OPTION,
      std::string(LOG_DIR_OPTION) + " 不是已有的目录：" + *log_dir};
  }
  return ServerArguments{*params_path, *devices_path, *log_dir};
}

}  // namespace server
}  // namespace wcs
