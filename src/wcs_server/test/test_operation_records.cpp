// 操作记录的测试（03 第 7 节“按操作记录”，04 第 4.5 节的目标请求表和取消请求表）。

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::NavFinished;
using wcs::core::OpType;
using wcs::core::StationFinished;
using wcs::server::ActionStatus;
using wcs::server::CancelGoal;
using wcs::server::CancelReplied;
using wcs::server::DeliverEvent;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::LogLevel;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecord;
using wcs::server::OperationRecords;
using wcs::server::RaiseShellAlarm;
using wcs::server::SendStage;
using wcs::server::ShellAction;
using wcs::server::ShellAlarmKind;
using wcs::server::StationResultReceived;
using wcs::server::SubstituteFailure;
using wcs::server::UnsentReason;
using wcs::server::WriteLog;

namespace
{

const char * const NAV_OP = "ORD-000001-01-NAV_SOURCE";
const char * const LOAD_OP = "ORD-000001-02-LOAD";

const char * const CANCEL_NAV = "cancel ORD-000001-01-NAV_SOURCE";
const char * const PENDING_ALARM =
  "alarm pending ORD-000001 ORD-000001-01-NAV_SOURCE "
  "设备 robot1：目标 ORD-000001-01-NAV_SOURCE 已发送，超过时限仍没有收到受理应答";
const char * const REJECTED_NAV =
  "nav ORD-000001-01-NAV_SOURCE 1 外壳：服务器拒绝受理目标";

/// 登记一个导航和一个装货，都还没有发出。
OperationRecords make_records()
{
  wcs::core::Operation nav;
  nav.op_id = NAV_OP;
  nav.order_id = "ORD-000001";
  nav.device_id = "robot1";
  nav.op_type = OpType::NAV_SOURCE;
  wcs::core::Operation load;
  load.op_id = LOAD_OP;
  load.order_id = "ORD-000001";
  load.device_id = "station_1";
  load.op_type = OpType::LOAD;
  OperationRecords records;
  EXPECT_TRUE(records.register_operation(nav));
  EXPECT_TRUE(records.register_operation(load));
  return records;
}

/// 两个目标都已调用发送，等待受理。
OperationRecords make_sent_records()
{
  OperationRecords records = make_records();
  records.mark_send_called(NAV_OP);
  records.mark_send_called(LOAD_OP);
  return records;
}

std::string describe_event(const wcs::core::Event & event)
{
  if (std::holds_alternative<NavFinished>(event)) {
    const NavFinished nav = std::get<NavFinished>(event);
    return "nav " + nav.op_id + " " + std::to_string(static_cast<int>(nav.result)) + " " +
           nav.reason;
  }
  const StationFinished station = std::get<StationFinished>(event);
  return "station " + station.op_id + " " + std::to_string(static_cast<int>(station.code)) +
         " " + station.detail;
}

/// 把动作写成一行文字，便于整个列表精确比对。日志只写级别，文字另行检查。
std::vector<std::string> describe(const std::vector<ShellAction> & actions)
{
  std::vector<std::string> lines;
  for (const ShellAction & action : actions) {
    if (std::holds_alternative<CancelGoal>(action)) {
      lines.push_back("cancel " + std::get<CancelGoal>(action).op_id);
    } else if (std::holds_alternative<DeliverEvent>(action)) {
      lines.push_back(describe_event(std::get<DeliverEvent>(action).event));
    } else if (std::holds_alternative<RaiseShellAlarm>(action)) {
      const RaiseShellAlarm alarm = std::get<RaiseShellAlarm>(action);
      const bool is_pending = alarm.kind == ShellAlarmKind::GOAL_RESPONSE_PENDING;
      lines.push_back(
        std::string(is_pending ? "alarm pending " : "alarm contract ") + alarm.order_id + " " +
        alarm.op_id + " " + alarm.reason);
    } else {
      lines.push_back(std::get<WriteLog>(action).level == LogLevel::INFO ? "info" : "warning");
    }
  }
  return lines;
}

SendStage stage_of(const OperationRecords & records, const std::string & op_id)
{
  return records.find(op_id).value().stage;
}

using Lines = std::vector<std::string>;

}  // namespace

// ---------- 登记和发送阶段 ----------

