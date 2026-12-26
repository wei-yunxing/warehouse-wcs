// 动作回调上报事实和接住回调异常的实现。

#include "wcs_server/device_fact_sink.hpp"

#include <exception>
#include <functional>
#include <optional>
#include <string>

namespace wcs
{
namespace server
{

std::string describe_callback(CallbackKind kind)
{
  switch (kind) {
    case CallbackKind::GOAL_RESPONSE:
      return "受理应答";
    case CallbackKind::CANCEL_REPLY:
      return "取消回包";
    case CallbackKind::NAV_RESULT:
      return "导航结果";
    case CallbackKind::STATION_RESULT:
      return "装卸结果";
  }
  return "未知回调";
}

DeviceFactSink::DeviceFactSink(
  CheckRecorder & recorder, FactQueue & queue,
  const std::function<void(const WriteLog &)> & write_log)
: recorder_(recorder),
  queue_(queue),
  write_log_(write_log)
{
}

void DeviceFactSink::run_callback(
  CallbackKind kind, const std::string & op_id, const std::function<void()> & body)
{
  is_fact_queued_ = false;
  try {
    body();
  } catch (const std::exception & error) {
    keep_failure(kind, op_id, error.what());
  } catch (...) {
    keep_failure(kind, op_id, "抛出的不是标准异常");
  }
}

std::optional<CallbackFailure> DeviceFactSink::take_callback_failure()
{
  const std::optional<CallbackFailure> taken = failure_;
  failure_.reset();
  return taken;
}

void DeviceFactSink::report(const GoalAccepted & fact)
{
  write_then_queue(make_goal_response_record(fact.op_id, true), fact.op_id, fact);
}

void DeviceFactSink::report(const GoalRejected & fact)
{
  write_then_queue(make_goal_response_record(fact.op_id, false), fact.op_id, fact);
}

void DeviceFactSink::report(const CancelReplied & fact)
{
  write_then_queue(make_cancel_reply_record(fact), fact.op_id, fact);
}

void DeviceFactSink::report(const NavResultReceived & fact)
{
  write_then_queue(make_raw_result_record(fact), fact.op_id, fact);
}

void DeviceFactSink::report(const StationResultReceived & fact)
{
  write_then_queue(make_raw_result_record(fact), fact.op_id, fact);
}

void DeviceFactSink::write_then_queue(
  const CheckLogRecord & record, const std::string & op_id, const ShellFact & fact)
{
  // 不看返回值：设备已经给出的事实不能因为日志写不进而丢掉（04 第 8 节“停写之后的业务处理”）。
  recorder_.write(record, op_id);
  queue_.push(fact);
  is_fact_queued_ = true;
}

void DeviceFactSink::keep_failure(
  CallbackKind kind, const std::string & op_id, const char * reason)
{
  try {
    if (!failure_.has_value()) {
      // 先建立记录，写不需要分配内存的两项，再填文字：填文字时出错，失败也已经锁存。
      failure_.emplace();
      failure_->kind = kind;
      failure_->is_fact_queued = is_fact_queued_;
      failure_->op_id = op_id;
      failure_->reason = reason;
    }
    const std::string text =
      "驱动回调“" + describe_callback(kind) + "”抛出异常，操作 " + op_id + "：" + reason +
      (is_fact_queued_ ? "" : "；这条事实没有入队，可能缺失");
    write_log_(WriteLog{LogLevel::ERROR, text});
  } catch (...) {
    // 不用再处理：失败已经锁存，照样会停止受理。最多是说明不全，或少一条日志。
  }
}

}  // namespace server
}  // namespace wcs
