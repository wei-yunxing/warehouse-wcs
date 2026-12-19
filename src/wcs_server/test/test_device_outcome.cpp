// 动作结果翻译的测试（03 第 5 节“结果映射”，04 第 4.5 节“工作站结果契约”）。

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/device_outcome.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::NavFinished;
using wcs::core::NavResult;
using wcs::core::StationFinished;
using wcs::core::StationResultCode;
using wcs::server::ActionStatus;
using wcs::server::DeliverEvent;
using wcs::server::ILLEGAL_NAV_RESULT;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecord;
using wcs::server::OperationRecords;
using wcs::server::RaiseShellAlarm;
using wcs::server::SendStage;
using wcs::server::ShellAction;
using wcs::server::ShellAlarmKind;
using wcs::server::StationResultReceived;
using wcs::server::translate_nav_result;
using wcs::server::translate_station_result;

namespace
{

const char * const NAV_OP = "ORD-000001-01-NAV_SOURCE";
const char * const LOAD_OP = "ORD-000001-02-LOAD";

/// 已经发出、等待应答的装货操作。
OperationRecords make_sent_load()
{
  wcs::core::Operation operation;
  operation.op_id = LOAD_OP;
  operation.order_id = "ORD-000001";
  operation.device_id = "station_1";
  operation.op_type = wcs::core::OpType::LOAD;
  OperationRecords records;
  EXPECT_TRUE(records.register_operation(operation));
  records.mark_send_called(LOAD_OP);
  return records;
}

}  // namespace

TEST(DeviceOutcome, NavFinalStatus_MappedOneByOne)
{
  const NavFinished succeeded = translate_nav_result({NAV_OP, ActionStatus::SUCCEEDED});
  EXPECT_EQ(succeeded.op_id, NAV_OP);
  EXPECT_EQ(succeeded.result, NavResult::SUCCEEDED);
  EXPECT_EQ(succeeded.reason, "");

  const NavFinished aborted = translate_nav_result({NAV_OP, ActionStatus::ABORTED});
  EXPECT_EQ(aborted.op_id, NAV_OP);
  EXPECT_EQ(aborted.result, NavResult::FAILED);
  EXPECT_EQ(aborted.reason, "");

  const NavFinished canceled = translate_nav_result({NAV_OP, ActionStatus::CANCELED});
  EXPECT_EQ(canceled.op_id, NAV_OP);
  EXPECT_EQ(canceled.result, NavResult::CANCELED);
  EXPECT_EQ(canceled.reason, "");
}

TEST(DeviceOutcome, NavUnknownStatus_BecomesIllegalResult)
{
  // 固定的非法结果码不能与任何合法取值相同，否则内核会当作终结结果。
  EXPECT_NE(ILLEGAL_NAV_RESULT, NavResult::SUCCEEDED);
  EXPECT_NE(ILLEGAL_NAV_RESULT, NavResult::FAILED);
  EXPECT_NE(ILLEGAL_NAV_RESULT, NavResult::CANCELED);

  // 0 是 UNKNOWN，1–3 是中间状态，其余没有定义。
  for (const int raw : {0, 1, 2, 3, 7, 127, -1}) {
    const NavFinished finished =
      translate_nav_result({NAV_OP, static_cast<ActionStatus>(raw)});
    EXPECT_EQ(finished.op_id, NAV_OP);
    EXPECT_EQ(finished.result, ILLEGAL_NAV_RESULT) << raw;
    EXPECT_EQ(
      finished.reason,
      "外壳：导航动作的外层状态不是终结状态，原值 " + std::to_string(raw));
  }
}

TEST(DeviceOutcome, StationSucceededWithResult_CodeAndDetailUnchanged)
{
  // 4 和 255 不是合法的结果码，也要原样交给内核，由内核按 FAULT 判断。
  for (const int code : {0, 1, 2, 3, 4, 255}) {
    const std::optional<StationFinished> finished = translate_station_result(
      {LOAD_OP, ActionStatus::SUCCEEDED, true, static_cast<std::uint8_t>(code), "夹具说明"});
    ASSERT_TRUE(finished.has_value());
    EXPECT_EQ(finished.value().op_id, LOAD_OP);
    EXPECT_EQ(static_cast<int>(finished.value().code), code);
    EXPECT_EQ(finished.value().detail, "夹具说明");
  }
}

