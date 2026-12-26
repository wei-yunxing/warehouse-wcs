// 对外输出的次序和出错处理的实现。

#include "wcs_server/output_publisher.hpp"

#include <exception>
#include <functional>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace wcs
{
namespace server
{
namespace
{

/// 报警的运行日志。与事件流写同样的内容，按 seq 可以对上。
WriteLog describe_alarm(const OrderEvent & event)
{
  std::string text = "报警（seq " + std::to_string(event.seq) + "，" + event.trigger + "）";
  if (!event.order_id.empty()) {
    text += "，订单 " + event.order_id;
  }
  if (!event.trigger_op_id.empty()) {
    text += "，操作 " + event.trigger_op_id;
  }
  return WriteLog{LogLevel::ERROR, text + "：" + event.reason};
}

}  // namespace

OutputPublisher::OutputPublisher(
  const std::string & run_id, EventProcessor & processor, const StopState & stop_state,
  TopicPort & topics, const std::function<bool()> & is_shutdown_requested,
  const std::function<void(const WriteLog &)> & write_log)
: processor_(processor),
  stop_state_(stop_state),
  topics_(topics),
  is_shutdown_requested_(is_shutdown_requested),
  write_log_(write_log),
  events_(run_id),
  status_feed_(run_id)
{
}

// ---------- 公开的输出 ----------

void OutputPublisher::publish_initial_status()
{
  const std::optional<SystemStatus> status = status_feed_.update(stop_state_, events_);
  if (!status.has_value()) {
    return;  // 已经发布过
  }
  const CommCall call = topics_.prepare_system_status(status.value());
  call();
  status_feed_.note_result(true);
}

void OutputPublisher::publish_report(const ProcessingReport & report)
{
  publish_batch(nullptr, report);
  publish_kept_stop();
}

void OutputPublisher::reply_and_publish(
  const ServiceOutput & reply, const ProcessingReport & report)
{
  publish_batch(&reply, report);
  publish_kept_stop();
}

void OutputPublisher::send_reply(const ServiceOutput & reply)
{
  run_output("发送服务 " + reply.service_name + " 的应答", reply.prepare);
  publish_kept_stop();
}

void OutputPublisher::finish_poll_round(const std::vector<DeviceStatusView> & views)
{
  // 先取定再发布设备状态，理由同 publish_batch。
  std::optional<SystemStatus> unpublished;
  run_own_step(
    "生成要补发的系统状态", [this, &unpublished]() {
      unpublished = status_feed_.take_unpublished(stop_state_, events_);
    });

  for (const DeviceStatusView & view : views) {
    if (is_shutdown_requested_()) {
      break;
    }
    run_output(
      "发布话题 /wcs/device_status（设备 " + view.device_id + "）",
      [this, &view]() {return topics_.prepare_device_status(view);});
  }

  if (unpublished.has_value() && !is_shutdown_requested_()) {
    publish_status(unpublished.value());
  }
  publish_kept_stop();
}

void OutputPublisher::publish_shutdown_notice()
{
  std::optional<OrderEvent> notice;
  std::optional<SystemStatus> status;
  run_own_step(
    "生成关闭通知和系统状态", [this, &notice, &status]() {
      notice = events_.note_shutdown();
      if (notice.has_value()) {
        status = status_feed_.update(stop_state_, events_);
      }
    });
  if (notice.has_value()) {
    publish_event(notice.value());
  }
  if (status.has_value()) {
    publish_status(status.value());
  }
  publish_kept_stop();
}

// ---------- 一次处理的输出 ----------

void OutputPublisher::publish_batch(const ServiceOutput * reply, const ProcessingReport & report)
{
  write_logs(report.logs);

  // 先把这一次的内容全部生成好，再开始输出。输出中途停止受理时，停止的状态要排在
  // 其余的输出之后；边输出边生成，第二次 update 会提前给出停止状态。
  // 停止受理的那一次：第一次 update 给出 seq 为 0 的停止状态，take 给报警分配 seq，
  // 第二次 update 给出分配之后的状态（05 第 1.3 节 SystemStatus）。
  std::optional<SystemStatus> status_before;
  EventBatch batch;
  std::optional<SystemStatus> status_after;
  run_own_step(
    "生成事件和系统状态", [this, &report, &status_before, &batch, &status_after]() {
      status_before = status_feed_.update(stop_state_, events_);
      batch = events_.take(report);
      status_after = status_feed_.update(stop_state_, events_);
    });

  if (reply != nullptr) {
    run_output("发送服务 " + reply->service_name + " 的应答", reply->prepare);
  }
  write_logs(batch.logs);
  // 报警要输出到日志和事件流两处（04 第 4.5 节）。先写日志：没有订阅端、发布失败，
  // 或通信上下文已经失效时，日志是唯一的线索。
  for (const OrderEvent & event : batch.events) {
    if (event.kind == OrderEventKind::ALARM) {
      write_log_(describe_alarm(event));
    }
  }
  if (status_before.has_value()) {
    publish_status(status_before.value());
  }
  for (const OrderEvent & event : batch.events) {
    publish_event(event);
  }
  if (status_after.has_value()) {
    publish_status(status_after.value());
  }
}

void OutputPublisher::publish_event(const OrderEvent & event)
{
  run_output(
    "发布话题 /wcs/order_events（seq " + std::to_string(event.seq) + "）",
    [this, &event]() {return topics_.prepare_order_event(event);});
}

void OutputPublisher::publish_status(const SystemStatus & status)
{
  // 不论哪一种失败都记下来：之后内容不再变化时，只能靠轮询结束时补发。
  const bool is_published = run_output(
    "发布话题 /wcs/system_status",
    [this, &status]() {return topics_.prepare_system_status(status);});
  status_feed_.note_result(is_published);
}

// ---------- 出错处理（04 第 4.6 节“对外输出出错”） ----------

bool OutputPublisher::run_output(
  const std::string & subject, const std::function<CommCall()> & prepare)
{
  CommCall call;
  const bool is_prepared = run_own_step(
    subject, [&call, &prepare]() {
      call = prepare();
      if (!call) {
        // 在这里查出来：留到下面调用时，抛出的 std::bad_function_call 是标准异常，
        // 会被当成通信故障。
        throw std::logic_error("没有给出对通信库的调用");
      }
    });
  if (!is_prepared) {
    return false;
  }

  try {
    call();
    return true;
  } catch (const std::bad_alloc &) {
    // 必须排在 std::exception 之前：内存分配失败也是标准异常，但算程序自身错误。
    handle_own_error(subject, "内存分配失败");
  } catch (const std::exception & error) {
    write_log_(WriteLog{LogLevel::ERROR, subject + "时通信库报错：" + error.what()});
  } catch (...) {
    handle_own_error(subject, "抛出的不是标准异常");
  }
  return false;
}

bool OutputPublisher::run_own_step(
  const std::string & subject, const std::function<void()> & step)
{
  try {
    step();
    return true;
  } catch (const std::exception & error) {
    handle_own_error(subject, error.what());
  } catch (...) {
    handle_own_error(subject, "抛出的不是标准异常");
  }
  return false;
}

void OutputPublisher::handle_own_error(const std::string & subject, const std::string & reason)
{
  const std::string text = subject + "时出现内部错误：" + reason;
  // 不能只靠停止受理报警：它自己也可能发布失败。
  write_log_(WriteLog{LogLevel::ERROR, text});
  const ProcessingReport report =
    processor_.report_problems(StopTrigger::STEP_THREW, "对外输出", subject, {text});
  if (report.outcome == ProcessingOutcome::STOPPED) {
    kept_stop_ = report;
  } else {
    write_logs(report.logs);  // 之前已经停止：首个原因不变，只留下诊断，没有第二条报警
  }
}

void OutputPublisher::publish_kept_stop()
{
  if (!kept_stop_.has_value()) {
    return;
  }
  const ProcessingReport report = kept_stop_.value();
  kept_stop_.reset();
  // 这里再出错时系统已经停止，handle_own_error 只写日志，不会再留下报告，所以不用循环。
  publish_batch(nullptr, report);
}

void OutputPublisher::write_logs(const std::vector<WriteLog> & logs)
{
  for (const WriteLog & log : logs) {
    write_log_(log);
  }
}

}  // namespace server
}  // namespace wcs
