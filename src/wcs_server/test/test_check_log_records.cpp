// wcs_server 核对日志记录种类的测试：编码后的整行与 06 第 7.4 节的字段表逐字节比对。

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

#include "wcs_server/check_log_records.hpp"

using wcs::core::Operation;
using wcs::core::OpType;
using wcs::core::SendNav;
using wcs::core::SendStationOp;
using wcs::server::ActionStatus;
using wcs::server::CancelReplied;
using wcs::server::CancelSource;
using wcs::server::CheckLogRecord;
using wcs::server::DeviceConfig;
using wcs::server::LoggedCommand;
using wcs::server::LoggedStage;
using wcs::server::NavResultReceived;
using wcs::server::OperationRecord;
using wcs::server::ResolvedNav;
using wcs::server::ResolvedStationOp;
using wcs::server::StationResultReceived;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

std::string encode(const CheckLogRecord & record)
{
  return wcs::server::encode_record(1, 2, RUN_ID, record.kind, record.fields);
}

// 没有发生替换时应得的整行；fields 是公共字段之后的部分。
std::string make_line(const std::string & kind, const std::string & fields)
{
  return std::string(R"({"seq":1,"mono_ns":2,"run_id":")") + RUN_ID +
         R"(","kind":")" + kind + R"(","replaced":[],)" + fields + "}\n";
}

// 操作中的设备编号不应出现在任何 SEND_BEGIN 里（取消记录用的是外壳记录），故意与目标不同。
Operation make_operation(OpType op_type)
{
  Operation operation;
  operation.op_id = "OP-1";
  operation.order_id = "ORDER-1";
  operation.device_id = "DEVICE-9";
  operation.op_type = op_type;
  return operation;
}

// 外壳为同一个操作保存的记录。被拦截的命令从它取订单号和导航的类型。
OperationRecord make_operation_record(OpType op_type)
{
  const Operation operation = make_operation(op_type);
  OperationRecord record;
  record.op_id = operation.op_id;
  record.order_id = operation.order_id;
  record.device_id = operation.device_id;
  record.op_type = operation.op_type;
  return record;
}

// 各字符串互不相同，字段写错位置时才能发现。
ResolvedNav make_resolved_nav(OpType op_type)
{
  return {make_operation(op_type), {"OP-1", "ORDER-1", "AMR-1", "TARGET-1"}};
}

// 装卸记录全部取自目标：操作保留默认的导航类型，取错来源时能发现。
ResolvedStationOp make_resolved_station(OpType op_type)
{
  return {
    make_operation(OpType::NAV_SOURCE),
    {"OP-1", "ORDER-1", "RUN-1", "STATION-1", "AMR-1", op_type, "CARGO-1"}};
}

SendNav make_send_nav()
{
  return {"OP-1", "AMR-1", "TARGET-1"};
}

SendStationOp make_send_station(OpType op_type)
{
  return {"OP-1", "STATION-1", "AMR-1", op_type, "CARGO-1"};
}

OperationRecord make_cancel_target()
{
  OperationRecord record;
  record.op_id = "OP-RECORD";
  record.order_id = "ORDER-1";
  record.device_id = "AMR-1";
  record.op_type = OpType::NAV_DEST;
  return record;
}

StationResultReceived make_station_result(std::uint8_t code, const std::string & detail)
{
  return {"OP-1", ActionStatus::SUCCEEDED, true, code, detail};
}

// 抛出 std::logic_error 时返回它的说明；没有抛出时返回空串。
template<typename Call>
std::string find_logic_error(const Call & call)
{
  try {
    call();
  } catch (const std::logic_error & error) {
    return error.what();
  }
  return "";
}

}  // namespace

TEST(CheckLogRecords, Start_FieldsMatchSpec)
{
  EXPECT_EQ(
    encode(wcs::server::make_start_record()),
    make_line("START", R"("process":"wcs_server","station_id":null)"));
}

TEST(CheckLogRecords, Devices_IdsAreSorted)
{
  DeviceConfig config;
  config.stations = {{"STATION_C", {}, {}}, {"STATION_A", {}, {}}, {"STATION_B", {}, {}}};
  config.amr_ids = {"robot2", "robot1"};

  EXPECT_EQ(
    encode(wcs::server::make_devices_record(config)),
    make_line(
      "DEVICES",
      R"("stations":["STATION_A","STATION_B","STATION_C"],"amrs":["robot1","robot2"])"));
}

