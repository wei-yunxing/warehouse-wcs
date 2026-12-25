// 事实内容的实现：字段次序和各种事件、事实的填法照 06 第 7.4 节。

#include "wcs_server/check_log_facts.hpp"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/public_codes.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 16 个字段的取值。没有带的保持 null。
struct FactContent
{
  std::string name;
  FieldValue op_id = nullptr;
  FieldValue order_id = nullptr;
  FieldValue device_id = nullptr;
  FieldValue cargo_id = nullptr;
  FieldValue online = nullptr;
  FieldValue ready = nullptr;
  FieldValue timer_id = nullptr;
  FieldValue generation = nullptr;
  FieldValue accepted = nullptr;
  FieldValue nav_result = nullptr;
  FieldValue status = nullptr;
  FieldValue has_result = nullptr;
  FieldValue code = nullptr;
  FieldValue return_code = nullptr;
  FieldValue detail = nullptr;
  std::vector<std::string> unavailable;
};

/// 按固定次序排成记录字段。逐个追加，不用花括号初始化列表一次建好（09 第 2.3 节）。
FactFields arrange(FactContent content)
{
  FactFields result;
  result.fields.push_back({"name", std::move(content.name)});
  result.fields.push_back({"op_id", std::move(content.op_id)});
  result.fields.push_back({"order_id", std::move(content.order_id)});
  result.fields.push_back({"device_id", std::move(content.device_id)});
  result.fields.push_back({"cargo_id", std::move(content.cargo_id)});
  result.fields.push_back({"online", std::move(content.online)});
  result.fields.push_back({"ready", std::move(content.ready)});
  result.fields.push_back({"timer_id", std::move(content.timer_id)});
  result.fields.push_back({"generation", std::move(content.generation)});
  result.fields.push_back({"accepted", std::move(content.accepted)});
  result.fields.push_back({"nav_result", std::move(content.nav_result)});
  result.fields.push_back({"status", std::move(content.status)});
  result.fields.push_back({"has_result", std::move(content.has_result)});
  result.fields.push_back({"code", std::move(content.code)});
  result.fields.push_back({"return_code", std::move(content.return_code)});
  result.fields.push_back({"detail", std::move(content.detail)});
  result.unavailable = std::move(content.unavailable);
  return result;
}

/// 按字段名取记录中的值，使两处的写法只在记录那边规定一次。
FieldValue find_field(const CheckLogRecord & record, const std::string & name)
{
  for (const RecordField & field : record.fields) {
    if (field.name == name) {
      return field.value;
    }
  }
  throw std::logic_error(record.kind + " 记录中没有字段 " + name);
}

/// 导航结果的名字；不是合法取值时返回空。
std::optional<std::string> find_nav_result_name(core::NavResult result)
{
  // 不写 default：新增枚举值后，编译器会提示这里漏了处理（09 第 2.5 节）。
  switch (result) {
    case core::NavResult::SUCCEEDED:
      return "SUCCEEDED";
    case core::NavResult::FAILED:
      return "FAILED";
    case core::NavResult::CANCELED:
      return "CANCELED";
  }
  return std::nullopt;
}

// ---------- 内核事件，每种一个重载：新增种类时因缺少重载而编译不过 ----------

void fill(const core::OrderSubmitted & event, FactContent & content)
{
  content.cargo_id = event.cargo_id;
  content.detail = "请求号“" + event.client_request_id + "”，从“" + event.source_station +
    "”到“" + event.dest_station + "”";
}

void fill(const core::CancelRequested & event, FactContent & content)
{
  content.order_id = event.order_id;
}

void fill(const core::ResolveRequested & event, FactContent & content)
{
  content.op_id = event.active_op_id;
  content.order_id = event.order_id;
  const std::optional<std::string_view> location = cargo_location_name(event.cargo_location);
  const std::string location_text = location.has_value() ?
    std::string(location.value()) :
    "不合法，原值 " + std::to_string(static_cast<int>(event.cargo_location));
  content.detail = "货物位置 " + location_text + "，" +
    (event.device_stopped ? "已确认设备停止" : "没有确认设备停止") + "，" +
    (event.abort ? "中止订单" : "继续订单") + "，备注“" + event.note + "”";
}

