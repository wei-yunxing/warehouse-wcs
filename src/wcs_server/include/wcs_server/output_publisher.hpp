// 对外输出（服务应答和三个话题）的次序和出错处理
// （04 第 4.6 节“对外输出出错”、第 4.7 节，05 第 1.3 节，03 第 7 节）。
//
// 这里不依赖 ROS：转换消息和调用通信库由节点实现，经 TopicPort 和 ServiceOutput 传入。
//
// 一项输出分两步：先准备内容，再调用通信库。两步抛出的异常含义不同，所以分开执行：
//   - 调用通信库时的标准异常（内存分配失败除外）是通信故障，只写错误日志，继续受理；
//   - 其他异常，包括准备内容时的全部异常，是程序自身错误，立即停止受理。
// 两种情况下，出错的一项都不重试，同一次处理其余的输出照常各尝试一次。

#ifndef WCS_SERVER__OUTPUT_PUBLISHER_HPP_
#define WCS_SERVER__OUTPUT_PUBLISHER_HPP_

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "wcs_server/device_status_view.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/stop_state.hpp"
#include "wcs_server/system_status.hpp"

namespace wcs
{
namespace server
{

/// 对通信库的一次调用。里面只放这一次调用：
/// 其他代码放进来，它的程序错误会被当成通信故障，系统带着错误继续受理。
using CommCall = std::function<void ()>;

/// 三个话题的发布，由节点实现。每个函数把内容转换成消息，返回发布这条消息的调用；
/// 函数本身不发布。返回的调用在函数返回之后才执行，所以消息要按值保存在里面。
class TopicPort
{
public:
  virtual ~TopicPort() = default;
  virtual CommCall prepare_order_event(const OrderEvent & event) = 0;
  virtual CommCall prepare_system_status(const SystemStatus & status) = 0;
  virtual CommCall prepare_device_status(const DeviceStatusView & view) = 0;
};

/// 一个服务应答。
struct ServiceOutput
{
  std::string service_name;           // 例如 "/wcs/submit_order"
  std::function<CommCall()> prepare;  // 生成并转换应答，返回发送它的调用；失败时抛出异常
};

/// 按规定的次序做输出，并处理其中的错误。只在执行器线程中使用。
///
/// 除 publish_initial_status 外，每个函数都接住输出中的异常。输出引起停止受理时，
/// 停止状态立即生效，它的报警和状态排在这一次其余的输出之后发布，函数返回前发完。
///
/// 已知局限：write_log 由调用方保证不抛出异常，这里不接它的异常。
class OutputPublisher
{
public:
  /// 引用的对象由调用方持有，必须比本对象活得更久。
  ///
  /// @param run_id                本次运行的运行编号
  /// @param is_shutdown_requested 是否已经提出关闭请求
  /// @param write_log             立即写一条运行日志，不得抛出异常
  OutputPublisher(
    const std::string & run_id, EventProcessor & processor, const StopState & stop_state,
    TopicPort & topics, const std::function<bool()> & is_shutdown_requested,
    const std::function<void(const WriteLog &)> & write_log);

  /// 启动时发布第一份 SystemStatus，只调用一次。
  ///
  /// @throws 准备和发布中的任何异常都原样抛出，由调用方按启动失败处理。
  ///   这时还没有开始受理，所以不停止受理，也不写日志
  void publish_initial_status();

  /// 处理完一个没有应答的输入之后调用：写日志，发布状态和事件。
  /// 事件中的报警同时写一条错误日志（04 第 4.5 节）。
  void publish_report(const ProcessingReport & report);

  /// 处理完一个修改类请求之后调用：先发送应答，其余同 publish_report。
  void reply_and_publish(const ServiceOutput & reply, const ProcessingReport & report);

  /// 只发送应答，用于没有处理报告的情况：查询，以及清队列时看到关闭请求、没有轮到处理的请求。
  void send_reply(const ServiceOutput & reply);

  /// 一轮设备轮询的事件都处理完之后调用：发布全部设备状态，再补发没有发布成功的
  /// SystemStatus。提出关闭请求之后，不再开始下一条，也不补发（04 第 4.7 节）。
  ///
  /// @param views 这一轮的设备状态，按发布的先后排列。为空时照样补发：
  ///   设备状态读不出的那一轮，SystemStatus 仍要发布
  void finish_poll_round(const std::vector<DeviceStatusView> & views);

  /// 看到关闭请求、没有对应的处理报告时调用：发布关闭通知和状态。
  /// 已经通知过时什么也不做。
  void publish_shutdown_notice();

private:
  /// publish_report 和 reply_and_publish 的共同部分。
  /// @param reply 没有应答时为空指针
  void publish_batch(const ServiceOutput * reply, const ProcessingReport & report);

  void publish_event(const OrderEvent & event);
  void publish_status(const SystemStatus & status);

  /// 做一项输出：准备内容，再调用通信库。
  /// @param subject 正在做的事，写进日志和停止原因
  /// @return 通信库的调用是否正常返回
  bool run_output(const std::string & subject, const std::function<CommCall()> & prepare);

  /// 执行不经过通信库的一步，其中的任何异常都是程序自身错误。
  /// @return 是否正常完成
  bool run_own_step(const std::string & subject, const std::function<void()> & step);

  /// 程序自身错误：写错误日志，立即停止受理，停止报告留到最后发布。
  void handle_own_error(const std::string & subject, const std::string & reason);

  /// 本次输出引起了停止受理时，发布停止的状态和报警。每个公开函数的最后一步。
  void publish_kept_stop();

  void write_logs(const std::vector<WriteLog> & logs);

  EventProcessor & processor_;
  const StopState & stop_state_;
  TopicPort & topics_;
  std::function<bool()> is_shutdown_requested_;
  std::function<void(const WriteLog &)> write_log_;
  OrderEventStream events_;
  SystemStatusFeed status_feed_;
  // 输出引起停止受理时的处理报告，等其余的输出做完再发布。一次运行最多出现一次
  std::optional<ProcessingReport> kept_stop_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__OUTPUT_PUBLISHER_HPP_