TEST(OperationRecords, Registered_IdentityStoredNotSent)
{
  const OperationRecords records = make_records();

  const OperationRecord nav = records.find(NAV_OP).value();
  EXPECT_EQ(nav.op_id, NAV_OP);
  EXPECT_EQ(nav.order_id, "ORD-000001");
  EXPECT_EQ(nav.device_id, "robot1");
  EXPECT_EQ(nav.op_type, OpType::NAV_SOURCE);
  EXPECT_EQ(nav.stage, SendStage::NOT_SENT);
  EXPECT_FALSE(nav.has_cancel_intent);
  EXPECT_FALSE(nav.is_cancel_attempted);
  EXPECT_FALSE(nav.is_cancel_call_failed);
  EXPECT_FALSE(nav.cancel_return_code.has_value());
  EXPECT_TRUE(nav.raised_alarms.empty());
  EXPECT_TRUE(nav.raw_results.empty());
  EXPECT_EQ(records.find(LOAD_OP).value().device_id, "station_1");
  EXPECT_EQ(records.find(LOAD_OP).value().op_type, OpType::LOAD);
  EXPECT_FALSE(records.find("ORD-000009-01-LOAD").has_value());
}

TEST(OperationRecords, DuplicateRegister_FirstRecordKept)
{
  OperationRecords records = make_sent_records();
  wcs::core::Operation other;
  other.op_id = NAV_OP;
  other.order_id = "ORD-000002";

  EXPECT_FALSE(records.register_operation(other));

  EXPECT_EQ(records.find(NAV_OP).value().order_id, "ORD-000001");
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::WAITING_ACCEPT);
}

TEST(OperationRecords, StageValues_MatchGetAmr)
{
  // 05 GetAmr 的 SEND_STATE_*。
  EXPECT_EQ(static_cast<int>(SendStage::NOT_SENT), 1);
  EXPECT_EQ(static_cast<int>(SendStage::WAITING_ACCEPT), 2);
  EXPECT_EQ(static_cast<int>(SendStage::ACCEPTED), 3);
  EXPECT_EQ(static_cast<int>(SendStage::REJECTED), 4);
  EXPECT_EQ(static_cast<int>(SendStage::ENDED), 5);
}

TEST(OperationRecords, NormalNav_StageAdvances)
{
  OperationRecords records = make_records();

  records.mark_send_called(NAV_OP);
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::WAITING_ACCEPT);

  EXPECT_TRUE(records.handle_accepted(GoalAccepted{NAV_OP}).empty());
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::ACCEPTED);

  EXPECT_EQ(
    describe(records.handle_nav_result({NAV_OP, ActionStatus::SUCCEEDED})),
    (Lines{"nav ORD-000001-01-NAV_SOURCE 0 "}));
  const OperationRecord record = records.find(NAV_OP).value();
  EXPECT_EQ(record.stage, SendStage::ENDED);
  ASSERT_EQ(record.raw_results.size(), 1u);
  EXPECT_EQ(std::get<NavResultReceived>(record.raw_results.front()).op_id, NAV_OP);
  EXPECT_EQ(
    std::get<NavResultReceived>(record.raw_results.front()).status, ActionStatus::SUCCEEDED);
  // 另一个操作不受影响。
  EXPECT_EQ(stage_of(records, LOAD_OP), SendStage::NOT_SENT);
}

TEST(OperationRecords, AcceptedAfterResult_StageNotMovedBack)
{
  OperationRecords records = make_sent_records();
  EXPECT_TRUE(records.request_cancel(NAV_OP).empty());
  records.handle_nav_result({NAV_OP, ActionStatus::ABORTED});

  // 原目标已有终结结果：阶段不后退，留着的取消意图也不再补发。
  EXPECT_EQ(describe(records.handle_accepted(GoalAccepted{NAV_OP})), (Lines{"warning"}));

  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::ENDED);
  EXPECT_FALSE(records.find(NAV_OP).value().is_cancel_attempted);
}

TEST(OperationRecords, RejectedOnceThenRepeated_FailureReportedOnce)
{
  OperationRecords records = make_sent_records();

  EXPECT_EQ(
    describe(records.handle_rejected(GoalRejected{NAV_OP})), (Lines{REJECTED_NAV}));
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::REJECTED);
  EXPECT_EQ(
    describe(records.handle_rejected(GoalRejected{LOAD_OP})),
    (Lines{"station ORD-000001-02-LOAD 2 外壳：服务器拒绝受理目标"}));

  EXPECT_EQ(describe(records.handle_rejected(GoalRejected{NAV_OP})), (Lines{"warning"}));
  EXPECT_EQ(describe(records.handle_accepted(GoalAccepted{NAV_OP})), (Lines{"warning"}));
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::REJECTED);
}

