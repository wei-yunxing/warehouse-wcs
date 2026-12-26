// 驱动接口，以及交给驱动的目标资料（03 第 5 节）。
// 从 ServerCheck 到文件末尾的定义与 03 第 5 节的代码块逐字一致，修改时两处一起改。

#ifndef WCS_SERVER__DEVICE_DRIVERS_HPP_
#define WCS_SERVER__DEVICE_DRIVERS_HPP_

#include <string>

#include "wcs_core/enums.hpp"

namespace wcs
{
namespace server
{

/// 动作服务器的可用性，发送前的即时检查和设备轮询共用
enum class ServerCheck
{
  READY,        // 可用
  NOT_READY,    // 不可用
  CHECK_FAILED  // 检查本身报错；检查不发请求，所以能确认没有发出目标
};

/// 一次发送调用的情况，只说明调用本身，不说明设备是否受理。
/// 通信异常（范围见 04 第 4.5 节）由驱动就地捕获后写成返回值；
/// 从驱动抛出的异常一律算内部错误（04 第 4.6 节）
enum class SendCall
{
  CALLED,         // 调用正常返回
  CALL_FAILED,    // 调用报错。目标：不能证明没有发出；取消：客户端可能在发出之前就拒绝了
  CONTEXT_CLOSED  // 调用报错，这时通信上下文已经失效。检查时已经失效的由外壳拦下，不调用
};

/// 已解析的导航目标。订单号取自内核的操作记录，不从操作号中切出
struct NavGoal
{
  std::string op_id;
  std::string order_id;
  std::string amr_id;
  std::string target;
};

/// 已解析的装卸目标。订单号的来源同上，运行编号由外壳提供
struct StationGoal
{
  std::string op_id;
  std::string order_id;
  std::string run_id;
  std::string station_id;
  std::string amr_id;
  core::OpType op_type = core::OpType::LOAD;  // 只允许 LOAD 或 UNLOAD，由整批预检保证
  std::string cargo_id;
};

/// AMR 驱动：把导航目标翻译成具体协议
class AmrDriver
{
public:
  virtual ~AmrDriver() = default;

  /// 驱动是否认识这台车，整批预检用
  virtual bool has_device(const std::string & amr_id) const = 0;

  /// 检查这台车的服务器是否可用，不发请求，不阻塞
  virtual ServerCheck check_server(const std::string & amr_id) = 0;

  /// 异步发送目标。受理、拒绝和结果由回调写成事实，放进外壳的待处理队列（03 第 7 节）
  virtual SendCall send_nav(const NavGoal & goal) = 0;

  /// 异步发送定向取消，只取消这个操作号对应的目标，它必须已被受理
  virtual SendCall cancel_nav(const std::string & op_id) = 0;

  // M4 起随 core::CancelAllNav 加入：virtual void cancel_all(const core::CancelAllNav & cmd) = 0;
};

/// 工作站驱动：把装卸目标和查询命令翻译成具体协议
class StationDriver
{
public:
  virtual ~StationDriver() = default;

  /// 驱动是否认识这个工作站，整批预检用
  virtual bool has_device(const std::string & station_id) const = 0;

  /// 检查这个工作站的服务器是否可用，不发请求，不阻塞
  virtual ServerCheck check_server(const std::string & station_id) = 0;

  /// 异步发送目标，应答和结果的上报方式同 AmrDriver::send_nav
  virtual SendCall send_op(const StationGoal & goal) = 0;

  // M4 起随 core::QueryOp 加入：virtual void query_op(const core::QueryOp & cmd) = 0;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__DEVICE_DRIVERS_HPP_
