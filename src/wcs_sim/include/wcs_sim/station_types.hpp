// station_sim 各部分共用的类型：装卸目标、结果码、对 TransferCargo 的调用。
// 数值与 05 第 1.3 节的接口定义相同，但不包含 ROS 生成的头文件，判断逻辑才能脱离 ROS 测试。

#ifndef WCS_SIM__STATION_TYPES_HPP_
#define WCS_SIM__STATION_TYPES_HPP_

#include <cstdint>
#include <string>

namespace wcs
{
namespace sim
{

/// 装卸类型的取值，与 05 第 1.3 节 StationOperation 的常量相同。
/// 不定义成枚举：目标中可能是任何值，要按原值写进日志。
constexpr std::uint8_t OP_TYPE_LOAD = 1;
constexpr std::uint8_t OP_TYPE_UNLOAD = 2;

/// 结果码，数值与 05 第 1.3 节 StationOperation 的常量相同。
enum class StationResultCode : std::uint8_t
{
  SUCCEEDED = 0,
  REJECTED = 1,  // 未执行
  FAILED = 2,    // 执行失败且无物理效果
  FAULT = 3      // 可能产生了部分物理效果
};

/// QueryOperation 的答复状态，数值与 05 第 1.3 节的接口定义相同。
enum class StationQueryStatus : std::uint8_t
{
  NOT_FOUND = 0,  // 只说明本工作站的操作表中没有
  RUNNING = 1,
  SUCCEEDED = 2,
  FAILED = 3,  // 包括“已拒绝，未执行”
  FAULT = 4
};

/// 一个装卸目标的内容，全部是收到的原值，不保证合法。
struct StationGoal
{
  std::string op_id;
  std::string run_id;
  std::string order_id;
  std::uint8_t op_type = 0;
  std::string cargo_id;
  std::string amr_id;
};

/// 对 TransferCargo 的一次调用。
struct TransferCall
{
  std::string op_id;
  std::int64_t call_no = 0;  // 本操作第几次调用，从 1 起
  std::string cargo_id;
  std::string from_location;
  std::string to_location;
};

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__STATION_TYPES_HPP_
