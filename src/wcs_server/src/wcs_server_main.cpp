// wcs_server 的进程入口：接管退出信号，持有编排器锁，其余都交给 run_wcs_server。

#include <signal.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>

#include "wcs_server/orchestrator_lock.hpp"
#include "wcs_server/run_id.hpp"
#include "wcs_server/system_calls.hpp"
#include "wcs_server/wcs_server_run.hpp"

namespace
{

// 信号处理函数没有参数可以传入对象，只能用全局变量。
std::atomic<bool> is_stop_requested{false};
// 处理函数可能打断任何一行代码；带锁的原子变量会在这时死锁。
static_assert(std::atomic<bool>::is_always_lock_free);

void handle_stop_signal([[maybe_unused]] int signal_number)
{
  is_stop_requested = true;
}

/// 用自己的处理函数接管中断信号和终止信号。@return 是否成功
bool install_signal_handlers()
{
  struct sigaction action = {};
  action.sa_handler = handle_stop_signal;
  sigemptyset(&action.sa_mask);
  // 让被打断的系统调用自动继续，否则信号正好打断 fsync 时，会被当成刷新失败而停写。
  action.sa_flags = SA_RESTART;
  for (const int signal_number : {SIGINT, SIGTERM}) {
    if (::sigaction(signal_number, &action, nullptr) != 0) {
      std::perror("wcs_server 启动失败：不能安装信号处理函数");
      return false;
    }
  }
  return true;
}

}  // namespace

int main(int argc, char ** argv)
{
  // 最先安装：之后任何时刻收到信号，都会走完正常关闭的步骤。
  if (!install_signal_handlers()) {
    return 1;
  }
  // 锁由 main 持有到最后：节点析构时进程还没有退出，不能那时就放开（03 第 7 节“单实例锁”）。
  wcs::server::OrchestratorLock lock;
  wcs::server::PosixSystemCalls system;
  return wcs::server::run_wcs_server(
    wcs::server::ProcessInputs{argc, argv, std::getenv("HOME"), std::getenv("ROS_DOMAIN_ID")},
    lock,
    wcs::server::ProcessPorts{
    system, wcs::server::read_system_random, []() {return is_stop_requested.load();},
    wcs::server::make_server_node, wcs::server::spin_executor_once});
}
