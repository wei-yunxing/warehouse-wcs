// 场景文件（YAML）的解析（07 第 3 节）。场景文件是外部输入，格式不对一律拒绝并说明位置
// （09 第 2.5 节）。测试目标中只有这个模块的实现使用 yaml-cpp。
//
// 解析比 YAML 本身严格：
// - 映射中不允许未知的键和重复的键；
// - 布尔值只接受不带引号的 true、false（不接受 yes、no、on、off 等）；
// - 整数只接受不带引号的十进制非负数（010 在 yaml-cpp 中会按八进制读成 8，所以拒绝）；
// - 空值（~、null、什么都不写）一律拒绝，空字符串要写成 ""；
// - 不支持显式 tag（!!str、!foo、!<?> 等）、anchor 与 alias（&、*）、合并键（<<，带引号也不行）：
//   它们能绕过上面的规则，或让失败信息指向别的行；
// - 文件必须是不带 BOM 的 UTF-8，不能有 NUL 字节。
//
// 整个场景的结构：
// - 顶层 name、covers、initial、steps、expect_final 全部必填，steps 和 covers 不能为空，
//   name 不能全是空白字符；
// - 每一步 event、args、expect_state、expect_commands 必填；服务请求另外必须写 expect_reply，
//   其他事件不能写；expect_logged 只用于设备结果和定时器；expect_vehicles、expect_held 可选；
// - expect_commands 的每一项写 type 和该命令的全部字段；RaiseAlarm 写 order_id 和 cause；
// - cause 和 covers 只能取 04 第 9 节 M1 列中的 T、V、E、A、I 编号，covers 不能重复；
// - expect_final 的 orders、vehicles、held 全部必填。

#ifndef SCENARIO_PARSER_HPP_
#define SCENARIO_PARSER_HPP_

#include <istream>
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

/// 解析一个场景文件的全部内容。这里只检查格式；covers 中的编号在运行时是否走到、
/// 设备能否登记，由执行场景的一方检查。
/// @param yaml_text 文件内容
/// @param file_name 写进失败信息的文件名
/// @param scenario  成功时写入结果；失败时不改
/// @param error     失败时写明文件名、第几步、位置、行号和问题
/// @return 成功返回 true
bool parse_scenario_text(
  const std::string & yaml_text, const std::string & file_name, Scenario & scenario,
  std::string & error);

/// 读出流中的全部内容。
/// 前提：流使用默认的异常掩码（没有用 exceptions() 开启异常）。开启后正常读到末尾也可能抛出
/// 异常，下面的返回约定不再成立。
/// @param input 输入流
/// @param text  成功时写入内容（流为空时是空串）；失败时不改
/// @return 读到流的末尾返回 true；中途出错返回 false，这时已读到的部分不完整，不能使用
bool read_all(std::istream & input, std::string & text);

/// 读取并解析一个场景文件。
/// @param path     场景文件的路径；失败信息只写其中的文件名，不写整个路径
/// @param scenario 成功时写入结果；失败时不改
/// @param error    失败时写明文件名和问题；解析失败时内容同 parse_scenario_text
/// @return 成功返回 true；文件打不开、读不出内容、没有读完整或解析失败时返回 false
bool load_scenario_file(const std::string & path, Scenario & scenario, std::string & error);

}  // namespace wcs_test

#endif  // SCENARIO_PARSER_HPP_
