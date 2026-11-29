// 场景回放（07 第 1 节 L2、第 3 节）：场景清单、场景目录的核对、逐个场景回放，
// 以及执行器自身的测试。新增场景时把文件名（不含 .yaml）加进 SCENARIO_NAMES。

#include <gtest/gtest.h>
#include <gtest/gtest-spi.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "orchestrator_test_support.hpp"
#include "scenario_model.hpp"
#include "scenario_parser.hpp"
#include "scenario_runner.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/orchestrator.hpp"

using wcs::core::Event;
using wcs::core::EventRecord;
using wcs::core::Orchestrator;
using wcs::core::OrchestratorTestAccess;
using wcs::core::OrderState;
using wcs_test::CheckedHandle;
using wcs_test::LoggedKind;
using wcs_test::Scenario;

namespace
{

// 要回放的场景。用显式清单而不是只扫描目录：目录为空或路径错了时不会变成“0 个场景全部通过”。
const std::vector<std::string> SCENARIO_NAMES = {
  "cancel_during_nav",
  "cancel_timeout_released_by_nav_result",
  "cancel_timeout_released_by_operator",
  "cancel_while_waiting_for_retry",
  "duplicate_result_and_stale_timer",
  "load_fault_resolved_back_to_source",
  "load_fault_resolved_with_abort",
  "load_rejected_and_failed_until_exhausted",
  "load_rejected_then_succeeds",
  "nav_dest_failed_until_exhausted",
  "nav_source_failed_until_exhausted",
  "resubmit_and_cancel_before_load",
  "strict_fifo_two_orders",
  "unload_fault_resolved_at_dest",
  "unload_rejected_until_exhausted_then_resolved_on_amr"};

// 清单中场景数的下限：清单被误删时，剩下的场景全部通过也要算失败。
const std::size_t MIN_SCENARIO_COUNT = 8;

bool is_scenario_file_name(const std::string & file_name)
{
  const std::string extension = ".yaml";
  if (file_name.size() <= extension.size() ||
    file_name.compare(file_name.size() - extension.size(), extension.size(), extension) != 0)
  {
    return false;
  }
  const std::string stem = file_name.substr(0, file_name.size() - extension.size());
  return stem.find_first_not_of("abcdefghijklmnopqrstuvwxyz_") == std::string::npos;
}

// 核对清单和目录中的文件名。
// @param listed 清单中的场景名（不含 .yaml）
// @param found  目录中的全部文件名
// @return 全部问题；为空表示两者完全一致
std::vector<std::string> check_scenario_files(
  const std::vector<std::string> & listed, const std::vector<std::string> & found)
{
  std::vector<std::string> problems;
  if (listed.empty()) {
    problems.push_back("场景清单为空");
  }
  std::set<std::string> expected;
  for (const std::string & name : listed) {
    if (!expected.insert(name + ".yaml").second) {
      problems.push_back("清单中重复：" + name);
    }
  }
  for (const std::string & file_name : found) {
    if (!is_scenario_file_name(file_name)) {
      problems.push_back("目录中的文件名应当是“小写下划线.yaml”：" + file_name);
    } else if (expected.count(file_name) == 0) {
      problems.push_back("目录中的文件不在清单里：" + file_name);
    }
  }
  for (const std::string & file_name : expected) {
    if (std::find(found.begin(), found.end(), file_name) == found.end()) {
      problems.push_back("清单中的场景在目录中找不到：" + file_name);
    }
  }
  return problems;
}

std::string joined(const std::vector<std::string> & lines)
{
  std::string text;
  for (const std::string & line : lines) {
    text += "\n  " + line;
  }
  return text;
}

// ---------- 执行器测试用的场景 ----------

// 两台设备、一个提交步骤和一个查不到操作的结果步骤。三处占位由参数填入。
std::string runner_scenario(
  const std::string & covers, const std::string & first_state, const std::string & second_state)
{
  return
    "name: n\n"
    "covers: " + covers + "\n"
    "initial:\n"
    "  amrs: [{id: robot1}]\n"
    "  stations: [{id: A, role: LOAD}, {id: B, role: UNLOAD}]\n"
    "steps:\n"
    "  - event: OrderSubmitted\n"
    "    args: {client_request_id: r, source_station: A, dest_station: B, cargo_id: c}\n"
    "    expect_reply: {accepted: true, reason: NONE, order_id: ORD-000001}\n"
    "    expect_state: {ORD-000001: " + first_state + "}\n"
    "    expect_commands:\n"
    "      - {type: SendNav, op_id: ORD-000001-01-NAV_SOURCE, amr_id: robot1, target: A}\n"
    "  - event: NavFinished\n"
    "    args: {op_id: unknown, result: SUCCEEDED}\n"
    "    expect_state: {ORD-000001: " + second_state + "}\n"
    "    expect_commands: []\n"
    "    expect_logged: 过期\n"
    "expect_final:\n"
    "  orders: {ORD-000001: {state: TO_SOURCE, cargo_location: SOURCE}}\n"
    "  vehicles: {robot1: ASSIGNED}\n"
    "  held: {robot1: ORD-000001, A: ORD-000001, B: ORD-000001}\n";
}

// 一个提交被 A1 拒绝的单步场景，initial 的内容由参数给出。
std::string rejected_submit_scenario(const std::string & initial)
{
  return
    "name: n\n"
    "covers: [A1]\n"
    "initial: " + initial + "\n"
    "steps:\n"
    "  - event: OrderSubmitted\n"
    "    args: {client_request_id: r, source_station: A, dest_station: B, cargo_id: c}\n"
    "    expect_reply: {accepted: false, reason: A1_SOURCE_NOT_CONFIGURED}\n"
    "    expect_state: {}\n"
    "    expect_commands: []\n"
    "expect_final: {orders: {}, vehicles: {}, held: {}}\n";
}

// 车辆起初未就绪，订单只能排队；就绪后分配，导航一次失败即用尽（nav_max_attempts: 1）。
const char NOT_READY_SCENARIO[] =
  "name: n\n"
  "covers: [T01, T03, T07]\n"
  "initial:\n"
  "  amrs: [{id: robot1, ready: false}]\n"
  "  stations: [{id: A, role: LOAD}, {id: B, role: UNLOAD}]\n"
  "  params: {nav_max_attempts: 1}\n"
  "steps:\n"
  "  - event: OrderSubmitted\n"
  "    args: {client_request_id: r, source_station: A, dest_station: B, cargo_id: c}\n"
  "    expect_reply: {accepted: true, reason: NONE, order_id: ORD-000001}\n"
  "    expect_state: {ORD-000001: QUEUED}\n"
  "    expect_commands: []\n"
  "  - event: DeviceReadyChanged\n"
  "    args: {device_id: robot1, ready: true}\n"
  "    expect_state: {ORD-000001: TO_SOURCE}\n"
  "    expect_commands:\n"
  "      - {type: SendNav, op_id: ORD-000001-01-NAV_SOURCE, amr_id: robot1, target: A}\n"
  "  - event: NavFinished\n"
  "    args: {op_id: ORD-000001-01-NAV_SOURCE, result: FAILED}\n"
  "    expect_state: {ORD-000001: FAILED}\n"
  "    expect_commands: []\n"
  "expect_final:\n"
  "  orders: {ORD-000001: {state: FAILED, cargo_location: SOURCE}}\n"
  "  vehicles: {robot1: AVAILABLE}\n"
  "  held: {}\n";

Scenario scenario_or_fail(const std::string & text)
{
  Scenario scenario;
  std::string error;
  EXPECT_TRUE(wcs_test::parse_scenario_text(text, "sample.yaml", scenario, error)) << error;
  return scenario;
}

std::vector<std::string> run_text(const std::string & text)
{
  return wcs_test::run_scenario(scenario_or_fail(text), "sample.yaml");
}

// 经真实的检查入口处理事件，但在第 number 个事件（从 1 起，初始化事件也算）之前先改坏内核状态。
wcs_test::CheckedHandler damage_before(
  int number, const std::function<void(Orchestrator &)> & damage)
{
  int count = 0;
  return [number, damage, count](Orchestrator & orchestrator, const Event & event) mutable {
           ++count;
           if (count == number) {
             damage(orchestrator);
           }
           return wcs_test::handle_with_check(orchestrator, event);
         };
}

// 持有者表中出现没有登记的车，检查器报 I1。
void add_unregistered_owner(Orchestrator & orchestrator)
{
  OrchestratorTestAccess::set_amr_owner(orchestrator, "robot9", "ORD-999999");
}

// 操作指向不存在的订单：它的结果到达时内核报程序自身错误（Q26），但没有不变量违反，
// 所以只有 program_error 能让检查不通过。
void damage_operation_order(Orchestrator & orchestrator)
{
  OrchestratorTestAccess::operation(orchestrator, "ORD-000001-01-NAV_SOURCE").order_id = "missing";
}

// 读取正式场景，供测试在回放中改动某一步的结果。
Scenario formal_scenario_or_fail(const std::string & name)
{
  Scenario scenario;
  std::string error;
  EXPECT_TRUE(
    wcs_test::load_scenario_file(
      std::string(WCS_SCENARIO_DIR) + "/" + name + ".yaml", scenario, error)) << error;
  return scenario;
}

// 回放两个正式场景之一：都是一台车、两个站，初始化事件 6 个，所以第 step 步是第 6 + step 个事件。
// 第 step 步换成 handle_step 处理，其余事件照常经检查入口。
std::vector<std::string> run_with_step_replaced(
  const Scenario & scenario, int step, const wcs_test::CheckedHandler & handle_step)
{
  int count = 0;
  return wcs_test::run_scenario(
    scenario, "sample.yaml",
    [step, handle_step, count](Orchestrator & orchestrator, const Event & event) mutable {
      ++count;
      if (count == 6 + step) {
        return handle_step(orchestrator, event);
      }
      return wcs_test::handle_with_check(orchestrator, event);
    });
}

// 第 step 步照常处理并通过检查，再改动交给比对函数的结果：模拟内核给出了错误的输出。
// 改动在检查之后，所以只验证比对函数能不能发现。
std::vector<std::string> run_with_result_changed(
  const Scenario & scenario, int step, const std::function<void(CheckedHandle &)> & change)
{
  return run_with_step_replaced(
    scenario, step, [change](Orchestrator & orchestrator, const Event & event) {
      CheckedHandle handled = wcs_test::handle_with_check(orchestrator, event);
      change(handled);
      return handled;
    });
}

// 默认路径下回放一个场景，检查入口运行了多少次检查。
std::size_t checks_when_running(const std::string & text)
{
  const std::size_t count_before = wcs_test::checked_handle_count();
  const std::vector<std::string> problems = run_text(text);
  EXPECT_TRUE(problems.empty()) << joined(problems);
  return wcs_test::checked_handle_count() - count_before;
}

void expect_one_problem(const std::vector<std::string> & problems, const std::string & part)
{
  ASSERT_EQ(problems.size(), 1u) << joined(problems);
  EXPECT_NE(problems[0].find(part), std::string::npos) << problems[0];
}

}  // namespace

