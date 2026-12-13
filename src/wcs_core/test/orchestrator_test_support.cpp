// Orchestrator 测试共用的辅助函数的实现，声明见 orchestrator_test_support.hpp。

#include "orchestrator_test_support.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/orchestrator.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace wcs_test
{

namespace
{

// 字符串加双引号并转义反斜杠、双引号和换行：内容里即使有引号、空格或 "null"，
// 也不会和字段分隔、“无值”混淆。
std::string quote(const std::string & value)
{
  std::string quoted = "\"";
  for (const char c : value) {
    if (c == '\\') {
      quoted += "\\\\";
    } else if (c == '"') {
      quoted += "\\\"";
    } else if (c == '\n') {
      quoted += "\\n";
    } else {
      quoted += c;
    }
  }
  quoted += "\"";
  return quoted;
}

// 有值时是带引号的字符串，无值时是不带引号的 null，所以无值与字符串 "null"、"-" 都不同。
std::string quote_optional(const std::optional<std::string> & value)
{
  return value.has_value() ? quote(*value) : "null";
}

// 终结结果按整数输出；无值时是 null。
std::string terminal_result_text(const std::optional<TerminalResult> & value)
{
  return value.has_value() ? std::to_string(static_cast<int>(*value)) : "null";
}

// 见 checked_handle_count。
std::size_t check_count = 0;

// 计数和检查放在同一个函数里：没有运行检查的调用不会被计数。
std::vector<InvariantViolation> check_and_count(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after)
{
  ++check_count;
  return check_after_handle(before, event, result, after);
}

}  // namespace

bool is_handle_check_passed(
  const HandleResult & result, const std::vector<InvariantViolation> & violations)
{
  return !result.program_error && violations.empty();
}

void expect_handle_check_passed(
  const std::string & event_text, const HandleResult & result,
  const std::vector<InvariantViolation> & violations)
{
  if (is_handle_check_passed(result, violations)) {
    return;
  }
  // 全部问题拼成一条失败信息：一次 handle 至多一条失败，测试入口本身时也好断言。
  std::ostringstream message;
  message << "handle 未通过检查（事件：" << event_text << "）";
  if (result.program_error) {
    message << "\n- program_error 为 true：不在豁免范围内的程序自身错误（Q26 的 M1 过渡做法）";
  }
  for (const InvariantViolation & violation : violations) {
    message << "\n- " << describe_violation(violation);
  }
  ADD_FAILURE() << message.str();
}

CheckedHandle handle_with_check(Orchestrator & orchestrator, const Event & event)
{
  CheckedHandle handled;
  handled.before = copy_core_state(orchestrator);
  handled.result = orchestrator.handle(event);
  handled.after = copy_core_state(orchestrator);
  const std::vector<InvariantViolation> violations =
    check_and_count(handled.before, event, handled.result, handled.after);
  expect_handle_check_passed(describe_event(event), handled.result, violations);
  handled.has_passed = is_handle_check_passed(handled.result, violations);
  return handled;
}

std::size_t checked_handle_count()
{
  return check_count;
}

HandleResult handle_and_check(Orchestrator & orchestrator, const Event & event)
{
  return handle_with_check(orchestrator, event).result;
}

HandleResult handle_exempt_after_fault_injection(Orchestrator & orchestrator, const Event & event)
{
  HandleResult result = orchestrator.handle(event);
  EXPECT_TRUE(result.program_error)
    << "豁免入口只用于故障注入后应当发现程序错误的那一次 handle（事件："
    << describe_event(event) << "）";
  return result;
}

std::string describe_state(const Orchestrator & orchestrator)
{
  std::ostringstream text;
  const CoreParams & params = orchestrator.params();
  text << "params nav_max_attempts=" << params.nav_max_attempts
       << " nav_backoff_sec=" << params.nav_backoff_sec
       << " station_max_attempts=" << params.station_max_attempts
       << " station_backoff_sec=" << params.station_backoff_sec
       << " cancel_timeout_sec=" << params.cancel_timeout_sec << "\n";
  text << "next_order_seq=" << orchestrator.next_order_seq() << "\n";
  for (const auto & [order_id, order] : orchestrator.orders()) {
    text << "order key=" << quote(order_id) << " order_id=" << quote(order.order_id)
         << " client_request_id=" << quote(order.client_request_id)
         << " source=" << quote(order.source_station) << " dest=" << quote(order.dest_station)
         << " cargo_id=" << quote(order.cargo_id) << " state=" << static_cast<int>(order.state)
         << " cargo_location=" << static_cast<int>(order.cargo_location)
         << " amr_id=" << quote_optional(order.amr_id)
         << " active_op_id=" << quote_optional(order.active_op_id)
         << " round=" << order.current_round << " next_op_seq=" << order.next_op_seq
         << " generation=" << order.timer_generation
         << " last_error=" << quote_optional(order.last_error) << "\n";
  }
  for (const auto & [op_id, operation] : orchestrator.operations()) {
    text << "operation key=" << quote(op_id) << " op_id=" << quote(operation.op_id)
         << " order_id=" << quote(operation.order_id)
         << " device_id=" << quote(operation.device_id)
         << " op_type=" << static_cast<int>(operation.op_type) << " round=" << operation.round
         << " attempt=" << operation.attempt << " status=" << static_cast<int>(operation.status)
         << " terminal_result=" << terminal_result_text(operation.terminal_result) << "\n";
  }
  const ResourceManager & resources = orchestrator.resources();
  for (const auto & [amr_id, vehicle] : resources.vehicles()) {
    text << "vehicle key=" << quote(amr_id) << " amr_id=" << quote(vehicle.amr_id)
         << " state=" << static_cast<int>(vehicle.state) << " online=" << vehicle.online
         << " ready=" << vehicle.ready
         << " quarantine_op_id=" << quote_optional(vehicle.quarantine_op_id)
         << " owner=" << quote_optional(resources.owner_of_amr(amr_id)) << "\n";
  }
  for (const auto & [station_id, station] : resources.stations()) {
    const auto role = orchestrator.find_station_role(station_id);
    text << "station key=" << quote(station_id) << " station_id=" << quote(station.station_id)
         << " online=" << station.online << " ready=" << station.ready
         << " owner=" << quote_optional(resources.owner_of_station(station_id)) << " role=";
    if (role.has_value()) {
      text << "{can_load=" << role->can_load << " can_unload=" << role->can_unload << "}";
    } else {
      text << "null";
    }
    text << "\n";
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
  const HandleResult result = handle_and_check(orchestrator, event);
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
  handle_and_check(orchestrator, online);
  DeviceReadyChanged ready;
  ready.device_id = device_id;
  ready.ready = true;
  handle_and_check(orchestrator, ready);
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
  return handle_and_check(orchestrator, event);
}

DeviceReadyChanged make_ready(const std::string & device_id, bool ready)
{
  DeviceReadyChanged event;
  event.device_id = device_id;
  event.ready = ready;
  return event;
}

HandleResult send_ready(Orchestrator & orchestrator, const std::string & device_id, bool ready)
{
  return handle_and_check(orchestrator, make_ready(device_id, ready));
}

const SendNav * only_send_nav(const HandleResult & result)
{
  if (result.commands.size() != 1) {
    return nullptr;
  }
  return std::get_if<SendNav>(&result.commands[0]);
}

::testing::AssertionResult last_error_written(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & order_id,
  const std::string & expected)
{
  // 不在第一处不符时返回：把全部不符一次列出，排查时不用反复重跑。
  std::ostringstream problems;
  const std::optional<std::string> expected_value = expected;

  const std::optional<Order> in_memory = orchestrator.find_order(order_id);
  if (!in_memory.has_value()) {
    problems << "\n内存中没有订单 " << order_id;
  } else if (in_memory->last_error != expected_value) {
    problems << "\n内存中订单的 last_error 不符：实际 " << quote_optional(in_memory->last_error) <<
      "，期望 " << quote(expected);
  }

  const auto changed = result.changes.orders.find(order_id);
  if (changed == result.changes.orders.end()) {
    problems << "\nchanges.orders 中没有订单 " << order_id;
  } else if (changed->second.last_error != expected_value) {
    problems << "\nchanges.orders 中订单的 last_error 不符：实际 " <<
      quote_optional(changed->second.last_error) << "，期望 " << quote(expected);
  }

  // 只看本订单的记录：同一次处理中可能还有调度给别的订单产生的记录，不能取 back()。
  std::vector<const EventRecord *> records;
  for (const EventRecord & record : result.changes.events) {
    if (record.order_id == order_id) {
      records.push_back(&record);
    }
  }
  if (records.size() != 1) {
    problems << "\n订单 " << order_id << " 的事件记录应恰好 1 条，实际 " << records.size() << " 条";
  } else if (records.front()->reason != expected) {
    problems << "\n事件记录的 reason 不符：实际 " << quote(records.front()->reason) <<
      "，期望 " << quote(expected);
  }

  const std::string text = problems.str();
  if (text.empty()) {
    return ::testing::AssertionSuccess();
  }
  return ::testing::AssertionFailure() << "订单 " << order_id << " 的最近错误写入不符：" << text;
}

::testing::AssertionResult last_error_kept(
  const Orchestrator & orchestrator, const HandleResult & result, const std::string & order_id,
  const std::optional<std::string> & old_value)
{
  std::ostringstream problems;

  const std::optional<Order> in_memory = orchestrator.find_order(order_id);
  if (!in_memory.has_value()) {
    problems << "\n内存中没有订单 " << order_id;
  } else if (in_memory->last_error != old_value) {
    problems << "\n内存中订单的 last_error 不符：实际 " << quote_optional(in_memory->last_error) <<
      "，期望 " << quote_optional(old_value);
  }

  // 订单因别的字段变化进入变更集时（例如 T05），那里的 last_error 同样必须是旧值。
  const auto changed = result.changes.orders.find(order_id);
  if (changed != result.changes.orders.end() && changed->second.last_error != old_value) {
    problems << "\nchanges.orders 中订单的 last_error 不符：实际 " <<
      quote_optional(changed->second.last_error) << "，期望 " << quote_optional(old_value);
  }

  const std::string text = problems.str();
  if (text.empty()) {
    return ::testing::AssertionSuccess();
  }
  return ::testing::AssertionFailure() << "订单 " << order_id << " 的最近错误应保持原值：" << text;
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

void OrchestratorTestAccess::set_amr_owner(
  Orchestrator & orchestrator, const std::string & amr_id, const std::string & order_id)
{
  orchestrator.resources_.amr_owners_.insert_or_assign(amr_id, order_id);
}

void OrchestratorTestAccess::set_station_owner(
  Orchestrator & orchestrator, const std::string & station_id, const std::string & order_id)
{
  orchestrator.resources_.station_owners_.insert_or_assign(station_id, order_id);
}

void OrchestratorTestAccess::set_vehicle_quarantine_op_id(
  Orchestrator & orchestrator, const std::string & amr_id, std::optional<std::string> op_id)
{
  orchestrator.resources_.vehicles_.at(amr_id).quarantine_op_id = std::move(op_id);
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
