// Orchestrator 测试共用的辅助函数：调用 handle 的检查入口和豁免入口、状态描述、
// 提交与设备上线的便捷封装，以及测试专用友元 OrchestratorTestAccess。

#ifndef ORCHESTRATOR_TEST_SUPPORT_HPP_
#define ORCHESTRATOR_TEST_SUPPORT_HPP_

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"

namespace wcs_test
{

/// 一次 handle 是否通过检查。条件只写在这里，发失败和返回结果的地方都用它。
/// 只判断，不发出测试失败；自身没有失败的情形。
/// @param result     这次处理的结果
/// @param violations 不变量检查器报出的全部违反
/// @return 没有 program_error（不在豁免范围内的程序自身错误，按 Q26 的 M1 过渡做法算测试失败）、
///         也没有违反时返回 true
bool is_handle_check_passed(
  const wcs::core::HandleResult & result,
  const std::vector<wcs::core::InvariantViolation> & violations);

// 没有通过检查（is_handle_check_passed 为 false）时，发出一条非致命失败，
// 依次列出 event_text 和全部问题；通过时什么也不做。
// 只看参数，不碰 Orchestrator，所以能用手工构造的结果和违反列表直接测试。
// 用 ADD_FAILURE 而不用 ASSERT：失败一定会让测试失败，又不依赖中止调用方。
void expect_handle_check_passed(
  const std::string & event_text, const wcs::core::HandleResult & result,
  const std::vector<wcs::core::InvariantViolation> & violations);

/// 一次经检查入口的处理：结果、检查时用的处理前后状态，以及这一次是否通过检查。
struct CheckedHandle
{
  wcs::core::HandleResult result;
  wcs::core::CoreStateCopy before;
  wcs::core::CoreStateCopy after;
  // 只反映这一次调用。不能用 gtest 的 HasFailure 代替：它累计整个测试，
  // 之前任何一处失败都会算到这一次头上。
  bool has_passed = false;
};

/// 检查入口：测试中调用 handle 一律经过这里（故障注入后的那一次用下面的豁免入口）。
/// 复制处理前的状态、调用 handle、复制处理后的状态，再交给 expect_handle_check_passed 判定。
/// 没有通过检查时发出一条非致命失败，测试因此失败，但不中止调用方，照常返回。
/// @param orchestrator 要处理事件的内核
/// @param event        输入事件
/// @return 处理结果和处理前后的状态；has_passed 表示这一次是否通过检查
CheckedHandle handle_with_check(
  wcs::core::Orchestrator & orchestrator, const wcs::core::Event & event);

/// 检查入口真正运行了多少次不变量检查（check_after_handle）。
/// 用来验证某段代码确实经过检查入口。没有失败的情形。
/// @return 本测试程序到目前为止的次数；一直累加，测试只看调用前后的差值
std::size_t checked_handle_count();

// 检查入口的简便写法，只返回 handle 的结果，用法与直接调用 handle 相同。
wcs::core::HandleResult handle_and_check(
  wcs::core::Orchestrator & orchestrator, const wcs::core::Event & event);

// 豁免入口：只用于借助 OrchestratorTestAccess 改坏内部状态之后的那一次 handle。
// 这次处理应当发现程序自身错误，此时的状态不在检查范围内，所以不做不变量检查和变更集核对；
// 只要求 program_error 为 true，防止把豁免用在没有出错的调用上。
// 测试自己对 program_error、应答、没写入状态的断言照常保留。
wcs::core::HandleResult handle_exempt_after_fault_injection(
  wcs::core::Orchestrator & orchestrator, const wcs::core::Event & event);

// 把 Orchestrator 的全部可观察状态拼成一个字符串：参数、下一个订单序号，
// 以及订单、操作、车辆、工作站的每一个字段（含车辆和工作站的持有者、工作站的角色）。
// 处理事件前后各拼一次，相等就说明什么都没有变。
// 用字符串比较，是因为 Order、Vehicle 等结构没有（也不需要）比较运算符。
// 字符串带引号并转义；optional 无值写 null（不带引号），所以无值与任何真实字符串都不同。
std::string describe_state(const wcs::core::Orchestrator & orchestrator);

wcs::core::OrderSubmitted make_submit(
  const std::string & client_request_id, const std::string & source_station,
  const std::string & dest_station, const std::string & cargo_id);

// 提交一个应被受理的请求，返回分到的订单号；没被受理时返回空串，并让测试失败。
std::string submit_accepted(
  wcs::core::Orchestrator & orchestrator, const wcs::core::OrderSubmitted & event);

// 让设备上线并就绪（走真实的事件处理，不绕过 handle）。调度测试也用它。
void bring_up(wcs::core::Orchestrator & orchestrator, const std::string & device_id);

// 调度测试用的设备：车辆 robot1；STATION_A、STATION_C 能装货；STATION_B、STATION_D 能卸货。
// 比 register_devices 多一个只能卸货的站点，这样可以同时排两个互不冲突的订单（A->B、C->D）。
void register_scheduling_devices(wcs::core::Orchestrator & orchestrator, bool add_robot = true);

// 让 robot1 和四个站点全部上线并就绪。
void bring_up_all(wcs::core::Orchestrator & orchestrator);

// 设备就绪状态变化事件。send_ready 用它构造事件，故障注入后的那一次 handle
// 用豁免入口时也用它，两处构造出的事件相同。
wcs::core::DeviceReadyChanged make_ready(const std::string & device_id, bool ready);

wcs::core::HandleResult send_online(
  wcs::core::Orchestrator & orchestrator, const std::string & device_id);

wcs::core::HandleResult send_ready(
  wcs::core::Orchestrator & orchestrator, const std::string & device_id, bool ready);

// 结果里恰好有一条命令且是 SendNav 时返回它，否则返回空指针。
const wcs::core::SendNav * only_send_nav(const wcs::core::HandleResult & result);

// 下面两个函数核对订单的最近错误（04 第 2 节“最近错误”）。返回 AssertionResult，
// 调用处写 EXPECT_TRUE(...)，失败时行号指向调用处；失败信息逐处写明哪里不符、实际值和期望值。
// 期望值由测试写成完整的字面量，不从记录里复制，否则核对不出原因写错。

// 本次处理执行了一次异常转移：按 order_id 找到的事件记录恰好一条（同一次处理中其他订单的记录，
// 例如调度产生的 T03，不算在内），并且内存中的订单（find_order）、changes.orders 中的订单
// 这两处的 last_error，以及这条记录的 reason，都与 expected 逐字相等。
::testing::AssertionResult last_error_written(
  const wcs::core::Orchestrator & orchestrator, const wcs::core::HandleResult & result,
  const std::string & order_id, const std::string & expected);

// 本次处理没有改变最近错误：内存中订单的 last_error 与 old_value 逐字相等（都无值也算相等）；
// 订单如果在 changes.orders 中，那里的 last_error 也必须与 old_value 相等。
::testing::AssertionResult last_error_kept(
  const wcs::core::Orchestrator & orchestrator, const wcs::core::HandleResult & result,
  const std::string & order_id, const std::optional<std::string> & old_value);

}  // namespace wcs_test

