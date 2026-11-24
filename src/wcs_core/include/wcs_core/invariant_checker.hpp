// 不变量检查器（04 第 8 节）：核对一次 handle 前后的内核状态与处理结果。
//
// 只读：只复制和比较，不修改内核状态（ADR-02）。不依赖 gtest，也不依赖 ROS（NFR-03）：
// 每项检查返回违反列表，为空表示满足，如何处理由调用方决定。
// 测试中由检查入口在每次 handle 后调用，违反即测试失败（03 第 6 节的错误出口）；
// 运行时如何使用见 Q15。
//
// 目前的检查项：变更集与内存是否相同、变更集是否完整。

#ifndef WCS_CORE__INVARIANT_CHECKER_HPP_
#define WCS_CORE__INVARIANT_CHECKER_HPP_

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"

namespace wcs
{
namespace core
{

/// 一次 handle 之前或之后的内核状态副本，是检查器的输入。
///
/// 复制而不直接读 Orchestrator，有两个原因：处理前的状态在 handle 之后就没有了，
/// 而“变更集是否完整”等核对必须拿处理前后对比；测试也能直接构造 ResourceManager 的接口
/// 做不出来的状态（例如车辆 ASSIGNED 却没有持有者），用来验证检查器本身。
/// 不叫 Snapshot：这个名字留给 M4 的 restore。
/// 工作站的在线、就绪标志不复制：它们不进变更集（Q25），检查器也不核对。
struct CoreStateCopy
{
  std::map<std::string, Order> orders;          // 订单号 -> 订单
  std::map<std::string, Operation> operations;  // 操作号 -> 操作
  std::map<std::string, Vehicle> vehicles;      // 车辆编号 -> 车辆
  // 资源编号 -> 持有它的订单号。没有持有者的资源不在表里（与 ResourceManager 的持有者表相同）
  std::map<std::string, std::string> amr_owners;
  std::map<std::string, std::string> station_owners;
  int next_order_seq = 1;                       // 下一个订单序号（06 meta 表）
};

/// 复制 Orchestrator 当前的状态。只读，不改任何东西。
CoreStateCopy copy_core_state(const Orchestrator & orchestrator);

/// 按持有者表汇总一个订单持有的资源，口径与 ResourceManager::held_by 相同：
/// 车辆取编号排在最后的那一台（正常最多一台），工作站按编号排序。
/// @return 订单号为空或什么都不持有时返回空结构
HeldResources held_resources_of(const CoreStateCopy & state, const std::string & order_id);

/// 检查项。I 编号对应 04 第 8 节；变更集的两项对应 06 第 3 节“一次 handle 一个事务”：
/// 外壳只按变更集写库，变更集与内存不一致或有遗漏，重启后恢复出来的状态就和内存不同。
enum class InvariantCheck
{
  CHANGES_MATCH_MEMORY,  // 变更集中的每一项与处理后的内存相同
  CHANGES_COMPLETE       // 处理前后有变化的内容都出现在变更集中
};

/// 检查项的名字，写进失败信息。
/// @return 名字；枚举值不是合法取值时返回“未知检查项”
std::string_view invariant_check_name(InvariantCheck check);

/// 一条违反记录。字段的用途是让人能直接定位问题，不用再去猜。
struct InvariantViolation
{
  InvariantCheck check = InvariantCheck::CHANGES_MATCH_MEMORY;
  // 涉及的对象，例如“changes.orders[ORD-000001] 的字段 state”“订单 ORD-000001”
  std::string subject;
  // 第几条事件记录（从 1 起，即 changes.events 的下标加一）；与事件记录无关时为空
  std::optional<std::size_t> record_number;
  std::string expected;  // 期望的情况
  std::string actual;    // 实际的情况
};

/// 把违反记录写成一行文字：检查项、对象、第几条事件记录、期望与实际。
std::string describe_violation(const InvariantViolation & violation);

/// 两个对象的一处不同：字段名，以及两边的值（写成文字，字符串带引号，无值写 null）。
struct FieldDifference
{
  std::string field;
  std::string left;
  std::string right;
};

/// 逐字段比较两个订单，返回全部不同的字段（按结构体中的声明顺序）；完全相同时返回空。
/// 不给 Order 加比较运算符（09 第 2.3 节禁止运算符重载），所以单独写比较函数。
/// Order 增加字段时，这里必须同步增加，否则新字段的差异发现不了。
std::vector<FieldDifference> differing_order_fields(const Order & left, const Order & right);

/// 逐字段比较两个操作，规则同 differing_order_fields。
std::vector<FieldDifference> differing_operation_fields(
  const Operation & left, const Operation & right);

/// 逐字段比较两辆车，规则同 differing_order_fields。
std::vector<FieldDifference> differing_vehicle_fields(const Vehicle & left, const Vehicle & right);

/// 逐字段比较两份持有资源，规则同 differing_order_fields。
std::vector<FieldDifference> differing_held_resources_fields(
  const HeldResources & left, const HeldResources & right);

/// 事件的类型名，与事件记录 trigger 的写法相同（例如 "NavFinished"）。
/// 检查器自己写这张对照表，不取生产代码里的字符串。
std::string event_type_name(const Event & event);

/// 事件的类型名和关键字段，写进失败信息，例如 "NavFinished op_id=\"ORD-000001-01-NAV_SOURCE\""。
std::string describe_event(const Event & event);

/// 变更集与内存相同：changes.orders、operations、vehicles 的每一项，与处理后内存中同一键的对象
/// 逐字段相同；changes.holdings 的每一项与处理后该订单持有的资源相同；
/// changes.next_order_seq 有值时与内存相同。变更集中的键在内存中找不到也算违反。
/// @param after 处理后的状态
std::vector<InvariantViolation> check_changes_match_memory(
  const HandleResult & result, const CoreStateCopy & after);

/// 变更集完整：处理前后有变化（包括新增）的订单、操作、车辆、各订单持有的资源和
/// next_order_seq，都必须出现在变更集中；处理后消失的订单、操作、车辆无法写进变更集，也算违反。
/// 没有变化却出现在变更集中不算错误（例如设备状态事件写入的车辆）。
std::vector<InvariantViolation> check_changes_complete(
  const CoreStateCopy & before, const HandleResult & result, const CoreStateCopy & after);

/// 依次执行全部检查项，返回全部违反记录（按检查项的顺序）。
std::vector<InvariantViolation> check_after_handle(
  const CoreStateCopy & before, const HandleResult & result, const CoreStateCopy & after);

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__INVARIANT_CHECKER_HPP_