// ---------- 场景回放 ----------

class ScenarioReplay : public ::testing::TestWithParam<std::string>
{
};

TEST_P(ScenarioReplay, Replay)
{
  const std::string file_name = GetParam() + ".yaml";
  Scenario scenario;
  std::string error;
  // WCS_SCENARIO_DIR 由 CMake 传入（09 第 2.5 节）
  ASSERT_TRUE(
    wcs_test::load_scenario_file(
      std::string(WCS_SCENARIO_DIR) + "/" + file_name, scenario, error)) << error;
  for (const std::string & problem : wcs_test::run_scenario(scenario, file_name)) {
    ADD_FAILURE() << problem;
  }
}

INSTANTIATE_TEST_SUITE_P(
  Scenarios, ScenarioReplay, ::testing::ValuesIn(SCENARIO_NAMES),
  [](const ::testing::TestParamInfo<std::string> & info) {return info.param;});

// ---------- 场景清单与目录 ----------

TEST(ScenarioFiles, DirectoryMatchesList)
{
  const std::filesystem::path directory(WCS_SCENARIO_DIR);
  ASSERT_TRUE(std::filesystem::is_directory(directory)) << "找不到场景目录";
  std::vector<std::string> found;
  for (const auto & entry : std::filesystem::directory_iterator(directory)) {
    found.push_back(entry.path().filename().string());
  }
  const std::vector<std::string> problems = check_scenario_files(SCENARIO_NAMES, found);
  EXPECT_TRUE(problems.empty()) << joined(problems);
}