namespace wcs
{
namespace core
{

class OrchestratorTestAccess
{
public:
  static Order & order(Orchestrator & orchestrator, const std::string & order_id);

  static Operation & operation(Orchestrator & orchestrator, const std::string & op_id);

  static ResourceManager & resources(Orchestrator & orchestrator);

  // 直接在持有者表中写一项，不经过登记检查（ResourceManager 的公开接口会先检查设备是否登记）。
  // 用来构造只存在于持有者表中的条目，验证不变量检查器的状态复制。
  static void set_amr_owner(
    Orchestrator & orchestrator, const std::string & amr_id, const std::string & order_id);

  static void set_station_owner(
    Orchestrator & orchestrator, const std::string & station_id, const std::string & order_id);

  // 直接改资源管理器中某台车辆记录的隔离操作号（缺失或任意值），不经过任何检查。
  // 只用来构造内核数据损坏（隔离中的车没有操作号），验证解除隔离入口的内核数据检查；
  // 车辆未登记时抛异常，测试随即失败。
  static void set_vehicle_quarantine_op_id(
    Orchestrator & orchestrator, const std::string & amr_id, std::optional<std::string> op_id);

  // 直接改“下一个订单序号”，用来测试序号上限（04 第 1.1 节）。
  static void set_next_order_seq(Orchestrator & orchestrator, int next_order_seq);

  static HandleResult make_internal_error_result(
    const std::string & trigger, const std::string & detail);

  static void finish_handle(Orchestrator & orchestrator, HandleResult & result);
};

}  // namespace core
}  // namespace wcs

#endif  // ORCHESTRATOR_TEST_SUPPORT_HPP_