TEST(OperationRecords, RejectedAfterAcceptedOrResult_NoSubstituteFailure)
{
  OperationRecords records = make_sent_records();
  records.handle_accepted(GoalAccepted{NAV_OP});
  records.handle_station_result({LOAD_OP, ActionStatus::SUCCEEDED, true, 0, ""});

  // 受理过或有过结果，可能已经执行，不能当作没有执行去重试。
  EXPECT_EQ(describe(records.handle_rejected(GoalRejected{NAV_OP})), (Lines{"warning"}));
  EXPECT_EQ(describe(records.handle_rejected(GoalRejected{LOAD_OP})), (Lines{"warning"}));

  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::ACCEPTED);
  EXPECT_EQ(stage_of(records, LOAD_OP), SendStage::ENDED);
}

TEST(OperationRecords, NotSent_SubstituteFailureByOpType)
{
  OperationRecords records = make_records();
  const std::string detail = "外壳：动作服务器不可用，目标未发送";

  EXPECT_EQ(
    describe(records.handle_substitute_failure(SubstituteFailure{NAV_OP, detail})),
    (Lines{"nav ORD-000001-01-NAV_SOURCE 1 " + detail}));
  EXPECT_EQ(
    describe(records.handle_substitute_failure(SubstituteFailure{LOAD_OP, detail})),
    (Lines{"station ORD-000001-02-LOAD 2 " + detail}));

  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::NOT_SENT);
}

// ---------- 等待受理的报警 ----------

TEST(OperationRecords, PendingAlarm_OnlyOnce)
{
  OperationRecords records = make_sent_records();

  EXPECT_EQ(describe(records.check_response_pending(NAV_OP)), (Lines{PENDING_ALARM}));
  EXPECT_TRUE(records.check_response_pending(NAV_OP).empty());
  // 发送调用报错与超时是同一个原因。
  EXPECT_TRUE(records.report_send_call_failed(NAV_OP).empty());

  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::WAITING_ACCEPT);
  // 只对同一操作去重，另一个操作照常报警。
  EXPECT_EQ(records.check_response_pending(LOAD_OP).size(), 1u);
}

TEST(OperationRecords, SendCallFails_AlarmAtOnceAndStillWaiting)
{
  OperationRecords records = make_sent_records();

  EXPECT_EQ(
    describe(records.report_send_call_failed(NAV_OP)),
    (Lines{
    "alarm pending ORD-000001 ORD-000001-01-NAV_SOURCE "
    "设备 robot1：目标 ORD-000001-01-NAV_SOURCE 的发送调用报错，不能证明没有发出"}));
  EXPECT_TRUE(records.check_response_pending(NAV_OP).empty());
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::WAITING_ACCEPT);

  // 之后收到应答照常处理。
  EXPECT_TRUE(records.handle_accepted(GoalAccepted{NAV_OP}).empty());
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::ACCEPTED);
}

TEST(OperationRecords, PendingCheckNotWaiting_NoAlarm)
{
  OperationRecords not_sent = make_records();
  EXPECT_TRUE(not_sent.check_response_pending(NAV_OP).empty());

  OperationRecords accepted = make_sent_records();
  accepted.handle_accepted(GoalAccepted{NAV_OP});
  EXPECT_TRUE(accepted.check_response_pending(NAV_OP).empty());

  OperationRecords rejected = make_sent_records();
  rejected.handle_rejected(GoalRejected{NAV_OP});
  EXPECT_TRUE(rejected.check_response_pending(NAV_OP).empty());

  OperationRecords ended = make_sent_records();
  ended.handle_nav_result({NAV_OP, ActionStatus::SUCCEEDED});
  EXPECT_TRUE(ended.check_response_pending(NAV_OP).empty());
}

TEST(OperationRecords, RejectedAfterAlarm_StillReportsFailure)
{
  OperationRecords records = make_sent_records();
  EXPECT_EQ(records.check_response_pending(NAV_OP).size(), 1u);

  EXPECT_EQ(
    describe(records.handle_rejected(GoalRejected{NAV_OP})), (Lines{REJECTED_NAV}));
}

// ---------- 取消请求表 ----------

TEST(OperationRecords, CancelWhileWaiting_IntentKept)
{
  OperationRecords records = make_sent_records();

  EXPECT_TRUE(records.request_cancel(NAV_OP).empty());

  const OperationRecord record = records.find(NAV_OP).value();
  EXPECT_TRUE(record.has_cancel_intent);
  EXPECT_FALSE(record.is_cancel_attempted);
  EXPECT_EQ(record.stage, SendStage::WAITING_ACCEPT);
}

