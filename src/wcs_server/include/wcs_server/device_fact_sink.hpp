// 两个驱动的动作回调上报事实的唯一入口：先写核对日志，再放进待处理队列
// （06 第 7.4 节，03 第 7 节“外壳的处理顺序”）。

#ifndef WCS_SERVER__DEVICE_FACT_SINK_HPP_
#define WCS_SERVER__DEVICE_FACT_SINK_HPP_

#include <string>

#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

/// 动作回调收到的应答和结果从这里上报。
///
/// 回调中不能调用内核，也不能发送命令，所以这里只写记录和入队。记录写不进时事实照常入队，
/// 失败由 CheckRecorder 锁存，回调返回之后由 EventProcessor::handle_callback_failure
/// 停止受理（04 第 4.6 节第 6 项）。
///
/// 设备上线、离线、就绪和代投失败没有对应的记录种类，不经过这里，直接入队。
class DeviceFactSink
{
public:
  /// 引用的对象由调用方持有，必须比本对象活得更久。
  DeviceFactSink(CheckRecorder & recorder, FactQueue & queue);

  /// 动作服务器受理了目标。
  void report(const GoalAccepted & fact);

  /// 动作服务器拒绝受理目标。
  void report(const GoalRejected & fact);

  /// 收到取消回包。
  void report(const CancelReplied & fact);

  /// 收到导航结果。
  void report(const NavResultReceived & fact);

  /// 收到装卸结果。
  void report(const StationResultReceived & fact);

private:
  /// 先写 record，再把 fact 放进队列。写不进也照常入队。
  void write_then_queue(
    const CheckLogRecord & record, const std::string & op_id, const ShellFact & fact);

  CheckRecorder & recorder_;
  FactQueue & queue_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__DEVICE_FACT_SINK_HPP_
