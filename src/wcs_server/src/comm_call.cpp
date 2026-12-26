// 把通信异常转成返回值的实现。

#include "wcs_server/comm_call.hpp"

#include <exception>
#include <functional>
#include <new>
#include <string>

namespace wcs
{
namespace server
{

namespace
{

/// 写一条通信异常的日志。
void log_comm_error(
  const std::string & subject, const std::exception & error,
  const std::function<void(const WriteLog &)> & write_log)
{
  write_log(WriteLog{LogLevel::INFO, subject + "报错：" + error.what()});
}

}  // namespace

ServerCheck run_server_check(
  const std::function<bool()> & call, const std::string & subject,
  const std::function<void(const WriteLog &)> & write_log)
{
  try {
    return call() ? ServerCheck::READY : ServerCheck::NOT_READY;
  } catch (const std::bad_alloc &) {
    // 必须排在 std::exception 之前：内存分配失败也是标准异常，但算内部错误。
    // rclcpp 的 RCLBadAlloc 同时继承 std::bad_alloc，也走这一条。
    throw;
  } catch (const std::exception & error) {
    log_comm_error(subject, error, write_log);
    return ServerCheck::CHECK_FAILED;
  }
}

SendCall run_send_call(
  const std::function<void()> & call, const std::function<bool()> & is_context_valid,
  const std::string & subject, const std::function<void(const WriteLog &)> & write_log)
{
  try {
    call();
    return SendCall::CALLED;
  } catch (const std::bad_alloc &) {
    throw;  // 理由同 run_server_check
  } catch (const std::exception & error) {
    log_comm_error(subject, error, write_log);
    return is_context_valid() ? SendCall::CALL_FAILED : SendCall::CONTEXT_CLOSED;
  }
}

}  // namespace server
}  // namespace wcs
