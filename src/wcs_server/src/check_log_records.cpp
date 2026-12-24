// wcs_server 核对日志记录种类的实现：字段和顺序照 06 第 7.4 节。

#include "wcs_server/check_log_records.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "wcs_core/enums.hpp"

namespace wcs
{
namespace server
{
namespace
{

// 下面三个名字函数处理的枚举都由外壳自己给出，走到 switch 之后是程序错误，
// 不能写成一个看似正常的名字。switch 不写 default（09 第 2.5 节）。

std::string command_name(LoggedCommand command)
{
  switch (command) {
    case LoggedCommand::SEND_NAV:
      return "SEND_NAV";
    case LoggedCommand::SEND_STATION_OP:
      return "SEND_STATION_OP";
    case LoggedCommand::CANCEL_NAV:
      return "CANCEL_NAV";
  }
  throw std::logic_error(
          "核对日志的命令种类不是合法取值: " + std::to_string(static_cast<int>(command)));
}

std::string cancel_source_name(CancelSource source)
{
  switch (source) {
    case CancelSource::COMMAND:
      return "COMMAND";
    case CancelSource::DEFERRED:
      return "DEFERRED";
  }
  throw std::logic_error(
          "核对日志的取消来源不是合法取值: " + std::to_string(static_cast<int>(source)));
}

std::string stage_name(LoggedStage stage)
{
  switch (stage) {
    case LoggedStage::NOT_SENT_UNAVAILABLE:
      return "NOT_SENT_UNAVAILABLE";
    case LoggedStage::CALLED:
      return "CALLED";
    case LoggedStage::CALL_FAILED:
      return "CALL_FAILED";
    case LoggedStage::CALL_EXCEPTION:
      return "CALL_EXCEPTION";
    case LoggedStage::CONTEXT_CLOSED:
      return "CONTEXT_CLOSED";
    case LoggedStage::NOT_SENT_STOPPED:
      return "NOT_SENT_STOPPED";
    case LoggedStage::NOT_SENT_SHUTDOWN:
      return "NOT_SENT_SHUTDOWN";
    case LoggedStage::INTENT_ONLY:
      return "INTENT_ONLY";
    case LoggedStage::NO_TARGET:
      return "NO_TARGET";
  }
  throw std::logic_error(
          "核对日志的发送经过不是合法取值: " + std::to_string(static_cast<int>(stage)));
}

/// 操作类型来自内核的数据。非法值只会在停止受理拦截一批命令时遇到，那时不能再抛异常，
/// 所以返回空，记录中写 null。
std::optional<std::string> find_op_type_name(core::OpType type)
{
  const std::optional<std::string_view> name = core::op_type_name(type);
  if (!name.has_value()) {
    return std::nullopt;
  }
  return std::string(*name);
}

/// 取不到的值写 null，不写空串。命令或操作中的空串也算取不到：预检会因为字段为空
/// 而拒绝整批，被拦截的记录正是在这种时候写出的。
FieldValue to_field_value(const std::optional<std::string> & text)
{
  if (text.has_value() && !text->empty()) {
    return *text;
  }
  return nullptr;
}

/// SEND_BEGIN 中可能为 null 的八项。没有填的就写 null。
struct BeginTarget
{
  std::optional<std::string> cancel_source;
  std::optional<std::string> order_id;
  std::optional<std::string> amr_id;
  std::optional<std::string> station_id;
  std::optional<std::string> op_type;
  std::optional<std::string> cargo_id;
  std::optional<std::string> from_location;
  std::optional<std::string> to_location;
};

/// SEND_BEGIN 的十个字段只在这里写出，各种情形的字段名和次序不会走样。
CheckLogRecord make_begin_record(
  const std::string & op_id, LoggedCommand command, const BeginTarget & target)
{
  const std::string command_text = command_name(command);  // 会抛出异常，见 09 第 2.3 节
  return {"SEND_BEGIN", {
      {"op_id", op_id},
      {"command", command_text},
      {"cancel_source", to_field_value(target.cancel_source)},
      {"order_id", to_field_value(target.order_id)},
      {"amr_id", to_field_value(target.amr_id)},
      {"station_id", to_field_value(target.station_id)},
      {"op_type", to_field_value(target.op_type)},
      {"cargo_id", to_field_value(target.cargo_id)},
      {"from_location", to_field_value(target.from_location)},
      {"to_location", to_field_value(target.to_location)}}};
}

/// 装卸记录中由目标本身决定的部分，通过预检和被拦截两种情形共用。order_id 由调用方填。
/// 两个位置是 TransferCargo 将用的来源和目标。
BeginTarget make_station_target(
  const std::string & station_id, const std::string & amr_id, core::OpType op_type,
  const std::string & cargo_id)
{
  BeginTarget target;
  target.station_id = station_id;
  target.amr_id = amr_id;
  target.op_type = find_op_type_name(op_type);
  target.cargo_id = cargo_id;
  switch (op_type) {
    case core::OpType::LOAD:
      target.from_location = station_id;
      target.to_location = amr_id;
      break;
    case core::OpType::UNLOAD:
      target.from_location = amr_id;
      target.to_location = station_id;
      break;
    case core::OpType::NAV_SOURCE:
    case core::OpType::NAV_DEST:
      // 装卸命令带导航类型时推不出搬运方向，两个位置留空。
      break;
  }
  return target;
}

}  // namespace

CheckLogRecord make_start_record()
{
  return {"START", {{"process", "wcs_server"}, {"station_id", nullptr}}};
}

CheckLogRecord make_devices_record(const DeviceConfig & config)
{
  std::vector<std::string> station_ids;
  for (const StationConfig & station : config.stations) {
    station_ids.push_back(station.id);
  }
  std::vector<std::string> amr_ids = config.amr_ids;
  // 配置保持文件中的次序，06 要求按编号排序。
  std::sort(station_ids.begin(), station_ids.end());
  std::sort(amr_ids.begin(), amr_ids.end());
  return {"DEVICES", {{"stations", station_ids}, {"amrs", amr_ids}}};
}

CheckLogRecord make_send_begin_record(const ResolvedNav & command)
{
  BeginTarget target;
  target.order_id = command.goal.order_id;
  target.amr_id = command.goal.amr_id;
  target.op_type = find_op_type_name(command.operation.op_type);
  target.to_location = command.goal.target;
  return make_begin_record(command.goal.op_id, LoggedCommand::SEND_NAV, target);
}

CheckLogRecord make_send_begin_record(const ResolvedStationOp & command)
{
  const StationGoal & goal = command.goal;
  BeginTarget target =
    make_station_target(goal.station_id, goal.amr_id, goal.op_type, goal.cargo_id);
  target.order_id = goal.order_id;
  return make_begin_record(goal.op_id, LoggedCommand::SEND_STATION_OP, target);
}

CheckLogRecord make_blocked_begin_record(
  const core::SendNav & command, const std::optional<core::Operation> & operation)
{
  BeginTarget target;
  target.amr_id = command.amr_id;
  target.to_location = command.target;
  // 订单号只从操作记录取，不从操作号中切取。
  if (operation.has_value()) {
    target.order_id = operation->order_id;
    target.op_type = find_op_type_name(operation->op_type);
  }
  return make_begin_record(command.op_id, LoggedCommand::SEND_NAV, target);
}

CheckLogRecord make_blocked_begin_record(
  const core::SendStationOp & command, const std::optional<core::Operation> & operation)
{
  BeginTarget target = make_station_target(
    command.station_id, command.amr_id, command.op_type, command.cargo_id);
  if (operation.has_value()) {
    target.order_id = operation->order_id;
  }
  return make_begin_record(command.op_id, LoggedCommand::SEND_STATION_OP, target);
}

CheckLogRecord make_cancel_begin_record(
  const std::string & op_id, CancelSource source, const std::optional<OperationRecord> & record)
{
  BeginTarget target;
  target.cancel_source = cancel_source_name(source);
  if (record.has_value()) {
    target.order_id = record->order_id;
    target.amr_id = record->device_id;
    target.op_type = find_op_type_name(record->op_type);
  }
  return make_begin_record(op_id, LoggedCommand::CANCEL_NAV, target);
}

CheckLogRecord make_send_stage_record(
  const std::string & op_id, LoggedCommand command, LoggedStage stage)
{
  // 两个名字函数都会抛出异常，见 09 第 2.3 节。
  const std::string command_text = command_name(command);
  const std::string stage_text = stage_name(stage);
  return {"SEND_STAGE", {
      {"op_id", op_id}, {"command", command_text}, {"stage", stage_text}}};
}

CheckLogRecord make_goal_response_record(const std::string & op_id, bool is_accepted)
{
  return {"GOAL_RESPONSE", {{"op_id", op_id}, {"accepted", is_accepted}}};
}

CheckLogRecord make_cancel_reply_record(const CancelReplied & reply)
{
  // 只看目标在不在列表中，与返回码无关：返回码另有原值字段。
  FieldValue detail = nullptr;
  if (!reply.is_goal_listed) {
    detail = "返回的目标列表不含该目标";
  }
  return {"CANCEL_REPLY", {
      {"op_id", reply.op_id},
      {"return_code", static_cast<std::int64_t>(reply.return_code)},
      {"detail", detail}}};
}

CheckLogRecord make_raw_result_record(const NavResultReceived & received)
{
  // 导航的结果体没有内容，后三项都写 null。
  return {"RAW_RESULT", {
      {"op_id", received.op_id},
      {"action", "NAVIGATE"},
      {"status", static_cast<std::int64_t>(received.status)},
      {"has_result", nullptr},
      {"code", nullptr},
      {"detail", nullptr}}};
}

CheckLogRecord make_raw_result_record(const StationResultReceived & received)
{
  // 没有结果体时，结构体中的 code、detail 只是默认值或残留内容，写出来会被当成设备给的。
  FieldValue code = nullptr;
  FieldValue detail = nullptr;
  if (received.has_result) {
    code = static_cast<std::int64_t>(received.code);
    detail = received.detail;
  }
  return {"RAW_RESULT", {
      {"op_id", received.op_id},
      {"action", "STATION"},
      {"status", static_cast<std::int64_t>(received.status)},
      {"has_result", received.has_result},
      {"code", code},
      {"detail", detail}}};
}

}  // namespace server
}  // namespace wcs
