// 核实清单事实内容的测试（06 第 7.4 节）。每种情形都把字段编码成整行后逐字节比对，
// 所以 16 个字段的名字、次序和 null 都会核对到。

#include <gtest/gtest.h>

#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/check_log_facts.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::CancelRequested;
using wcs::core::CargoLocation;
using wcs::core::DeviceOffline;
using wcs::core::DeviceOnline;
using wcs::core::DeviceReadyChanged;
using wcs::core::Event;
using wcs::core::NavFinished;
using wcs::core::NavResult;
using wcs::core::OrderSubmitted;
using wcs::core::ReleaseAmrRequested;
using wcs::core::ResolveRequested;
using wcs::core::StationFinished;
using wcs::core::StationResultCode;
using wcs::core::TimerFired;
using wcs::server::ActionStatus;
using wcs::server::CancelReplied;
using wcs::server::FactFields;
using wcs::server::GoalAccepted;
using wcs::server::GoalRejected;
using wcs::server::make_event_fields;
using wcs::server::make_fact_fields;
using wcs::server::NavResultReceived;
using wcs::server::PollRoundEnded;
using wcs::server::ShellFact;
using wcs::server::StationResultReceived;
using wcs::server::SubstituteFailure;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

/// 字段名 → 期望的 JSON 文字。没有列出的字段应当是 null。
using Values = std::map<std::string, std::string>;
using Names = std::vector<std::string>;

/// 字符串值的 JSON 文字。本文件用到的文字都不需要转义。
std::string quoted(const std::string & text)
{
  return "\"" + text + "\"";
}

/// 期望的整行：字段名和次序在这里逐个写出。
std::string expected_line(const Values & values)
{
  std::string line = std::string(R"({"seq":1,"mono_ns":2,"run_id":")") + RUN_ID +
    R"(","kind":"VERIFY_ITEM","replaced":[])";
  std::size_t used = 0;
  for (const char * const name : {"name", "op_id", "order_id", "device_id", "cargo_id", "online",
      "ready", "timer_id", "generation", "accepted", "nav_result", "status", "has_result",
      "code", "return_code", "detail"})
  {
    const auto found = values.find(name);
    used += found == values.end() ? 0 : 1;
    line += std::string(",\"") + name + "\":" + (found == values.end() ? "null" : found->second);
  }
  EXPECT_EQ(used, values.size()) << "期望值中有写错的字段名";
  return line + "}\n";
}

void expect_fields(const FactFields & actual, const Values & values, const Names & unavailable = {})
{
  EXPECT_EQ(
    wcs::server::encode_record(1, 2, RUN_ID, "VERIFY_ITEM", actual.fields), expected_line(values));
  EXPECT_EQ(actual.unavailable, unavailable);
}

}  // namespace

TEST(FactFields, EachKernelEvent_FieldsPlaced)
{
  const std::vector<std::pair<Event, Values>> samples = {
    {OrderSubmitted{"request-1", "station-a", "station-b", "cargo-1"},
      {{"name", quoted("OrderSubmitted")}, {"cargo_id", quoted("cargo-1")},
        {"detail", quoted("请求号“request-1”，从“station-a”到“station-b”")}}},
    {CancelRequested{"order-2"},
      {{"name", quoted("CancelRequested")}, {"order_id", quoted("order-2")}}},
    {ResolveRequested{"order-3", "op-3", CargoLocation::SOURCE, true, false, "note-3"},
      {{"name", quoted("ResolveRequested")}, {"op_id", quoted("op-3")},
        {"order_id", quoted("order-3")},
        {"detail", quoted("货物位置 SOURCE，已确认设备停止，继续订单，备注“note-3”")}}},
    {ReleaseAmrRequested{"amr-4", "op-4", "note-4"},
      {{"name", quoted("ReleaseAmrRequested")}, {"op_id", quoted("op-4")},
        {"device_id", quoted("amr-4")}, {"detail", quoted("备注“note-4”")}}},
    {NavFinished{"op-5", NavResult::SUCCEEDED, "reason-5"},
      {{"name", quoted("NavFinished")}, {"op_id", quoted("op-5")},
        {"nav_result", quoted("SUCCEEDED")}, {"detail", quoted("reason-5")}}},
    {StationFinished{"op-6", StationResultCode::FAILED, "detail-6"},
      {{"name", quoted("StationFinished")}, {"op_id", quoted("op-6")}, {"code", "2"},
        {"detail", quoted("detail-6")}}},
    {TimerFired{"timer-7", 7},
      {{"name", quoted("TimerFired")}, {"timer_id", quoted("timer-7")}, {"generation", "7"}}},
    {DeviceOnline{"device-8"},
      {{"name", quoted("DeviceOnline")}, {"device_id", quoted("device-8")}, {"online", "true"}}},
    {DeviceOffline{"device-9"},
      {{"name", quoted("DeviceOffline")}, {"device_id", quoted("device-9")},
        {"online", "false"}}},
    {DeviceReadyChanged{"device-10", true},
      {{"name", quoted("DeviceReadyChanged")}, {"device_id", quoted("device-10")},
        {"ready", "true"}}},
    {DeviceReadyChanged{"device-11", false},
      {{"name", quoted("DeviceReadyChanged")}, {"device_id", quoted("device-11")},
        {"ready", "false"}}}};
  for (const auto & [event, values] : samples) {
    SCOPED_TRACE(values.at("name"));
    expect_fields(make_event_fields(event), values);
  }
}

