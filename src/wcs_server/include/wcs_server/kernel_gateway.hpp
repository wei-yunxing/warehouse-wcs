// 处理路径用到的三个内核调用：复制状态、处理事件、运行检查器（04 第 4.6 节“处理路径”）。
// 放在接口后面，测试才能计数每一步的调用，并在任一步注入错误。

#ifndef WCS_SERVER__KERNEL_GATEWAY_HPP_
#define WCS_SERVER__KERNEL_GATEWAY_HPP_

#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/orchestrator.hpp"

namespace wcs
{
namespace server
{

/// 内核的调用入口。
class KernelGateway
{
public:
  virtual ~KernelGateway() = default;

  /// 复制内核当前的状态。
  virtual core::CoreStateCopy copy_state() = 0;

  /// 把一个事件交给内核处理。
  virtual core::HandleResult handle(const core::Event & event) = 0;

  /// 运行不变量检查器。返回空列表表示全部满足。
  virtual std::vector<core::InvariantViolation> check(
    const core::CoreStateCopy & before, const core::Event & event,
    const core::HandleResult & result, const core::CoreStateCopy & after) = 0;
};

/// 节点使用的实现：原样转给内核和检查器，不做任何判断。
class OrchestratorGateway : public KernelGateway
{
public:
  /// orchestrator 由调用方持有，必须比本对象活得更久。
  explicit OrchestratorGateway(core::Orchestrator & orchestrator);

  core::CoreStateCopy copy_state() override;
  core::HandleResult handle(const core::Event & event) override;
  std::vector<core::InvariantViolation> check(
    const core::CoreStateCopy & before, const core::Event & event,
    const core::HandleResult & result, const core::CoreStateCopy & after) override;

private:
  core::Orchestrator & orchestrator_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__KERNEL_GATEWAY_HPP_
