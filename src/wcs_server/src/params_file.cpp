// 启动参数读取层的实现。

#include "wcs_server/params_file.hpp"

#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "wcs_server/text_file.hpp"

namespace wcs
{
namespace server
{

std::variant<std::string, ParamsError> read_params_file(const std::string & path)
{
  std::variant<std::string, TextFileError> content = read_text_file(path);
  if (const TextFileError * error = std::get_if<TextFileError>(&content)) {
    const ParamsErrorKind kind =
      error->is_missing ? ParamsErrorKind::FILE_NOT_FOUND : ParamsErrorKind::FILE_READ_FAILED;
    return ParamsError{kind, path, std::nullopt, std::nullopt, "", error->reason};
  }
  return std::get<std::string>(std::move(content));
}

}  // namespace server
}  // namespace wcs
