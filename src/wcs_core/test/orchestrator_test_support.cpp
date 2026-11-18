// Orchestrator 测试共用的辅助函数（任务 1.6）的实现，声明见 orchestrator_test_support.hpp。

#include "orchestrator_test_support.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <sstream>
#include <string>
#include <variant>

#include "wcs_core/enums.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/orchestrator.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace wcs_test
{

std::string describe_state(const Orchestrator & orchestrator)
{
  std::ostringstream text;
  for (const auto & [order_id, order] : orchestrator.orders()) {
    text << "order " << order_id << " state=" << static_cast<int>(order.state)
         << " cargo_location=" << static_cast<int>(order.cargo_location)
         << " amr=" << order.amr_id.value_or("-") << " op=" << order.active_op_id.value_or("-")
         << " round=" << order.current_round << " next_op_seq=" << order.next_op_seq
         << " generation=" << order.timer_generation << "\n";
  }
  for (const auto & [op_id, operation] : orchestrator.operations()) {
    text << "operation " << op_id << " status=" << static_cast<int>(operation.status)
         << " attempt=" << operation.attempt << "\n";
  }
  const ResourceManager & resources = orchestrator.resources();
  for (const auto & [amr_id, vehicle] : resources.vehicles()) {
    text << "vehicle " << amr_id << " state=" << static_cast<int>(vehicle.state)
         << " online=" << vehicle.online << " ready=" << vehicle.ready
         << " quarantine_op=" << vehicle.quarantine_op_id.value_or("-")
         << " owner=" << resources.owner_of_amr(amr_id).value_or("-") << "\n";
  }
  for (const auto & [station_id, station] : resources.stations()) {
    const auto role = orchestrator.find_station_role(station_id);
    text << "station " << station_id << " online=" << station.online << " ready=" << station.ready
         << " owner=" << resources.owner_of_station(station_id).value_or("-")
         << " can_load=" << (role.has_value() && role->can_load)
         << " can_unload=" << (role.has_value() && role->can_unload) << "\n";
  }
  return text.str();
}

OrderSubmitted make_submit(
  const std::string & client_request_id, const std::string & source_station,
  const std::string & dest_station, const std::string & cargo_id)
{
  OrderSubmitted event;
  event.client_request_id = client_request_id;
  event.source_station = source_station;
  event.dest_station = dest_station;
  event.cargo_id = cargo_id;
  return event;
}

std::string submit_accepted(Orchestrator & orchestrator, const OrderSubmitted & event)
{
  const HandleResult result = orchestrator.handle(event);
  EXPECT_TRUE(result.reply.has_value() && result.reply->accepted);
  if (!result.reply.has_value() || !result.reply->order_id.has_value()) {
    ADD_FAILURE() << "请求没有得到订单号";
    return "";
  }
  return *result.reply->order_id;
}

void bring_up(Orchestrator & orchestrator, const std::string & device_id)
{
  DeviceOnline online;
  online.device_id = device_id;
  orchestrator.handle(online);
  DeviceReadyChanged ready;
  ready.device_id = device_id;
  ready.ready = true;
  orchestrator.handle(ready);
}

void register_scheduling_devices(Orchestrator & orchestrator, bool add_robot)
{
  if (add_robot) {
    ASSERT_EQ(orchestrator.add_vehicle("robot1"), ResourceResult::OK);
  }
  ASSERT_EQ(orchestrator.add_station("STATION_A", StationRole{true, false}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_B", StationRole{false, true}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_C", StationRole{true, false}), ResourceResult::OK);
  ASSERT_EQ(orchestrator.add_station("STATION_D", StationRole{false, true}), ResourceResult::OK);
}

void bring_up_all(Orchestrator & orchestrator)
{
  for (const char * id : {"robot1", "STATION_A", "STATION_B", "STATION_C", "STATION_D"}) {
    bring_up(orchestrator, id);
  }
}

HandleResult send_online(Orchestrator & orchestrator, const std::string & device_id)
{
  DeviceOnline event;
  event.device_id = device_id;
  return orchestrator.handle(event);
}

HandleResult send_ready(Orchestrator & orchestrator, const std::string & device_id, bool ready)
{
  DeviceReadyChanged event;
  event.device_id = device_id;
  event.ready = ready;
  return orchestrator.handle(event);
}

const SendNav * only_send_nav(const HandleResult & result)
{
  if (result.commands.size() != 1) {
    return nullptr;
  }
  return std::get_if<SendNav>(&result.commands[0]);
}

}  // namespace wcs_test

namespace wcs
{
namespace core
{

Order & OrchestratorTestAccess::order(Orchestrator & orchestrator, const std::string & order_id)
{
  return orchestrator.orders_.at(order_id);  // 订单不存在时抛异常，测试随即失败
}

Operation & OrchestratorTestAccess::operation(
  Orchestrator & orchestrator,
  const std::string & op_id)
{
  return orchestrator.operations_.at(op_id);  // 操作不存在时抛异常，测试随即失败
}

void OrchestratorTestAccess::set_next_order_seq(Orchestrator & orchestrator, int next_order_seq)
{
  orchestrator.next_order_seq_ = next_order_seq;
}

ResourceManager & OrchestratorTestAccess::resources(Orchestrator & orchestrator)
{
  return orchestrator.resources_;
}

HandleResult OrchestratorTestAccess::make_internal_error_result(
  const std::string & trigger, const std::string & detail)
{
  return Orchestrator::make_internal_error_result(trigger, detail);
}

void OrchestratorTestAccess::finish_handle(Orchestrator & orchestrator, HandleResult & result)
{
  orchestrator.finish_handle(result);
}

}  // namespace core
}  // namespace wcs