TEST(ScenarioFiles, ListHasEnoughScenarios)
{
  EXPECT_GE(SCENARIO_NAMES.size(), MIN_SCENARIO_COUNT);
}

TEST(ScenarioFiles, ListCheck_Mismatch_Reported)
{
  EXPECT_TRUE(check_scenario_files({"a_b", "c"}, {"c.yaml", "a_b.yaml"}).empty());
  const std::vector<std::string> empty = check_scenario_files({}, {});
  expect_one_problem(empty, "场景清单为空");
  expect_one_problem(check_scenario_files({"a"}, {}), "找不到：a.yaml");
  expect_one_problem(check_scenario_files({"a"}, {"a.yaml", "b.yaml"}), "不在清单里：b.yaml");
  expect_one_problem(check_scenario_files({"a", "a"}, {"a.yaml"}), "清单中重复：a");
  for (const std::string bad : {"b.yml", "B.yaml", "b-c.yaml", "b2.yaml", ".yaml", "notes.txt"}) {
    expect_one_problem(
      check_scenario_files({"a"}, {"a.yaml", bad}), "小写下划线.yaml”：" + bad);
  }
}

// ---------- 执行器 ----------

TEST(ScenarioRunner, MatchingScenario_NoProblem)
{
  const std::vector<std::string> problems =
    run_text(runner_scenario("[T01, T03, E1, V01, I1]", "TO_SOURCE", "TO_SOURCE"));
  EXPECT_TRUE(problems.empty()) << joined(problems);
}