TEST(OperationRecords, AcceptedWithIntent_CanceledOnce)
{
  OperationRecords records = make_sent_records();
  records.request_cancel(NAV_OP);

  EXPECT_EQ(describe(records.handle_accepted(GoalAccepted{NAV_OP})), (Lines{CANCEL_NAV}));
  EXPECT_TRUE(records.find(NAV_OP).value().is_cancel_attempted);
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::ACCEPTED);

  // 重复的受理和再来一次的取消，都不再发送。
  EXPECT_EQ(describe(records.handle_accepted(GoalAccepted{NAV_OP})), (Lines{"warning"}));
  EXPECT_EQ(describe(records.request_cancel(NAV_OP)), (Lines{"warning"}));
}

TEST(OperationRecords, RejectedWithIntent_FailureReportedNoCancel)
{
  OperationRecords records = make_sent_records();
  records.request_cancel(NAV_OP);

  EXPECT_EQ(
    describe(records.handle_rejected(GoalRejected{NAV_OP})), (Lines{REJECTED_NAV}));
  EXPECT_FALSE(records.find(NAV_OP).value().is_cancel_attempted);
}

TEST(OperationRecords, CancelAccepted_SentOnce)
{
  OperationRecords records = make_sent_records();
  records.handle_accepted(GoalAccepted{NAV_OP});

  EXPECT_EQ(describe(records.request_cancel(NAV_OP)), (Lines{CANCEL_NAV}));
  EXPECT_EQ(describe(records.request_cancel(NAV_OP)), (Lines{"warning"}));

  // 已发出、还没有回包：尝试过，调用没有报错，返回码为空。
  const OperationRecord record = records.find(NAV_OP).value();
  EXPECT_TRUE(record.has_cancel_intent);
  EXPECT_TRUE(record.is_cancel_attempted);
  EXPECT_FALSE(record.is_cancel_call_failed);
  EXPECT_FALSE(record.cancel_return_code.has_value());
}

TEST(OperationRecords, CancelNotSentRejectedOrEnded_WarningOnly)
{
  OperationRecords not_sent = make_records();
  EXPECT_EQ(describe(not_sent.request_cancel(NAV_OP)), (Lines{"warning"}));
  EXPECT_FALSE(not_sent.find(NAV_OP).value().is_cancel_attempted);

  OperationRecords rejected = make_sent_records();
  rejected.handle_rejected(GoalRejected{NAV_OP});
  EXPECT_EQ(describe(rejected.request_cancel(NAV_OP)), (Lines{"warning"}));
  EXPECT_FALSE(rejected.find(NAV_OP).value().is_cancel_attempted);

  OperationRecords ended = make_sent_records();
  ended.handle_nav_result({NAV_OP, ActionStatus::SUCCEEDED});
  EXPECT_EQ(describe(ended.request_cancel(NAV_OP)), (Lines{"warning"}));
  EXPECT_FALSE(ended.find(NAV_OP).value().is_cancel_attempted);
}

TEST(OperationRecords, CancelCallFails_WarnedAndResultStillDelivered)
{
  OperationRecords records = make_sent_records();
  records.handle_accepted(GoalAccepted{NAV_OP});
  records.request_cancel(NAV_OP);

  EXPECT_EQ(describe(records.report_cancel_call_failed(NAV_OP)), (Lines{"warning"}));
  EXPECT_TRUE(records.find(NAV_OP).value().is_cancel_call_failed);
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::ACCEPTED);
  EXPECT_EQ(describe(records.request_cancel(NAV_OP)), (Lines{"warning"}));

  EXPECT_EQ(
    describe(records.handle_nav_result({NAV_OP, ActionStatus::CANCELED})),
    (Lines{"nav ORD-000001-01-NAV_SOURCE 2 "}));
}

TEST(CancelRequest, EachReturnCode_NeverBecomesResult)
{
  struct Sample
  {
    int return_code;
    bool is_goal_listed;
    LogLevel level;
    std::string text_part;
  };
  const std::vector<Sample> samples = {
    {0, true, LogLevel::INFO, "取消请求已被接受"},
    {1, false, LogLevel::WARNING, "ERROR_REJECTED"},
    {2, false, LogLevel::WARNING, "ERROR_UNKNOWN_GOAL_ID"},
    {3, false, LogLevel::WARNING, "ERROR_GOAL_TERMINATED"},
    {4, false, LogLevel::WARNING, "没有定义，原值 4"},
    {-1, true, LogLevel::WARNING, "没有定义，原值 -1"}};
  for (const Sample & sample : samples) {
    OperationRecords records = make_sent_records();
    records.handle_accepted(GoalAccepted{NAV_OP});
    records.request_cancel(NAV_OP);

    const std::vector<ShellAction> actions = records.handle_cancel_replied(
      CancelReplied{
      NAV_OP, static_cast<std::int8_t>(sample.return_code), sample.is_goal_listed});

    // 只有一条日志：没有交给内核的事件，也没有再次取消。
    ASSERT_EQ(actions.size(), 1u);
    ASSERT_TRUE(std::holds_alternative<WriteLog>(actions.front())) << sample.return_code;
    const WriteLog log = std::get<WriteLog>(actions.front());
    EXPECT_EQ(log.level, sample.level) << sample.return_code;
    EXPECT_NE(log.text.find(NAV_OP), std::string::npos) << log.text;
    EXPECT_NE(log.text.find(sample.text_part), std::string::npos) << log.text;

    const OperationRecord record = records.find(NAV_OP).value();
    EXPECT_EQ(record.cancel_return_code, static_cast<std::int8_t>(sample.return_code));
    EXPECT_EQ(record.stage, SendStage::ACCEPTED);
    EXPECT_TRUE(record.raw_results.empty());
  }
}

