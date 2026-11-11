// 占位头文件：只用来证明 wcs_core 库能构建、能被测试程序链接。
// 任务 1.2 加入真实的领域类型后删除。

#ifndef WCS_CORE__LIBRARY_INFO_HPP_
#define WCS_CORE__LIBRARY_INFO_HPP_

namespace wcs
{
namespace core
{

/// 返回库的名字。
/// @return 指向静态字符串的指针，不会为空，调用者不需要释放。
const char * library_name();

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__LIBRARY_INFO_HPP_