TEST(ScenarioRunner, StopsAtFirstStepWithDifference)
{
  // 两步的期望都写错，只报第一步
  const std::vector<std::string> problems =
    run_text(runner_scenario("[T01]", "LOADING", "LOADING"));
  expect_one_problem(problems, "sample.yaml：第 1 步（第 7 行）：订单状态 ORD-000001");
  expect_one_problem(
    run_text(runner_scenario("[T01]", "TO_SOURCE", "LOADING")),
    "sample.yaml：第 2 步（第 13 行）：订单状态 ORD-000001");
}

TEST(ScenarioRunner, EveryEvent_PassesCheckEntry)
{
  // 三台设备各上线、就绪一次，再加两步
  EXPECT_EQ(checks_when_running(runner_scenario("[T01]", "TO_SOURCE", "TO_SOURCE")), 8u);
  // 车辆未就绪，少一个初始化事件；三步
  EXPECT_EQ(checks_when_running(NOT_READY_SCENARIO), 8u);
  // 没有设备，或设备离线：没有初始化事件，只有一步
  EXPECT_EQ(checks_when_running(rejected_submit_scenario("{amrs: [], stations: []}")), 1u);
  EXPECT_EQ(
    checks_when_running(
      rejected_submit_scenario(
        "{amrs: [], stations: [{id: s, role: LOAD, online: false, ready: false}]}")), 1u);
}

TEST(ScenarioRunner, RealViolation_StopsAtThatPoint)
{
  const Scenario scenario = scenario_or_fail(runner_scenario("[T01]", "TO_SOURCE", "TO_SOURCE"));
  std::vector<std::string> problems;
  // 第 1–6 个是初始化事件，第 7、8 个是两个步骤
  EXPECT_NONFATAL_FAILURE(
    problems = wcs_test::run_scenario(
      scenario, "sample.yaml", damage_before(1, &add_unregistered_owner)),
    "[I1] 车辆 robot9");
  expect_one_problem(
    problems, "sample.yaml：initial：DeviceOnline device_id=\"robot1\"：不变量检查器或程序错误");
  EXPECT_NONFATAL_FAILURE(
    problems = wcs_test::run_scenario(
      scenario, "sample.yaml", damage_before(7, &add_unregistered_owner)),
    "[I1] 车辆 robot9");
  expect_one_problem(
    problems, "sample.yaml：第 1 步（第 7 行）：不变量检查器或程序错误已让测试失败");
  EXPECT_NONFATAL_FAILURE(
    problems = wcs_test::run_scenario(
      scenario, "sample.yaml", damage_before(8, &add_unregistered_owner)),
    "[I1] 车辆 robot9");
  expect_one_problem(
    problems, "sample.yaml：第 2 步（第 13 行）：不变量检查器或程序错误已让测试失败");
}