TEST(CheckLogRecords, Devices_EmptyConfig_WritesEmptyArrays)
{
  EXPECT_EQ(
    encode(wcs::server::make_devices_record(DeviceConfig{})),
    make_line("DEVICES", R"("stations":[],"amrs":[])"));
}

TEST(CheckLogRecords, SendBegin_NavSource)
{
  EXPECT_EQ(
    encode(wcs::server::make_send_begin_record(make_resolved_nav(OpType::NAV_SOURCE))),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_NAV","cancel_source":null,"order_id":"ORDER-1",)"
      R"("amr_id":"AMR-1","station_id":null,"op_type":"NAV_SOURCE","cargo_id":null,)"
      R"("from_location":null,"to_location":"TARGET-1")"));
}

TEST(CheckLogRecords, SendBegin_NavDest)
{
  EXPECT_EQ(
    encode(wcs::server::make_send_begin_record(make_resolved_nav(OpType::NAV_DEST))),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_NAV","cancel_source":null,"order_id":"ORDER-1",)"
      R"("amr_id":"AMR-1","station_id":null,"op_type":"NAV_DEST","cargo_id":null,)"
      R"("from_location":null,"to_location":"TARGET-1")"));
}

TEST(CheckLogRecords, SendBegin_Load_MovesFromStationToAmr)
{
  EXPECT_EQ(
    encode(wcs::server::make_send_begin_record(make_resolved_station(OpType::LOAD))),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_STATION_OP","cancel_source":null,)"
      R"("order_id":"ORDER-1","amr_id":"AMR-1","station_id":"STATION-1","op_type":"LOAD",)"
      R"("cargo_id":"CARGO-1","from_location":"STATION-1","to_location":"AMR-1")"));
}

TEST(CheckLogRecords, SendBegin_Unload_MovesFromAmrToStation)
{
  EXPECT_EQ(
    encode(wcs::server::make_send_begin_record(make_resolved_station(OpType::UNLOAD))),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_STATION_OP","cancel_source":null,)"
      R"("order_id":"ORDER-1","amr_id":"AMR-1","station_id":"STATION-1","op_type":"UNLOAD",)"
      R"("cargo_id":"CARGO-1","from_location":"AMR-1","to_location":"STATION-1")"));
}

TEST(CheckLogRecords, BlockedBegin_NavWithOperation_SameAsResolved)
{
  EXPECT_EQ(
    encode(
      wcs::server::make_blocked_begin_record(
        make_send_nav(), make_operation_record(OpType::NAV_DEST))),
    encode(wcs::server::make_send_begin_record(make_resolved_nav(OpType::NAV_DEST))));
}

TEST(CheckLogRecords, BlockedBegin_StationWithOperation_SameAsResolved)
{
  EXPECT_EQ(
    encode(
      wcs::server::make_blocked_begin_record(
        make_send_station(OpType::UNLOAD), make_operation_record(OpType::UNLOAD))),
    encode(wcs::server::make_send_begin_record(make_resolved_station(OpType::UNLOAD))));
}

TEST(CheckLogRecords, BlockedBegin_NavWithoutOperation_WritesNulls)
{
  EXPECT_EQ(
    encode(wcs::server::make_blocked_begin_record(make_send_nav(), std::nullopt)),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_NAV","cancel_source":null,"order_id":null,)"
      R"("amr_id":"AMR-1","station_id":null,"op_type":null,"cargo_id":null,)"
      R"("from_location":null,"to_location":"TARGET-1")"));
}

TEST(CheckLogRecords, BlockedBegin_StationWithoutOperation_WritesNullOrderId)
{
  EXPECT_EQ(
    encode(
      wcs::server::make_blocked_begin_record(make_send_station(OpType::LOAD), std::nullopt)),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_STATION_OP","cancel_source":null,"order_id":null,)"
      R"("amr_id":"AMR-1","station_id":"STATION-1","op_type":"LOAD","cargo_id":"CARGO-1",)"
      R"("from_location":"STATION-1","to_location":"AMR-1")"));
}

TEST(CheckLogRecords, BlockedBegin_StationWithNavOpType_WritesNullLocations)
{
  EXPECT_EQ(
    encode(
      wcs::server::make_blocked_begin_record(
        make_send_station(OpType::NAV_DEST), make_operation_record(OpType::LOAD))),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_STATION_OP","cancel_source":null,)"
      R"("order_id":"ORDER-1","amr_id":"AMR-1","station_id":"STATION-1",)"
      R"("op_type":"NAV_DEST","cargo_id":"CARGO-1","from_location":null,"to_location":null)"));
}

