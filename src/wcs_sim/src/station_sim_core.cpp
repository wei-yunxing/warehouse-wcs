// 仿真工作站的实现（04 第 4.7 节）。核对日志先于它所记的动作写出（04 第 8 节“记录与刷新”）。

#include "wcs_sim/station_sim_core.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace wcs
{
namespace sim
{

namespace
{

constexpr char LOG_STOPPED_REFUSAL[] = "核对日志已停写，本次未执行";
constexpr char RUN_ID_REFUSAL[] =
  "工作站因运行编号不符已进入拒绝状态，须整体重启，本次未执行";
constexpr char NOT_REQUESTED[] = "核对日志已停写，未发出移货请求";

// 按操作表中的一项给出查询结论（05 第 1.3 节），说明文字中还不含运行编号。
StationQueryReply describe_operation(const std::optional<StationOperation> & operation)
{
  if (!operation.has_value()) {
    return {StationQueryStatus::NOT_FOUND, "本工作站的操作表中没有这个操作号"};
  }
  if (!operation->result.has_value()) {
    return {StationQueryStatus::RUNNING, "正在执行"};
  }
  const std::string & detail = operation->result->detail;
  switch (operation->result->code) {
    case StationResultCode::SUCCEEDED:
      return {StationQueryStatus::SUCCEEDED, "已成功: " + detail};
    case StationResultCode::REJECTED:
      return {StationQueryStatus::FAILED, "已拒绝，未执行: " + detail};
    case StationResultCode::FAILED:
      return {StationQueryStatus::FAILED, "已失败: " + detail};
    case StationResultCode::FAULT:
      return {StationQueryStatus::FAULT, "结果为 FAULT: " + detail};
  }
  throw std::logic_error("操作表中的结果码不合法");
}

}  // namespace

StationSimCore::StationSimCore(
  const std::string & station_id, const std::string & log_dir, SystemCalls & system,
  DiagnosticLog diagnostic)
: station_id_(station_id),
  diagnostic_(std::move(diagnostic)),
  check_log_(
    log_dir, "station_sim." + station_id, system,
    [this](const std::string & message) {report_log_error(message);})
{
}

std::optional<std::string> StationSimCore::start()
{
  require_stage(Stage::CONSTRUCTED);
  const std::optional<std::string> open_error = check_log_.open();
  if (open_error.has_value()) {
    return open_error;
  }
  if (!write_record(make_start(station_id_)) || !check_log_.flush()) {
    return "核对日志开头的记录写出或刷新失败";
  }
  stage_ = Stage::STARTED;
  return std::nullopt;
}

void StationSimCore::begin(StationPort & port, const StationTiming & timing)
{
  require_stage(Stage::STARTED);
  port_ = &port;
  timing_ = timing;
  stage_ = Stage::RUNNING;
}

void StationSimCore::handle_goal(
  GoalId goal_id, const StationGoal & goal, std::chrono::steady_clock::time_point now)
{
  require_stage(Stage::RUNNING);
  // 写不进也继续：停写只影响新操作，由下面的拒绝说明处理。
  write_record(make_goal_received(goal));
  if (!accept_run_id(goal_id, goal)) {
    return;
  }

  const StationGoalDecision decision = operations_.accept(goal, find_refusal());
  switch (decision.action) {
    case StationGoalAction::EXECUTE:
      start_execution(goal_id, goal, now);
      return;
    case StationGoalAction::WAIT:
      // 操作表中没有结果的只有正在执行的那一个，所以这时 execution_ 一定有值。
      execution_.value().waiting_goal_ids.push_back(goal_id);
      return;
    case StationGoalAction::REJECT:
      write_record(make_result(goal.op_id, decision.reply->code, decision.reply->detail));
      report_not_executed(goal.op_id, decision.reply->detail);
      break;
    case StationGoalAction::REPLY_OLD:
      write_record(make_old_result(goal.op_id, decision.reply->code, decision.reply->detail));
      break;
    case StationGoalAction::REPLY_CONFLICT:
      write_record(make_conflict(goal, decision.reply->code, decision.reply->detail));
      report_not_executed(goal.op_id, decision.reply->detail);
      break;
  }
  port_->reply_goal(goal_id, decision.reply.value());
}

void StationSimCore::check(std::chrono::steady_clock::time_point now)
{
  require_stage(Stage::RUNNING);
  if (!execution_.has_value()) {
    return;
  }
  if (!execution_->has_requested) {
    // 因别的目标停写：不再发出第一次请求，结果已经确定，不用等到时间。
    if (check_log_.is_stopped()) {
      finish_execution({StationResultCode::FAILED, NOT_REQUESTED});
      return;
    }
    if (now < execution_->first_call_time) {
      return;
    }
  }
  apply(execution_->inquiry.check(now, port_->is_transfer_ready()));
}

void StationSimCore::handle_transfer_reply(
  const std::string & op_id, std::int64_t call_no, std::uint8_t result,
  const std::string & detail)
{
  require_stage(Stage::RUNNING);
  write_record(make_transfer_reply(op_id, call_no, result, detail));
  // 已经给出结果的操作，迟到的应答只留下记录（04 第 4.7 节：结果一旦给出就不再改变）。
  if (!execution_.has_value() || execution_->goal.op_id != op_id) {
    return;
  }
  apply(execution_->inquiry.handle_reply(call_no, result, detail));
}

StationQueryReply StationSimCore::query(const std::string & op_id) const
{
  require_stage(Stage::RUNNING);
  StationQueryReply reply = describe_operation(operations_.find(op_id));
  reply.detail += "；绑定的运行编号: " + bound_run_id_.value_or("尚未收到");
  return reply;
}

bool StationSimCore::finish()
{
  require_stage(Stage::RUNNING);
  // 先改阶段：结束步骤中的失败只处理日志，不进入拒绝状态（04 第 8 节）。
  stage_ = Stage::FINISHED;
  return check_log_.finish();
}

void StationSimCore::require_stage(Stage stage) const
{
  if (stage_ != stage) {
    throw std::logic_error("工作站的调用顺序不对");
  }
}

// 返回 false 表示写入失败或已经停写。停写由 CheckLog 报告一次，这里不另外报告。
bool StationSimCore::write_record(const StationRecord & record)
{
  return check_log_.write(record.kind, record.fields);
}

// 接收核对日志的错误级日志：停写，或已提交之后关闭提交标记出错。
void StationSimCore::report_log_error(const std::string & message)
{
  // 只有运行期间的停写进入拒绝状态；启动阶段和结束步骤中的只报告原消息。
  if (stage_ != Stage::RUNNING) {
    diagnostic_.error(message);
    return;
  }
  diagnostic_.error(message + "；工作站进入拒绝状态，须整体停机");
}

void StationSimCore::report_not_executed(const std::string & op_id, const std::string & detail)
{
  diagnostic_.info("没有执行目标 " + op_id + ": " + detail);
}

// 核对运行编号，第一次收到时绑定。返回 false 表示已经拒绝并答复，不再查操作表：
// 它可能与本次运行的操作同号，写进操作表会毁掉真实的执行证据（04 第 4.7 节）。
bool StationSimCore::accept_run_id(GoalId goal_id, const StationGoal & goal)
{
  std::string reason;
  switch (check_run_id(goal.run_id, bound_run_id_)) {
    case RunIdCheck::MATCHED:
      return true;
    case RunIdCheck::FIRST:
      // 写不进也算绑定，否则停写之后分不出哪个编号是本次运行的。
      bound_run_id_ = goal.run_id;
      check_log_.bind(goal.run_id);
      return true;
    case RunIdCheck::INVALID:
      reason = "运行编号无效";
      write_record(make_reject_run_id(goal, reason));
      report_not_executed(goal.op_id, reason);
      break;
    case RunIdCheck::MISMATCHED:
      reason = "运行编号不符，须整体重启";
      write_record(make_reject_run_id(goal, reason));
      if (has_run_id_mismatch_) {
        report_not_executed(goal.op_id, reason);
      } else {
        has_run_id_mismatch_ = true;
        diagnostic_.error(
          "收到不同的运行编号 " + goal.run_id + "，本工作站绑定的是 " + bound_run_id_.value() +
          "；工作站进入拒绝状态，须整体停机");
      }
      break;
  }
  port_->reply_goal(goal_id, {StationResultCode::REJECTED, reason});
  return false;
}

// 工作站处于拒绝状态时的说明，不在拒绝状态时返回空。两个原因都有时写停写的。
std::optional<std::string> StationSimCore::find_refusal() const
{
  if (check_log_.is_stopped()) {
    return LOG_STOPPED_REFUSAL;
  }
  if (has_run_id_mismatch_) {
    return RUN_ID_REFUSAL;
  }
  return std::nullopt;
}

void StationSimCore::start_execution(
  GoalId goal_id, const StationGoal & goal, std::chrono::steady_clock::time_point now)
{
  if (!write_record(make_exec_start(goal))) {
    // 动作以这条记录为界，写不进就确实没有开始，可以改记“已拒绝，未执行”。
    const StationResult rejected = {StationResultCode::REJECTED, LOG_STOPPED_REFUSAL};
    operations_.set_result(goal.op_id, rejected);
    port_->reply_goal(goal_id, rejected);
    return;
  }
  execution_ = Execution{
    goal, {goal_id}, now + timing_.operation_time,
    TransferInquiry(goal, station_id_, timing_.transfer), false};
}

void StationSimCore::apply(const InquiryDecision & decision)
{
  switch (decision.action) {
    case InquiryAction::NONE:
      return;
    case InquiryAction::CALL:
      request_transfer(decision.call.value());
      return;
    case InquiryAction::FINISH:
      if (decision.error_message.has_value()) {
        diagnostic_.error(decision.error_message.value());
      }
      finish_execution(decision.result.value());
      return;
  }
}

void StationSimCore::request_transfer(const TransferCall & call)
{
  const bool is_written = write_record(make_transfer_call(call));
  if (!is_written && !execution_->has_requested) {
    finish_execution({StationResultCode::FAILED, NOT_REQUESTED});
    return;
  }
  // 发出过请求之后，写不进也要继续查明：货物可能已经移动，停下来就永远不知道结果。
  // 先记下再调用：调用报错不能证明请求没有送达，仍算已发出。
  execution_->has_requested = true;
  const std::optional<std::string> call_error =
    port_->call_transfer(call, execution_->goal.run_id);
  if (call_error.has_value()) {
    write_record(make_transfer_error(call.op_id, call.call_no, call_error.value()));
  }
}

void StationSimCore::finish_execution(const StationResult & result)
{
  const std::string op_id = execution_->goal.op_id;
  const std::vector<GoalId> goal_ids = execution_->waiting_goal_ids;
  operations_.set_result(op_id, result);
  write_record(make_result(op_id, result.code, result.detail));
  // 先清掉再答复：答复时这个操作已经结束，工作站可以接受下一个。
  execution_.reset();
  for (const GoalId goal_id : goal_ids) {
    port_->reply_goal(goal_id, result);
  }
}

}  // namespace sim
}  // namespace wcs