// 返回码是成功、列表却不含该目标：信息照记，另记一条警告（04 第 4.5 节）。
TEST(CancelRequest, AcceptedButGoalNotListed_InfoThenWarning)
{
  OperationRecords records = make_sent_records();
  records.handle_accepted(GoalAccepted{NAV_OP});
  records.request_cancel(NAV_OP);

  const std::vector<ShellAction> actions =
    records.handle_cancel_replied(CancelReplied{NAV_OP, 0, false});

  ASSERT_EQ(actions.size(), 2u);
  EXPECT_EQ(std::get<WriteLog>(actions.at(0)).level, LogLevel::INFO);
  EXPECT_NE(std::get<WriteLog>(actions.at(0)).text.find("继续等待原导航的结果"), std::string::npos);
  EXPECT_EQ(std::get<WriteLog>(actions.at(1)).level, LogLevel::WARNING);
  EXPECT_NE(std::get<WriteLog>(actions.at(1)).text.find("不含该目标"), std::string::npos);
  EXPECT_EQ(records.find(NAV_OP).value().stage, SendStage::ACCEPTED);
}

TEST(CancelRequest, ReplyAfterResult_CodeRecordedStageEnded)
{
  OperationRecords records = make_sent_records();
  records.handle_accepted(GoalAccepted{NAV_OP});
  records.request_cancel(NAV_OP);
  records.handle_nav_result({NAV_OP, ActionStatus::SUCCEEDED});

  EXPECT_EQ(
    describe(records.handle_cancel_replied(CancelReplied{NAV_OP, 3, false})),
    (Lines{"warning"}));

  const OperationRecord record = records.find(NAV_OP).value();
  EXPECT_EQ(record.cancel_return_code, static_cast<std::int8_t>(3));
  EXPECT_EQ(record.stage, SendStage::ENDED);
}

// ---------- 外壳自身的记录错误（04 第 4.6 节条件 5） ----------

TEST(OperationRecords, UnknownOperation_Throws)
{
  OperationRecords records;
  EXPECT_THROW(records.mark_send_called(NAV_OP), std::logic_error);
  EXPECT_THROW(records.report_send_call_failed(NAV_OP), std::logic_error);
  EXPECT_THROW(records.check_response_pending(NAV_OP), std::logic_error);
  EXPECT_THROW(records.request_cancel(NAV_OP), std::logic_error);
  EXPECT_THROW(records.report_cancel_call_failed(NAV_OP), std::logic_error);
  EXPECT_THROW(records.handle_accepted(GoalAccepted{NAV_OP}), std::logic_error);
  EXPECT_THROW(records.handle_rejected(GoalRejected{NAV_OP}), std::logic_error);
  EXPECT_THROW(records.handle_cancel_replied(CancelReplied{NAV_OP, 0, true}), std::logic_error);
  EXPECT_THROW(
    records.handle_nav_result({NAV_OP, ActionStatus::SUCCEEDED}), std::logic_error);
  EXPECT_THROW(
    records.handle_station_result({LOAD_OP, ActionStatus::SUCCEEDED, true, 0, ""}),
    std::logic_error);
  EXPECT_THROW(
    records.handle_substitute_failure(SubstituteFailure{NAV_OP, ""}), std::logic_error);
  EXPECT_FALSE(records.find(NAV_OP).has_value());
}

