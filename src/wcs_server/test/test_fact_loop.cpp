// 清队列顺序的测试（03 第 7 节“外壳的处理顺序”；04 第 4.7 节的关闭检查点）。

#include <gtest/gtest.h>

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "wcs_server/fact_loop.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::server::DrainResult;
using wcs::server::FactLoop;
using wcs::server::FactQueue;
using wcs::server::GoalAccepted;
using wcs::server::ShellFact;

namespace
{

/// 这里只关心顺序，所以全部用受理事实，用操作号当名字。
std::string name_of(const ShellFact & fact)
{
  return std::get<GoalAccepted>(fact).op_id;
}

/// 取出队列中剩下的全部事实的名字。
std::vector<std::string> take_rest(FactQueue & queue)
{
  std::vector<std::string> names;
  std::optional<ShellFact> fact = queue.take_next();
  while (fact.has_value()) {
    names.push_back(name_of(fact.value()));
    fact = queue.take_next();
  }
  return names;
}

bool never_shutdown()
{
  return false;
}

}  // namespace

TEST(FactLoop, FactAddedWhileDraining_HandledLast)
{
  FactQueue queue;
  for (const char * name : {"A", "B", "C"}) {
    queue.push(GoalAccepted{name});
  }
  std::vector<std::string> handled;
  // 处理 A 时产生 D，处理 D 时又产生 E：两代新事实都要在同一次清完。
  const auto handle_fact = [&queue, &handled](const ShellFact & fact) {
      handled.push_back(name_of(fact));
      if (name_of(fact) == "A") {
        queue.push(GoalAccepted{"D"});
      }
      if (name_of(fact) == "D") {
        queue.push(GoalAccepted{"E"});
      }
    };
  FactLoop loop(queue, handle_fact, never_shutdown);

  EXPECT_EQ(loop.drain(), DrainResult::QUEUE_EMPTY);

  EXPECT_EQ(handled, (std::vector<std::string>{"A", "B", "C", "D", "E"}));
  EXPECT_TRUE(queue.is_empty());
}

TEST(FactLoop, OwnWork_RunsAfterQueueAndItsFactsStay)
{
  FactQueue queue;
  queue.push(GoalAccepted{"A"});
  std::vector<std::string> handled;
  const auto handle_fact = [&queue, &handled](const ShellFact & fact) {
      handled.push_back(name_of(fact));
      if (name_of(fact) == "A") {
        queue.push(GoalAccepted{"B"});
      }
    };
  FactLoop loop(queue, handle_fact, never_shutdown);

  const bool is_own_run = loop.drain_then_run(
    [&queue, &handled]() {
      handled.push_back("own");
      queue.push(GoalAccepted{"C"});
    });

  EXPECT_TRUE(is_own_run);
  EXPECT_EQ(handled, (std::vector<std::string>{"A", "B", "own"}));
  // 外壳靠这个查询得知还要再安排一次清队列。
  EXPECT_FALSE(queue.is_empty());
  EXPECT_EQ(take_rest(queue), (std::vector<std::string>{"C"}));
}

TEST(FactLoop, ShutdownRequested_RestStaysInQueue)
{
  FactQueue queue;
  for (const char * name : {"A", "B", "C"}) {
    queue.push(GoalAccepted{name});
  }
  bool is_shutdown = false;
  std::vector<std::string> handled;
  const auto handle_fact = [&is_shutdown, &handled](const ShellFact & fact) {
      handled.push_back(name_of(fact));
      is_shutdown = true;
    };
  FactLoop loop(queue, handle_fact, [&is_shutdown]() {return is_shutdown;});

  EXPECT_EQ(loop.drain(), DrainResult::SHUTDOWN_REQUESTED);

  EXPECT_EQ(handled, (std::vector<std::string>{"A"}));
  EXPECT_EQ(take_rest(queue), (std::vector<std::string>{"B", "C"}));
}

TEST(FactLoop, ShutdownRequested_OwnWorkNotRun)
{
  FactQueue queue;
  bool is_shutdown = false;
  int own_count = 0;
  const auto handle_own = [&own_count]() {++own_count;};
  FactLoop loop(
    queue, [&is_shutdown](const ShellFact &) {is_shutdown = true;},
    [&is_shutdown]() {return is_shutdown;});

  // 处理队列中最后一个事实时提出关闭：队列虽然已空，自己的处理也不能再开始。
  queue.push(GoalAccepted{"A"});
  EXPECT_FALSE(loop.drain_then_run(handle_own));
  EXPECT_TRUE(queue.is_empty());

  // 进入之前就已提出关闭。
  EXPECT_FALSE(loop.drain_then_run(handle_own));
  EXPECT_EQ(own_count, 0);
}

TEST(FactLoop, HandlerThrows_RestStaysInQueue)
{
  FactQueue queue;
  for (const char * name : {"A", "B", "C"}) {
    queue.push(GoalAccepted{name});
  }
  const auto handle_fact = [](const ShellFact & fact) {
      if (name_of(fact) == "B") {
        throw std::runtime_error("注入的错误");
      }
    };
  FactLoop loop(queue, handle_fact, never_shutdown);

  EXPECT_THROW(loop.drain(), std::runtime_error);

  EXPECT_EQ(take_rest(queue), (std::vector<std::string>{"C"}));
}
