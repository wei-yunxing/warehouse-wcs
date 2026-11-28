// 场景的执行（07 第 3 节）：按 initial 建好内核和设备，逐步处理事件并比对期望。
// 所有事件都经检查入口 handle_and_check，即每一步之后都运行不变量检查器（07 第 1 节 L2）。

#ifndef SCENARIO_RUNNER_HPP_
#define SCENARIO_RUNNER_HPP_

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "scenario_model.hpp"

namespace wcs_test
{

/// 执行一个已解析的场景。
///
/// 顺序：登记车辆和工作站 -> 有 params 时设置内核参数 -> 按文件顺序让设备上线、就绪
/// （走真实的设备事件，这些事件不应产生命令和应答）-> 逐步执行 -> 比对最终状态 ->
/// 核对 covers：声明的 T、E 编号要出现在某条事件记录原因的开头，A 编号要出现在某次应答原因的
/// 名字开头；V、I 编号不核对。声明了却没走到算失败，走到了没声明不算。
///
/// 任何一步出问题就停在那里：之后的步骤建立在错误的状态上，继续比对只会连锁报错。
/// @param scenario    解析好的场景
/// @param file_name   写进失败信息的文件名
/// @param has_failure 判断当前测试是否已经失败（检查入口发现违反时只让测试失败、不返回结果）。
///                    默认询问 gtest；参数只为让执行器自己的测试能走到这条分支
/// @return 全部问题；为空表示场景通过
std::vector<std::string> run_scenario(
  const Scenario & scenario, const std::string & file_name,
  bool (* has_failure)() = ::testing::Test::HasFailure);

}  // namespace wcs_test

#endif  // SCENARIO_RUNNER_HPP_
