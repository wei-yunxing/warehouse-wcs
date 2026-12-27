// 停止受理状态的实现。

#include "wcs_server/stop_state.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace wcs
{
namespace server
{

std::string describe_trigger(StopTrigger trigger)
{
  switch (trigger) {
    case StopTrigger::PROGRAM_ERROR:
      return "内核报告程序自身错误";
    case StopTrigger::INVARIANT_VIOLATED:
      return "不变量检查器报告违反";
    case StopTrigger::STEP_THREW:
      return "处理步骤抛出异常";
    case StopTrigger::DUPLICATE_GOAL:
      return "整批预检发现重复的目标命令";
    case StopTrigger::BROKEN_ASSOCIATION:
      return "外壳的记录或关联缺失、矛盾";
    case StopTrigger::CHECK_LOG_FAILED:
      return "核对日志写入失败";
  }
  return "未知条件";
}

std::string describe_cause(const StopCause & cause)
{
  return describe_trigger(cause.trigger) + "：" + cause.reason;
}

bool StopState::is_stopped() const
{
  return first_cause_.has_value();
}

const std::optional<StopCause> & StopState::first_cause() const
{
  return first_cause_;
}

const std::optional<ViolationScene> & StopState::violation_scene() const
{
  return violation_scene_;
}

std::vector<ShellAction> StopState::enter(StopCause cause, std::optional<ViolationScene> scene)
{
  if (first_cause_.has_value()) {
    return {WriteLog{
        LogLevel::WARNING,
        "系统已经停止受理，又出现一个原因，首个原因不变。本次：" +
        describe_trigger(cause.trigger) + "，输入“" + cause.input + "”，步骤“" + cause.step +
        "”，" + cause.reason}};
  }
  // 先记下停止状态再做其他事：移动不需要分配内存，之后即使生成报警时抛出异常，
  // 系统也已经处于停止状态，不会再进入一次。
  first_cause_ = std::move(cause);
  violation_scene_ = std::move(scene);
  const std::string reply_text =
    first_cause_->kernel_reply.empty() ? "" : "。" + first_cause_->kernel_reply;
  const std::string alarm_text =
    "系统停止受理。触发条件：" + describe_trigger(first_cause_->trigger) + "；首个原因：" +
    first_cause_->reason + reply_text + "。在途和已放弃的操作仍可能在执行，须核实设备和货物";
  // 逐项赋值，不用花括号一次构造：GCC 11 在后面的成员构造失败时，不析构已经构造好的成员。
  RaiseShellAlarm alarm;
  alarm.kind = ShellAlarmKind::SYSTEM_STOPPED;
  alarm.order_id = first_cause_->order_id;
  alarm.op_id = first_cause_->op_id;
  alarm.reason = alarm_text;
  return {alarm};
}

}  // namespace server
}  // namespace wcs
