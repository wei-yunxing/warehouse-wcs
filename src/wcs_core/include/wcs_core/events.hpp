// 外壳投递给内核的事件（03 第 4.2 节）。
//
// M4 才用到的事件（QueryAnswered、RecoveryStarted、RecoveryFinished）暂不定义，
// 到 M4 再加入 Event，避免 M1 的处理函数里出现无用的分支。

#ifndef WCS_CORE__EVENTS_HPP_
#define WCS_CORE__EVENTS_HPP_

#include <limits>
#include <string>
#include <type_traits>
#include <variant>

#include "wcs_core/enums.hpp"

namespace wcs
{
namespace core
{

/// 提交订单（SubmitOrder 服务）。
struct OrderSubmitted
{
  std::string client_request_id;
  std::string source_station;
  std::string dest_station;
  std::string cargo_id;
};

/// 取消订单（CancelOrder 服务）。
struct CancelRequested
{
  std::string order_id;
};

/// 人工核验（ResolveOrder 服务，04 第 3.5 节）。
struct ResolveRequested
{
  std::string order_id;
  // 调用方所针对的那次核验的操作号（期望值），按完整字符串与订单当前操作号比对，
  // 不一致（包括空串）时拒绝（T26）
  std::string active_op_id;
  CargoLocation cargo_location = CargoLocation::UNKNOWN;  // 操作员陈述的货物位置
  bool device_stopped = false;                            // 是否确认相关设备已停止
  bool abort = false;
  std::string note;
};

/// 解除车辆隔离（ReleaseAmr 服务，V04）。
struct ReleaseAmrRequested
{
  std::string amr_id;
  // 调用方所针对的那次隔离的操作号（期望值），按完整字符串与车辆记录的隔离操作号比对，
  // 不一致（包括空串）时拒绝（04 第 3.4 节）
  std::string quarantine_op_id;
  std::string note;
};

/// 导航驱动上报的导航结果。
struct NavFinished
{
  std::string op_id;
  NavResult result = NavResult::FAILED;
  std::string reason;
};

// 驱动把 05 StationOperation 的 code（uint8）原样转换为 StationResultCode，所以枚举的底层类型
// 必须能表示 0–255 的全部取值，否则 0–3 以外的取值传到内核时已经变了，注明的取值就是错的。
// 看 digits（不含符号位的位数）而不看 sizeof：int8_t 也是一个字节，但最大只能表示 127。
static_assert(
  std::numeric_limits<std::underlying_type_t<StationResultCode>>::digits >= 8,
  "StationResultCode must be able to represent every uint8 value (0-255)");

/// 工作站驱动上报的装卸结果。
struct StationFinished
{
  std::string op_id;
  StationResultCode code = StationResultCode::FAULT;
  // 设备说明（05 StationOperation 的 detail），驱动原样传入，可为空。触发 T11、T12、T13、T18、T19
  // 时附在原因末尾（04 第 2 节“最近错误”）。
  // 写 {} 是为了只给出前两个成员的初始化写法仍然有效，且不产生“缺少初始值”的警告。
  std::string detail{};
};

/// 定时器到期。generation 必须原样带回 StartTimer 给出的代次（E3）。
struct TimerFired
{
  std::string timer_id;
  int generation = 0;
};

/// 设备上线（V05、E6）。
struct DeviceOnline
{
  std::string device_id;
};

/// 设备离线（V05、E6）。
struct DeviceOffline
{
  std::string device_id;
};

/// 设备就绪状态变化（V05、E6）。
struct DeviceReadyChanged
{
  std::string device_id;
  bool ready = false;
};

/// 内核能处理的全部事件。处理时用 std::visit，漏掉任何一种编译期就会报错。
using Event = std::variant<
  OrderSubmitted,
  CancelRequested,
  ResolveRequested,
  ReleaseAmrRequested,
  NavFinished,
  StationFinished,
  TimerFired,
  DeviceOnline,
  DeviceOffline,
  DeviceReadyChanged>;

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__EVENTS_HPP_
