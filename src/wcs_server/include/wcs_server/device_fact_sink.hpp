// 两个驱动的动作回调上报事实的唯一入口：先写核对日志，再放进待处理队列；
// 回调中的异常也在这里接住（06 第 7.4 节，03 第 7 节“外壳的处理顺序”）。

#ifndef WCS_SERVER__DEVICE_FACT_SINK_HPP_
#define WCS_SERVER__DEVICE_FACT_SINK_HPP_

#include <functional>
#include <optional>
#include <string>

#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

/// 驱动回调的种类。
enum class CallbackKind
{
  GOAL_RESPONSE,  // 受理应答，包括拒绝
  CANCEL_REPLY,   // 取消回包
  NAV_RESULT,     // 导航结果
  STATION_RESULT  // 装卸结果
};

/// 回调种类的中文说明，写进停止原因和日志。
std::string describe_callback(CallbackKind kind);

/// 一个驱动回调抛出了异常（04 第 4.6 节第 3 项）。
struct CallbackFailure
{
  CallbackKind kind = CallbackKind::GOAL_RESPONSE;
  std::string op_id;            // 驱动给出的操作号，不一定登记过
  std::string reason;           // 异常的说明
  bool is_fact_queued = false;  // 这次回调的事实已经入队
};

/// 动作回调收到的应答和结果从这里上报，回调的全部内容都放在 run_callback 中执行。
///
/// 回调中不能调用内核，也不能发送命令，所以这里只写记录和入队。记录写不进时事实照常入队，
/// 失败由 CheckRecorder 锁存；回调中的其他异常由本类锁存。两者都在回调返回之后由
/// EventProcessor::handle_callback_failure 停止受理（04 第 4.6 节第 3、6 项）。
///
/// 设备上线、离线、就绪和代投失败没有对应的记录种类，不经过这里，直接入队。
class DeviceFactSink
{
public:
  /// 引用的对象由调用方持有，必须比本对象活得更久。
  ///
  /// @param write_log 立即写一条运行日志。它抛出的异常不影响失败的锁存
  DeviceFactSink(
    CheckRecorder & recorder, FactQueue & queue,
    const std::function<void(const WriteLog &)> & write_log);

  /// 执行一个驱动回调的全部内容，任何异常都不逃出：逃出去会打断通信库对这个目标的
  /// 取结果流程（03 第 7 节）。抛出异常时锁存第一个，每次都写一条错误级日志。
  ///
  /// @param op_id 这个回调所属的操作号
  /// @param body  回调的内容，在其中调用 report
  void run_callback(
    CallbackKind kind, const std::string & op_id, const std::function<void()> & body);

  /// 取走锁存的失败，没有时为空。取走之后再出现的异常会重新锁存：
  /// 那时已经停止受理，处理路径只补一条诊断（04 第 4.6 节）。
  std::optional<CallbackFailure> take_callback_failure();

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

  /// 锁存一次失败并写日志，本身不抛异常。
  /// reason 不用 std::string：构造它可能因内存不足抛出异常，那时失败还没有锁存。
  void keep_failure(CallbackKind kind, const std::string & op_id, const char * reason);

  CheckRecorder & recorder_;
  FactQueue & queue_;
  std::function<void(const WriteLog &)> write_log_;
  bool is_fact_queued_ = false;  // 当前这次回调的事实已经入队
  std::optional<CallbackFailure> failure_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__DEVICE_FACT_SINK_HPP_
