// 业务定时器登记的测试（03 第 4.3 节，E3）。

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/events.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/fact_loop.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/shell_facts.hpp"

using wcs::core::StartTimer;
using wcs::core::TimerFired;
using wcs::server::BusinessTimers;
using wcs::server::DrainResult;
using wcs::server::FactLoop;
using wcs::server::FactQueue;
using wcs::server::GoalAccepted;
using wcs::server::ShellFact;
using wcs::server::TimerPort;

namespace
{

const char * const BACKOFF_ID = "backoff-ORD-000001";
const char * const CANCEL_ID = "cancel-ORD-000001";

/// 只记下收到的调用，不计时。到期由测试自己调用 take_expired 模拟。
class FakeTimerPort : public TimerPort
{
public:
  void start(const StartTimer & timer) override
  {
    calls.push_back(
      "start " + timer.timer_id + " " + std::to_string(timer.duration_sec) + "s gen" +
      std::to_string(timer.generation));
    if (is_failing) {
      throw std::runtime_error("注入的定时器错误");
    }
  }

  void cancel(const std::string & timer_id) override
  {
    calls.push_back("cancel " + timer_id);
    if (is_failing) {
      throw std::runtime_error("注入的定时器错误");
    }
  }

  std::vector<std::string> calls;
  bool is_failing = false;
};

/// 清空队列，返回按顺序处理到的内容。定时器到期按外壳的做法处理：
/// 登记存在才算交给内核，记为 "kernel …"，否则记为 "log …"。
std::vector<std::string> drain_all(FactQueue & queue, BusinessTimers & timers)
{
  std::vector<std::string> handled;
  const auto handle_fact = [&timers, &handled](const ShellFact & fact) {
      if (std::holds_alternative<GoalAccepted>(fact)) {
        handled.push_back(std::get<GoalAccepted>(fact).op_id);
        return;
      }
      const TimerFired fired = std::get<TimerFired>(fact);
      handled.push_back(
        (timers.take_expired(fired) ? "kernel " : "log ") + fired.timer_id + " gen" +
        std::to_string(fired.generation));
    };
  FactLoop loop(queue, handle_fact, []() {return false;});
  EXPECT_EQ(loop.drain(), DrainResult::QUEUE_EMPTY);
  return handled;
}

}  // namespace

TEST(BusinessTimers, SameIdNewGeneration_BothKept)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);

  timers.start(StartTimer{BACKOFF_ID, 5, 2});
  timers.start(StartTimer{BACKOFF_ID, 7, 3});

  EXPECT_EQ(
    port.calls, (std::vector<std::string>{
    "start backoff-ORD-000001 5s gen2", "start backoff-ORD-000001 7s gen3"}));
  // 有时长的定时器由 port 计时，不能提前出现在队列中。
  EXPECT_TRUE(queue.is_empty());
  // 旧代次也照样交给内核：是否过期由内核按 E3 判断，外壳不代为判断。
  EXPECT_TRUE(timers.take_expired(TimerFired{BACKOFF_ID, 2}));
  EXPECT_TRUE(timers.take_expired(TimerFired{BACKOFF_ID, 3}));
}

TEST(BusinessTimers, Expired_DeliveredOnlyOnce)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);
  timers.start(StartTimer{BACKOFF_ID, 5, 2});

  EXPECT_FALSE(timers.take_expired(TimerFired{BACKOFF_ID, 1}));
  EXPECT_FALSE(timers.take_expired(TimerFired{CANCEL_ID, 2}));
  EXPECT_TRUE(timers.take_expired(TimerFired{BACKOFF_ID, 2}));
  EXPECT_FALSE(timers.take_expired(TimerFired{BACKOFF_ID, 2}));
}

