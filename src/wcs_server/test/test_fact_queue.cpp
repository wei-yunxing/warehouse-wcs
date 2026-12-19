// 待处理队列的测试（03 第 7 节“外壳的处理顺序”）。

#include <gtest/gtest.h>

#include <optional>
#include <variant>

#include "wcs_core/events.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::server::FactQueue;
using wcs::server::GoalAccepted;
using wcs::server::ShellFact;
using wcs::server::StationResultReceived;

TEST(FactQueue, SeveralFacts_KeepOrder)
{
  FactQueue queue;
  queue.push(GoalAccepted{"ORD-000001-03-LOAD"});
  queue.push(
    StationResultReceived{
    "ORD-000001-03-LOAD", wcs::server::ActionStatus::SUCCEEDED, true, 250, "夹具报警"});
  queue.push(wcs::core::DeviceOffline{"robot1"});

  const std::optional<ShellFact> first = queue.take_next();
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(std::holds_alternative<GoalAccepted>(first.value()));
  EXPECT_EQ(std::get<GoalAccepted>(first.value()).op_id, "ORD-000001-03-LOAD");

  // 结果码不是合法取值时也要原样保留，供人工核实。
  const std::optional<ShellFact> second = queue.take_next();
  ASSERT_TRUE(second.has_value());
  ASSERT_TRUE(std::holds_alternative<StationResultReceived>(second.value()));
  const StationResultReceived result = std::get<StationResultReceived>(second.value());
  EXPECT_EQ(result.op_id, "ORD-000001-03-LOAD");
  EXPECT_EQ(result.status, wcs::server::ActionStatus::SUCCEEDED);
  EXPECT_TRUE(result.has_result);
  EXPECT_EQ(result.code, 250);
  EXPECT_EQ(result.detail, "夹具报警");

  const std::optional<ShellFact> third = queue.take_next();
  ASSERT_TRUE(third.has_value());
  ASSERT_TRUE(std::holds_alternative<wcs::core::DeviceOffline>(third.value()));
  EXPECT_EQ(std::get<wcs::core::DeviceOffline>(third.value()).device_id, "robot1");

  EXPECT_FALSE(queue.take_next().has_value());
}

TEST(FactQueue, IsEmpty_FollowsContent)
{
  FactQueue queue;
  EXPECT_TRUE(queue.is_empty());
  EXPECT_FALSE(queue.take_next().has_value());

  queue.push(wcs::core::DeviceOnline{"robot1"});
  queue.push(wcs::core::DeviceOnline{"robot2"});
  EXPECT_FALSE(queue.is_empty());

  queue.take_next();
  EXPECT_FALSE(queue.is_empty());

  queue.take_next();
  EXPECT_TRUE(queue.is_empty());
}
