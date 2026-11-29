// 场景的执行（07 第 3 节）：按 initial 建好内核和设备，逐步处理事件并比对期望。
// 所有事件都经检查入口 handle_with_check，即每一步之后都运行不变量检查器（07 第 1 节 L2）。

#ifndef SCENARIO_RUNNER_HPP_
#define SCENARIO_RUNNER_HPP_

#include <functional>
#include <string>
#include <vector>

#include "orchestrator_test_support.hpp"
#include "scenario_model.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/orchestrator.hpp"

namespace wcs_test
{

/// 处理一个事件并检查的函数，形式与检查入口 handle_with_check 相同。
using CheckedHandler =
  std::function<CheckedHandle(wcs::core::Orchestrator &, const wcs::core::Event &)>;

/// 执行一个已解析的场景。
///
/// 顺序：登记车辆和工作站 -> 有 params 时设置内核参数 -> 按文件顺序让设备上线、就绪
/// （走真实的设备事件，这些事件不应产生命令和应答）-> 逐步执行 -> 比对最终状态 ->
/// 核对 covers：声明的 T、E 编号要出现在某条事件记录原因的开头，A 编号要出现在某次应答原因的
/// 名字开头；V、I 编号不核对。只看各步骤的事件，初始化事件不算：设备默认都会上线，
/// 算进去的话任何场景都“走到”了 E6。声明了却没走到算失败，走到了没声明不算。
///
/// 任何一步出问题就停在那里：之后的步骤建立在错误的状态上，继续比对只会连锁报错。
/// @param scenario     解析好的场景
/// @param file_name    写进失败信息的文件名
/// @param handle_event 处理事件的函数，默认是检查入口。参数只为让执行器自己的测试
///                     能在某个事件之前改坏内核状态；函数为空时报告问题，不执行场景
/// @return 全部问题；为空表示场景通过
std::vector<std::string> run_scenario(
  const Scenario & scenario, const std::string & file_name,
  const CheckedHandler & handle_event = handle_with_check);

}  // namespace wcs_test

#endif  // SCENARIO_RUNNER_HPP_
