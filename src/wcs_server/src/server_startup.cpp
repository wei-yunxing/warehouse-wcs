// 启动准备的实现。

#include "wcs_server/server_startup.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "wcs_server/check_log_records.hpp"
#include "wcs_server/params_file.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 写成“路径:行:列：参数名：原因”，没有的部分不写。
std::string describe_error(const ParamsError & error)
{
  std::string text = error.path;
  if (error.line.has_value()) {
    text += ":" + std::to_string(error.line.value());
    if (error.column.has_value()) {
      text += ":" + std::to_string(error.column.value());
    }
  }
  if (!error.name.empty()) {
    text += "：" + error.name;
  }
  return text + "：" + error.reason;
}

/// 写成“路径:行：原因”，没有行号时不写。
std::string describe_error(const DeviceConfigError & error)
{
  std::string text = error.path;
  if (error.line.has_value()) {
    text += ":" + std::to_string(error.line.value());
  }
  return text + "：" + error.reason;
}

ParseResult load_startup_params(const std::string & path)
{
  const std::variant<std::string, ParamsError> content = read_params_file(path);
  if (const ParamsError * error = std::get_if<ParamsError>(&content)) {
    return std::vector<ParamsError>{*error};
  }
  return parse_startup_params(std::get<std::string>(content), path);
}

/// 写开头的两条记录并刷新。@return 失败时返回原因
std::optional<std::string> write_opening_records(CheckLog & log, const DeviceConfig & devices)
{
  // 不经过 CheckRecorder：它锁存的失败用来在运行期间停止受理，启动阶段的失败是启动失败。
  for (const CheckLogRecord & record : {make_start_record(), make_devices_record(devices)}) {
    if (!log.write(record.kind, record.fields)) {
      return "核对日志写不进开头的记录 " + record.kind;
    }
  }
  if (!log.flush()) {
    return "核对日志开头的记录刷新失败";
  }
  return std::nullopt;
}

}  // namespace

PreparedServer::PreparedServer(
  const ServerArguments & arguments_value, const StartupConfig & params_value,
  const DeviceConfig & devices_value, const std::string & run_id_value, SystemCalls & system,
  const CheckLog::ErrorReporter & report_error)
: arguments(arguments_value),
  params(params_value),
  devices(devices_value),
  run_id(run_id_value),
  log(arguments_value.log_dir, run_id_value, system, report_error),
  recorder(
    [this](const CheckLogRecord & record) {return log.write(record.kind, record.fields);})
{
}

std::variant<std::unique_ptr<PreparedServer>, StartupFailure> prepare_server(
  const StartupInputs & inputs, OrchestratorLock & lock, const RandomSource & random_source,
  SystemCalls & system, const CheckLog::ErrorReporter & report_error)
{
  const auto arguments = parse_command_line(inputs.arguments);
  if (const CommandLineError * error = std::get_if<CommandLineError>(&arguments)) {
    return StartupFailure{{error->reason}};
  }
  const ServerArguments & paths = std::get<ServerArguments>(arguments);

  const auto location = resolve_lock_location(inputs.home, inputs.domain_id);
  if (const LockError * error = std::get_if<LockError>(&location)) {
    return StartupFailure{{error->reason}};
  }
  const std::optional<LockError> lock_error = lock.acquire(std::get<LockLocation>(location));
  if (lock_error.has_value()) {
    return StartupFailure{{lock_error->reason}};
  }

  const ParseResult params = load_startup_params(paths.params_path);
  const DeviceConfigResult devices = load_device_config(paths.devices_path);
  StartupFailure config_failure;
  if (const auto * errors = std::get_if<std::vector<ParamsError>>(&params)) {
    for (const ParamsError & error : *errors) {
      config_failure.reasons.push_back(describe_error(error));
    }
  }
  if (const auto * errors = std::get_if<std::vector<DeviceConfigError>>(&devices)) {
    for (const DeviceConfigError & error : *errors) {
      config_failure.reasons.push_back(describe_error(error));
    }
  }
  if (!config_failure.reasons.empty()) {
    return config_failure;
  }

  const auto run_id = generate_run_id(random_source);
  if (const RunIdError * error = std::get_if<RunIdError>(&run_id)) {
    return StartupFailure{{error->reason}};
  }

  auto prepared = std::make_unique<PreparedServer>(
    paths, std::get<StartupConfig>(params), std::get<DeviceConfig>(devices),
    std::get<std::string>(run_id), system, report_error);

  // 校验通过之后，这两步不应失败；失败是程序自身的错误，同样算启动失败（06 第 8.2 节）。
  const std::optional<ParamsError> kernel_error =
    apply_kernel_params(prepared->orchestrator, prepared->params, paths.params_path);
  if (kernel_error.has_value()) {
    return StartupFailure{{describe_error(kernel_error.value())}};
  }
  const std::optional<std::string> register_error =
    register_devices(prepared->orchestrator, prepared->devices);
  if (register_error.has_value()) {
    return StartupFailure{{register_error.value()}};
  }

  const std::optional<std::string> open_error = prepared->log.open();
  if (open_error.has_value()) {
    return StartupFailure{{open_error.value()}};
  }
  const std::optional<std::string> write_error =
    write_opening_records(prepared->log, prepared->devices);
  if (write_error.has_value()) {
    return StartupFailure{{write_error.value()}};
  }
  return prepared;
}

}  // namespace server
}  // namespace wcs