TEST(OperationRecords, FactContradictsRecord_ThrowsStageUnchanged)
{
  // 没有发出的目标不该收到任何应答或结果。
  OperationRecords not_sent = make_records();
  EXPECT_THROW(not_sent.handle_accepted(GoalAccepted{NAV_OP}), std::logic_error);
  EXPECT_THROW(not_sent.handle_rejected(GoalRejected{NAV_OP}), std::logic_error);
  EXPECT_THROW(
    not_sent.handle_nav_result({NAV_OP, ActionStatus::SUCCEEDED}), std::logic_error);
  EXPECT_THROW(
    not_sent.handle_station_result({LOAD_OP, ActionStatus::SUCCEEDED, true, 0, ""}),
    std::logic_error);
  EXPECT_EQ(stage_of(not_sent, NAV_OP), SendStage::NOT_SENT);
  EXPECT_EQ(stage_of(not_sent, LOAD_OP), SendStage::NOT_SENT);
  // 原始结果照样留下，供核实。
  EXPECT_EQ(not_sent.find(NAV_OP).value().raw_results.size(), 1u);
  EXPECT_EQ(not_sent.find(LOAD_OP).value().raw_results.size(), 1u);

  OperationRecords sent = make_sent_records();
  // 已调用过发送，就不能再发，也不能按“没有发出”代投失败。
  EXPECT_THROW(sent.mark_send_called(NAV_OP), std::logic_error);
  EXPECT_THROW(
    sent.handle_substitute_failure(SubstituteFailure{NAV_OP, ""}), std::logic_error);
  // 没有尝试过取消。
  EXPECT_THROW(sent.handle_cancel_replied(CancelReplied{NAV_OP, 0, true}), std::logic_error);
  EXPECT_THROW(sent.report_cancel_call_failed(NAV_OP), std::logic_error);
  EXPECT_FALSE(sent.find(NAV_OP).value().cancel_return_code.has_value());
  // 结果的种类与操作类型不符。
  EXPECT_THROW(
    sent.handle_nav_result({LOAD_OP, ActionStatus::SUCCEEDED}), std::logic_error);
  EXPECT_THROW(
    sent.handle_station_result({NAV_OP, ActionStatus::SUCCEEDED, true, 0, ""}),
    std::logic_error);
  EXPECT_EQ(stage_of(sent, NAV_OP), SendStage::WAITING_ACCEPT);
  EXPECT_EQ(stage_of(sent, LOAD_OP), SendStage::WAITING_ACCEPT);
}

// ---------- 没有发出的原因和被拦截的取消（04 第 4.6、4.7 节） ----------

TEST(OperationRecords, UnsentReason_FirstOneKept)
{
  OperationRecords records = make_records();
  EXPECT_FALSE(records.find(NAV_OP).value().unsent_reason.has_value());

  records.record_unsent(NAV_OP, UnsentReason::SERVER_UNAVAILABLE);
  records.record_unsent(NAV_OP, UnsentReason::STOP_BLOCKED);
  records.record_unsent(LOAD_OP, UnsentReason::SHUTDOWN_BLOCKED);

  EXPECT_EQ(records.find(NAV_OP).value().unsent_reason, UnsentReason::SERVER_UNAVAILABLE);
  EXPECT_EQ(records.find(LOAD_OP).value().unsent_reason, UnsentReason::SHUTDOWN_BLOCKED);
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::NOT_SENT);
  EXPECT_EQ(stage_of(records, LOAD_OP), SendStage::NOT_SENT);
}

TEST(OperationRecords, UnsentReasonForSentGoal_Throws)
{
  OperationRecords records = make_sent_records();

  EXPECT_THROW(records.record_unsent(NAV_OP, UnsentReason::STOP_BLOCKED), std::logic_error);
  EXPECT_THROW(
    records.record_unsent("ORD-000009-01-LOAD", UnsentReason::STOP_BLOCKED), std::logic_error);

  EXPECT_FALSE(records.find(NAV_OP).value().unsent_reason.has_value());
}

TEST(OperationRecords, BlockedCancel_IntentAndUnsentStageUnchanged)
{
  OperationRecords records = make_sent_records();

  records.record_blocked_cancel(NAV_OP, UnsentReason::STOP_BLOCKED);

  const OperationRecord record = records.find(NAV_OP).value();
  EXPECT_TRUE(record.has_cancel_intent);
  EXPECT_EQ(record.unsent_cancel_reason, UnsentReason::STOP_BLOCKED);
  EXPECT_FALSE(record.is_cancel_attempted);
  EXPECT_EQ(record.stage, SendStage::WAITING_ACCEPT);
}

