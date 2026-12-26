// 系统状态的内容和再次发布的时机（05 第 1.3 节 SystemStatus）。

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>

#include "event_processor_bench.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/order_event_stream.hpp"
#include "wcs_server/shell_facts.hpp"
#include "wcs_server/stop_state.hpp"
#include "wcs_server/system_status.hpp"

using wcs::server::ActionStatus;
using wcs::server::GoalRejected;
using wcs::server::NavResultReceived;
using wcs::server::OrderEventStream;
using wcs::server::ProcessingReport;
using wcs::server::StopCause;
using wcs::server::StopState;
using wcs::server::StopTrigger;
using wcs::server::SystemStatus;
using wcs::server::SystemStatusFeed;

namespace
{

const char * const RUN_ID = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

/// 核对全部字段。
void expect_status(
  const std::optional<SystemStatus> & status, bool is_stopped, bool is_shutting_down,
  const std::string & stop_reason, const std::string & stop_trigger,
  std::uint64_t stop_event_seq)
{
  ASSERT_TRUE(status.has_value());
  EXPECT_EQ(status.value().run_id, RUN_ID);
  EXPECT_EQ(status.value().is_stopped, is_stopped);
  EXPECT_EQ(status.value().is_shutting_down, is_shutting_down);
  EXPECT_EQ(status.value().stop_reason, stop_reason);
  EXPECT_EQ(status.value().stop_trigger, stop_trigger);
  EXPECT_EQ(status.value().stop_event_seq, stop_event_seq);
}

}  // namespace

TEST(SystemStatus, FirstUpdate_PublishedThenOnlyOnChange)
{
  Bench bench;
  bring_up(bench);
  OrderEventStream events(RUN_ID);
  SystemStatusFeed feed(RUN_ID);

  expect_status(feed.update(bench.stop_state, events), false, false, "", "", 0);
  EXPECT_FALSE(feed.update(bench.stop_state, events).has_value());

  // 发布了普通事件，seq 增加，但系统状态没有变化。
  events.take(submit(bench, 1));
  EXPECT_FALSE(feed.update(bench.stop_state, events).has_value());
}

TEST(SystemStatus, StopSeqAssignedLater_PublishedAgain)
{
  Bench bench;
  start_order(bench);
  OrderEventStream events(RUN_ID);
  SystemStatusFeed feed(RUN_ID);
  feed.update(bench.stop_state, events);

  // 已拒绝的目标又收到结果：记录矛盾，停止受理。
  events.take(bench.processor.handle_fact(GoalRejected{NAV_1}));
  const ProcessingReport report =
    bench.processor.handle_fact(NavResultReceived{NAV_1, ActionStatus::SUCCEEDED});
  const std::string reason =
    "处理步骤抛出异常：" + bench.stop_state.first_cause().value().reason;
  const std::string trigger =
    "输入“收到导航结果 ORD-000001-01-NAV_SOURCE”，步骤“更新操作记录”，"
    "订单 ORD-000001，操作 ORD-000001-01-NAV_SOURCE";

  // 停止立即生效，不等报警分到 seq。
  expect_status(feed.update(bench.stop_state, events), true, false, reason, trigger, 0);
  EXPECT_FALSE(feed.update(bench.stop_state, events).has_value());

  const std::uint64_t stop_seq = events.take(report).events.back().seq;
  EXPECT_GT(stop_seq, 1u);
  expect_status(
    feed.update(bench.stop_state, events), true, false, reason, trigger, stop_seq);
  EXPECT_FALSE(feed.update(bench.stop_state, events).has_value());
}

TEST(SystemStatus, ShutdownAfterStop_StopFieldsKept)
{
  StopState stop_state;
  stop_state.enter(
    StopCause{StopTrigger::PROGRAM_ERROR, "具体原因", "TimerFired", "内核处理", "", ""});
  OrderEventStream events(RUN_ID);
  SystemStatusFeed feed(RUN_ID);
  feed.update(stop_state, events);

  events.note_shutdown();

  // 不能核实订单号和操作号时不写。
  expect_status(
    feed.update(stop_state, events), true, true, "内核报告程序自身错误：具体原因",
    "输入“TimerFired”，步骤“内核处理”", 0);

  // 后来的原因不改变首个原因，也不要求再发布。
  stop_state.enter(StopCause{StopTrigger::STEP_THREW, "后来的原因", "", "", "", ""});
  events.note_shutdown();
  EXPECT_FALSE(feed.update(stop_state, events).has_value());
}

TEST(SystemStatus, ShutdownWithoutStop_StopFieldsEmpty)
{
  const StopState stop_state;
  OrderEventStream events(RUN_ID);
  SystemStatusFeed feed(RUN_ID);
  feed.update(stop_state, events);

  events.note_shutdown();

  expect_status(feed.update(stop_state, events), false, true, "", "", 0);
}

TEST(SystemStatus, NotPublished_OnlyTakeUnpublishedGivesItUntilSuccess)
{
  const StopState stop_state;
  OrderEventStream events(RUN_ID);
  SystemStatusFeed feed(RUN_ID);
  EXPECT_FALSE(feed.take_unpublished(stop_state, events).has_value());  // 还没有给出过内容
  feed.update(stop_state, events);

  // 没有调用 note_result 和发布失败一样，都算没有发布成功。
  expect_status(feed.take_unpublished(stop_state, events), false, false, "", "", 0);
  feed.note_result(false);
  EXPECT_FALSE(feed.update(stop_state, events).has_value());
  expect_status(feed.take_unpublished(stop_state, events), false, false, "", "", 0);

  feed.note_result(true);
  EXPECT_FALSE(feed.take_unpublished(stop_state, events).has_value());
  EXPECT_FALSE(feed.update(stop_state, events).has_value());

  // 有新内容时，重新变为没有发布成功。
  events.note_shutdown();
  expect_status(feed.update(stop_state, events), false, true, "", "", 0);
  expect_status(feed.take_unpublished(stop_state, events), false, true, "", "", 0);
}

TEST(SystemStatus, TakeUnpublished_GivesLatestContentAndUpdateDoesNotRepeat)
{
  StopState stop_state;
  OrderEventStream events(RUN_ID);
  SystemStatusFeed feed(RUN_ID);
  feed.update(stop_state, events);
  feed.note_result(false);

  stop_state.enter(
    StopCause{StopTrigger::PROGRAM_ERROR, "具体原因", "TimerFired", "内核处理", "", ""});
  events.note_shutdown();

  expect_status(
    feed.take_unpublished(stop_state, events), true, true, "内核报告程序自身错误：具体原因",
    "输入“TimerFired”，步骤“内核处理”", 0);
  EXPECT_FALSE(feed.update(stop_state, events).has_value());
}
