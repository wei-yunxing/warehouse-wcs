// station_sim 移货查明的实现（04 第 4.7 节的结果码表）。

#include "wcs_sim/transfer_inquiry.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

namespace wcs
{
namespace sim
{

namespace
{

InquiryDecision make_none()
{
  return {InquiryAction::NONE, std::nullopt, std::nullopt, std::nullopt};
}

}  // namespace

TransferInquiry::TransferInquiry(
  const StationGoal & goal, const std::string & station_id, const TransferTiming & timing)
: timing_(timing)
{
  call_.op_id = goal.op_id;
  call_.cargo_id = goal.cargo_id;
  if (goal.op_type == OP_TYPE_LOAD) {
    call_.from_location = station_id;
    call_.to_location = goal.amr_id;
  } else if (goal.op_type == OP_TYPE_UNLOAD) {
    call_.from_location = goal.amr_id;
    call_.to_location = station_id;
  } else {
    throw std::logic_error("装卸类型不合法: " + std::to_string(goal.op_type));
  }
}

InquiryDecision TransferInquiry::check(
  std::chrono::steady_clock::time_point now, bool is_service_ready)
{
  if (is_finished_) {
    return make_none();
  }
  if (call_.call_no == 0) {
    if (!is_service_ready) {
      // 从未发出过请求，可以断定货物没有动过，所以答 FAILED，订单能退避重试。
      return finish(
        StationResultCode::FAILED, "sim_world 不可用，未发出移货请求", std::nullopt);
    }
    first_call_time_ = now;
    return make_call(now);
  }

  // 先看时限再看重发：时限已到时再发一次，也等不到它的应答。
  if (now - first_call_time_ >= timing_.time_limit) {
    return finish(StationResultCode::FAULT, "无法确认货物是否已移动", std::nullopt);
  }
  if (now - last_call_time_ >= timing_.retry_interval && is_service_ready) {
    return make_call(now);
  }
  return make_none();
}

InquiryDecision TransferInquiry::handle_reply(
  std::int64_t call_no, std::uint8_t result, const std::string & detail)
{
  if (call_no < 1 || call_no > call_.call_no) {
    throw std::logic_error("没有发出过这一次移货请求: " + std::to_string(call_no));
  }
  if (is_finished_) {
    return make_none();
  }

  // MOVED、NOT_MOVED 是对整个操作号的结论，不论对应第几次调用，也不论时限是否已过，都算数。
  if (result == TRANSFER_MOVED) {
    return finish(StationResultCode::SUCCEEDED, detail, std::nullopt);
  }
  if (result == TRANSFER_NOT_MOVED) {
    return finish(
      StationResultCode::FAILED, detail, "操作 " + call_.op_id + " 没有移动货物: " + detail);
  }
  if (result == TRANSFER_REJECTED_CONFLICT) {
    return finish(
      StationResultCode::FAULT, "操作号在 sim_world 已用于不同内容，无法确认货物是否已移动",
      std::nullopt);
  }
  if (result == TRANSFER_REJECTED_RUN_ID) {
    rejected_call_nos_.insert(call_no);
    if (is_every_call_rejected()) {
      const std::string reason = "sim_world 运行编号不符，须整体重启";
      return finish(
        StationResultCode::FAILED, reason, "操作 " + call_.op_id + ": " + reason);
    }
    return make_none();
  }
  // 默认值 0 和未定义的值不对应任何结论：这次调用可能已经移动了货物。
  has_unclear_reply_ = true;
  return make_none();
}

InquiryDecision TransferInquiry::make_call(std::chrono::steady_clock::time_point now)
{
  // 只有 call_no 改变：sim_world 按操作号去重，内容必须与第一次完全相同才算同一个请求。
  call_.call_no += 1;
  last_call_time_ = now;
  return {InquiryAction::CALL, call_, std::nullopt, std::nullopt};
}

InquiryDecision TransferInquiry::finish(
  StationResultCode code, const std::string & detail,
  const std::optional<std::string> & error_message)
{
  is_finished_ = true;
  return {InquiryAction::FINISH, std::nullopt, StationResult{code, detail}, error_message};
}

// 拒绝只说明那一次请求没有移动货物，所以要每一次都被拒，才能断定整个操作没有效果。
// 按调用编号记而不是数应答：同一次调用的应答重复送入时，不能顶替另一次没有应答的调用。
bool TransferInquiry::is_every_call_rejected() const
{
  return !has_unclear_reply_ &&
         static_cast<std::int64_t>(rejected_call_nos_.size()) == call_.call_no;
}

}  // namespace sim
}  // namespace wcs