TEST(FactFields, ResolveRequested_DetailListsAllParts)
{
  struct Sample
  {
    CargoLocation location;
    bool device_stopped;
    bool abort;
    std::string detail;
  };
  const std::vector<Sample> samples = {
    {CargoLocation::SOURCE, true, true, "货物位置 SOURCE，已确认设备停止，中止订单，备注“n”"},
    {CargoLocation::AMR, false, false, "货物位置 AMR，没有确认设备停止，继续订单，备注“n”"},
    {CargoLocation::DEST, true, false, "货物位置 DEST，已确认设备停止，继续订单，备注“n”"},
    {CargoLocation::UNKNOWN, false, true,
      "货物位置 UNKNOWN，没有确认设备停止，中止订单，备注“n”"},
    {static_cast<CargoLocation>(99), false, false,
      "货物位置 不合法，原值 99，没有确认设备停止，继续订单，备注“n”"}};
  for (const Sample & sample : samples) {
    SCOPED_TRACE(sample.detail);
    const ResolveRequested event{
      "order-1", "op-1", sample.location, sample.device_stopped, sample.abort, "n"};

    expect_fields(
      make_event_fields(event),
      {{"name", quoted("ResolveRequested")}, {"op_id", quoted("op-1")},
        {"order_id", quoted("order-1")}, {"detail", quoted(sample.detail)}});
  }
}

TEST(FactFields, NavFinished_InvalidResultListedUnavailable)
{
  const std::vector<std::pair<NavResult, std::string>> samples = {
    {NavResult::SUCCEEDED, "SUCCEEDED"}, {NavResult::FAILED, "FAILED"},
    {NavResult::CANCELED, "CANCELED"}};
  for (const auto & [result, name] : samples) {
    SCOPED_TRACE(name);
    expect_fields(
      make_event_fields(NavFinished{"op-1", result, "reason"}),
      {{"name", quoted("NavFinished")}, {"op_id", quoted("op-1")}, {"nav_result", quoted(name)},
        {"detail", quoted("reason")}});
  }

  expect_fields(
    make_event_fields(NavFinished{"op-1", static_cast<NavResult>(99), "reason"}),
    {{"name", quoted("NavFinished")}, {"op_id", quoted("op-1")}, {"detail", quoted("reason")}},
    {"nav_result"});
}

TEST(FactFields, StationFinished_CodeKeptRaw)
{
  for (const int code : {0, 255}) {
    SCOPED_TRACE(code);
    expect_fields(
      make_event_fields(
        StationFinished{"op-1", static_cast<StationResultCode>(code), "detail"}),
      {{"name", quoted("StationFinished")}, {"op_id", quoted("op-1")},
        {"code", std::to_string(code)}, {"detail", quoted("detail")}});
  }
}

