// 动作回调上报事实的实现。

#include "wcs_server/device_fact_sink.hpp"

#include <string>

namespace wcs
{
namespace server
{

DeviceFactSink::DeviceFactSink(CheckRecorder & recorder, FactQueue & queue)
: recorder_(recorder),
  queue_(queue)
{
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
}

}  // namespace server
}  // namespace wcs
