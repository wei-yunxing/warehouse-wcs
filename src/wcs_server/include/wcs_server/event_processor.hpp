// 外壳处理一个输入的完整路径，以及停止受理（04 第 4.6、4.7 节，03 第 6、7 节）。
//
// 正常时：处理前复制 → 查关闭标志 → 内核处理 → 判断程序错误 → 处理后复制 → 检查器
// → 核对内核应答（只对请求）→ 整批预检和执行 → 写订单快照。
// 停止受理之后：只更新外壳的记录，不调用内核，不发起任何业务发送。

#ifndef WCS_SERVER__EVENT_PROCESSOR_HPP_
#define WCS_SERVER__EVENT_PROCESSOR_HPP_

#include <cstddef>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/command_executor.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/device_observations.hpp"
#include "wcs_server/kernel_gateway.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"

namespace wcs
{
namespace server
{

/// 一个输入处理到了哪里。
enum class ProcessingOutcome
{
  COMPLETED,         // 正常处理完
  RECORDED_ONLY,     // 之前已经停止受理，只记录；修改类请求即“本次未处理”
  SHUTDOWN_BLOCKED,  // 看到关闭请求，没有交给内核，或有命令没有执行
  STOPPED            // 本次处理触发了停止受理
};

/// 处理一个输入的全部结果。应答和事件发布都由它推出，这里不决定应答的类别和代码。
struct ProcessingReport
{
  ProcessingOutcome outcome = ProcessingOutcome::COMPLETED;

  // 已经开始调用内核。内核抛出异常时 result 为空，而这一项仍为 true，
  // 所以“有没有交给内核”只看这一项（04 第 4.6 节应答表）。
  bool is_handle_called = false;
  std::optional<core::HandleResult> result;  // 内核的原始结果，包括原来的应答

  // 开始预检之后才有，说明哪些命令已经调用。其中的报警和日志已移到下面。
  std::optional<ExecutionReport> execution;

  std::vector<core::RaiseAlarm> kernel_alarms;  // 内核要求的报警，不论命令有没有执行
  std::vector<RaiseShellAlarm> shell_alarms;    // 外壳报警，按发生顺序；停止受理报警总在最后
  // 本次处理第一次看到关闭请求时，shell_alarms 中已有的条数；没有看到时为空。
  // 关闭通知按它排在外壳报警之间（05 第 1.3 节“按发生顺序”）。
  std::optional<std::size_t> shutdown_seen_at;
  std::vector<WriteLog> logs;
};

/// 停止受理或关闭请求提出之后才处理到的一个设备结果。
struct LateResult
{
  std::variant<NavResultReceived, StationResultReceived> result;
  bool is_after_stop = false;      // 处理到它时已经停止受理
  bool is_after_shutdown = false;  // 处理到它时已经提出关闭请求
};

/// 没有正常处理完、要写进核实清单的内容（04 第 4.7 节“核实清单”）。
/// 只包括操作记录和设备状态记录中没有的部分。
struct UnfinishedWork
{
  // 已出队、没有交给内核的事件，按发生顺序。
  // 停止受理之后的设备结果、设备变化和代投失败不在这里，它们各有自己的记录
  std::vector<core::Event> events_not_handed;
  std::vector<LateResult> late_results;  // 按发生顺序
  // 有命令被关闭拦截、又没有停止受理的那一次处理，内核给出的结果。没有过时为空
  std::optional<core::HandleResult> blocked_result;
};

/// 处理路径。所有输入都在执行器线程中依次处理，一个处理完才处理下一个。
///
/// 五个公开的处理函数都不让异常逃出：任一步抛出异常时进入停止受理（04 第 4.6 节）。
class EventProcessor
{
public:
  /// 引用的对象由调用方持有，必须比本对象活得更久。
  EventProcessor(
    KernelGateway & kernel, OperationRecords & records, BusinessTimers & timers,
    CommandExecutor & executor, CheckRecorder & recorder, StopState & stop_state,
    DeviceObservations & observations, const std::function<bool()> & is_shutdown_requested);

  /// 处理一个事实：来自待处理队列的，或刚到期的业务定时器（core::TimerFired）。
  ProcessingReport handle_fact(const ShellFact & fact);

  /// 处理一个修改类服务请求（提交、取消、核验、解除隔离）。
  ProcessingReport handle_request(const core::Event & request);

  /// 等待受理的计时到期。停止受理之后照常报警（04 第 4.6 节）。
  ProcessingReport handle_response_timeout(const std::string & op_id);

  /// 处理路径以外发现的程序自身错误，例如查询时发现记录损坏：进入停止受理（04 第 4.6 节）。
  ///
  /// 第一次停止时，全部问题写进报警。已经停止时只写日志，而且同一个问题只写一次：
  /// 设备状态每轮都生成，不去重就会每轮写一遍同样的日志。
  ///
  /// @param trigger  符合的停止条件
  /// @param input    正在做什么，写进触发现场
  /// @param step     进行到哪一步
  /// @param problems 各处问题的说明；为空时什么也不做
  ProcessingReport report_problems(
    StopTrigger trigger, const std::string & input, const std::string & step,
    const std::vector<std::string> & problems);

  /// 驱动回调中写核对日志失败或抛出异常时，进入停止受理（04 第 4.6 节第 3、6 项）。
  /// 两者都有时先处理写入失败，由它作首个原因。
  ///
  /// 回调里只锁存失败。执行循环每轮在回调返回之后、检查关闭标志之前调用这里，
  /// 离开执行循环时也要调用（03 第 7 节“正常关闭”），才能赶在任何下一项业务处理之前停下。
  ///
  /// @param failure DeviceFactSink::take_callback_failure 取走的失败，没有时为空
  /// @return 处理报告；两种失败都没有时为空，不产生任何影响
  std::optional<ProcessingReport> handle_callback_failure(
    const std::optional<CallbackFailure> & failure);

