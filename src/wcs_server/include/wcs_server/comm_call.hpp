// 执行一次对通信库的调用，把通信异常转成返回值（04 第 4.5 节，03 第 5 节）。
// 两个驱动共用，不依赖 ROS。

#ifndef WCS_SERVER__COMM_CALL_HPP_
#define WCS_SERVER__COMM_CALL_HPP_

#include <functional>
#include <string>

#include "wcs_server/device_drivers.hpp"
#include "wcs_server/operation_records.hpp"

namespace wcs
{
namespace server
{

/// 执行一次可用性检查。
///
/// 只有 call 抛出的标准异常算通信异常，内存分配失败除外；其他异常原样抛出，不写日志，
/// 由外壳按内部错误停止受理（04 第 4.6 节）。所以 call 只包住对通信库的那一次调用，
/// 查表、组装消息都要在外面先做好，否则那里的程序错误会被当成通信异常。
///
/// @param call      对通信库的调用，返回服务器是否可用
/// @param subject   正在做的事，写在日志开头，例如“检查车辆 amr_1 的导航服务器”
/// @param write_log 立即写一条运行日志。只记异常的说明；警告和报警由外壳给出
/// @return 可用为 READY，不可用为 NOT_READY，通信异常为 CHECK_FAILED
ServerCheck run_server_check(
  const std::function<bool()> & call, const std::string & subject,
  const std::function<void(const WriteLog &)> & write_log);

/// 执行一次发送或取消。哪些异常算通信异常、call 里可以放什么，同 run_server_check。
///
/// @param is_context_valid 通信上下文是否有效，只在出现通信异常之后查询。
///                         上下文失效而调用没有报错时，仍按 CALLED 返回
/// @return 正常返回为 CALLED；通信异常为 CALL_FAILED，这时上下文已失效的为 CONTEXT_CLOSED
SendCall run_send_call(
  const std::function<void()> & call, const std::function<bool()> & is_context_valid,
  const std::string & subject, const std::function<void(const WriteLog &)> & write_log);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__COMM_CALL_HPP_
