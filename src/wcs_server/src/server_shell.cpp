// 外壳总装的实现。

#include "wcs_server/server_shell.hpp"

#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/check_log_verify.hpp"
#include "wcs_server/device_status_view.hpp"

namespace wcs
{
namespace server
{
namespace
{

std::set<std::string> list_ids(const std::map<std::string, core::Station> & stations)
{
  std::set<std::string> ids;
  for (const auto & entry : stations) {
    ids.insert(entry.first);
  }
  return ids;
}

}  // namespace

std::string describe_error(const std::exception_ptr & error)
{
  try {
    std::rethrow_exception(error);
  } catch (const std::exception & exception) {
    const std::string text = exception.what();
    // 空说明不能原样返回：report_problems 会当成没有问题，不停止受理。
    return text.empty() ? "异常没有附带说明" : text;
  } catch (...) {
    return "抛出的不是标准异常";
  }
}

ServerShell::ServerShell(
  const std::string & run_id, const std::vector<std::string> & amr_ids,
  const ShellPorts & ports, const ShellHooks & hooks)
: kernel_(ports.kernel),
  stations_(ports.stations),
  queue_(ports.queue),
  sink_(ports.sink),
  hooks_(hooks),
  timers_(ports.queue, ports.timers),
  executor_(
    ports.queue, records_, timers_, ports.response_timers, ports.amr_driver,
    ports.station_driver, ports.recorder, run_id, hooks.is_shutdown_requested,
    hooks.is_context_valid),
  processor_(
    ports.kernel, records_, timers_, executor_, ports.recorder, stop_state_, observations_,
    hooks.is_shutdown_requested),
  publisher_(
    run_id, processor_, stop_state_, ports.topics, hooks.is_shutdown_requested,
    hooks.write_log),
  device_poll_(
    std::set<std::string>(amr_ids.begin(), amr_ids.end()), list_ids(ports.stations),
    ports.amr_driver, ports.station_driver, ports.queue, hooks.is_shutdown_requested,
    hooks.is_context_valid),
  fact_loop_(
    ports.queue, [this](const ShellFact & fact) {handle_queued_fact(fact);},
    hooks.is_shutdown_requested)
{
}

void ServerShell::publish_initial_status()
{
  publisher_.publish_initial_status();
}

// ---------- 修改类请求 ----------

void ServerShell::submit_order(
  const core::OrderSubmitted & request,
  const std::function<CommCall(const SubmitReply &)> & prepare)
{
  handle_request(
    "/wcs/submit_order", request,
    [&prepare](const ProcessingReport & report) {return prepare(make_submit_reply(report));},
    [&prepare](const ServiceReply & common) {return prepare(SubmitReply{common, ""});});
}

void ServerShell::cancel_order(
  const core::CancelRequested & request,
  const std::function<CommCall(const ServiceReply &)> & prepare)
{
  handle_request(
    "/wcs/cancel_order", request,
    [&prepare](const ProcessingReport & report) {return prepare(make_service_reply(report));},
    prepare);
}

void ServerShell::resolve_order(
  const core::ResolveRequested & request,
  const std::function<CommCall(const ResolveReply &)> & prepare)
{
  handle_request(
    "/wcs/resolve_order", request,
    [this, &request, &prepare](const ProcessingReport & report) {
      std::optional<core::Order> order;
      // 没有正常处理完时应答用不到订单，而内核状态可能已经读不出来：
      // 再读会抛出异常，把“结果不确定”的应答变成没有应答。
      if (report.outcome == ProcessingOutcome::COMPLETED) {
        const core::CoreStateCopy state = kernel_.copy_state();
        const auto found = state.orders.find(request.order_id);
        if (found != state.orders.end()) {
          order = found->second;
        }
      }
      return prepare(make_resolve_reply(report, order));
    },
    [&prepare](const ServiceReply & common) {return prepare(ResolveReply{common, ""});});
}

void ServerShell::release_amr(
  const core::ReleaseAmrRequested & request,
  const std::function<CommCall(const ServiceReply &)> & prepare)
{
  handle_request(
    "/wcs/release_amr", request,
    [&prepare](const ProcessingReport & report) {return prepare(make_service_reply(report));},
    prepare);
}

void ServerShell::handle_request(
  const std::string & service_name, const core::Event & request,
  const std::function<CommCall(const ProcessingReport &)> & prepare_processed,
  const std::function<CommCall(const ServiceReply &)> & prepare_not_reached)
{
  const bool is_reached = fact_loop_.drain_then_run(
    [this, &service_name, &request, &prepare_processed]() {
      const ProcessingReport report = processor_.handle_request(request);
      // 应答在 prepare 中生成：生成时抛出的异常才会按程序自身错误停止受理。
      publisher_.reply_and_publish(
        ServiceOutput{
          service_name, [&report, &prepare_processed]() {return prepare_processed(report);}},
        report);
    });
  if (is_reached) {
    return;
  }

  // 清队列时可能先停止受理、再看到关闭请求，这时用停止受理的代码
  // （04 第 4.7 节“与停止受理的关系”）。
  const ServiceReply common = make_not_reached_reply(stop_state_.is_stopped());
  publisher_.send_reply(
    ServiceOutput{
        service_name, [&common, &prepare_not_reached]() {return prepare_not_reached(common);}});
  publisher_.publish_shutdown_notice();
}

// ---------- 查询 ----------

void ServerShell::get_order(
  const std::string & order_id, const std::function<CommCall(const OrderView &)> & prepare)
{
  // 不用 drain_then_run：它看到关闭请求时不执行后面的处理，而查询这时仍要应答。
  const DrainResult drained = fact_loop_.drain();
  OrderView view;
  const std::optional<std::string> read_error = try_run(
    "读取内核状态",
    [this, &order_id, &view]() {view = make_order_view(kernel_.copy_state(), order_id);});
  if (read_error.has_value()) {
    view = make_unreadable_order_view();
  }
  finish_query(
    ServiceOutput{"/wcs/get_order", [&view, &prepare]() {return prepare(view);}},
    "查询订单 " + order_id, read_error, view.damages, drained);
}

void ServerShell::get_amr(
  const std::string & amr_id, const std::function<CommCall(const AmrView &)> & prepare)
{
  const DrainResult drained = fact_loop_.drain();  // 理由同 get_order
  AmrView view;
  const std::optional<std::string> read_error = try_run(
    "读取内核状态",
    [this, &amr_id, &view]() {view = make_amr_view(kernel_.copy_state(), records_, amr_id);});
  if (read_error.has_value()) {
    view = make_unreadable_amr_view();
  }
  finish_query(
    ServiceOutput{"/wcs/get_amr", [&view, &prepare]() {return prepare(view);}},
    "查询车辆 " + amr_id, read_error, view.damages, drained);
}

std::optional<std::string> ServerShell::try_run(
  const std::string & subject, const std::function<void()> & step)
{
  try {
    step();
    return std::nullopt;
  } catch (const std::exception & error) {
    return subject + "时抛出异常：" + error.what();
  } catch (...) {
    return subject + "时抛出的不是标准异常";
  }
}

void ServerShell::finish_query(
  const ServiceOutput & reply, const std::string & input,
  const std::optional<std::string> & read_error, const std::vector<std::string> & damages,
  DrainResult drained)
{
  // 先登记再应答：发送应答也可能出错，首个原因应当是先发现的读取错误（04 第 4.6 节）。
  const std::optional<ProcessingReport> problem_report =
    register_read_problems(input, read_error, damages);
  publisher_.send_reply(reply);
  // 关闭请求在清队列时就看到了，早于读取，所以通知排在停止受理的报警之前（05 第 1.3 节）。
  if (drained == DrainResult::SHUTDOWN_REQUESTED) {
    publisher_.publish_shutdown_notice();
  }
  if (problem_report.has_value()) {
    publisher_.publish_report(problem_report.value());
  }
}

std::optional<ProcessingReport> ServerShell::register_read_problems(
  const std::string & input, const std::optional<std::string> & read_error,
  const std::vector<std::string> & damages)
{
  // 已经停止受理时，report_problems 只给出日志，首个原因不变。
  if (read_error.has_value()) {
    return processor_.report_problems(
      StopTrigger::STEP_THREW, input, "读取内核状态", {read_error.value()});
  }
  if (!damages.empty()) {
    return processor_.report_problems(
      StopTrigger::BROKEN_ASSOCIATION, input, "核对记录的关联", damages);
  }
  return std::nullopt;
}

// ---------- 定时器到期 ----------

void ServerShell::handle_timer_expired(const core::TimerFired & fired)
{
  const bool is_reached = fact_loop_.drain_then_run(
    [this, &fired]() {publisher_.publish_report(processor_.handle_fact(fired));});
  if (!is_reached) {
    // ROS 定时器只到期一次，不放进队列，核实清单就少了这个没有交给内核的事件。
    queue_.push(fired);
    publisher_.publish_shutdown_notice();
  }
}

void ServerShell::handle_response_timeout(const std::string & op_id)
{
  const bool is_reached = fact_loop_.drain_then_run(
    [this, &op_id]() {publisher_.publish_report(processor_.handle_response_timeout(op_id));});
  if (!is_reached) {
    // 这次到期不用留下：操作记录中仍是“等待受理”，核实清单照样列出这个操作。
    publisher_.publish_shutdown_notice();
  }
}

void ServerShell::run_poll_round()
{
  const bool is_reached = fact_loop_.drain_then_run(
    [this]() {
      std::vector<WriteLog> logs;
      const std::optional<std::string> error =
      try_run("检查设备", [this, &logs]() {logs = device_poll_.run_round();});
      for (const WriteLog & log : logs) {
        hooks_.write_log(log);
      }
      if (error.has_value()) {
        // 通信上下文失效也从这里停止受理，不把设备报成离线（04 第 4.6 节第 3 项）。
        publisher_.publish_report(
          processor_.report_problems(
            StopTrigger::STEP_THREW, "设备轮询", "检查设备可用性", {error.value()}));
      }
    });
  if (!is_reached) {
    publisher_.publish_shutdown_notice();
  }
}

// ---------- 执行循环的每一轮 ----------

bool ServerShell::run_between_callbacks()
{
  // 放在查关闭标志之前：关闭请求已经提出时，也要先让回调中的失败停止受理，
  // 否则关闭路径会漏掉这个停止原因（04 第 4.6 节）。
  handle_latched_failure();

  // 先查关闭标志：关闭之后上下文失效是正常的，不算程序自身错误（04 第 4.7 节）。
  // 失效之后每一轮都会走到这里，report_problems 对同一个问题只报告一次。
  if (!hooks_.is_shutdown_requested() && !hooks_.is_context_valid()) {
    publisher_.publish_report(
      processor_.report_problems(
        StopTrigger::STEP_THREW, "执行循环", "检查通信上下文",
        {"没有关闭请求，通信上下文却已经失效"}));
  }

  if (fact_loop_.drain() == DrainResult::SHUTDOWN_REQUESTED) {
    publisher_.publish_shutdown_notice();
    return false;
  }
  return true;
}

void ServerShell::handle_latched_failure()
{
  if (!callback_failure_.has_value()) {
    callback_failure_ = sink_.take_callback_failure();
  }
  const std::optional<ProcessingReport> report =
    processor_.handle_callback_failure(callback_failure_);
  callback_failure_.reset();  // 登记成了才清除，中途出错的下一次重做
  if (report.has_value()) {
    publisher_.publish_report(report.value());
  }
}

// ---------- 外层异常和收尾 ----------

void ServerShell::handle_loop_failure(const char * step, const std::exception_ptr & error)
{
  // 先保存，保存不需要分配内存：登记途中出错时，核实清单仍能补登。
  if (!loop_failure_.has_value()) {
    loop_failure_ = LoopFailure{step, error};
  }
  register_loop_failure();
}

void ServerShell::register_loop_failure()
{
  if (!loop_failure_.has_value()) {
    return;
  }
  // 锁存的错误发生在先，首个原因应当是它（04 第 4.6 节）。
  handle_latched_failure();
  const ProcessingReport report = processor_.report_problems(
    StopTrigger::STEP_THREW, "执行循环", loop_failure_->step,
    {describe_error(loop_failure_->error)});
  loop_failure_.reset();
  publisher_.publish_report(report);
}

bool ServerShell::is_stopped() const
{
  return stop_state_.is_stopped();
}

void ServerShell::publish_shutdown_notice()
{
  publisher_.publish_shutdown_notice();
}

std::vector<CheckLogRecord> ServerShell::make_verify_list(
  std::optional<std::int64_t> shutdown_mono_ns)
{
  // 还没有登记成的先补登，否则清单会写成“没有停止受理”。
  register_loop_failure();
  const core::CoreStateCopy state = kernel_.copy_state();
  return make_verify_records(
    VerifySources{
        state, stations_, records_, queue_, observations_, processor_.unfinished_work(),
        stop_state_, shutdown_mono_ns});
}

// ---------- 队列中的事实 ----------

void ServerShell::handle_queued_fact(const ShellFact & fact)
{
  publisher_.publish_report(processor_.handle_fact(fact));
  // 这一轮看到的变化都排在这个标记之前，处理到它时已经全部生效（05 第 1.3 节）。
  if (std::holds_alternative<PollRoundEnded>(fact)) {
    publish_device_statuses();
  }
}

void ServerShell::publish_device_statuses()
{
  std::vector<DeviceStatusView> views;
  // 一轮只复制一次，全部设备才是同一时刻的内容。
  const std::optional<std::string> read_error = try_run(
    "读取内核状态",
    [this, &views]() {views = make_device_status_views(kernel_.copy_state(), stations_);});

  std::vector<std::string> damages;
  for (const DeviceStatusView & view : views) {
    damages.insert(damages.end(), view.damages.begin(), view.damages.end());
  }
  // 合在一起一次登记：分开登记时，只有第一台的损坏能写进停止原因。
  // 先登记再发布，理由同 finish_query。
  const std::optional<ProcessingReport> problem_report =
    register_read_problems("发布设备状态", read_error, damages);

  // 读不出时也要调用：没有发布成功的系统状态在这里补发（04 第 4.6 节）。
  publisher_.finish_poll_round(views);
  if (problem_report.has_value()) {
    publisher_.publish_report(problem_report.value());
  }
}

}  // namespace server
}  // namespace wcs
