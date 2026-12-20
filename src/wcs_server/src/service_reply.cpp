// 应答生成的实现。

#include "wcs_server/service_reply.hpp"

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "wcs_core/handle_result.hpp"
#include "wcs_server/public_codes.hpp"

namespace wcs
{
namespace server
{
namespace
{

/// 类别 1：内核给出的应答。
ServiceReply make_processed_reply(const ProcessingReport & report)
{
  if (!report.result.has_value() || !report.result.value().reply.has_value()) {
    throw std::logic_error("请求正常处理完，却没有内核的应答");
  }
  const core::Reply & reply = report.result.value().reply.value();
  const std::optional<std::string_view> code = public_reason_code(reply.reason);
  if (!code.has_value()) {
    throw std::logic_error("请求正常处理完，内核应答的原因却没有对外代码");
  }
  return ServiceReply{
    ReplyOutcome::PROCESSED, reply.accepted, std::string(code.value()),
    std::string(core::reply_reason_text(reply.reason))};
}

/// 类别 3：已经交给内核之后才停止受理或关闭。
/// @param cause 04 应答表中原因原文的前半句
ServiceReply make_uncertain_reply(
  const std::string & code, const std::string & cause, const ProcessingReport & report)
{
  // 两项都在调用之前置位，所以都为 false 就能证明没有调用过。
  // 没有执行报告说明预检之前就停下了，同样没有调用过。
  const bool can_be_sent =
    report.execution.has_value() &&
    (report.execution.value().has_device_call || report.execution.value().has_timer_started);
  const std::string suffix =
    can_be_sent ? "设备命令可能已发出，须核实" : "本次的设备命令没有发出";
  return ServiceReply{
    ReplyOutcome::UNCERTAIN, false, code, cause + "，结果不确定，" + suffix};
}

}  // namespace

ServiceReply make_not_reached_reply(bool is_stopped)
{
  if (is_stopped) {
    return ServiceReply{
      ReplyOutcome::NOT_PROCESSED, false, "SYSTEM_STOPPED", "系统已停止受理，本次请求未处理"};
  }
  return ServiceReply{
    ReplyOutcome::NOT_PROCESSED, false, "SHUTTING_DOWN", "系统正在关闭，本次请求未处理"};
}

ServiceReply make_service_reply(const ProcessingReport & report)
{
  switch (report.outcome) {
    case ProcessingOutcome::COMPLETED:
      if (!report.is_handle_called) {
        throw std::logic_error("请求正常处理完，却没有调用过内核");
      }
      return make_processed_reply(report);
    case ProcessingOutcome::RECORDED_ONLY:
      if (report.is_handle_called) {
        throw std::logic_error("之前已经停止受理，却又调用了内核");
      }
      return make_not_reached_reply(true);
    case ProcessingOutcome::STOPPED:
      // 停止与关闭重叠时处理报告给出的也是 STOPPED，所以用停止的代码。
      if (!report.is_handle_called) {
        return make_not_reached_reply(true);
      }
      return make_uncertain_reply(
        "STOPPED_DURING_PROCESSING", "处理本次请求时系统停止受理", report);
    case ProcessingOutcome::SHUTDOWN_BLOCKED:
      if (!report.is_handle_called) {
        return make_not_reached_reply(false);
      }
      return make_uncertain_reply(
        "SHUTDOWN_DURING_PROCESSING", "处理本次请求时系统关闭", report);
  }
  throw std::logic_error("处理报告的结果不是合法取值");
}

SubmitReply make_submit_reply(const ProcessingReport & report)
{
  SubmitReply reply{make_service_reply(report), ""};
  if (reply.common.outcome == ReplyOutcome::PROCESSED) {
    // 被拒绝时没有订单号，为空；被接受时一定有，处理路径在执行命令之前核对过。
    reply.order_id = report.result.value().reply.value().order_id.value_or("");
  }
  return reply;
}

ResolveReply make_resolve_reply(
  const ProcessingReport & report, const std::optional<core::Order> & order)
{
  ResolveReply reply{make_service_reply(report), ""};
  if (reply.common.outcome != ReplyOutcome::PROCESSED) {
    return reply;
  }
  if (!order.has_value()) {
    if (reply.common.accepted) {
      throw std::logic_error("核验被接受，处理后却查不到订单");
    }
    return reply;
  }
  const std::optional<std::string_view> state = order_state_name(order.value().state);
  if (!state.has_value()) {
    // 检查器在命令执行之前就会按 I3 报告，正常走不到这里。
    throw std::logic_error("订单 " + order.value().order_id + " 的状态不是合法取值");
  }
  reply.new_state = std::string(state.value());
  return reply;
}

}  // namespace server
}  // namespace wcs
