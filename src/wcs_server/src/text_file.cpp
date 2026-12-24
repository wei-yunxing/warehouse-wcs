// 读文本文件的实现。

#include "wcs_server/text_file.hpp"

#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <variant>

namespace wcs
{
namespace server
{

std::variant<std::string, TextFileError> read_text_file(const std::string & path)
{
  // 用带 error_code 的版本：路径不存在、没有权限都用返回值表达，不抛异常。
  std::error_code error;
  const std::filesystem::file_status status = std::filesystem::status(path, error);
  if (status.type() == std::filesystem::file_type::not_found) {
    return TextFileError{true, "文件不存在"};
  }
  if (error) {
    return TextFileError{false, "无法访问文件：" + error.message()};
  }
  // 先挡掉目录和设备文件：打开它们可能读不出内容，或者永远读不完。
  if (!std::filesystem::is_regular_file(status)) {
    return TextFileError{false, "不是普通文件（例如是目录），无法读取"};
  }

  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return TextFileError{false, "无法打开文件"};
  }
  try {
    std::string content{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (input.bad()) {
      return TextFileError{false, "读取文件出错"};
    }
    return content;
  } catch (const std::exception & exception) {
    // 读到一半出错时，标准库可能抛异常而不是置错误标志。
    return TextFileError{false, std::string("读取文件出错：") + exception.what()};
  }
}

}  // namespace server
}  // namespace wcs
