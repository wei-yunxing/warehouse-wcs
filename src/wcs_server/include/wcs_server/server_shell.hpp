// 外壳总装：把处理路径、操作记录、命令执行、设备轮询和对外输出装在一起，处理四个修改类请求、
// 两个查询和三种定时器到期，并提供执行循环每一轮要做的事
// （03 第 7 节“外壳的处理顺序”“对外的应答、事件和状态”“正常关闭”）。
//
// 只规定各部分的调用次序，不新增业务规则。这里不依赖 ROS：
// 消息的转换和收发由节点实现，经 ShellPorts 和各函数的 prepare 参数传入。

#ifndef WCS_SERVER__SERVER_SHELL_HPP_
#define WCS_SERVER__SERVER_SHELL_HPP_

#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/command_executor.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/device_observations.hpp"
#include "wcs_server/device_poll.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/fact_loop.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/kernel_gateway.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/output_publisher.hpp"
#include "wcs_server/service_reply.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/status_view.hpp"
#include "wcs_server/stop_state.hpp"

namespace wcs
{
namespace server
{

/// 外壳用到的对象，由调用方持有，必须比 ServerShell 活得更久。
struct ShellPorts
{
  KernelGateway & kernel;
  // 内核中的全部工作站：状态副本中没有它们的在线、就绪标志
  const std::map<std::string, core::Station> & stations;
  AmrDriver & amr_driver;
  StationDriver & station_driver;
  TimerPort & timers;
  ResponseTimerPort & response_timers;
  TopicPort & topics;
  // 下面三个与驱动共用：驱动回调写记录、放事实、锁存异常
  FactQueue & queue;
  CheckRecorder & recorder;
  DeviceFactSink & sink;
};

/// 外壳要查询和调用的函数。
struct ShellHooks
{
  std::function<bool()> is_shutdown_requested;        // 是否已经提出关闭请求
  std::function<bool()> is_context_valid;             // 通信上下文是否有效
  std::function<void(const WriteLog &)> write_log;    // 立即写一条运行日志，不得抛出异常
};

/// 异常的说明，不会是空的。不是标准异常的算同一种，没有附带说明的也算同一种。
std::string describe_error(const std::exception_ptr & error);

/// 外壳的入口：每个服务回调、定时器回调调用一个函数，执行循环每一轮调用 run_between_callbacks。
///
/// 全部函数都在同一个执行器线程中调用，彼此不能嵌套：prepare 和 ShellPorts 中的对象
/// 都不得再调用本类，否则会在一个输入处理到一半时去处理下一个，破坏串行处理。
///
/// 各函数的 prepare 由调用方提供：把应答转换成消息，返回发送它的那一次调用。
/// prepare 中的异常是程序自身错误，不给出应答并停止受理；返回的调用中的异常按
/// 通信故障处理（见 OutputPublisher）。
class ServerShell
{
public:
  /// @param run_id  本次运行的运行编号
  /// @param amr_ids 已登记的车辆编号，设备轮询用；工作站编号取自 ports.stations
  ServerShell(
    const std::string & run_id, const std::vector<std::string> & amr_ids,
    const ShellPorts & ports, const ShellHooks & hooks);

  // 成员之间互相保存引用，复制之后仍会指向原来的对象。
  ServerShell(const ServerShell &) = delete;
  ServerShell & operator=(const ServerShell &) = delete;

  /// 启动时发布第一份 SystemStatus，在处理任何输入之前调用一次。
  /// @throws 发布中的异常原样抛出，由调用方按启动失败处理
  void publish_initial_status();

  // 下面四个处理修改类请求：先处理完排队的事实，再处理请求，先应答后发布事件。
  // 清队列时看到关闭请求的，不处理请求，按“本次未处理”应答（04 第 4.7 节）。

  void submit_order(
    const core::OrderSubmitted & request,
    const std::function<CommCall(const SubmitReply &)> & prepare);
  void cancel_order(
    const core::CancelRequested & request,
    const std::function<CommCall(const ServiceReply &)> & prepare);
  void resolve_order(
    const core::ResolveRequested & request,
    const std::function<CommCall(const ResolveReply &)> & prepare);
  void release_amr(
    const core::ReleaseAmrRequested & request,
    const std::function<CommCall(const ServiceReply &)> & prepare);

  // 下面两个处理查询：先处理完排队的事实，再读取。停止受理和提出关闭请求之后照常应答。
  // 读不出内核状态，或发现记录损坏时，应答之后停止受理（05 第 1.3 节）。

  void get_order(
    const std::string & order_id, const std::function<CommCall(const OrderView &)> & prepare);
  void get_amr(
    const std::string & amr_id, const std::function<CommCall(const AmrView &)> & prepare);

  // 下面三个处理定时器到期：先处理完排队的事实，再处理自己。
  // 清队列时看到关闭请求的，不处理自己，只发布关闭通知（04 第 4.7 节）。

  /// 业务定时器（退避、取消超时）到期。没有轮到处理时把它放进队列，留给核实清单。
  void handle_timer_expired(const core::TimerFired & fired);

