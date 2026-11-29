// 场景期望与实际结果的比对（07 第 3 节）。纯函数：只看参数，不执行场景、不读文件，
// 所以能用手工构造的数据直接测试。
//
// 比对规则：
// - 应答：accepted、reason、order_id 三项；期望中没有应答时要求实际也没有，order_id 同理；
// - 订单状态：期望与处理后的全部订单比对，多一个、少一个、状态不同都算差异；
// - 命令：条数、顺序、类型和每个字段完全一致；报警只比 order_id，并要求实际原因以
//   “事件类型名：cause：”开头，后面的文字不比；
// - expect_logged：写了，这一步必须是对应的那一种“只记录”，记录关联的订单和状态要对得上；
//   “过期”按事件类型只认一个编号：设备结果是 E1，定时器是 E3。
//   写“已结束”时，车辆不能正因这个导航操作而隔离：那时应当按 V04 解除隔离，而不是只记录。
//   没写，则不能是任何一种“只记录”，任何一条记录也不能是重复、过期、已放弃或已结束
//   （这几种本就不该改变任何状态）；唯一的例外是导航结果按 V04 解除车辆隔离，
//   条件见实现中 why_not_release 的说明；
// - 车辆状态、持有者：写了才比，写了就要列全；同一编号同时在车辆和工作站的持有者表中算差异。

#ifndef SCENARIO_COMPARE_HPP_
#define SCENARIO_COMPARE_HPP_

#include <string>
#include <vector>

#include "scenario_model.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"

namespace wcs_test
{

/// 比对一步。输入事件取 step.event。
/// @param step   这一步的输入事件和期望
/// @param before 处理前的状态
/// @param result 这次处理的结果
/// @param after  处理后的状态
/// @return 全部差异，每项一句话；为空表示完全符合
std::vector<std::string> compare_step(
  const ScenarioStep & step, const wcs::core::CoreStateCopy & before,
  const wcs::core::HandleResult & result, const wcs::core::CoreStateCopy & after);

/// 比对场景结束时的状态：全部订单的状态和货物位置、全部车辆状态、全部持有关系。
/// @return 全部差异；为空表示完全符合
std::vector<std::string> compare_final(
  const ExpectedFinal & expected, const wcs::core::CoreStateCopy & after);

}  // namespace wcs_test

#endif  // SCENARIO_COMPARE_HPP_
