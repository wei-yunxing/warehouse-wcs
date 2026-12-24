// 假驱动和假计时器的实现。

#include "fake_ports.hpp"

#include <string>
#include <variant>

using wcs::core::OpType;
using wcs::server::CheckLogRecord;
using wcs::server::NavGoal;
using wcs::server::RecordField;
using wcs::server::SendCall;
using wcs::server::ServerCheck;
using wcs::server::StationGoal;

namespace
{

/// 写成“<种类> <操作号> <命令> <阶段>”，没有的部分不写。
std::string describe_record(const CheckLogRecord & record)
{
  std::string text = record.kind;
  for (const RecordField & field : record.fields) {
    const bool is_shown =
      field.name == "op_id" || field.name == "command" || field.name == "stage";
    if (is_shown && std::holds_alternative<std::string>(field.value)) {
      text += " " + std::get<std::string>(field.value);
    }
  }
  return text;
}

}  // namespace

void PortScript::add_call(const std::string & line)
{
  calls.push_back(line);
  timeline.push_back(line);
  on_call(line);
}

bool PortScript::write_record(const CheckLogRecord & record)
{
  const std::string text = describe_record(record);
  if (text == failing_record) {
    timeline.push_back("log-failed " + text);
    return false;
  }
  records.push_back(record);
  timeline.push_back("log " + text);
  return true;
}

FakeAmrDriver::FakeAmrDriver(PortScript & script)
: script_(script)
{
}

bool FakeAmrDriver::has_device(const std::string & amr_id) const
{
  return script_.devices.count(amr_id) > 0;
}

ServerCheck FakeAmrDriver::check_server(const std::string & amr_id)
{
  script_.add_call("check " + amr_id);
  return script_.check_result;
}

SendCall FakeAmrDriver::send_nav(const NavGoal & goal)
{
  script_.add_call(
    "nav " + goal.op_id + " " + goal.order_id + " " + goal.amr_id + " " + goal.target);
  return script_.send_result;
}

SendCall FakeAmrDriver::cancel_nav(const std::string & op_id)
{
  script_.add_call("cancel " + op_id);
  return script_.send_result;
}

FakeStationDriver::FakeStationDriver(PortScript & script)
: script_(script)
{
}

bool FakeStationDriver::has_device(const std::string & station_id) const
{
  return script_.devices.count(station_id) > 0;
}

ServerCheck FakeStationDriver::check_server(const std::string & station_id)
{
  script_.add_call("check " + station_id);
  return script_.check_result;
}

SendCall FakeStationDriver::send_op(const StationGoal & goal)
{
  const std::string type = goal.op_type == OpType::LOAD ? "LOAD" : "UNLOAD";
  script_.add_call(
    "station " + goal.op_id + " " + goal.order_id + " " + goal.run_id + " " + goal.station_id +
    " " + goal.amr_id + " " + type + " " + goal.cargo_id);
  return script_.send_result;
}

FakeTimers::FakeTimers(PortScript & script)
: script_(script)
{
}

void FakeTimers::start(const wcs::core::StartTimer & timer)
{
  script_.add_call(
    "timer " + timer.timer_id + " " + std::to_string(timer.duration_sec) + "s gen" +
    std::to_string(timer.generation));
}

void FakeTimers::cancel(const std::string & timer_id)
{
  script_.add_call("cancel-timer " + timer_id);
}

FakeResponseTimers::FakeResponseTimers(PortScript & script)
: script_(script)
{
}

void FakeResponseTimers::start(const std::string & op_id)
{
  script_.add_call("response " + op_id);
}
