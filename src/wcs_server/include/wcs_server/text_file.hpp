// 读取层的公共部分：把一个文本文件整个读出来，启动参数和设备配置共用（03 第 7 节）。

#ifndef WCS_SERVER__TEXT_FILE_HPP_
#define WCS_SERVER__TEXT_FILE_HPP_

#include <string>
#include <variant>

namespace wcs
{
namespace server
{

/// 读文件失败的原因。
struct TextFileError
{
  bool is_missing = false;  // 文件不存在
  std::string reason;       // 给人看的中文原因
};

/// 读出文件的全部内容，按字节原样返回。
///
/// @param path 文件路径；相对路径按进程的当前目录解析
/// @return 文件内容；失败时返回原因。目录、设备文件等不是普通文件的路径不去打开
std::variant<std::string, TextFileError> read_text_file(const std::string & path);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__TEXT_FILE_HPP_
