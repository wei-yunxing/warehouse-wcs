// 内核调用入口的测试：三个调用确实转给了内核和检查器。

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_server/kernel_gateway.hpp"

using wcs::core::CoreStateCopy;
using wcs::core::DeviceOnline;
using wcs::core::HandleResult;
using wcs::core::InvariantCheck;
using wcs::core::InvariantViolation;
using wcs::core::Orchestrator;
using wcs::core::OrderSubmitted;
using wcs::server::OrchestratorGateway;

namespace
{

/// 登记一台车和两个工作站。
void register_devices(Orchestrator & orchestrator)
{
  orchestrator.add_vehicle("robot1");
  orchestrator.add_station("station_1", {true, false});
  orchestrator.add_station("station_2", {false, true});
}

}  // namespace

TEST(KernelGateway, HandleAndCopy_GoToTheSameKernel)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  OrchestratorGateway gateway(orchestrator);

  const CoreStateCopy before = gateway.copy_state();
  const DeviceOnline event{"robot1"};
  const HandleResult result = gateway.handle(event);
  const CoreStateCopy after = gateway.copy_state();

  EXPECT_FALSE(before.vehicles.at("robot1").online);
  EXPECT_TRUE(after.vehicles.at("robot1").online);
  EXPECT_TRUE(orchestrator.resources().find_vehicle("robot1")->online);
  EXPECT_TRUE(gateway.check(before, event, result, after).empty());
}

TEST(KernelGateway, Check_DamagedAfterState_Reported)
{
  Orchestrator orchestrator;
  register_devices(orchestrator);
  OrchestratorGateway gateway(orchestrator);

  const CoreStateCopy before = gateway.copy_state();
  const OrderSubmitted event{"request-1", "station_1", "station_2", "cargo_1"};
  const HandleResult result = gateway.handle(event);
  CoreStateCopy after = gateway.copy_state();
  // 订单从内存中消失，变更集里却有它。
  after.orders.clear();

  const std::vector<InvariantViolation> violations =
    gateway.check(before, event, result, after);

  ASSERT_FALSE(violations.empty());
  bool has_changes_violation = false;
  for (const InvariantViolation & violation : violations) {
    has_changes_violation =
      has_changes_violation || violation.check == InvariantCheck::CHANGES_MATCH_MEMORY;
  }
  EXPECT_TRUE(has_changes_violation);
}
