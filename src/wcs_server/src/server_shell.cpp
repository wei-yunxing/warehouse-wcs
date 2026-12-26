// 外壳总装的实现。

#include "wcs_server/server_shell.hpp"

#include <exception>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

ServerShell::ServerShell(
  const std::string & run_id, const ShellPorts & ports, const ShellHooks & hooks)
: kernel_(ports.kernel),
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
  fact_loop_(
    ports.queue,
    [this](const ShellFact & fact) {publisher_.publish_report(processor_.handle_fact(fact));},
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
  const std::optional<std::string> read_error = try_read(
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
  const std::optional<std::string> read_error = try_read(
    [this, &amr_id, &view]() {view = make_amr_view(kernel_.copy_state(), records_, amr_id);});
  if (read_error.has_value()) {
    view = make_unreadable_amr_view();
  }
  finish_query(
    ServiceOutput{"/wcs/get_amr", [&view, &prepare]() {return prepare(view);}},
    "查询车辆 " + amr_id, read_error, view.damages, drained);
}

std::optional<std::string> ServerShell::try_read(const std::function<void()> & read)
{
  try {
    read();
    return std::nullopt;
  } catch (const std::exception & error) {
    return std::string("读取内核状态时抛出异常：") + error.what();
  } catch (...) {
    return "读取内核状态时抛出的不是标准异常";
  }
}

void ServerShell::finish_query(
  const ServiceOutput & reply, const std::string & input,
  const std::optional<std::string> & read_error, const std::vector<std::string> & damages,
  DrainResult drained)
{
  publisher_.send_reply(reply);

  // 已经停止受理时，report_problems 只给出日志，首个原因不变。
  if (read_error.has_value()) {
    publisher_.publish_report(
      processor_.report_problems(
        StopTrigger::STEP_THREW, input, "读取内核状态", {read_error.value()}));
  } else if (!damages.empty()) {
    publisher_.publish_report(
      processor_.report_problems(
        StopTrigger::BROKEN_ASSOCIATION, input, "核对记录的关联", damages));
  }

  if (drained == DrainResult::SHUTDOWN_REQUESTED) {
    publisher_.publish_shutdown_notice();
  }
}

}  // namespace server
}  // namespace wcs
