// 内核要求外壳执行的命令（03 第 4.3 节）。
// 外壳必须在变更落库之后才能执行命令（ADR-03）。
//
// M4 才用到的命令（QueryOp、CancelAllNav）暂不定义，到 M4 再加入 Command。

#ifndef WCS_CORE__COMMANDS_HPP_
#define WCS_CORE__COMMANDS_HPP_

#include <string>
#include <variant>

#include "wcs_core/enums.hpp"

namespace wcs
{
namespace core
{

/// 让 AMR 导航到目标。
struct SendNav
{
  std::string op_id;
  std::string amr_id;
  std::string target;  // M1 是站点号；M6 起也可以是路网节点号
};

/// 取消一个进行中的导航。
struct CancelNav
{
  std::string op_id;
};

/// 让工作站执行装货或卸货。
/// 不带 order_id：外壳根据 op_id 关联的订单取得它（03 第 4.3 节）。
struct SendStationOp
{
  std::string op_id;
  std::string station_id;
  std::string amr_id;  // 货物装到或卸自哪台车
  OpType op_type = OpType::LOAD;  // 只允许 LOAD 或 UNLOAD，由生成命令的代码保证
  std::string cargo_id;
};

/// 请外壳启动定时器。外壳在 TimerFired 中原样带回 generation（E3）。
struct StartTimer
{
  std::string timer_id;
  int duration_sec = 0;
  int generation = 0;
};

/// 作废一个定时器。
struct CancelTimer
{
  std::string timer_id;
};

/// 报警（日志 + 事件流）。
struct RaiseAlarm
{
  std::string order_id;
  std::string reason;
};

/// 内核能产生的全部命令。外壳用 std::visit 执行，漏掉任何一种编译期就会报错。
using Command = std::variant<
  SendNav,
  CancelNav,
  SendStationOp,
  StartTimer,
  CancelTimer,
  RaiseAlarm>;

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__COMMANDS_HPP_
