// 启动参数的读取层：只读文件，不解析内容（03 第 7 节“启动参数”）。

#ifndef WCS_SERVER__PARAMS_FILE_HPP_
#define WCS_SERVER__PARAMS_FILE_HPP_

#include <string>
#include <variant>

#include "wcs_server/startup_params.hpp"

namespace wcs
{
namespace server
{

/// 读出参数文件的全部内容。
///
/// @param path 文件路径；相对路径按进程的当前目录解析
/// @return 文件内容；失败时返回 FILE_NOT_FOUND 或 FILE_READ_FAILED。
///         目录、设备文件等不是普通文件的路径算读取失败，不去打开
std::variant<std::string, ParamsError> read_params_file(const std::string & path);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__PARAMS_FILE_HPP_
