// 内核用到的全部枚举。枚举值与 04 规格中的状态名保持一致，方便对照。

#ifndef WCS_CORE__ENUMS_HPP_
#define WCS_CORE__ENUMS_HPP_

#include <optional>
#include <string_view>

namespace wcs
{
namespace core
{

/// 订单状态（04 第 2 节）。
/// “等待重试”不是单独的状态：它是 TO_SOURCE 等状态下“没有处于 ISSUED 的操作”的情形。
enum class OrderState
{
  QUEUED,
  TO_SOURCE,
  LOADING,
  TO_DEST,
  UNLOADING,
  CANCELING,
  NEEDS_RECONCILIATION,
  COMPLETED,  // 终态
  FAILED,     // 终态
  CANCELED    // 终态
};

/// 车辆状态（04 第 2.1 节）。在线、就绪是另外两个标志，不在这里。
enum class VehicleState
{
  AVAILABLE,
  ASSIGNED,
  QUARANTINED
};

/// 操作类型（04 第 1 节、第 4.1 节）。
enum class OpType
{
  NAV_SOURCE,
  LOAD,
  NAV_DEST,
  UNLOAD
};

/// 操作状态（04 第 4.2 节）。
/// 设备“被拒”和“失败”在这里都记为 FAILED；两者的区别保存在 TerminalResult 中。
enum class OperationStatus
{
  ISSUED,
  SUCCEEDED,
  FAILED,
  CANCELED,
  UNDETERMINED,
  ABANDONED
};

/// 货物位置（编排器认为的，04 第 1 节）。
enum class CargoLocation
{
  SOURCE,
  AMR,
  DEST,
  UNKNOWN
};

/// 终结结果：设备对一个操作给出的最终答复（04 第 1 节）。
/// RUNNING、NOT_FOUND 和“设备不可达”不是终结结果，所以不在这里。
/// 记录第一个被接受的终结结果，E2 靠它判断“重复”（04 第 3.1 节）。
enum class TerminalResult
{
  SUCCEEDED,
  FAILED,
  REJECTED,
  FAULT,
  CANCELED
};

/// 导航驱动上报的结果（03 第 4.2 节 NavFinished）。
enum class NavResult
{
  SUCCEEDED,
  FAILED,
  CANCELED
};

/// 工作站驱动上报的结果码（03 第 4.2 节 StationFinished）。
/// 数值与 05 StationOperation 的结果码相同，不能改：驱动把动作结果中的 code（uint8）原样转换为
/// 本枚举，不先判断取值，数值不一致时结果会被认错。
/// 0–3 以外的取值由内核按 FAULT 参与判断，并在原因中注明（04 第 3.1 节、09 第 2.5 节）。
enum class StationResultCode
{
  SUCCEEDED = 0,
  REJECTED = 1,
  FAILED = 2,
  FAULT = 3
};

/// 返回操作类型的名字，例如 "NAV_SOURCE"，用于拼接操作号（04 第 1.1 节）。
/// @return 名字；枚举值不是合法取值（例如从整数强转而来）时返回空。
std::optional<std::string_view> op_type_name(OpType type);

/// 订单是否处于终态：COMPLETED、FAILED、CANCELED（04 第 2 节）。
/// 受理规则 A4 用它判断“活动订单”（04 第 1 节：非终态的订单）。
/// order_transition.cpp 的 decide_transition 也把这三个状态并在一起处理（decide_ended），
/// 订单状态增减终态时，两处要同步修改。
/// @return 终态返回 true；枚举值不是合法取值（例如从整数强转而来）时返回 false，
///         即按“活动订单”处理：宁可多拦一件货物，也不放过可能重复的订单（I9）
bool is_terminal(OrderState state);

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__ENUMS_HPP_
