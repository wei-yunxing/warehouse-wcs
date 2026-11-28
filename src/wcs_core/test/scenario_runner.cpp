// 场景执行的实现，执行顺序和核对规则见 scenario_runner.hpp。

#include "scenario_runner.hpp"

#include <cstddef>
#include <string>
#include <vector>

#include "orchestrator_test_support.hpp"
#include "scenario_compare.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace wcs_test
{

namespace
{

// 一次执行过程中的状态。
struct Run
{
  Orchestrator orchestrator;
  bool (* has_failure)() = nullptr;
  std::vector<std::string> record_reasons;  // 全部事件记录的原因，核对 covers 用
  std::vector<std::string> reply_reasons;   // 全部应答原因的名字，核对 covers 用
};

const char CHECKER_FAILED[] = "不变量检查器或程序错误已让测试失败（详见上面的失败信息），停在这里";

// 经检查入口处理一个事件，并收集核对 covers 需要的内容。
HandleResult process(Run & run, const Event & event)
{
  const HandleResult result = handle_and_check(run.orchestrator, event);
  for (const EventRecord & record : result.changes.events) {
    run.record_reasons.push_back(record.reason);
  }
  if (result.reply.has_value()) {
    run.reply_reasons.push_back(reply_reason_name(result.reply->reason));
  }
  return result;
}

// 登记失败的原因。场景只可能遇到前两种。
std::string registration_error_text(ResourceResult result)
{
  if (result == ResourceResult::INVALID_ARGUMENT) {
    return "编号为空或站点角色无效";
  }
  if (result == ResourceResult::DUPLICATE_DEVICE) {
    return "编号重复";
  }
  return "错误码 " + std::to_string(static_cast<int>(result));
}

// 登记设备并设置参数。configure 必须在第一个事件之前，登记设备不算事件。
// @return 成功返回空串，否则返回问题
std::string set_up(Run & run, const ScenarioInitial & initial)
{
  for (const ScenarioVehicle & vehicle : initial.vehicles) {
    const ResourceResult result = run.orchestrator.add_vehicle(vehicle.id);
    if (result != ResourceResult::OK) {
      return "登记车辆 \"" + vehicle.id + "\" 失败：" + registration_error_text(result);
    }
  }
  for (const ScenarioStation & station : initial.stations) {
    const ResourceResult result = run.orchestrator.add_station(station.id, station.role);
    if (result != ResourceResult::OK) {
      return "登记工作站 \"" + station.id + "\" 失败：" + registration_error_text(result);
    }
  }
  if (initial.params.has_value() && !run.orchestrator.configure(*initial.params)) {
    return "params 取值无效，内核拒绝（尝试次数至少为 1）";
  }
  return "";
}

// 处理一个初始化用的设备事件。此时还没有订单，不应产生命令和应答。
std::string process_initial_event(Run & run, const Event & event)
{
  const HandleResult result = process(run, event);
  if (run.has_failure()) {
    return describe_event(event) + "：" + CHECKER_FAILED;
  }
  if (!result.commands.empty() || result.reply.has_value()) {
    return describe_event(event) + "：初始化事件不应产生命令或应答";
  }
  return "";
}

std::string bring_device_up(Run & run, const std::string & id, bool online, bool ready)
{
  std::string problem;
  if (online) {
    problem = process_initial_event(run, DeviceOnline{id});
  }
  if (problem.empty() && ready) {
    problem = process_initial_event(run, DeviceReadyChanged{id, true});
  }
  return problem;
}

// 按文件顺序（先车辆后工作站）让设备上线、就绪。
std::string bring_devices_up(Run & run, const ScenarioInitial & initial)
{
  for (const ScenarioVehicle & vehicle : initial.vehicles) {
    const std::string problem = bring_device_up(run, vehicle.id, vehicle.online, vehicle.ready);
    if (!problem.empty()) {
      return problem;
    }
  }
  for (const ScenarioStation & station : initial.stations) {
    const std::string problem = bring_device_up(run, station.id, station.online, station.ready);
    if (!problem.empty()) {
      return problem;
    }
  }
  return "";
}

// 执行一步。
// @return 这一步的全部问题；为空表示通过
std::vector<std::string> run_step(Run & run, const ScenarioStep & step)
{
  const HandleResult result = process(run, step.event);
  if (run.has_failure()) {
    return {CHECKER_FAILED};
  }
  return compare_step(step, result, copy_core_state(run.orchestrator));
}

// covers 中的一个编号是否走到。
bool is_covered(const Run & run, const std::string & id)
{
  if (id[0] == 'T' || id[0] == 'E') {
    const std::string prefix = id + "：";
    for (const std::string & reason : run.record_reasons) {
      if (reason.compare(0, prefix.size(), prefix) == 0) {
        return true;
      }
    }
    return false;
  }
  if (id[0] == 'A') {
    const std::string prefix = id + "_";
    for (const std::string & reason : run.reply_reasons) {
      if (reason.compare(0, prefix.size(), prefix) == 0) {
        return true;
      }
    }
    return false;
  }
  return true;  // V、I 编号在运行结果中没有可靠的标记，不核对
}

}  // namespace

std::vector<std::string> run_scenario(
  const Scenario & scenario, const std::string & file_name, bool (* has_failure)())
{
  Run run;
  run.has_failure = has_failure;

  std::string problem = set_up(run, scenario.initial);
  if (problem.empty()) {
    problem = bring_devices_up(run, scenario.initial);
  }
  if (!problem.empty()) {
    return {file_name + "：initial：" + problem};
  }

  std::vector<std::string> problems;
  for (std::size_t i = 0; i < scenario.steps.size(); ++i) {
    const ScenarioStep & step = scenario.steps[i];
    const std::string title = file_name + "：第 " + std::to_string(i + 1) + " 步（第 " +
      std::to_string(step.line) + " 行）：";
    for (const std::string & difference : run_step(run, step)) {
      problems.push_back(title + difference);
    }
    if (!problems.empty()) {
      return problems;
    }
  }

  for (const std::string & difference :
    compare_final(scenario.final_state, copy_core_state(run.orchestrator)))
  {
    problems.push_back(file_name + "：expect_final：" + difference);
  }
  for (const std::string & id : scenario.covers) {
    if (!is_covered(run, id)) {
      problems.push_back(file_name + "：covers：声明了 " + id + "，但场景运行中没有走到");
    }
  }
  return problems;
}

}  // namespace wcs_test