TEST(CheckLogRecords, BlockedBegin_StationWithInvalidOpType_WritesNulls)
{
  EXPECT_EQ(
    encode(
      wcs::server::make_blocked_begin_record(
        make_send_station(static_cast<OpType>(99)), std::nullopt)),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_STATION_OP","cancel_source":null,"order_id":null,)"
      R"("amr_id":"AMR-1","station_id":"STATION-1","op_type":null,"cargo_id":"CARGO-1",)"
      R"("from_location":null,"to_location":null)"));
}

TEST(CheckLogRecords, BlockedBegin_NavWithInvalidOpType_WritesNullOpType)
{
  EXPECT_EQ(
    encode(
      wcs::server::make_blocked_begin_record(
        make_send_nav(), make_operation_record(static_cast<OpType>(99)))),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_NAV","cancel_source":null,"order_id":"ORDER-1",)"
      R"("amr_id":"AMR-1","station_id":null,"op_type":null,"cargo_id":null,)"
      R"("from_location":null,"to_location":"TARGET-1")"));
}

// 预检会因为这些字段为空而拒绝整批，所以被拦截时可能遇到空串。
TEST(CheckLogRecords, BlockedBegin_EmptyFields_WritesNulls)
{
  OperationRecord record = make_operation_record(OpType::LOAD);
  record.order_id = "";
  const SendStationOp command{"OP-1", "", "", OpType::LOAD, ""};

  EXPECT_EQ(
    encode(wcs::server::make_blocked_begin_record(command, record)),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"SEND_STATION_OP","cancel_source":null,"order_id":null,)"
      R"("amr_id":null,"station_id":null,"op_type":"LOAD","cargo_id":null,)"
      R"("from_location":null,"to_location":null)"));
}

TEST(CheckLogRecords, CancelBegin_Command)
{
  EXPECT_EQ(
    encode(
      wcs::server::make_cancel_begin_record("OP-1", CancelSource::COMMAND, make_cancel_target())),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"CANCEL_NAV","cancel_source":"COMMAND",)"
      R"("order_id":"ORDER-1","amr_id":"AMR-1","station_id":null,"op_type":"NAV_DEST",)"
      R"("cargo_id":null,"from_location":null,"to_location":null)"));
}

TEST(CheckLogRecords, CancelBegin_Deferred)
{
  EXPECT_EQ(
    encode(
      wcs::server::make_cancel_begin_record(
        "OP-1", CancelSource::DEFERRED, make_cancel_target())),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"CANCEL_NAV","cancel_source":"DEFERRED",)"
      R"("order_id":"ORDER-1","amr_id":"AMR-1","station_id":null,"op_type":"NAV_DEST",)"
      R"("cargo_id":null,"from_location":null,"to_location":null)"));
}

TEST(CheckLogRecords, CancelBegin_WithoutRecord_WritesNulls)
{
  EXPECT_EQ(
    encode(wcs::server::make_cancel_begin_record("OP-1", CancelSource::COMMAND, std::nullopt)),
    make_line(
      "SEND_BEGIN",
      R"("op_id":"OP-1","command":"CANCEL_NAV","cancel_source":"COMMAND","order_id":null,)"
      R"("amr_id":null,"station_id":null,"op_type":null,"cargo_id":null,)"
      R"("from_location":null,"to_location":null)"));
}

TEST(CheckLogRecords, SendStage_StageNamesMatchSpec)
{
  const auto encode_stage = [](LoggedStage stage) {
      return encode(
        wcs::server::make_send_stage_record("OP-1", LoggedCommand::CANCEL_NAV, stage));
    };
  const auto expect_line = [](const std::string & name) {
      return make_line(
        "SEND_STAGE", R"("op_id":"OP-1","command":"CANCEL_NAV","stage":")" + name + "\"");
    };

  EXPECT_EQ(
    encode_stage(LoggedStage::NOT_SENT_UNAVAILABLE), expect_line("NOT_SENT_UNAVAILABLE"));
  EXPECT_EQ(encode_stage(LoggedStage::CALLED), expect_line("CALLED"));
  EXPECT_EQ(encode_stage(LoggedStage::CALL_FAILED), expect_line("CALL_FAILED"));
  EXPECT_EQ(encode_stage(LoggedStage::CALL_EXCEPTION), expect_line("CALL_EXCEPTION"));
  EXPECT_EQ(encode_stage(LoggedStage::CONTEXT_CLOSED), expect_line("CONTEXT_CLOSED"));
  EXPECT_EQ(encode_stage(LoggedStage::NOT_SENT_STOPPED), expect_line("NOT_SENT_STOPPED"));
  EXPECT_EQ(encode_stage(LoggedStage::NOT_SENT_SHUTDOWN), expect_line("NOT_SENT_SHUTDOWN"));
  EXPECT_EQ(encode_stage(LoggedStage::INTENT_ONLY), expect_line("INTENT_ONLY"));
  EXPECT_EQ(encode_stage(LoggedStage::NO_TARGET), expect_line("NO_TARGET"));
}

