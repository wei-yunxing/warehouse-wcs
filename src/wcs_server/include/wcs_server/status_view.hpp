// GetOrder、GetAmr 的应答内容（05 第 1.3 节）。
//
// 只读取内核状态的副本和外壳的操作记录，不改动任何状态，也不判断系统是否已停止受理：
// 停止期间照常回答，读到的是冻结的内核状态（04 第 4.6 节）。
// 发现的损坏写在 damages 中，由调用方交给 EventProcessor::report_problems。

#ifndef WCS_SERVER__STATUS_VIEW_HPP_
#define WCS_SERVER__STATUS_VIEW_HPP_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/operation_records.hpp"

namespace wcs
{
namespace server
{

/// GetOrder 的应答，字段与 05 相同；damages 不对外。
struct OrderView
{
  bool is_found = false;
  std::string state;
  std::string amr_id;        // 这张订单当前持有的车辆，没有为空
  std::string active_op_id;  // 记录完好时原样给出，可能是历史操作号
  std::string cargo_location;
  std::string last_error;
  std::vector<std::string> unavailable_fields;  // 对外的字段名，按消息定义中的顺序
  std::vector<std::string> damages;             // 每处损坏的说明，带原始值
};

/// GetAmr 的应答，字段与 05 相同；damages 不对外。
struct AmrView
{
  bool is_found = false;
  std::string state;
  bool is_online = false;
  bool is_ready = false;
  std::string order_id;          // 持有这台车的订单，没有为空
  std::string quarantine_op_id;  // 不在隔离中时为空
  // 数值与 05 的 SEND_STATE_* 相同：1–5 取自 SendStage，0 表示不适用或不可用。
  std::uint8_t quarantine_op_send_state = 0;
  std::vector<std::string> unavailable_fields;
  std::vector<std::string> damages;
};

/// 订单号为空或不存在时，is_found 为 false，其余为空。
OrderView make_order_view(const core::CoreStateCopy & state, const std::string & order_id);

/// 车辆编号为空或未登记时，is_found 为 false，其余为空、false 或 0。
///
/// 两个参数须在同一次回调内取得，中间不处理其他事件，才是同一时刻的内容（04 第 3.4 节）。
AmrView make_amr_view(
  const core::CoreStateCopy & state, const OperationRecords & records,
  const std::string & amr_id);

/// 内核状态读不出来（复制时抛出异常）时的应答：全部字段都列为不可用，包括 found。
OrderView make_unreadable_order_view();
AmrView make_unreadable_amr_view();

/// 核实隔离操作在内核中的关联：操作号非空，所指操作存在、是导航、所属订单存在、
/// 执行设备是本车（05 第 1.3 节，GetAmr 和 DeviceStatus 共用）。
/// @return 有问题时返回说明，带原始值；没有问题时返回 std::nullopt
std::optional<std::string> find_quarantine_op_problem(
  const core::CoreStateCopy & state, const std::string & amr_id, const std::string & op_id);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__STATUS_VIEW_HPP_
