// 停止受理状态的测试（04 第 4.6 节：只进入一次，保留首个原因和触发现场）。

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/stop_state.hpp"

using wcs::server::describe_cause;
using wcs::server::LogLevel;
using wcs::server::RaiseShellAlarm;
using wcs::server::ShellAction;
using wcs::server::ShellAlarmKind;
using wcs::server::StopCause;
using wcs::server::StopState;
using wcs::server::StopTrigger;
using wcs::server::ViolationScene;
using wcs::server::WriteLog;

namespace
{

StopCause make_first_cause()
{
  return StopCause{
    StopTrigger::PROGRAM_ERROR, "首个原因的文字", "NavFinished", "内核处理",
    "ORD-000001", "ORD-000001-01-NAV_SOURCE"};
}

ViolationScene make_scene(const std::string & device_id)
{
  ViolationScene scene;
  scene.event = wcs::core::DeviceOnline{device_id};
  scene.before.next_order_seq = 3;
  scene.after.next_order_seq = 4;
  scene.violations.push_back({});
  scene.violations.front().subject = device_id;
  return scene;
}

}  // namespace

TEST(StopState, DescribeCause_TriggerThenReason)
{
  EXPECT_EQ(describe_cause(make_first_cause()), "内核报告程序自身错误：首个原因的文字");
}

TEST(StopState, Initially_NotStopped)
{
  const StopState state;

  EXPECT_FALSE(state.is_stopped());
  EXPECT_FALSE(state.first_cause().has_value());
  EXPECT_FALSE(state.violation_scene().has_value());
}

TEST(StopState, FirstEntry_CauseKeptAndOneAlarm)
{
  StopState state;

  const std::vector<ShellAction> actions = state.enter(make_first_cause());

  EXPECT_TRUE(state.is_stopped());
  const StopCause cause = state.first_cause().value();
  EXPECT_EQ(cause.trigger, StopTrigger::PROGRAM_ERROR);
  EXPECT_EQ(cause.reason, "首个原因的文字");
  EXPECT_EQ(cause.input, "NavFinished");
  EXPECT_EQ(cause.step, "内核处理");
  EXPECT_EQ(cause.order_id, "ORD-000001");
  EXPECT_EQ(cause.op_id, "ORD-000001-01-NAV_SOURCE");
  EXPECT_FALSE(state.violation_scene().has_value());

  ASSERT_EQ(actions.size(), 1u);
  const RaiseShellAlarm alarm = std::get<RaiseShellAlarm>(actions.front());
  EXPECT_EQ(alarm.kind, ShellAlarmKind::SYSTEM_STOPPED);
  EXPECT_EQ(alarm.order_id, "ORD-000001");
  EXPECT_EQ(alarm.op_id, "ORD-000001-01-NAV_SOURCE");
  EXPECT_EQ(
    alarm.reason,
    "系统停止受理。触发条件：内核报告程序自身错误；首个原因：首个原因的文字。"
    "在途和已放弃的操作仍可能在执行，须核实设备和货物");
}

// 被停止覆盖的内核应答只写在首次进入的报警里（04 第 4.6 节应答表）。
TEST(StopState, KernelReply_OnlyInFirstAlarm)
{
  StopState state;
  StopCause cause = make_first_cause();
  cause.kernel_reply = "内核原来的应答：接受，订单号 ORD-000001";

  const std::vector<ShellAction> first = state.enter(cause);
  const std::vector<ShellAction> later = state.enter(cause);

  EXPECT_EQ(
    std::get<RaiseShellAlarm>(first.front()).reason,
    "系统停止受理。触发条件：内核报告程序自身错误；首个原因：首个原因的文字。"
    "内核原来的应答：接受，订单号 ORD-000001。"
    "在途和已放弃的操作仍可能在执行，须核实设备和货物");
  ASSERT_EQ(later.size(), 1u);
  EXPECT_EQ(
    std::get<WriteLog>(later.front()).text.find("内核原来的应答"), std::string::npos);
}

TEST(StopState, LaterCause_OnlyLoggedFirstUnchanged)
{
  StopState state;
  state.enter(make_first_cause(), make_scene("robot1"));

  const std::vector<ShellAction> actions = state.enter(
    StopCause{StopTrigger::STEP_THREW, "后来的原因", "TimerFired", "执行命令", "", ""},
    make_scene("robot2"));

  ASSERT_EQ(actions.size(), 1u);
  const WriteLog log = std::get<WriteLog>(actions.front());
  EXPECT_EQ(log.level, LogLevel::WARNING);
  EXPECT_EQ(
    log.text,
    "系统已经停止受理，又出现一个原因，首个原因不变。本次：处理步骤抛出异常，"
    "输入“TimerFired”，步骤“执行命令”，后来的原因");
  EXPECT_EQ(state.first_cause().value().reason, "首个原因的文字");
  EXPECT_EQ(state.first_cause().value().trigger, StopTrigger::PROGRAM_ERROR);
  EXPECT_EQ(state.violation_scene().value().violations.front().subject, "robot1");
}

TEST(StopState, ViolationScene_SavedWithFirstCause)
{
  StopState state;

  state.enter(make_first_cause(), make_scene("robot1"));

  const ViolationScene & scene = state.violation_scene().value();
  EXPECT_EQ(std::get<wcs::core::DeviceOnline>(scene.event).device_id, "robot1");
  EXPECT_EQ(scene.before.next_order_seq, 3);
  EXPECT_EQ(scene.after.next_order_seq, 4);
  ASSERT_EQ(scene.violations.size(), 1u);
  EXPECT_EQ(scene.violations.front().subject, "robot1");
}

TEST(StopState, SceneAfterFirstEntry_NotAdded)
{
  StopState state;
  state.enter(make_first_cause());

  state.enter(make_first_cause(), make_scene("robot2"));

  EXPECT_FALSE(state.violation_scene().has_value());
}

TEST(StopState, EachTrigger_NamedInAlarm)
{
  const std::vector<std::pair<StopTrigger, std::string>> samples = {
    {StopTrigger::PROGRAM_ERROR, "内核报告程序自身错误"},
    {StopTrigger::INVARIANT_VIOLATED, "不变量检查器报告违反"},
    {StopTrigger::STEP_THREW, "处理步骤抛出异常"},
    {StopTrigger::DUPLICATE_GOAL, "整批预检发现重复的目标命令"},
    {StopTrigger::BROKEN_ASSOCIATION, "外壳的记录或关联缺失、矛盾"},
    {StopTrigger::CHECK_LOG_FAILED, "核对日志写入失败"},
    {static_cast<StopTrigger>(99), "未知条件"}};
  for (const auto & [trigger, name] : samples) {
    SCOPED_TRACE(name);
    StopState state;
    StopCause cause = make_first_cause();
    cause.trigger = trigger;

    const std::vector<ShellAction> actions = state.enter(cause);

    const std::string reason = std::get<RaiseShellAlarm>(actions.front()).reason;
    EXPECT_NE(reason.find("触发条件：" + name + "；"), std::string::npos) << reason;
  }
}