TEST(FactFields, EachShellFact_FieldsPlaced)
{
  const std::vector<std::pair<ShellFact, Values>> samples = {
    {GoalAccepted{"op-1"},
      {{"name", quoted("GoalAccepted")}, {"op_id", quoted("op-1")}, {"accepted", "true"}}},
    {GoalRejected{"op-2"},
      {{"name", quoted("GoalRejected")}, {"op_id", quoted("op-2")}, {"accepted", "false"}}},
    {CancelReplied{"op-3", 1, true},
      {{"name", quoted("CancelReplied")}, {"op_id", quoted("op-3")}, {"return_code", "1"}}},
    {NavResultReceived{"op-4", ActionStatus::CANCELED},
      {{"name", quoted("NavResultReceived")}, {"op_id", quoted("op-4")}, {"status", "5"}}},
    {StationResultReceived{"op-5", ActionStatus::SUCCEEDED, true, 1, "detail-5"},
      {{"name", quoted("StationResultReceived")}, {"op_id", quoted("op-5")}, {"status", "4"},
        {"has_result", "true"}, {"code", "1"}, {"detail", quoted("detail-5")}}},
    {SubstituteFailure{"op-6", "detail-6"},
      {{"name", quoted("SubstituteFailure")}, {"op_id", quoted("op-6")},
        {"detail", quoted("detail-6")}}},
    {TimerFired{"timer-7", 7},
      {{"name", quoted("TimerFired")}, {"timer_id", quoted("timer-7")}, {"generation", "7"}}},
    {DeviceOnline{"device-8"},
      {{"name", quoted("DeviceOnline")}, {"device_id", quoted("device-8")}, {"online", "true"}}},
    {DeviceOffline{"device-9"},
      {{"name", quoted("DeviceOffline")}, {"device_id", quoted("device-9")},
        {"online", "false"}}},
    {DeviceReadyChanged{"device-10", true},
      {{"name", quoted("DeviceReadyChanged")}, {"device_id", quoted("device-10")},
        {"ready", "true"}}},
    {PollRoundEnded{}, {{"name", quoted("PollRoundEnded")}}}};
  for (const auto & [fact, values] : samples) {
    SCOPED_TRACE(values.at("name"));
    expect_fields(make_fact_fields(fact), values);
  }
}

TEST(FactFields, CancelReplied_ReturnCodeAndListing)
{
  for (const int return_code : {-128, 127}) {
    for (const bool is_listed : {true, false}) {
      SCOPED_TRACE(std::to_string(return_code) + (is_listed ? " 在列表中" : " 不在列表中"));
      Values values = {
        {"name", quoted("CancelReplied")}, {"op_id", quoted("op-1")},
        {"return_code", std::to_string(return_code)}};
      if (!is_listed) {
        values["detail"] = quoted("返回的目标列表不含该目标");
      }

      expect_fields(
        make_fact_fields(
          CancelReplied{"op-1", static_cast<std::int8_t>(return_code), is_listed}),
        values);
    }
  }
}

// 没有结果体时，结构体里残留的结果码和说明不能当成设备给的。
TEST(FactFields, StationResultWithoutBody_CodeAndDetailNull)
{
  expect_fields(
    make_fact_fields(StationResultReceived{"op-1", ActionStatus::ABORTED, true, 3, "夹爪故障"}),
    {{"name", quoted("StationResultReceived")}, {"op_id", quoted("op-1")}, {"status", "6"},
      {"has_result", "true"}, {"code", "3"}, {"detail", quoted("夹爪故障")}});

  expect_fields(
    make_fact_fields(StationResultReceived{"op-1", ActionStatus::ABORTED, false, 3, "残留"}),
    {{"name", quoted("StationResultReceived")}, {"op_id", quoted("op-1")}, {"status", "6"},
      {"has_result", "false"}});
}

TEST(FactFields, EmptyText_WrittenAsEmptyString)
{
  expect_fields(
    make_event_fields(OrderSubmitted{"", "", "", ""}),
    {{"name", quoted("OrderSubmitted")}, {"cargo_id", quoted("")},
      {"detail", quoted("请求号“”，从“”到“”")}});
  expect_fields(
    make_event_fields(CancelRequested{""}),
    {{"name", quoted("CancelRequested")}, {"order_id", quoted("")}});
  expect_fields(
    make_event_fields(ReleaseAmrRequested{"", "", ""}),
    {{"name", quoted("ReleaseAmrRequested")}, {"op_id", quoted("")}, {"device_id", quoted("")},
      {"detail", quoted("备注“”")}});
  expect_fields(
    make_event_fields(NavFinished{"", NavResult::FAILED, ""}),
    {{"name", quoted("NavFinished")}, {"op_id", quoted("")}, {"nav_result", quoted("FAILED")},
      {"detail", quoted("")}});
  expect_fields(
    make_fact_fields(StationResultReceived{"", ActionStatus::SUCCEEDED, true, 0, ""}),
    {{"name", quoted("StationResultReceived")}, {"op_id", quoted("")}, {"status", "4"},
      {"has_result", "true"}, {"code", "0"}, {"detail", quoted("")}});
  expect_fields(
    make_fact_fields(SubstituteFailure{"", ""}),
    {{"name", quoted("SubstituteFailure")}, {"op_id", quoted("")}, {"detail", quoted("")}});
}
