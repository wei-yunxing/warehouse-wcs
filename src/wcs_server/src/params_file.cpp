// 启动参数读取层的实现。

#include "wcs_server/params_file.hpp"

#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <variant>

namespace wcs
{
namespace server
{
namespace
{

ParamsError make_read_error(
  ParamsErrorKind kind, const std::string & path, const std::string & reason)
{
  return ParamsError{kind, path, std::nullopt, std::nullopt, "", reason};
}

}  // namespace

std::variant<std::string, ParamsError> read_params_file(const std::string & path)
{
  // 用带 error_code 的版本：路径不存在、没有权限都用返回值表达，不抛异常。
  std::error_code error;
  const std::filesystem::file_status status = std::filesystem::status(path, error);
  if (status.type() == std::filesystem::file_type::not_found) {
    return make_read_error(ParamsErrorKind::FILE_NOT_FOUND, path, "参数文件不存在");
  }
  if (error) {
    return make_read_error(
      ParamsErrorKind::FILE_READ_FAILED, path, "无法访问参数文件：" + error.message());
  }
  // 先挡掉目录和设备文件：打开它们可能读不出内容，或者永远读不完。
  if (!std::filesystem::is_regular_file(status)) {
    return make_read_error(
      ParamsErrorKind::FILE_READ_FAILED, path, "不是普通文件（例如是目录），无法读取");
  }

  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return make_read_error(ParamsErrorKind::FILE_READ_FAILED, path, "无法打开参数文件");
  }
  try {
    std::string content{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (input.bad()) {
      return make_read_error(ParamsErrorKind::FILE_READ_FAILED, path, "读取参数文件出错");
    }
    return content;
  } catch (const std::exception & exception) {
    // 读到一半出错时，标准库可能抛异常而不是置错误标志。
    return make_read_error(
      ParamsErrorKind::FILE_READ_FAILED, path,
      std::string("读取参数文件出错：") + exception.what());
  }
}

}  // namespace server
}  // namespace wcs
