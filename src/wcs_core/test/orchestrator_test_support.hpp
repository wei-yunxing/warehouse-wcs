// Orchestrator 测试共用的辅助函数：状态描述、提交与设备上线的便捷封装、
// 以及测试专用友元 OrchestratorTestAccess。

#ifndef ORCHESTRATOR_TEST_SUPPORT_HPP_
#define ORCHESTRATOR_TEST_SUPPORT_HPP_

#include <string>

#include "wcs_core/commands.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"

namespace wcs_test
{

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

wcs::core::HandleResult send_online(
  wcs::core::Orchestrator & orchestrator, const std::string & device_id);

wcs::core::HandleResult send_ready(
  wcs::core::Orchestrator & orchestrator, const std::string & device_id, bool ready);

// 结果里恰好有一条命令且是 SendNav 时返回它，否则返回空指针。
const wcs::core::SendNav * only_send_nav(const wcs::core::HandleResult & result);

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

  // 读“下一个订单序号”：它是私有成员，describe_state 要把它放进描述。
  static int next_order_seq(const Orchestrator & orchestrator);

  // 直接改“下一个订单序号”，用来测试序号上限（04 第 1.1 节）。
  static void set_next_order_seq(Orchestrator & orchestrator, int next_order_seq);

  static HandleResult make_internal_error_result(
    const std::string & trigger, const std::string & detail);

  static void finish_handle(Orchestrator & orchestrator, HandleResult & result);
};

}  // namespace core
}  // namespace wcs

#endif  // ORCHESTRATOR_TEST_SUPPORT_HPP_