TEST(CheckLogRecords, SendStage_CommandNamesMatchSpec)
{
  const auto encode_command = [](LoggedCommand command) {
      return encode(wcs::server::make_send_stage_record("OP-1", command, LoggedStage::CALLED));
    };
  const auto expect_line = [](const std::string & name) {
      return make_line(
        "SEND_STAGE", R"("op_id":"OP-1","command":")" + name + R"(","stage":"CALLED")");
    };

  EXPECT_EQ(encode_command(LoggedCommand::SEND_NAV), expect_line("SEND_NAV"));
  EXPECT_EQ(encode_command(LoggedCommand::SEND_STATION_OP), expect_line("SEND_STATION_OP"));
  EXPECT_EQ(encode_command(LoggedCommand::CANCEL_NAV), expect_line("CANCEL_NAV"));
}

TEST(CheckLogRecords, InvalidCommand_Throws)
{
  EXPECT_EQ(
    find_logic_error(
      [] {
        wcs::server::make_send_stage_record(
          "OP-1", static_cast<LoggedCommand>(97), LoggedStage::CALLED);
      }),
    "核对日志的命令种类不是合法取值: 97");
}

TEST(CheckLogRecords, InvalidCancelSource_Throws)
{
  EXPECT_EQ(
    find_logic_error(
      [] {
        wcs::server::make_cancel_begin_record(
          "OP-1", static_cast<CancelSource>(98), std::nullopt);
      }),
    "核对日志的取消来源不是合法取值: 98");
}

TEST(CheckLogRecords, InvalidStage_Throws)
{
  EXPECT_EQ(
    find_logic_error(
      [] {
        wcs::server::make_send_stage_record(
          "OP-1", LoggedCommand::SEND_NAV, static_cast<LoggedStage>(99));
      }),
    "核对日志的发送经过不是合法取值: 99");
}

TEST(CheckLogRecords, GoalResponse_Accepted)
{
  EXPECT_EQ(
    encode(wcs::server::make_goal_response_record("OP-1", true)),
    make_line("GOAL_RESPONSE", R"("op_id":"OP-1","accepted":true)"));
}

TEST(CheckLogRecords, GoalResponse_Rejected)
{
  EXPECT_EQ(
    encode(wcs::server::make_goal_response_record("OP-1", false)),
    make_line("GOAL_RESPONSE", R"("op_id":"OP-1","accepted":false)"));
}

TEST(CheckLogRecords, CancelReply_GoalListed_WritesNullDetail)
{
  const auto encode_reply = [](std::int8_t return_code) {
      return encode(wcs::server::make_cancel_reply_record({"OP-1", return_code, true}));
    };
  const auto expect_line = [](const std::string & code) {
      return make_line(
        "CANCEL_REPLY", R"("op_id":"OP-1","return_code":)" + code + R"(,"detail":null)");
    };

  EXPECT_EQ(encode_reply(-128), expect_line("-128"));
  EXPECT_EQ(encode_reply(0), expect_line("0"));
  EXPECT_EQ(encode_reply(127), expect_line("127"));
}

TEST(CheckLogRecords, CancelReply_GoalNotListed_WritesDetail)
{
  const auto encode_reply = [](std::int8_t return_code) {
      return encode(wcs::server::make_cancel_reply_record({"OP-1", return_code, false}));
    };
  const auto expect_line = [](const std::string & code) {
      return make_line(
        "CANCEL_REPLY",
        R"("op_id":"OP-1","return_code":)" + code + R"(,"detail":"返回的目标列表不含该目标")");
    };

  EXPECT_EQ(encode_reply(-128), expect_line("-128"));
  EXPECT_EQ(encode_reply(0), expect_line("0"));
  EXPECT_EQ(encode_reply(127), expect_line("127"));
}

