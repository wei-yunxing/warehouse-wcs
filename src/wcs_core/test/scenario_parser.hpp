// 场景文件（YAML）的解析（07 第 3 节）。场景文件是外部输入，格式不对一律拒绝并说明位置
// （09 第 2.5 节）。测试目标中只有这个模块的实现使用 yaml-cpp。
//
// 解析比 YAML 本身严格：
// - 映射中不允许未知的键和重复的键；
// - 布尔值只接受不带引号的 true、false（不接受 yes、no、on、off 等）；
// - 整数只接受不带引号的十进制非负数（010 在 yaml-cpp 中会按八进制读成 8，所以拒绝）；
// - 空值（~、null、什么都不写）一律拒绝，空字符串要写成 ""。

#ifndef SCENARIO_PARSER_HPP_
#define SCENARIO_PARSER_HPP_

#include <string>

#include "scenario_model.hpp"
#include "wcs_core/events.hpp"

namespace wcs_test
{

/// 解析 initial 部分。
/// @param yaml_text initial 的内容（一个映射：amrs、stations、可选的 params）
/// @param initial   成功时写入结果；失败时不改
/// @param error     失败时写明位置、行号和问题
/// @return 成功返回 true
bool parse_initial_text(
  const std::string & yaml_text, ScenarioInitial & initial, std::string & error);

/// 解析一个事件。args 的键名与事件结构体的字段同名，除说明文字（note、reason）外全部必填。
/// @param event_name     事件类型名，例如 "OrderSubmitted"
/// @param args_yaml_text args 的内容（一个映射）
/// @param event          成功时写入结果；失败时不改
/// @param error          失败时写明位置、行号和问题
/// @return 成功返回 true
bool parse_event_text(
  const std::string & event_name, const std::string & args_yaml_text,
  wcs::core::Event & event, std::string & error);

}  // namespace wcs_test

#endif  // SCENARIO_PARSER_HPP_