TEST(DeviceOutcome, StationOuterNotSucceeded_AlarmOnly)
{
  struct Sample
  {
    StationResultReceived received;
    std::string reason;
  };
  // code 都写 0（成功）：外层不对时，看上去成功的结果体也不能当作业务结果。
  const std::vector<Sample> samples = {
    {{LOAD_OP, ActionStatus::ABORTED, true, 0, "完成"},
      "动作外层状态 6，结果体 code 0，detail“完成”"},
    {{LOAD_OP, ActionStatus::CANCELED, true, 0, ""}, "动作外层状态 5，结果体 code 0，detail“”"},
    {{LOAD_OP, ActionStatus::UNKNOWN, false, 0, ""}, "动作外层状态 0，没有结果体"},
    {{LOAD_OP, ActionStatus::SUCCEEDED, false, 0, ""}, "动作外层状态 4，没有结果体"}};
  for (const Sample & sample : samples) {
    EXPECT_FALSE(translate_station_result(sample.received).has_value());

    OperationRecords records = make_sent_load();
    const std::vector<ShellAction> actions = records.handle_station_result(sample.received);

    ASSERT_EQ(actions.size(), 1u);
    ASSERT_TRUE(std::holds_alternative<RaiseShellAlarm>(actions.front()));
    const RaiseShellAlarm alarm = std::get<RaiseShellAlarm>(actions.front());
    EXPECT_EQ(alarm.kind, ShellAlarmKind::STATION_RESULT_CONTRACT);
    EXPECT_EQ(alarm.order_id, "ORD-000001");
    EXPECT_EQ(alarm.op_id, LOAD_OP);
    EXPECT_EQ(
      alarm.reason,
      "设备 station_1：目标 ORD-000001-02-LOAD 的装卸结果不符合契约：" + sample.reason);
    // 第二次不再报警，但两次的原始结果都要留下。
    EXPECT_TRUE(records.handle_station_result(sample.received).empty());
    const OperationRecord record = records.find(LOAD_OP).value();
    EXPECT_EQ(record.stage, SendStage::ENDED);
    EXPECT_EQ(record.raw_results.size(), 2u);
  }
}

TEST(DeviceOutcome, LateResultAfterFault_RawResultKept)
{
  OperationRecords records = make_sent_load();
  records.handle_station_result({LOAD_OP, ActionStatus::SUCCEEDED, true, 3, "夹具卡住"});

  // FAULT 转人工核验之后，又到了一个矛盾的“成功”。
  const std::vector<ShellAction> actions =
    records.handle_station_result({LOAD_OP, ActionStatus::SUCCEEDED, true, 0, "已装好"});

  // 仍然交给内核，由内核按 E2 或 E4 处理，外壳不代为丢弃。
  ASSERT_EQ(actions.size(), 1u);
  ASSERT_TRUE(std::holds_alternative<DeliverEvent>(actions.front()));
  const wcs::core::Event event = std::get<DeliverEvent>(actions.front()).event;
  ASSERT_TRUE(std::holds_alternative<StationFinished>(event));
  EXPECT_EQ(std::get<StationFinished>(event).op_id, LOAD_OP);
  EXPECT_EQ(std::get<StationFinished>(event).code, StationResultCode::SUCCEEDED);
  EXPECT_EQ(std::get<StationFinished>(event).detail, "已装好");

  const OperationRecord record = records.find(LOAD_OP).value();
  ASSERT_EQ(record.raw_results.size(), 2u);
  const auto first = std::get<StationResultReceived>(record.raw_results.at(0));
  EXPECT_EQ(first.op_id, LOAD_OP);
  EXPECT_EQ(first.status, ActionStatus::SUCCEEDED);
  EXPECT_TRUE(first.has_result);
  EXPECT_EQ(first.code, 3);
  EXPECT_EQ(first.detail, "夹具卡住");
  const auto second = std::get<StationResultReceived>(record.raw_results.at(1));
  EXPECT_EQ(second.status, ActionStatus::SUCCEEDED);
  EXPECT_TRUE(second.has_result);
  EXPECT_EQ(second.code, 0);
  EXPECT_EQ(second.detail, "已装好");
}
