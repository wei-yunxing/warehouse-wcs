// 内核的数据结构：订单、操作、车辆、工作站。
// 字段对应 06 数据模型的 orders、operations、vehicles 表；Station 没有对应的表。
//
// 这里没有创建时间、更新时间、首次下发时间：内核不读时钟（ADR-01），
// 这些时间由外壳在写库时填入。

#ifndef WCS_CORE__MODELS_HPP_
#define WCS_CORE__MODELS_HPP_

#include <optional>
#include <string>

#include "wcs_core/enums.hpp"

namespace wcs
{
namespace core
{

/// 订单（04 第 2 节，06 orders 表）。
struct Order
{
  std::string order_id;           // ORD-000001
  std::string client_request_id;  // 提交幂等（T02）
  std::string source_station;
  std::string dest_station;
  std::string cargo_id;
  OrderState state = OrderState::QUEUED;
  CargoLocation cargo_location = CargoLocation::SOURCE;
  std::optional<std::string> amr_id;        // 分配到的 AMR，未分配为空
  std::optional<std::string> active_op_id;  // 当前操作号，没有当前操作时为空
  int current_round = 1;                    // 轮次，从 1 开始（04 第 1.2 节）
  int next_op_seq = 1;                      // 订单内下一个操作序号，永不回退（04 第 1.1 节）
  // 定时器代次；初值为 0，按 E3 在同一次 handle 中对同一订单合计至多加一
  int timer_generation = 0;
  // 最近一次异常转移的事件记录原因全文（04 第 2 节“最近错误”），是历史记录，
  // 不表示订单当前仍有故障。订单创建时为空，之后只在异常转移时改写，从不清空
  std::optional<std::string> last_error;
};

/// 操作：发给某台设备的一个动作（04 第 4 节，06 operations 表）。
/// 是否幂等由 op_type 决定（04 第 4.1 节），不单独存字段。
struct Operation
{
  std::string op_id;      // ORD-000001-03-LOAD
  std::string order_id;
  std::string device_id;  // AMR 或工作站的编号
  OpType op_type = OpType::NAV_SOURCE;
  int round = 1;          // 所属轮次
  int attempt = 1;        // 本轮内同一操作类型的第几次尝试（04 第 1.2 节）
  OperationStatus status = OperationStatus::ISSUED;
  // 第一个被接受的终结结果，未收到时为空；E2 靠它区分“FAULT 后转人工”和“硬超时后转人工”
  std::optional<TerminalResult> terminal_result;
};

/// 车辆（04 第 2.1 节，06 vehicles 表）。
struct Vehicle
{
  std::string amr_id;
  VehicleState state = VehicleState::AVAILABLE;
  bool online = false;  // 设备在线
  bool ready = false;   // 设备报告可以接受新任务
  // 隔离前那个导航操作的操作号，仅 QUARANTINED 时有值（V04）
  std::optional<std::string> quarantine_op_id;
};

/// 工作站（04 第 6 节“工作站空闲”：没有被活动订单持有，且在线、就绪）。
/// 谁持有工作站由 ResourceManager 记录，不放在这里，保证持有者只有一份记录（I2）。
struct Station
{
  std::string station_id;
  bool online = false;  // 设备在线
  bool ready = false;   // 设备报告可以接受新任务
};

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__MODELS_HPP_
