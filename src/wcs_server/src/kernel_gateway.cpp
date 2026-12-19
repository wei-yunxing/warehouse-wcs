// 内核调用入口的实现。

#include "wcs_server/kernel_gateway.hpp"

#include <vector>

namespace wcs
{
namespace server
{

OrchestratorGateway::OrchestratorGateway(core::Orchestrator & orchestrator)
: orchestrator_(orchestrator)
{
}

core::CoreStateCopy OrchestratorGateway::copy_state()
{
  return core::copy_core_state(orchestrator_);
}

core::HandleResult OrchestratorGateway::handle(const core::Event & event)
{
  return orchestrator_.handle(event);
}

std::vector<core::InvariantViolation> OrchestratorGateway::check(
  const core::CoreStateCopy & before, const core::Event & event,
  const core::HandleResult & result, const core::CoreStateCopy & after)
{
  return core::check_after_handle(before, event, result, after);
}

}  // namespace server
}  // namespace wcs
