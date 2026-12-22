// station_sim 命令行参数解析和检查的实现（06 第 7.1、8.2 节）。

#include "wcs_sim/station_sim_args.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <variant>
#include <vector>

namespace wcs
{
namespace sim
{

namespace
{

constexpr char STATION_ID_OPTION[] = "--wcs-station-id";
constexpr char LOG_DIR_OPTION[] = "--wcs-log-dir";

constexpr std::size_t MAX_STATION_ID_LENGTH = 64;

// 不用 std::isalpha、std::isdigit：它们受区域设置影响，传入负的 char 还是未定义行为。
bool is_digit(char character)
{
  return '0' <= character && character <= '9';
}

bool is_letter_or_underscore(char character)
{
  return ('a' <= character && character <= 'z') ||
         ('A' <= character && character <= 'Z') ||
         character == '_';
}

// 以 -- 开头的当作另一个选项，不当作值：漏写值时，下一个选项不能被吞掉。
bool is_option_like(const std::string & argument)
{
  return argument.compare(0, 2, "--") == 0;
}

// 不存在、不是目录、没有权限确认，都返回 false。带 error_code 的版本不抛异常。
bool is_existing_directory(const std::string & path)
{
  std::error_code error;
  return std::filesystem::is_directory(path, error);
}

}  // namespace

bool is_valid_station_id(const std::string & text)
{
  if (text.empty() || text.size() > MAX_STATION_ID_LENGTH) {
    return false;
  }
  if (is_digit(text.front())) {
    return false;
  }
  for (const char character : text) {
    if (!is_digit(character) && !is_letter_or_underscore(character)) {
      return false;
    }
  }
  return true;
}

std::variant<StationSimArgs, ArgumentError> parse_station_sim_args(
  const std::vector<std::string> & arguments)
{
  std::optional<std::string> station_id;
  std::optional<std::string> log_dir;

  std::size_t index = 0;
  while (index < arguments.size()) {
    const std::string & option = arguments[index];
    std::optional<std::string> * target = nullptr;
    if (option == STATION_ID_OPTION) {
      target = &station_id;
    } else if (option == LOG_DIR_OPTION) {
      target = &log_dir;
    } else {
      return ArgumentError{"不认识的参数: " + option};
    }

    // 先查重复再查值：第二次出现本身就是错误，与后面有没有值无关。
    if (target->has_value()) {
      return ArgumentError{"重复的选项: " + option};
    }
    if (index + 1 >= arguments.size() || is_option_like(arguments[index + 1])) {
      return ArgumentError{"缺少值: " + option};
    }
    const std::string & value = arguments[index + 1];
    if (value.empty()) {
      return ArgumentError{"值为空字符串: " + option};
    }
    *target = value;
    index += 2;
  }

  if (!station_id.has_value()) {
    return ArgumentError{std::string("缺少选项: ") + STATION_ID_OPTION};
  }
  if (!log_dir.has_value()) {
    return ArgumentError{std::string("缺少选项: ") + LOG_DIR_OPTION};
  }
  if (!is_valid_station_id(station_id.value())) {
    return ArgumentError{"工作站编号不合规: " + station_id.value()};
  }
  // 相对路径随当前目录变化，日志可能写到别的运行目录，所以存在也不接受（04 第 8 节）。
  if (!std::filesystem::path(log_dir.value()).is_absolute()) {
    return ArgumentError{"--wcs-log-dir 不是绝对路径: " + log_dir.value()};
  }
  if (!is_existing_directory(log_dir.value())) {
    return ArgumentError{"--wcs-log-dir 不是已有的目录: " + log_dir.value()};
  }
  return StationSimArgs{station_id.value(), log_dir.value()};
}

}  // namespace sim
}  // namespace wcs
