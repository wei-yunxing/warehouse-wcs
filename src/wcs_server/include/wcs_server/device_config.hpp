// 设备配置 devices.yaml 的读取、校验，以及把设备登记到内核（06 第 8 节，03 第 7 节）。
// 不依赖 ROS。

#ifndef WCS_SERVER__DEVICE_CONFIG_HPP_
#define WCS_SERVER__DEVICE_CONFIG_HPP_

#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/orchestrator.hpp"

namespace wcs
{
namespace server
{

/// 车辆去一个工作站时的导航目标：map 坐标系，x、y 单位米，yaw 单位弧度。
struct StationPose
{
  double x = 0.0;
  double y = 0.0;
  double yaw = 0.0;
};

/// 一个工作站。
struct StationConfig
{
  std::string id;
  core::StationRole role;
  StationPose pose;
};

/// devices.yaml 的内容，两项都保持文件中的次序。
struct DeviceConfig
{
  std::vector<StationConfig> stations;
  std::vector<std::string> amr_ids;
};

/// 一条设备配置错误。
struct DeviceConfigError
{
  std::string path;         // 配置文件路径
  std::optional<int> line;  // 行号，从 1 起；取不到时为空
  std::string reason;       // 给人看的中文原因
};

/// 要么是完整的配置，要么是错误列表（非空）。
using DeviceConfigResult = std::variant<DeviceConfig, std::vector<DeviceConfigError>>;

/// 按 06 第 8.2 节校验配置文件的内容。
///
/// 空文件、YAML 语法错误和写法问题（多文档、锚点、别名、空值写法、标签）只报一条。
/// 之后的字段错误全部收集，按发现的次序返回。
///
/// @param text 文件的全部内容
/// @param path 文件路径，只写进错误信息
DeviceConfigResult parse_device_config(const std::string & text, const std::string & path);

/// 读取文件并校验。读不到文件时返回一条没有行号的错误。
DeviceConfigResult load_device_config(const std::string & path);

/// 按文件次序向内核登记设备，先工作站、后车辆，第一个失败就返回。
///
/// 配置校验通过后登记不应失败；失败属于程序错误，由调用方报告并以非零状态退出。
///
/// @return 成功时为空；失败时返回带编号的中文原因
std::optional<std::string> register_devices(
  core::Orchestrator & orchestrator, const DeviceConfig & config);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__DEVICE_CONFIG_HPP_
