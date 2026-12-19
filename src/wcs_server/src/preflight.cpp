// 整批预检的实现。

#include "wcs_server/preflight.hpp"

#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{
namespace
{

/// 一条命令的检查结果：已解析的命令，或不通过的原因。
using CheckResult = std::variant<ResolvedCommand, std::string>;

bool is_nav_type(core::OpType type)
{
  return type == core::OpType::NAV_SOURCE || type == core::OpType::NAV_DEST;
}

bool is_station_type(core::OpType type)
{
  return type == core::OpType::LOAD || type == core::OpType::UNLOAD;
}

/// 运行编号：32 个字符，只含 0–9 和小写 a–f（04 第 1.1 节）。
bool is_valid_run_id(const std::string & run_id)
{
  return run_id.size() == 32 && run_id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

/// 检查一批命令。记住本批已经出现过的操作号和定时器，才能发现同批内的重复。
class BatchChecker
{
public:
  explicit BatchChecker(const PreflightContext & context)
  : context_(context)
  {
  }

  /// 已检查过的命令中是否发现了重复的目标命令。
  bool has_duplicate_goal() const
  {
    return has_duplicate_goal_;
  }

  CheckResult check(const core::SendNav & command)
  {
    const std::variant<core::Operation, std::string> found = find_new_operation(command.op_id);
    if (std::holds_alternative<std::string>(found)) {
      return std::get<std::string>(found);
    }
    const core::Operation & operation = std::get<core::Operation>(found);
    if (!is_nav_type(operation.op_type)) {
      return "操作 " + command.op_id + " 在内核中不是导航";
    }
    if (operation.device_id != command.amr_id) {
      return "操作 " + command.op_id + " 的设备是“" + operation.device_id +
             "”，命令中是“" + command.amr_id + "”";
    }
    if (command.amr_id.empty() || command.target.empty()) {
      return "操作 " + command.op_id + " 的车辆或目标为空";
    }
    if (!context_.amr_driver.has_device(command.amr_id)) {
      return "驱动不认识车辆“" + command.amr_id + "”";
    }
    return ResolvedCommand{ResolvedNav{
        operation, NavGoal{command.op_id, operation.order_id, command.amr_id, command.target}}};
  }

  CheckResult check(const core::SendStationOp & command)
  {
    const std::variant<core::Operation, std::string> found = find_new_operation(command.op_id);
    if (std::holds_alternative<std::string>(found)) {
      return std::get<std::string>(found);
    }
    const core::Operation & operation = std::get<core::Operation>(found);
    if (!is_station_type(command.op_type) || operation.op_type != command.op_type) {
      return "操作 " + command.op_id + " 的类型不是装货或卸货，或与内核中的不一致";
    }
    if (operation.device_id != command.station_id) {
      return "操作 " + command.op_id + " 的设备是“" + operation.device_id +
             "”，命令中是“" + command.station_id + "”";
    }
    if (command.station_id.empty() || command.amr_id.empty() || command.cargo_id.empty()) {
      return "操作 " + command.op_id + " 的工作站、车辆或货物为空";
    }
    if (!is_valid_run_id(context_.run_id)) {
      return "运行编号“" + context_.run_id + "”格式不对";
    }
    if (!context_.station_driver.has_device(command.station_id)) {
      return "驱动不认识工作站“" + command.station_id + "”";
    }
    return ResolvedCommand{ResolvedStationOp{
        operation,
        StationGoal{
          command.op_id, operation.order_id, context_.run_id, command.station_id,
          command.amr_id, command.op_type, command.cargo_id}}};
  }

  CheckResult check(const core::CancelNav & command)
  {
    const auto found = context_.state.operations.find(command.op_id);
    if (found == context_.state.operations.end() || !is_nav_type(found->second.op_type)) {
      return "要取消的操作“" + command.op_id + "”在内核中不存在，或不是导航";
    }
    if (!context_.records.find(command.op_id).has_value()) {
      return "外壳没有要取消的操作 " + command.op_id + " 的记录";
    }
    return ResolvedCommand{command};
  }

  CheckResult check(const core::StartTimer & command)
  {
    if (command.timer_id.empty() || command.duration_sec < 0 || command.generation < 0) {
      return "定时器“" + command.timer_id + "”的编号为空，或时长、代次为负";
    }
    const bool is_new_in_batch =
      timers_in_batch_.insert({command.timer_id, command.generation}).second;
    if (!is_new_in_batch || context_.timers.is_registered(command.timer_id, command.generation)) {
      return "定时器“" + command.timer_id + "”代次 " + std::to_string(command.generation) +
             " 重复启动";
    }
    return ResolvedCommand{command};
  }

  CheckResult check(const core::CancelTimer & command)
  {
    if (command.timer_id.empty()) {
      return std::string("要作废的定时器编号为空");
    }
    return ResolvedCommand{command};
  }

  CheckResult check(const core::RaiseAlarm & command)
  {
    // 报警照常输出，内容不全也不能拦下来。
    return ResolvedCommand{command};
  }

private:
  /// 目标命令共同的检查：操作号没有用过，操作和所属订单都在内核中（04 第 4.5 节“重复命令”）。
  /// @return 内核中的操作；不通过时返回原因
  std::variant<core::Operation, std::string> find_new_operation(const std::string & op_id)
  {
    if (op_id.empty()) {
      return std::string("目标命令的操作号为空");
    }
    if (!op_ids_in_batch_.insert(op_id).second || context_.records.find(op_id).has_value()) {
      has_duplicate_goal_ = true;
      return "目标命令重复：操作 " + op_id + " 已经下发过，或在同一批中出现两次";
    }
    const auto operation = context_.state.operations.find(op_id);
    if (operation == context_.state.operations.end()) {
      return "内核中没有操作 " + op_id;
    }
    const std::string & order_id = operation->second.order_id;
    if (order_id.empty() || context_.state.orders.count(order_id) == 0) {
      return "操作 " + op_id + " 所属的订单“" + order_id + "”在内核中不存在";
    }
    return operation->second;
  }

  const PreflightContext & context_;
  std::set<std::string> op_ids_in_batch_;
  std::set<std::pair<std::string, int>> timers_in_batch_;
  bool has_duplicate_goal_ = false;
};

}  // namespace

std::variant<std::vector<ResolvedCommand>, PreflightFailure> check_batch(
  const std::vector<core::Command> & commands, const PreflightContext & context)
{
  BatchChecker checker(context);
  std::vector<ResolvedCommand> resolved;
  for (std::size_t index = 0; index < commands.size(); ++index) {
    const CheckResult result = std::visit(
      [&checker](const auto & command) {return checker.check(command);}, commands.at(index));
    if (std::holds_alternative<std::string>(result)) {
      return PreflightFailure{
        index, std::get<std::string>(result), checker.has_duplicate_goal()};
    }
    resolved.push_back(std::get<ResolvedCommand>(result));
  }
  return resolved;
}

}  // namespace server
}  // namespace wcs