TEST(CheckLogRecords, NavResult_StatusIsWrittenAsIs)
{
  const auto encode_status = [](std::int8_t status) {
      const NavResultReceived received{"OP-1", static_cast<ActionStatus>(status)};
      return encode(wcs::server::make_raw_result_record(received));
    };
  const auto expect_line = [](const std::string & status) {
      return make_line(
        "RAW_RESULT",
        R"("op_id":"OP-1","action":"NAVIGATE","status":)" + status +
        R"(,"has_result":null,"code":null,"detail":null)");
    };

  EXPECT_EQ(encode_status(-128), expect_line("-128"));
  EXPECT_EQ(encode_status(4), expect_line("4"));
  EXPECT_EQ(encode_status(127), expect_line("127"));
}

TEST(CheckLogRecords, StationResult_CodeIsWrittenAsIs)
{
  const auto encode_code = [](std::uint8_t code) {
      return encode(wcs::server::make_raw_result_record(make_station_result(code, "DETAIL-1")));
    };
  const auto expect_line = [](const std::string & code) {
      return make_line(
        "RAW_RESULT",
        R"("op_id":"OP-1","action":"STATION","status":4,"has_result":true,"code":)" + code +
        R"(,"detail":"DETAIL-1")");
    };

  EXPECT_EQ(encode_code(0), expect_line("0"));
  EXPECT_EQ(encode_code(3), expect_line("3"));
  EXPECT_EQ(encode_code(255), expect_line("255"));
}

TEST(CheckLogRecords, StationResult_EmptyDetail_WritesEmptyString)
{
  EXPECT_EQ(
    encode(wcs::server::make_raw_result_record(make_station_result(2, ""))),
    make_line(
      "RAW_RESULT",
      R"("op_id":"OP-1","action":"STATION","status":4,"has_result":true,"code":2,"detail":"")"));
}

TEST(CheckLogRecords, StationResult_WithoutResultBody_WritesNulls)
{
  const StationResultReceived received{"OP-1", ActionStatus::ABORTED, false, 3, "DETAIL-1"};

  EXPECT_EQ(
    encode(wcs::server::make_raw_result_record(received)),
    make_line(
      "RAW_RESULT",
      R"("op_id":"OP-1","action":"STATION","status":6,"has_result":false,"code":null,)"
      R"("detail":null)"));
}

// 外层状态和结果体是否存在各自原样记录，不互相推断。
TEST(CheckLogRecords, StationResult_AbortedWithResultBody_WritesCodeAndDetail)
{
  const StationResultReceived received{"OP-1", ActionStatus::ABORTED, true, 3, "DETAIL-1"};

  EXPECT_EQ(
    encode(wcs::server::make_raw_result_record(received)),
    make_line(
      "RAW_RESULT",
      R"("op_id":"OP-1","action":"STATION","status":6,"has_result":true,"code":3,)"
      R"("detail":"DETAIL-1")"));
}

TEST(CheckLogRecords, StationResult_SucceededWithoutResultBody_WritesNulls)
{
  const StationResultReceived received{"OP-1", ActionStatus::SUCCEEDED, false, 3, "DETAIL-1"};

  EXPECT_EQ(
    encode(wcs::server::make_raw_result_record(received)),
    make_line(
      "RAW_RESULT",
      R"("op_id":"OP-1","action":"STATION","status":4,"has_result":false,"code":null,)"
      R"("detail":null)"));
}

TEST(CheckLogRecords, RawResultExample_MatchesSpec)
{
  const StationResultReceived received{
    "ORD-000002-02-LOAD", static_cast<ActionStatus>(-1), false, 0, ""};
  const CheckLogRecord record = wcs::server::make_raw_result_record(received);

  EXPECT_EQ(
    wcs::server::encode_record(12, 9000000500, RUN_ID, record.kind, record.fields),
    R"({"seq":12,"mono_ns":9000000500,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"RAW_RESULT","replaced":[],"op_id":"ORD-000002-02-LOAD","action":"STATION",)"
    R"("status":-1,"has_result":false,"code":null,"detail":null})"
    "\n");
}

TEST(CheckLogRecords, InvalidBytes_FieldNamesAreListedInReplaced)
{
  const StationResultReceived received{"OP-\xFF", ActionStatus::SUCCEEDED, true, 1, "D\xFF"};

  EXPECT_EQ(
    encode(wcs::server::make_raw_result_record(received)),
    std::string(R"({"seq":1,"mono_ns":2,"run_id":")") + RUN_ID +
    R"(","kind":"RAW_RESULT","replaced":["op_id","detail"],"op_id":"OP-)" "\xEF\xBF\xBD"
    R"(","action":"STATION","status":4,"has_result":true,"code":1,"detail":"D)" "\xEF\xBF\xBD"
    "\"}\n");
}