TEST(ScenarioRunner, RealProgramError_StopsAtThatPoint)
{
  // 五个初始化事件之后是三步，第 8 个事件是导航结果
  const Scenario scenario = scenario_or_fail(NOT_READY_SCENARIO);
  std::vector<std::string> problems;
  EXPECT_NONFATAL_FAILURE(
    problems = wcs_test::run_scenario(
      scenario, "sample.yaml", damage_before(8, &damage_operation_order)),
    "program_error 为 true");
  expect_one_problem(
    problems, "sample.yaml：第 3 步（第 18 行）：不变量检查器或程序错误已让测试失败");
}

TEST(ScenarioRunner, EmptyHandler_Reported)
{
  const Scenario scenario = scenario_or_fail(NOT_READY_SCENARIO);
  expect_one_problem(
    wcs_test::run_scenario(scenario, "sample.yaml", wcs_test::CheckedHandler()),
    "sample.yaml：没有给出处理事件的函数");
}

TEST(ScenarioRunner, DuplicateOrEmptyDeviceId_Reported)
{
  const auto problems = [](const std::string & initial) {
      return run_text(rejected_submit_scenario(initial));
    };
  expect_one_problem(
    problems("{amrs: [{id: r}, {id: r}], stations: []}"), "登记车辆 \"r\" 失败：编号重复");
  expect_one_problem(
    problems("{amrs: [{id: r}], stations: [{id: r, role: LOAD}]}"),
    "登记工作站 \"r\" 失败：编号重复");
  expect_one_problem(
    problems("{amrs: [], stations: [{id: s, role: LOAD}, {id: s, role: UNLOAD}]}"),
    "登记工作站 \"s\" 失败：编号重复");
  expect_one_problem(
    problems("{amrs: [{id: \"\"}], stations: []}"), "登记车辆 \"\" 失败：编号为空");
  expect_one_problem(
    problems("{amrs: [], stations: [{id: \"\", role: LOAD}]}"),
    "登记工作站 \"\" 失败：编号为空");
}

TEST(ScenarioRunner, ParamsRejectedByKernel_Reported)
{
  expect_one_problem(
    run_text(
      rejected_submit_scenario("{amrs: [], stations: [], params: {nav_max_attempts: 0}}")),
    "sample.yaml：initial：params 取值无效");
}

TEST(ScenarioRunner, ParamsApplied_AndDevicesLeftNotReady)
{
  const std::vector<std::string> problems = run_text(NOT_READY_SCENARIO);
  EXPECT_TRUE(problems.empty()) << joined(problems);
}

TEST(ScenarioRunner, FinalStateDifference_Reported)
{
  std::string text = runner_scenario("[T01]", "TO_SOURCE", "TO_SOURCE");
  const std::string from = "vehicles: {robot1: ASSIGNED}";
  text.replace(text.find(from), from.size(), "vehicles: {robot1: AVAILABLE}");
  expect_one_problem(run_text(text), "sample.yaml：expect_final：最终车辆状态 robot1");
}

TEST(ScenarioRunner, DeclaredButNotReachedNumbers_Reported)
{
  // T04、E2 走不到；A4 没有对应的应答；V、I 编号不核对
  const std::vector<std::string> problems = run_text(
    runner_scenario("[T01, T04, E1, E2, A4, V03, I9]", "TO_SOURCE", "TO_SOURCE"));
  ASSERT_EQ(problems.size(), 3u) << joined(problems);
  EXPECT_EQ(problems[0], "sample.yaml：covers：声明了 T04，但场景运行中没有走到");
  EXPECT_EQ(problems[1], "sample.yaml：covers：声明了 E2，但场景运行中没有走到");
  EXPECT_EQ(problems[2], "sample.yaml：covers：声明了 A4，但场景运行中没有走到");
  // A1 由应答原因的名字核对
  const std::vector<std::string> reached =
    run_text(rejected_submit_scenario("{amrs: [], stations: []}"));
  EXPECT_TRUE(reached.empty()) << joined(reached);
}