void fill(const core::ReleaseAmrRequested & event, FactContent & content)
{
  content.op_id = event.quarantine_op_id;
  content.device_id = event.amr_id;
  content.detail = "备注“" + event.note + "”";
}

void fill(const core::NavFinished & event, FactContent & content)
{
  content.op_id = event.op_id;
  content.detail = event.reason;
  const std::optional<std::string> result = find_nav_result_name(event.result);
  if (result.has_value()) {
    content.nav_result = result.value();
  } else {
    content.unavailable.push_back("nav_result");
  }
}

void fill(const core::StationFinished & event, FactContent & content)
{
  content.op_id = event.op_id;
  content.code = static_cast<std::int64_t>(event.code);
  content.detail = event.detail;
}

void fill(const core::TimerFired & event, FactContent & content)
{
  content.timer_id = event.timer_id;
  content.generation = static_cast<std::int64_t>(event.generation);
}

void fill(const core::DeviceOnline & event, FactContent & content)
{
  content.device_id = event.device_id;
  content.online = true;
}

void fill(const core::DeviceOffline & event, FactContent & content)
{
  content.device_id = event.device_id;
  content.online = false;
}

void fill(const core::DeviceReadyChanged & event, FactContent & content)
{
  content.device_id = event.device_id;
  content.ready = event.ready;
}

// ---------- 外壳事实，每种一个重载 ----------

// 队列中的内核事件与交给内核的事件写法相同，name 仍是事件类型名。
void fill_event(const core::Event & event, FactContent & content)
{
  content.name = core::event_type_name(event);
  std::visit([&content](const auto & concrete) {fill(concrete, content);}, event);
}

// ---------- 外壳事实，每种一个重载 ----------

void fill_fact(const GoalAccepted & fact, FactContent & content)
{
  content.name = "GoalAccepted";
  content.op_id = fact.op_id;
  content.accepted = true;
}

void fill_fact(const GoalRejected & fact, FactContent & content)
{
  content.name = "GoalRejected";
  content.op_id = fact.op_id;
  content.accepted = false;
}

void fill_fact(const CancelReplied & fact, FactContent & content)
{
  const CheckLogRecord record = make_cancel_reply_record(fact);
  content.name = "CancelReplied";
  content.op_id = fact.op_id;
  content.return_code = find_field(record, "return_code");
  content.detail = find_field(record, "detail");
}

void fill_fact(const NavResultReceived & fact, FactContent & content)
{
  content.name = "NavResultReceived";
  content.op_id = fact.op_id;
  content.status = static_cast<std::int64_t>(fact.status);
}

void fill_fact(const StationResultReceived & fact, FactContent & content)
{
  const CheckLogRecord record = make_raw_result_record(fact);
  content.name = "StationResultReceived";
  content.op_id = fact.op_id;
  content.status = find_field(record, "status");
  content.has_result = find_field(record, "has_result");
  content.code = find_field(record, "code");
  content.detail = find_field(record, "detail");
}

void fill_fact(const SubstituteFailure & fact, FactContent & content)
{
  content.name = "SubstituteFailure";
  content.op_id = fact.op_id;
  content.detail = fact.detail;
}

void fill_fact(const PollRoundEnded &, FactContent & content)
{
  content.name = "PollRoundEnded";
}

void fill_fact(const core::TimerFired & fact, FactContent & content)
{
  fill_event(fact, content);
}

void fill_fact(const core::DeviceOnline & fact, FactContent & content)
{
  fill_event(fact, content);
}

void fill_fact(const core::DeviceOffline & fact, FactContent & content)
{
  fill_event(fact, content);
}

void fill_fact(const core::DeviceReadyChanged & fact, FactContent & content)
{
  fill_event(fact, content);
}

}  // namespace

FactFields make_event_fields(const core::Event & event)
{
  FactContent content;
  fill_event(event, content);
  return arrange(std::move(content));
}

FactFields make_fact_fields(const ShellFact & fact)
{
  FactContent content;
  std::visit([&content](const auto & concrete) {fill_fact(concrete, content);}, fact);
  return arrange(std::move(content));
}

}  // namespace server
}  // namespace wcs