TEST(BusinessTimers, CanceledTimer_LateExpiryNotDelivered)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);
  timers.start(StartTimer{BACKOFF_ID, 5, 2});
  timers.start(StartTimer{BACKOFF_ID, 5, 3});
  timers.start(StartTimer{CANCEL_ID, 30, 4});
  port.calls.clear();

  timers.cancel(BACKOFF_ID);

  EXPECT_EQ(port.calls, (std::vector<std::string>{"cancel backoff-ORD-000001"}));
  EXPECT_FALSE(timers.take_expired(TimerFired{BACKOFF_ID, 2}));
  EXPECT_FALSE(timers.take_expired(TimerFired{BACKOFF_ID, 3}));
  // 其他编号的定时器不受影响。
  EXPECT_TRUE(timers.take_expired(TimerFired{CANCEL_ID, 4}));
}

TEST(BusinessTimers, CancelUnknownTimer_PortNotCalled)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);

  timers.cancel(BACKOFF_ID);

  EXPECT_TRUE(port.calls.empty());
}

TEST(BusinessTimers, ZeroDuration_QueuedAtTail)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);
  queue.push(GoalAccepted{"A"});
  queue.push(GoalAccepted{"B"});

  timers.start(StartTimer{BACKOFF_ID, 0, 2});

  EXPECT_TRUE(port.calls.empty());
  EXPECT_EQ(
    drain_all(queue, timers),
    (std::vector<std::string>{"A", "B", "kernel backoff-ORD-000001 gen2"}));
  // 从队列交出的到期同样要删除登记。
  EXPECT_FALSE(timers.take_expired(TimerFired{BACKOFF_ID, 2}));
}

TEST(BusinessTimers, ZeroDurationCanceledInQueue_NotDelivered)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);
  timers.start(StartTimer{BACKOFF_ID, 0, 2});

  timers.cancel(BACKOFF_ID);

  // port 从来不知道这个定时器，作废时也不通知它。
  EXPECT_TRUE(port.calls.empty());
  EXPECT_EQ(
    drain_all(queue, timers), (std::vector<std::string>{"log backoff-ORD-000001 gen2"}));
}

TEST(BusinessTimers, InvalidStart_ThrowsAndChangesNothing)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);

  EXPECT_THROW(timers.start(StartTimer{"", 5, 2}), std::logic_error);
  EXPECT_THROW(timers.start(StartTimer{BACKOFF_ID, -1, 2}), std::logic_error);
  EXPECT_THROW(timers.start(StartTimer{BACKOFF_ID, 5, -1}), std::logic_error);

  EXPECT_TRUE(port.calls.empty());
  EXPECT_TRUE(queue.is_empty());
  EXPECT_FALSE(timers.take_expired(TimerFired{"", 2}));
  EXPECT_FALSE(timers.take_expired(TimerFired{BACKOFF_ID, 2}));
  EXPECT_FALSE(timers.take_expired(TimerFired{BACKOFF_ID, -1}));
}

TEST(BusinessTimers, SameIdSameGeneration_SecondStartThrows)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);
  timers.start(StartTimer{BACKOFF_ID, 5, 2});

  EXPECT_THROW(timers.start(StartTimer{BACKOFF_ID, 7, 2}), std::logic_error);
  EXPECT_THROW(timers.start(StartTimer{BACKOFF_ID, 0, 2}), std::logic_error);

  EXPECT_EQ(port.calls, (std::vector<std::string>{"start backoff-ORD-000001 5s gen2"}));
  EXPECT_TRUE(queue.is_empty());
  // 原来的登记不受影响。
  EXPECT_TRUE(timers.take_expired(TimerFired{BACKOFF_ID, 2}));
}

TEST(BusinessTimers, PortStartThrows_NotRegistered)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);
  port.is_failing = true;

  EXPECT_THROW(timers.start(StartTimer{BACKOFF_ID, 5, 2}), std::runtime_error);

  EXPECT_FALSE(timers.take_expired(TimerFired{BACKOFF_ID, 2}));
}

TEST(BusinessTimers, PortCancelThrows_LateExpiryNotDelivered)
{
  FactQueue queue;
  FakeTimerPort port;
  BusinessTimers timers(queue, port);
  timers.start(StartTimer{BACKOFF_ID, 5, 2});
  port.is_failing = true;

  EXPECT_THROW(timers.cancel(BACKOFF_ID), std::runtime_error);

  EXPECT_FALSE(timers.take_expired(TimerFired{BACKOFF_ID, 2}));
}