TEST(ScenarioRunner, Covers_EmptyOrUnknownPrefix_NotCovered)
{
  // 解析器不会给出这样的编号，这里直接改解析后的场景
  for (const std::string id : {"", "X1", "Q24", "t01", "1"}) {
    Scenario scenario = scenario_or_fail(runner_scenario("[T01]", "TO_SOURCE", "TO_SOURCE"));
    scenario.covers = {id};
    expect_one_problem(
      wcs_test::run_scenario(scenario, "sample.yaml"),
      "sample.yaml：covers：声明了 " + id + "，但场景运行中没有走到");
  }
}

TEST(ScenarioRunner, Covers_InitialEventsNotCounted)
{
  // 初始化时设备上线、就绪都是 E6，但步骤中没有设备状态事件
  expect_one_problem(
    run_text(runner_scenario("[T01, E6]", "TO_SOURCE", "TO_SOURCE")),
    "sample.yaml：covers：声明了 E6，但场景运行中没有走到");
  // 步骤中的设备状态事件算走到
  std::string text = NOT_READY_SCENARIO;
  const std::string from = "covers: [T01, T03, T07]";
  text.replace(text.find(from), from.size(), "covers: [E6]");
  const std::vector<std::string> problems = run_text(text);
  EXPECT_TRUE(problems.empty()) << joined(problems);
}

// ---------- 内核输出与处理前的状态矛盾 ----------

// 导航解除隔离的场景：第 5 步真实解除 robot1 的隔离，并把它分配给第二单。
const char RELEASE_SCENARIO[] = "cancel_timeout_released_by_nav_result";
// 重复结果的场景：第 4 步重复，第 5 步退避重发，第 7 步查不到操作。
const char DUPLICATE_SCENARIO[] = "duplicate_result_and_stale_timer";

TEST(ScenarioRunner, ReleaseRecordMissing_Reported)
{
  const std::vector<std::string> problems = run_with_result_changed(
    formal_scenario_or_fail(RELEASE_SCENARIO), 5, [](CheckedHandle & handled) {
      std::vector<EventRecord> & events = handled.result.changes.events;
      ASSERT_EQ(events.size(), 2u);
      events.erase(events.begin());
    });
  expect_one_problem(problems, "第 5 步");
  expect_one_problem(problems, "第一条记录的原因不以 E5：开头");
}

TEST(ScenarioRunner, ReleaseRecordReasonReplaced_Reported)
{
  const std::vector<std::string> problems = run_with_result_changed(
    formal_scenario_or_fail(RELEASE_SCENARIO), 5, [](CheckedHandle & handled) {
      handled.result.changes.events.at(0).reason = "正常处理";
    });
  expect_one_problem(problems, "第 5 步");
  expect_one_problem(problems, "第一条记录的原因不以 E5：开头");
}

TEST(ScenarioRunner, ReleasedVehicleFlagChanged_Reported)
{
  // 解除隔离的同时误改在线标志，内存和变更集一致
  const std::vector<std::string> problems = run_with_result_changed(
    formal_scenario_or_fail(RELEASE_SCENARIO), 5, [](CheckedHandle & handled) {
      handled.after.vehicles.at("robot1").online = false;
      handled.result.changes.vehicles.at("robot1").online = false;
    });
  expect_one_problem(problems, "第 5 步");
  expect_one_problem(problems, "车辆 robot1 的 online 由 true 变为 false");
}

TEST(ScenarioRunner, SchedulingRecordWithOtherNumber_Reported)
{
  // 场景中没有重复取消。调度记录冒充别的转移时，不能算走到了它
  Scenario scenario = formal_scenario_or_fail(RELEASE_SCENARIO);
  scenario.covers = {"T29"};
  const std::vector<std::string> problems = run_with_result_changed(
    scenario, 5, [](CheckedHandle & handled) {
      handled.result.changes.events.at(1).reason = "T29：错误编号";
    });
  expect_one_problem(problems, "第 5 步");
  expect_one_problem(problems, "第 2 条记录的原因不以 T03：开头");
}

TEST(ScenarioRunner, ActiveOrderRecordedAsEnded_Reported)
{
  // 订单还在 LOADING，内核和场景都写成“已结束”
  Scenario scenario = formal_scenario_or_fail(DUPLICATE_SCENARIO);
  scenario.covers = {"T01"};  // 不让整场的覆盖核对代替这一步的判断
  scenario.steps.at(3).logged = LoggedKind::ENDED;
  const std::vector<std::string> problems = run_with_result_changed(
    scenario, 4, [](CheckedHandle & handled) {
      handled.result.changes.events.at(0).reason = "E5：订单已是终态，只记录";
    });
  expect_one_problem(problems, "第 4 步");
  expect_one_problem(problems, "应当属于“重复”");
}

