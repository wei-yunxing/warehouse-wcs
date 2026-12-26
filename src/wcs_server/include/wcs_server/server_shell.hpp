// 外壳总装：把处理路径、操作记录、命令执行和对外输出装在一起，处理四个修改类请求和两个查询
// （03 第 7 节“外壳的处理顺序”“对外的应答、事件和状态”）。
//
// 只规定各部分的调用次序，不新增业务规则。这里不依赖 ROS：
// 消息的转换和收发由节点实现，经 ShellPorts 和各函数的 prepare 参数传入。

#ifndef WCS_SERVER__SERVER_SHELL_HPP_
#define WCS_SERVER__SERVER_SHELL_HPP_

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/command_executor.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/device_observations.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/fact_loop.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/kernel_gateway.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/output_publisher.hpp"
#include "wcs_server/service_reply.hpp"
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
  AmrDriver & amr_driver;
  StationDriver & station_driver;
  TimerPort & timers;
  ResponseTimerPort & response_timers;
  TopicPort & topics;
  // 下面两个与驱动共用：驱动回调写记录、放事实
  FactQueue & queue;
  CheckRecorder & recorder;
};

/// 外壳要查询和调用的函数。
struct ShellHooks
{
  std::function<bool()> is_shutdown_requested;        // 是否已经提出关闭请求
  std::function<bool()> is_context_valid;             // 通信上下文是否有效
  std::function<void(const WriteLog &)> write_log;    // 立即写一条运行日志，不得抛出异常
};

/// 外壳的入口，每个服务回调调用一个函数。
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
  /// @param run_id 本次运行的运行编号
  ServerShell(const std::string & run_id, const ShellPorts & ports, const ShellHooks & hooks);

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

private:
  /// 四个修改类请求共同的处理过程。
  /// @param prepare_processed   由处理报告生成应答
  /// @param prepare_not_reached 没有轮到这个请求时的应答
  void handle_request(
    const std::string & service_name, const core::Event & request,
    const std::function<CommCall(const ProcessingReport &)> & prepare_processed,
    const std::function<CommCall(const ServiceReply &)> & prepare_not_reached);

  /// 执行查询的读取，接住其中的异常。
  /// @return 抛出异常时返回原因，正常时返回 std::nullopt
  static std::optional<std::string> try_read(const std::function<void()> & read);

  /// 两个查询共同的后半部分：应答，上报问题，必要时发布关闭通知。
  /// @param input      正在查询什么，写进触发现场
  /// @param read_error 读不出时的原因，正常时为空
  /// @param damages    读取时发现的损坏
  /// @param drained    读取之前清队列的结果
  void finish_query(
    const ServiceOutput & reply, const std::string & input,
    const std::optional<std::string> & read_error, const std::vector<std::string> & damages,
    DrainResult drained);

  KernelGateway & kernel_;
  // 后面的成员引用前面的，声明的次序不能改。
  OperationRecords records_;
  BusinessTimers timers_;
  CommandExecutor executor_;
  StopState stop_state_;
  DeviceObservations observations_;
  EventProcessor processor_;
  OutputPublisher publisher_;
  FactLoop fact_loop_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__SERVER_SHELL_HPP_
