// 场景文件解析后的数据结构，以及场景文件中使用的名字与内核枚举的对照（07 第 3 节）。
// 这里只有数据和名字对照，不涉及 yaml-cpp：解析、执行、比对三部分靠这些结构传递内容。

#ifndef SCENARIO_MODEL_HPP_
#define SCENARIO_MODEL_HPP_

#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/orchestrator.hpp"

namespace wcs_test
{

/// initial.amrs 中的一项。
struct ScenarioVehicle
{
  std::string id;
  bool online = true;  // 默认让设备上线、就绪，否则订单永远分配不出去
  bool ready = true;
};

/// initial.stations 中的一项。
struct ScenarioStation
{
  std::string id;
  wcs::core::StationRole role;  // A1 用：能装货、能卸货
  bool online = true;
  bool ready = true;
};

/// 场景的初始状态。params 为空表示不调用 configure，使用默认参数。
struct ScenarioInitial
{
  std::vector<ScenarioVehicle> vehicles;
  std::vector<ScenarioStation> stations;
  std::optional<wcs::core::CoreParams> params;
};

/// expect_reply：服务请求的应答。order_id 为空表示应答中也不应有订单号。
struct ExpectedReply
{
  bool accepted = false;
  wcs::core::ReplyReason reason = wcs::core::ReplyReason::NONE;
  std::optional<std::string> order_id;
};

/// 期望的报警。RaiseAlarm 的原因是长段中文，场景里只写它依据的规格编号（cause）。
struct ExpectedAlarm
{
  std::string order_id;  // 与订单无关的报警为空串
  std::string cause;     // 规格编号，例如 E4、T24
};

/// expect_commands 中的一项。除报警外，字段要全部写出，所以直接复用内核的命令结构。
using ExpectedCommand = std::variant<
  wcs::core::SendNav,
  wcs::core::CancelNav,
  wcs::core::SendStationOp,
  wcs::core::StartTimer,
  wcs::core::CancelTimer,
  ExpectedAlarm>;

/// expect_logged：这一步的事件只被记录、没有改变任何状态时属于哪一种。
enum class LoggedKind
{
  DUPLICATE,  // 重复（E2）
  STALE,      // 过期（E1、E3）
  ABANDONED,  // 已放弃（E4）
  ENDED       // 已结束（E5）
};

/// 场景中的一步：一个输入事件和处理它之后的期望。
struct ScenarioStep
{
  int line = 0;  // 在场景文件中的行号，失败信息用
  wcs::core::Event event;
  std::optional<ExpectedReply> reply;  // 只有服务请求才有
  std::map<std::string, wcs::core::OrderState> order_states;  // 处理后的全部订单
  std::vector<ExpectedCommand> commands;                     // 条数、顺序完全一致
  std::optional<LoggedKind> logged;
  // 下面两项没写时这一步不比较；写了就要列出全部
  std::optional<std::map<std::string, wcs::core::VehicleState>> vehicle_states;
  std::optional<std::map<std::string, std::string>> held;  // 资源编号 -> 持有它的订单号
};

/// expect_final 中的一个订单。
struct ExpectedFinalOrder
{
  wcs::core::OrderState state = wcs::core::OrderState::QUEUED;
  wcs::core::CargoLocation cargo_location = wcs::core::CargoLocation::SOURCE;
};

/// 场景结束时的状态：全部订单、全部车辆、全部持有关系。
struct ExpectedFinal
{
  std::map<std::string, ExpectedFinalOrder> orders;
  std::map<std::string, wcs::core::VehicleState> vehicle_states;
  std::map<std::string, std::string> held;
};

/// 一个场景文件的全部内容。
struct Scenario
{
  std::string name;
  std::vector<std::string> covers;
  ScenarioInitial initial;
  std::vector<ScenarioStep> steps;
  ExpectedFinal final_state;
};

// ---------- 场景文件中的名字与枚举值的对照 ----------
// 名字区分大小写，与内核枚举值的名字相同；站点角色和 expect_logged 除外，取值见各自的说明。

/// 按名字取站点角色，用于 initial.stations 的 role：LOAD、UNLOAD、BOTH。
/// @return 角色；名字不认识时返回空
std::optional<wcs::core::StationRole> station_role_from_name(const std::string & name);

/// 按名字取导航结果，用于 NavFinished 的 result：SUCCEEDED、FAILED、CANCELED。
/// @return 导航结果；名字不认识时返回空
std::optional<wcs::core::NavResult> nav_result_from_name(const std::string & name);

/// 按名字取装卸结果码，用于 StationFinished 的 code：SUCCEEDED、REJECTED、FAILED、FAULT。
/// @return 装卸结果码；名字不认识时返回空
std::optional<wcs::core::StationResultCode> station_result_from_name(const std::string & name);

/// 按名字取工作站操作类型，用于 SendStationOp 的 op_type：只有 LOAD、UNLOAD。
/// @return 操作类型；名字不认识（包括 NAV_SOURCE、NAV_DEST）时返回空
std::optional<wcs::core::OpType> station_op_type_from_name(const std::string & name);

/// 按名字取货物位置，用于核验请求和 expect_final。
/// @return 货物位置；名字不认识时返回空
std::optional<wcs::core::CargoLocation> cargo_location_from_name(const std::string & name);

/// 货物位置的名字，写进失败信息。
/// @return 名字；不是合法枚举值时返回“未知取值 N”
std::string cargo_location_name(wcs::core::CargoLocation value);

/// 按名字取订单状态，用于 expect_state 和 expect_final。
/// @return 订单状态；名字不认识时返回空
std::optional<wcs::core::OrderState> order_state_from_name(const std::string & name);

/// 订单状态的名字，写进失败信息。
/// @return 名字；不是合法枚举值时返回“未知取值 N”
std::string order_state_name(wcs::core::OrderState value);

/// 按名字取车辆状态，用于 expect_vehicles 和 expect_final。
/// @return 车辆状态；名字不认识时返回空
std::optional<wcs::core::VehicleState> vehicle_state_from_name(const std::string & name);

/// 车辆状态的名字，写进失败信息。
/// @return 名字；不是合法枚举值时返回“未知取值 N”
std::string vehicle_state_name(wcs::core::VehicleState value);

/// 按名字取应答原因，用于 expect_reply 的 reason。
/// @return 应答原因；名字不认识时返回空
std::optional<wcs::core::ReplyReason> reply_reason_from_name(const std::string & name);

/// 应答原因的名字，写进失败信息，也用来核对 covers 中的 A 编号。
/// @return 名字；不是合法枚举值时返回“未知取值 N”
std::string reply_reason_name(wcs::core::ReplyReason value);

/// 按名字取 expect_logged 的种类，取值是中文：重复、过期、已放弃、已结束。
/// @return 种类；名字不认识时返回空
std::optional<LoggedKind> logged_kind_from_name(const std::string & name);

/// expect_logged 种类的名字，写进失败信息。
/// @return 名字；不是合法枚举值时返回“未知取值 N”
std::string logged_kind_name(LoggedKind value);

}  // namespace wcs_test

#endif  // SCENARIO_MODEL_HPP_
