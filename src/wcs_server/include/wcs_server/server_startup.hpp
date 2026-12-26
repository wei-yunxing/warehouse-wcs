// 构造 ROS 节点对象之前的启动准备：命令行、编排器锁、两份配置、内核、运行编号和核对日志
// （04 第 4.7 节“单实例锁”、第 8 节“启动顺序”，06 第 8.2 节，03 第 7 节“启动参数”）。
// 不依赖 ROS：任何一步失败时都还没有对外端点。

#ifndef WCS_SERVER__SERVER_STARTUP_HPP_
#define WCS_SERVER__SERVER_STARTUP_HPP_

#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/orchestrator.hpp"
#include "wcs_server/check_log.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/command_line.hpp"
#include "wcs_server/device_config.hpp"
#include "wcs_server/orchestrator_lock.hpp"
#include "wcs_server/run_id.hpp"
#include "wcs_server/startup_params.hpp"
#include "wcs_server/system_calls.hpp"

namespace wcs
{
namespace server
{

/// 启动准备的输入，都由调用方读出后传入，才能用构造的输入测试。
struct StartupInputs
{
  std::vector<std::string> arguments;  // 去掉程序名和 ROS 参数之后的命令行参数
  const char * home = nullptr;         // 环境变量 HOME，没有设置时为空指针
  const char * domain_id = nullptr;    // 环境变量 ROS_DOMAIN_ID，没有设置时为空指针
};

/// 准备好的内容，活到进程结束步骤做完。内核已经配置好、登记了全部设备，还没有处理过事件；
/// 核对日志已经打开，开头的两条记录已经刷新到磁盘。
struct PreparedServer
{
  /// 只保存内容，不碰文件。参数同 prepare_server 和各成员。
  PreparedServer(
    const ServerArguments & arguments_value, const StartupConfig & params_value,
    const DeviceConfig & devices_value, const std::string & run_id_value, SystemCalls & system,
    const CheckLog::ErrorReporter & report_error);

  // recorder 引用 log，复制之后仍会指向原来的对象。
  PreparedServer(const PreparedServer &) = delete;
  PreparedServer & operator=(const PreparedServer &) = delete;

  ServerArguments arguments;
  StartupConfig params;
  DeviceConfig devices;
  std::string run_id;
  core::Orchestrator orchestrator;
  CheckLog log;
  CheckRecorder recorder;  // 运行期间写 log 的入口；声明在 log 之后
};

/// 启动失败的原因，一条一行，给人看。至少有一条。
struct StartupFailure
{
  std::vector<std::string> reasons;
};

/// 依次做完构造节点之前的各步，第一个失败的步骤之后不再往下做：
/// 解析命令行 → 取得编排器锁 → 读取并校验两份配置 → 生成运行编号 → 配置内核、登记设备 →
/// 新建核对日志 → 写 START、DEVICES 并刷新。
///
/// 新建核对日志放在全部校验之后：校验失败的进程不留下自己的主文件（06 第 8.2 节第 8 条）。
/// 两份配置的错误一次全部报告，不用改好一份再发现另一份也有错。
///
/// @param inputs        命令行参数和环境变量
/// @param lock          由 main 持有的锁对象，还没有取得锁。启动失败时锁可能已经取得，
///   随它析构放开
/// @param random_source 运行编号的随机源
/// @param system        核对日志用的系统调用，必须比返回的对象活得更久
/// @param report_error  核对日志停写时报告一条错误，不得抛异常
/// @return 准备好的内容，或失败的原因。原因只返回，不在这里输出
/// @throws std::logic_error lock 已经持有锁；内存分配失败等异常也原样抛出，
///   都由调用方按启动失败处理
std::variant<std::unique_ptr<PreparedServer>, StartupFailure> prepare_server(
  const StartupInputs & inputs, OrchestratorLock & lock, const RandomSource & random_source,
  SystemCalls & system, const CheckLog::ErrorReporter & report_error);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__SERVER_STARTUP_HPP_