  /// 到目前为止留下的未完成内容，供写核实清单使用。一次运行内只增加，不清除。
  const UnfinishedWork & unfinished_work() const;

private:
  /// 正在处理的输入。出错时由它写出触发现场。
  struct Attempt
  {
    ProcessingReport report;
    std::string input;  // 输入是什么
    std::string step;   // 进行到哪一步
    // 写进停止原因的编号，没有时为空。op_id 是输入带有的操作号；
    // 处理请求时，两项记下请求涉及的、与内核状态对得上的订单号和操作号
    std::string order_id;
    std::string op_id;
    bool is_request = false;  // 是修改类服务请求，内核必须给出能对外表达的应答
    // 交给内核的是代投的失败：目标没有发出，或被拒绝受理
    bool is_substitute = false;
    // 本次要交给内核的事件，包括停止受理之后到期、因此不再交出的定时器；没有时为空
    std::optional<core::Event> event;
    // 正在登记一个已经发现的错误，不是在处理事件
    bool is_reporting = false;
  };

  /// 执行 work，并把其中抛出的异常和核对日志的写入失败转成停止受理。
  ProcessingReport run_guarded(
    const std::string & input, const std::string & op_id,
    const std::function<void(Attempt &)> & work);

  /// 处理结束时，把没有交给内核的事件和被关闭拦截的内核结果留给核实清单。
  void keep_unfinished_work(const Attempt & attempt);

  /// 已经停止受理或提出关闭请求时，把这个设备结果留给核实清单。
  /// 必须在更新操作记录之前调用：操作号没有登记时更新会抛出异常，结果也不能丢。
  /// @param report 看到关闭请求时，在这里记下位置
  void keep_late_result(
    const std::variant<NavResultReceived, StationResultReceived> & result,
    ProcessingReport & report);

  // 每种事实一个函数，用 std::visit 分派。
  void process(const GoalAccepted & fact, Attempt & attempt);
  void process(const GoalRejected & fact, Attempt & attempt);
  void process(const CancelReplied & fact, Attempt & attempt);
  void process(const NavResultReceived & fact, Attempt & attempt);
  void process(const StationResultReceived & fact, Attempt & attempt);
  void process(const SubstituteFailure & fact, Attempt & attempt);
  void process(const core::TimerFired & fact, Attempt & attempt);
  void process(const core::DeviceOnline & fact, Attempt & attempt);
  void process(const core::DeviceOffline & fact, Attempt & attempt);
  void process(const core::DeviceReadyChanged & fact, Attempt & attempt);
  void process(const PollRoundEnded & fact, Attempt & attempt);

  /// 执行操作记录要求的动作。停止受理之后，投递和取消都在这一处拦下。
  void apply(const std::vector<ShellAction> & actions, Attempt & attempt);

  /// 迟到受理之后的定向取消；已经停止受理或看到关闭请求时改记为“未发出”，并写出发送记录。
  void cancel_goal(const std::string & op_id, Attempt & attempt);

  /// 把一个事件交给内核，执行它给出的命令，正常处理完时写一份订单快照。
  /// 停止受理之后不得调用。
  void run_event(const core::Event & event, Attempt & attempt);

  /// 整批预检并执行命令，after 是处理后的内核状态。
  void run_commands(const core::CoreStateCopy & after, Attempt & attempt);

  /// 进入停止受理；已经停止时只写一条日志。
  void enter_stop(
    StopTrigger trigger, const std::string & reason, Attempt & attempt,
    const std::optional<ViolationScene> & scene = std::nullopt);

  /// 核对日志有还没有处理的写入失败时，进入停止受理（04 第 4.6 节第 6 项）。
  void stop_on_record_failure(Attempt & attempt);

  /// 把本批没有执行的目标和取消记为被拦截，并写出它们的发送记录
  /// （04 第 4.6、4.7 节，06 第 7.4 节）。
  ///
  /// 某一条登记失败时，它的发送记录照写，并继续处理其余的。
  /// 关闭拦截之后写入失败时会再执行一次；那时核对日志已经停写，发送记录不会重复。
  ///
  /// @return 各条登记失败的原因
  std::vector<std::string> record_blocked(UnsentReason reason, const ProcessingReport & report);

  /// 在操作记录中登记一条被拦截的命令。定时器和报警不按操作记录，什么也不做。
  void register_blocked(
    const core::Command & command, UnsentReason reason, const core::HandleResult & result);
  void record_blocked_goal(
    const std::string & op_id, UnsentReason reason, const core::HandleResult & result);

  /// 写出一条被拦截的命令的发送记录，目标资料取自操作记录，所以要先登记。
  /// 定时器和报警没有发送记录。
  void write_blocked(const core::Command & command, UnsentReason reason);

  /// 写出一对相邻的开始发送和发送阶段记录，阶段由拦截的原因决定。
  /// 写入失败由 recorder_ 锁存，在 run_guarded 的结尾统一处理。
  void write_blocked_pair(
    const CheckLogRecord & begin, const std::string & op_id, LoggedCommand command,
    UnsentReason reason);

  KernelGateway & kernel_;
  OperationRecords & records_;
  BusinessTimers & timers_;
  CommandExecutor & executor_;
  CheckRecorder & recorder_;
  StopState & stop_state_;
  DeviceObservations & observations_;
  std::function<bool()> is_shutdown_requested_;
  std::set<std::string> reported_problems_;  // 由 report_problems 报告过的问题
  std::optional<RecordFailure> record_failure_;  // 取来还没有登记成的写入失败
  UnfinishedWork unfinished_work_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__EVENT_PROCESSOR_HPP_
