// 处理路径测试共用装配的实现。

#include "event_processor_bench.hpp"

#include <functional>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::CoreStateCopy;
using wcs::core::DeviceOnline;
using wcs::core::DeviceReadyChanged;
using wcs::core::Event;
using wcs::core::HandleResult;
using wcs::core::InvariantViolation;
using wcs::core::OrderSubmitted;
using wcs::server::GoalAccepted;
using wcs::server::ProcessingReport;
using wcs::server::RaiseShellAlarm;
using wcs::server::ShellAlarmKind;

const char ORDER_1[] = "ORD-000001";
const char ORDER_2[] = "ORD-000002";
const char NAV_1[] = "ORD-000001-01-NAV_SOURCE";
const char NAV_2[] = "ORD-000002-01-NAV_SOURCE";
const char LOAD_1[] = "ORD-000001-02-LOAD";
const char EXTRA_LOAD[] = "ORD-000002-77-LOAD";

FakeKernel::FakeKernel(wcs::core::Orchestrator & orchestrator, PortScript & script)
: change_result([](HandleResult &) {}),
  change_after([](CoreStateCopy &) {}),
  real_(orchestrator),
  script_(script)
{
}

CoreStateCopy FakeKernel::copy_state()
{
  if (!is_handled_) {
    script_.add_call("copy before");
    return real_.copy_state();
  }
  is_handled_ = false;
  script_.add_call("copy after");
  CoreStateCopy state = real_.copy_state();
  change_after(state);
  return state;
}

HandleResult FakeKernel::handle(const Event & event)
{
  script_.add_call("handle " + wcs::core::event_type_name(event));
  HandleResult result = real_.handle(event);
  change_result(result);
  is_handled_ = true;
  return result;
}

std::vector<InvariantViolation> FakeKernel::check(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after)
{
  script_.add_call("check");
  if (check_result.has_value()) {
    return check_result.value();
  }
  return real_.check(before, event, result, after);
}

Bench::Bench()
{
  script.devices = {"robot1", "robot2", "station_1", "station_2", "station_3", "station_4"};
  orchestrator.add_vehicle("robot1");
  orchestrator.add_vehicle("robot2");
  orchestrator.add_station("station_1", {true, false});
  orchestrator.add_station("station_2", {false, true});
  orchestrator.add_station("station_3", {true, false});
  orchestrator.add_station("station_4", {false, true});
}

void bring_up(Bench & bench)
{
  for (const std::string & device_id : bench.script.devices) {
    bench.processor.handle_fact(DeviceOnline{device_id});
    bench.processor.handle_fact(DeviceReadyChanged{device_id, true});
  }
  bench.script.calls.clear();
}

ProcessingReport submit(Bench & bench, int number)
{
  if (number == 1) {
    return bench.processor.handle_request(
      OrderSubmitted{"request-1", "station_1", "station_2", "cargo_1"});
  }
  return bench.processor.handle_request(
    OrderSubmitted{"request-2", "station_3", "station_4", "cargo_2"});
}

void start_order(Bench & bench)
{
  bring_up(bench);
  submit(bench, 1);
  bench.script.calls.clear();
}

void accept_order(Bench & bench)
{
  start_order(bench);
  bench.processor.handle_fact(GoalAccepted{NAV_1});
}

void replace_batch(Bench & bench, const std::vector<wcs::core::Command> & commands)
{
  wcs::core::Operation load;
  load.op_id = EXTRA_LOAD;
  load.order_id = ORDER_2;
  load.device_id = "station_3";
  load.op_type = wcs::core::OpType::LOAD;
  bench.kernel.change_result = [commands, load](HandleResult & result) {
      result.commands = commands;
      result.changes.operations[EXTRA_LOAD] = load;
    };
  bench.kernel.change_after = [load](CoreStateCopy & state) {
      state.operations[EXTRA_LOAD] = load;
    };
  bench.kernel.check_result = std::vector<InvariantViolation>{};
}

void on_line(Bench & bench, const std::string & line, const std::function<void()> & action)
{
  bench.script.on_call = [line, action](const std::string & called) {
      if (called == line) {
        action();
      }
    };
}

void stop_system(Bench & bench)
{
  bench.kernel.change_result = [](HandleResult & result) {result.program_error = true;};
  bench.processor.handle_fact(DeviceOnline{"robot2"});
  bench.kernel.change_result = [](HandleResult &) {};
  bench.script.calls.clear();
}

std::size_t handle_count(const Bench & bench)
{
  std::size_t count = 0;
  for (const std::string & line : bench.script.calls) {
    if (line.rfind("handle ", 0) == 0) {
      ++count;
    }
  }
  return count;
}

Lines port_calls(const Bench & bench)
{
  Lines lines;
  for (const std::string & line : bench.script.calls) {
    const bool is_kernel_call =
      line == "copy before" || line == "copy after" || line == "check" ||
      line.rfind("handle ", 0) == 0;
    if (!is_kernel_call) {
      lines.push_back(line);
    }
  }
  return lines;
}

Lines alarm_lines(const ProcessingReport & report)
{
  Lines lines;
  for (const RaiseShellAlarm & alarm : report.shell_alarms) {
    std::string kind;
    switch (alarm.kind) {
      case ShellAlarmKind::GOAL_RESPONSE_PENDING:
        kind = "pending ";
        break;
      case ShellAlarmKind::STATION_RESULT_CONTRACT:
        kind = "contract ";
        break;
      case ShellAlarmKind::SYSTEM_STOPPED:
        kind = "stopped ";
        break;
    }
    lines.push_back(kind + alarm.op_id);
  }
  return lines;
}

wcs::server::OperationRecord record_of(const Bench & bench, const std::string & op_id)
{
  return bench.records.find(op_id).value();
}

wcs::core::OrderState order_state(const Bench & bench, const std::string & order_id)
{
  return bench.orchestrator.find_order(order_id).value().state;
}