TEST(OperationRecords, BlockedCancelAfterRealAttempt_AttemptKept)
{
  OperationRecords records = make_sent_records();
  records.handle_accepted(GoalAccepted{NAV_OP});
  records.request_cancel(NAV_OP);

  records.record_blocked_cancel(NAV_OP, UnsentReason::SHUTDOWN_BLOCKED);

  const OperationRecord record = records.find(NAV_OP).value();
  EXPECT_TRUE(record.is_cancel_attempted);
  EXPECT_EQ(record.unsent_cancel_reason, UnsentReason::SHUTDOWN_BLOCKED);
}

TEST(OperationRecords, UnsentCancelReason_FirstOneKept)
{
  struct Sample
  {
    UnsentReason first;
    UnsentReason second;
  };
  const std::vector<Sample> samples = {
    {UnsentReason::SHUTDOWN_BLOCKED, UnsentReason::STOP_BLOCKED},
    {UnsentReason::STOP_BLOCKED, UnsentReason::SHUTDOWN_BLOCKED}};
  for (const Sample & sample : samples) {
    SCOPED_TRACE(static_cast<int>(sample.first));
    // 先撤掉一次取消尝试，再拦截一次内核的取消。
    OperationRecords withdrawn = make_sent_records();
    withdrawn.request_cancel(NAV_OP);
    withdrawn.handle_accepted(GoalAccepted{NAV_OP});
    withdrawn.withdraw_cancel_attempt(NAV_OP, sample.first);
    withdrawn.record_blocked_cancel(NAV_OP, sample.second);
    EXPECT_EQ(withdrawn.find(NAV_OP).value().unsent_cancel_reason, sample.first);

    // 反过来：先拦截内核的取消，受理后补发的取消又被撤掉。
    OperationRecords blocked = make_sent_records();
    blocked.record_blocked_cancel(NAV_OP, sample.first);
    blocked.handle_accepted(GoalAccepted{NAV_OP});
    blocked.withdraw_cancel_attempt(NAV_OP, sample.second);
    EXPECT_EQ(blocked.find(NAV_OP).value().unsent_cancel_reason, sample.first);
  }
}

TEST(OperationRecords, WithdrawCancel_AttemptClearedStageUnchanged)
{
  OperationRecords records = make_sent_records();
  records.request_cancel(NAV_OP);
  ASSERT_EQ(describe(records.handle_accepted(GoalAccepted{NAV_OP})), (Lines{CANCEL_NAV}));

  records.withdraw_cancel_attempt(NAV_OP, UnsentReason::SHUTDOWN_BLOCKED);

  const OperationRecord record = records.find(NAV_OP).value();
  EXPECT_FALSE(record.is_cancel_attempted);
  EXPECT_EQ(record.unsent_cancel_reason, UnsentReason::SHUTDOWN_BLOCKED);
  EXPECT_TRUE(record.has_cancel_intent);
  EXPECT_EQ(record.stage, SendStage::ACCEPTED);
}

TEST(OperationRecords, WithdrawWithoutPendingAttempt_Throws)
{
  // 从来没有尝试过。
  OperationRecords none = make_sent_records();
  EXPECT_THROW(
    none.withdraw_cancel_attempt(NAV_OP, UnsentReason::STOP_BLOCKED), std::logic_error);
  EXPECT_FALSE(none.find(NAV_OP).value().unsent_cancel_reason.has_value());

  // 已经有回包：请求确实发出过。
  OperationRecords replied = make_sent_records();
  replied.handle_accepted(GoalAccepted{NAV_OP});
  replied.request_cancel(NAV_OP);
  replied.handle_cancel_replied(CancelReplied{NAV_OP, 0, true});
  EXPECT_THROW(
    replied.withdraw_cancel_attempt(NAV_OP, UnsentReason::STOP_BLOCKED), std::logic_error);
  EXPECT_TRUE(replied.find(NAV_OP).value().is_cancel_attempted);

  // 调用报过错：调用过，不能证明没有发出。
  OperationRecords failed = make_sent_records();
  failed.handle_accepted(GoalAccepted{NAV_OP});
  failed.request_cancel(NAV_OP);
  failed.report_cancel_call_failed(NAV_OP);
  EXPECT_THROW(
    failed.withdraw_cancel_attempt(NAV_OP, UnsentReason::STOP_BLOCKED), std::logic_error);
  EXPECT_TRUE(failed.find(NAV_OP).value().is_cancel_attempted);
}

// ---------- 发送调用是否正常返回 ----------

TEST(OperationRecords, SendReturned_MarkedOnlyForThatGoal)
{
  OperationRecords records = make_sent_records();
  EXPECT_FALSE(records.find(NAV_OP).value().is_send_returned);

  records.mark_send_returned(NAV_OP);

  EXPECT_TRUE(records.find(NAV_OP).value().is_send_returned);
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::WAITING_ACCEPT);
  EXPECT_FALSE(records.find(LOAD_OP).value().is_send_returned);
}