TEST(ScenarioRunner, UnknownOperationRecordedAsDuplicate_Reported)
{
  Scenario scenario = formal_scenario_or_fail(DUPLICATE_SCENARIO);
  scenario.covers = {"T01"};  // 不让整场的覆盖核对代替这一步的判断
  scenario.steps.at(6).logged = LoggedKind::DUPLICATE;
  const std::vector<std::string> problems = run_with_result_changed(
    scenario, 7, [](CheckedHandle & handled) {
      handled.result.changes.events.at(0).reason = "E2：重复，该操作已有终结结果";
    });
  expect_one_problem(problems, "第 7 步");
  expect_one_problem(problems, "应当属于“过期”");
}

TEST(ScenarioRunner, CurrentTimerRecordedAsStale_Reported)
{
  // 代次相同，应当重发装货；模拟内核丢掉重试、只留下过期记录，场景也写“过期”、没有命令
  Scenario scenario = formal_scenario_or_fail(DUPLICATE_SCENARIO);
  scenario.covers = {"T01"};
  scenario.steps.resize(5);  // 之后的步骤建立在重发之上，用不到
  scenario.steps.at(4).logged = LoggedKind::STALE;
  scenario.steps.at(4).commands.clear();
  const std::vector<std::string> problems = run_with_step_replaced(
    scenario, 5, [](Orchestrator & orchestrator, const Event &) {
      CheckedHandle handled;
      handled.before = wcs::core::copy_core_state(orchestrator);
      handled.after = handled.before;
      handled.result.changes.events = {EventRecord{
          "ORD-000001", OrderState::LOADING, OrderState::LOADING, "TimerFired", std::nullopt,
          "E3：过期"}};
      handled.has_passed = true;
      return handled;
    });
  expect_one_problem(problems, "第 5 步");
  expect_one_problem(problems, "不属于任何一种只记录");
}

// ---------- 先前已有失败时的回放 ----------

namespace
{

// 子进程的退出码。避开 0 和 1：子进程没有走到约定的出口时，常见的就是这两个。
const int EXIT_REPLAY_CLEAN = 10;       // 先前的失败没有影响回放
const int EXIT_NO_EARLIER_FAILURE = 11;  // 没能先产生失败，测试的前提不成立
const int EXIT_REPLAY_PROBLEM = 12;     // 正确的场景报出了问题

// 在子进程中运行：先真的留下一条失败，再经默认的检查入口回放一个正确的场景。
// 只能放在子进程里：不拦截的失败会让所在的测试失败，而拦截（EXPECT_NONFATAL_FAILURE）之后
// HasFailure() 又不为真，模拟不出“先前已有失败”。
[[noreturn]] void replay_after_real_failure()
{
  const Scenario scenario = scenario_or_fail(runner_scenario("[T01]", "TO_SOURCE", "TO_SOURCE"));
  ADD_FAILURE() << "子进程中故意留下的失败";
  if (!::testing::Test::HasFailure()) {
    std::exit(EXIT_NO_EARLIER_FAILURE);
  }
  const std::vector<std::string> problems = wcs_test::run_scenario(scenario, "sample.yaml");
  if (!problems.empty()) {
    std::cerr << joined(problems) << std::endl;  // 父进程只收集标准错误，失败时会显示出来
    std::exit(EXIT_REPLAY_PROBLEM);
  }
  std::exit(EXIT_REPLAY_CLEAN);
}

}  // namespace

// 测试套件名以 DeathTest 结尾是 gtest 对子进程测试的要求：这样的套件先于其他测试运行。
TEST(ScenarioRunnerDeathTest, EarlierFailure_DoesNotAffectReplay)
{
  // threadsafe：子进程重新执行本程序，只跑这一个测试，不继承父进程里已有的失败。
  // gtest 在每个测试结束后恢复这个设置。
  ::testing::FLAGS_gtest_death_test_style = "threadsafe";
  EXPECT_EXIT(
    replay_after_real_failure(), ::testing::ExitedWithCode(EXIT_REPLAY_CLEAN), "");
}