  /// 等待受理的计时到期：仍在等待时报警（04 第 4.5 节）。
  void handle_response_timeout(const std::string & op_id);

  /// 检查一轮设备（03 第 5 节）。看到的变化留在队列中，由下一次清队列处理；
  /// 这一轮的变化都处理完之后发布全部设备状态。检查中的异常使系统停止受理。
  void run_poll_round();

  /// 执行循环每一轮、取下一个回调之前调用：处理驱动回调中锁存的失败，
  /// 检查通信上下文，再清空队列（03 第 7 节“正常关闭”）。
  /// @return 是否继续执行循环。只有提出关闭请求之后才返回 false：停止受理之后进程不退出，
  ///   还要回答查询
  bool run_between_callbacks();

  // 下面四个供执行循环处理外层异常和收尾（03 第 7 节“正常关闭”）。都不清队列。

  /// 执行循环外层捕获到异常之后调用：先处理锁存的错误，再停止受理。
  /// 已经提出关闭请求的也一样：分不清是不是由通信关闭引起，不适用 04 第 4.7 节的豁免。
  /// @param step   异常发生在哪一步，写进触发现场
  /// 登记途中再出错时抛出异常，停止受理可能还没有生效：用同样的参数重做。
  /// 一直没有登记成的，由 make_verify_list 补登。
  /// @param error  捕获的异常
  void handle_loop_failure(const char * step, const std::exception_ptr & error);

  /// 是否已经停止受理。
  bool is_stopped() const;

  /// 发布关闭通知。已经通知过时什么也不做。
  void publish_shutdown_notice();

  /// 生成核实清单，在执行循环返回之后调用（04 第 4.7 节“核实清单”）。
  /// @param shutdown_mono_ns 第一次看到关闭请求的单调时钟时间，没有看到时为空
  std::vector<CheckLogRecord> make_verify_list(std::optional<std::int64_t> shutdown_mono_ns);

private:
  /// 执行循环外层捕获的一次异常。保存它不需要分配内存。
  struct LoopFailure
  {
    const char * step;  // 异常发生在哪一步
    std::exception_ptr error;
  };

  /// 处理驱动回调中锁存的失败，没有时什么也不做。
  void handle_latched_failure();

  /// 登记执行循环外层捕获、还没有登记成的异常，没有时什么也不做。
  void register_loop_failure();

  /// 四个修改类请求共同的处理过程。
  /// @param prepare_processed   由处理报告生成应答
  /// @param prepare_not_reached 没有轮到这个请求时的应答
  void handle_request(
    const std::string & service_name, const core::Event & request,
    const std::function<CommCall(const ProcessingReport &)> & prepare_processed,
    const std::function<CommCall(const ServiceReply &)> & prepare_not_reached);

  /// 处理队列中的一个事实并发布结果；一轮设备轮询结束时，接着发布设备状态。
  void handle_queued_fact(const ShellFact & fact);

  /// 按当时的内核状态发布全部设备状态（05 第 1.3 节 DeviceStatus）。
  void publish_device_statuses();

  /// 执行一步，接住其中的异常。
  /// @param subject 这一步在做什么，写进原因
  /// @return 抛出异常时返回原因，正常时返回 std::nullopt
  static std::optional<std::string> try_run(
    const std::string & subject, const std::function<void()> & step);

  /// 读取内核状态之后登记发现的问题，使系统停止受理。查询和发布设备状态共用。
  /// 只登记，不发布：调用方先完成原来的输出，再发布返回的报告。
  /// @param input      正在做什么，写进触发现场
  /// @param read_error 读不出时的原因，正常时为空
  /// @param damages    读取时发现的损坏
  /// @return 要发布的报告，没有问题时为空
  std::optional<ProcessingReport> register_read_problems(
    const std::string & input, const std::optional<std::string> & read_error,
    const std::vector<std::string> & damages);

  /// 两个查询共同的后半部分：登记问题，应答，发布报告，必要时发布关闭通知。
  /// @param drained 读取之前清队列的结果，其余参数同 register_read_problems
  void finish_query(
    const ServiceOutput & reply, const std::string & input,
    const std::optional<std::string> & read_error, const std::vector<std::string> & damages,
    DrainResult drained);

  KernelGateway & kernel_;
  const std::map<std::string, core::Station> & stations_;
  FactQueue & queue_;
  DeviceFactSink & sink_;
  ShellHooks hooks_;
  // 后面的成员引用前面的，声明的次序不能改。
  OperationRecords records_;
  BusinessTimers timers_;
  CommandExecutor executor_;
  StopState stop_state_;
  DeviceObservations observations_;
  EventProcessor processor_;
  OutputPublisher publisher_;
  DevicePoll device_poll_;
  FactLoop fact_loop_;

  // 已经发生、还没有登记进停止状态的错误。登记途中内存不足时留在这里，下一次重做。
  std::optional<CallbackFailure> callback_failure_;
  std::optional<LoopFailure> loop_failure_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__SERVER_SHELL_HPP_