TEST(OperationRecords, SendReturnedWithoutCall_ThrowsRecordUnchanged)
{
  OperationRecords records = make_records();

  EXPECT_THROW(records.mark_send_returned(NAV_OP), std::logic_error);
  EXPECT_THROW(records.mark_send_returned("ORD-000009-01-LOAD"), std::logic_error);

  EXPECT_FALSE(records.find(NAV_OP).value().is_send_returned);
  EXPECT_EQ(stage_of(records, NAV_OP), SendStage::NOT_SENT);
  EXPECT_FALSE(records.find("ORD-000009-01-LOAD").has_value());
}

// ---------- 全部记录 ----------

TEST(OperationRecords, All_EveryRecordSortedByOpId)
{
  OperationRecords records;
  EXPECT_TRUE(records.all().empty());
  // 按与排序相反的次序登记。
  for (const char * const op_id : {"ORD-000002-01-NAV_SOURCE", LOAD_OP, NAV_OP}) {
    wcs::core::Operation operation;
    operation.op_id = op_id;
    ASSERT_TRUE(records.register_operation(operation));
  }
  records.mark_send_called(NAV_OP);

  Lines lines;
  for (const auto & [op_id, record] : records.all()) {
    lines.push_back(
      op_id + " " + record.op_id + " " + std::to_string(static_cast<int>(record.stage)));
  }

  EXPECT_EQ(
    lines, (Lines{
    "ORD-000001-01-NAV_SOURCE ORD-000001-01-NAV_SOURCE 2",
    "ORD-000001-02-LOAD ORD-000001-02-LOAD 1",
    "ORD-000002-01-NAV_SOURCE ORD-000002-01-NAV_SOURCE 1"}));
}

// ---------- 发送途中出错 ----------

TEST(OperationRecords, SendInterrupted_AlarmOnceForWaitingGoal)
{
  OperationRecords records = make_sent_records();

  const std::vector<ShellAction> actions = records.report_send_interrupted(NAV_OP);

  EXPECT_EQ(
    describe(actions),
    (Lines{
    "alarm pending ORD-000001 ORD-000001-01-NAV_SOURCE "
    "设备 robot1：目标 ORD-000001-01-NAV_SOURCE 发送过程中出现内部错误，"
    "不能证明没有发出，也不会再有超时报警"}));
  EXPECT_TRUE(records.report_send_interrupted(NAV_OP).empty());
  EXPECT_TRUE(records.check_response_pending(NAV_OP).empty());
}

TEST(OperationRecords, SendInterruptedAfterAlarmOrAccept_NoAlarm)
{
  OperationRecords alarmed = make_sent_records();
  alarmed.report_send_call_failed(NAV_OP);
  EXPECT_TRUE(alarmed.report_send_interrupted(NAV_OP).empty());

  OperationRecords accepted = make_sent_records();
  accepted.handle_accepted(GoalAccepted{NAV_OP});
  EXPECT_TRUE(accepted.report_send_interrupted(NAV_OP).empty());
}

// ---------- 已拒绝的目标又收到结果 ----------

TEST(OperationRecords, ResultAfterRejected_ThrowsRawResultKept)
{
  OperationRecords records = make_sent_records();
  records.handle_rejected(GoalRejected{NAV_OP});
  records.handle_rejected(GoalRejected{LOAD_OP});

  EXPECT_THROW(
    records.handle_nav_result({NAV_OP, ActionStatus::SUCCEEDED}), std::logic_error);
  EXPECT_THROW(
    records.handle_station_result({LOAD_OP, ActionStatus::SUCCEEDED, true, 0, ""}),
    std::logic_error);

  for (const char * op_id : {NAV_OP, LOAD_OP}) {
    EXPECT_EQ(stage_of(records, op_id), SendStage::REJECTED);
    EXPECT_EQ(records.find(op_id).value().raw_results.size(), 1u);
  }
}

TEST(OperationRecords, MarkSubstituteHandled_SetsOnlyThatRecord)
{
  OperationRecords records = make_records();
  EXPECT_FALSE(records.find(NAV_OP).value().is_substitute_handled);

  records.mark_substitute_handled(NAV_OP);

  EXPECT_TRUE(records.find(NAV_OP).value().is_substitute_handled);
  EXPECT_FALSE(records.find(LOAD_OP).value().is_substitute_handled);
  EXPECT_THROW(records.mark_substitute_handled("ORD-000009-01-LOAD"), std::logic_error);
}
