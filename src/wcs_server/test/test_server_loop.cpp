// 执行循环和收尾的测试（03 第 7 节“正常关闭”，07 第 1 节“退出码和执行循环”）。
// 外壳和内核是真实的，执行器、时钟和等待用替身：时间只在等待和测试指定的地方前进，
// 才能精确核对间隔。

#include <gtest/gtest.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "event_processor_bench.hpp"
#include "faulty_system_calls.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_server/check_log.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/output_publisher.hpp"
#include "wcs_server/server_loop.hpp"
#include "wcs_server/server_shell.hpp"

using wcs::core::CancelRequested;
using wcs::core::DeviceOnline;
using wcs::core::DeviceReadyChanged;
using wcs::core::OrderSubmitted;
using wcs::server::CallbackKind;
using wcs::server::CheckLog;
using wcs::server::CheckRecorder;
using wcs::server::CommCall;
using wcs::server::GoalAccepted;
using wcs::server::LogLevel;
using wcs::server::LoopPorts;
using wcs::server::OrderView;
using wcs::server::ServerShell;
using wcs::server::ServiceReply;
using wcs::server::ShellHooks;
using wcs::server::ShellPorts;
using wcs::server::ShutdownWatch;
using wcs::server::SubmitReply;
using wcs::server::SystemStatus;
using wcs::server::WriteLog;

namespace
{

// 还能成功分配几次内存，用完之后每一次都失败。没有值时不限制。
// 停止状态生效之前只有内存分配会出错，所以要从这里注入。
std::optional<int> allocations_left;
int failures_left = 0;  // 再失败几次之后恢复。为 0 时不自动恢复

void * allocate(std::size_t size) noexcept
{
  if (allocations_left.has_value()) {
    if (allocations_left.value() == 0) {
      if (failures_left > 0 && --failures_left == 0) {
        allocations_left.reset();
      }
      return nullptr;
    }
    --allocations_left.value();
  }
  return std::malloc(size == 0 ? 1 : size);
}

}  // namespace

// 替换全局的分配和释放函数。四个要一起替换，否则分配和释放可能不配对。
void * operator new(std::size_t size)
{
  void * const memory = allocate(size);
  if (memory == nullptr) {
    throw std::bad_alloc();
  }
  return memory;
}

void * operator new(std::size_t size, const std::nothrow_t &) noexcept
{
  return allocate(size);
}

void operator delete(void * memory) noexcept
{
  std::free(memory);
}

void operator delete(void * memory, std::size_t) noexcept
{
  std::free(memory);
}

namespace
{

const char RUN_ID[] = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char MAIN[] = "wcs_server.jsonl";
const char COMMITTED[] = "wcs_server.committed";
const char ERRORS[] = "wcs_server.errors.jsonl";

constexpr std::int64_t MS = 1000000;  // 1 毫秒的纳秒数

/// 只记下事件的触发源和最近一份系统状态。
class FakeTopics : public wcs::server::TopicPort
{
public:
  CommCall prepare_order_event(const wcs::server::OrderEvent & event) override
  {
    return [this, trigger = event.trigger]() {triggers.push_back(trigger);};
  }

  CommCall prepare_system_status(const SystemStatus & status) override
  {
    return [this, status]() {last_status = status;};
  }

  CommCall prepare_device_status(const wcs::server::DeviceStatusView &) override
  {
    return []() {};
  }

  std::size_t count(const std::string & trigger) const
  {
    std::size_t total = 0;
    for (const std::string & found : triggers) {
      total += found == trigger ? 1 : 0;
    }
    return total;
  }

  Lines triggers;
  SystemStatus last_status;
};

/// 被测的循环。设备全部在线、就绪，订单 1 的导航已经发出，还没有受理。
///
/// 每一轮由 rounds 中的一项决定做什么；全部做完之后，下一轮提出关闭请求。
struct LoopBench
{
  LoopBench()
  {
    for (const std::string & device_id : bench.script.devices) {
      bench.orchestrator.handle(DeviceOnline{device_id});
      bench.orchestrator.handle(DeviceReadyChanged{device_id, true});
    }
    shell.publish_initial_status();
    shell.submit_order(
      OrderSubmitted{"request-1", "station_1", "station_2", "cargo_1"},
      [](const SubmitReply &) {return []() {};});
    bench.script.calls.clear();
    topics.triggers.clear();
  }

  void run()
  {
    run_server_loop(
      shell, LoopPorts{
        [this]() {spin_once();},
        [this]() {return watch.check();},
        [this](std::chrono::nanoseconds duration) {
          sleeps.push_back(duration.count());
          now_ns += duration.count();
          on_sleep();
        },
        write_log});
  }

  /// 执行器的替身：记下时刻，执行这一轮的动作。
  void spin_once()
  {
    spin_times.push_back(now_ns);
    if (spin_times.size() > rounds.size()) {
      is_requested = true;
      return;
    }
    rounds[spin_times.size() - 1]();
  }

  /// 查关闭标志。外壳的每一轮开头都会查，从这里可以注入异常。
  bool read_flag()
  {
    ++flag_reads;
    on_read_flag();
    return is_requested;
  }

  Bench bench;
  FakeTopics topics;
  Lines logs;
  std::int64_t now_ns = 0;
  bool is_requested = false;
  int flag_reads = 0;
  std::vector<std::function<void()>> rounds;
  std::vector<std::int64_t> spin_times;
  std::vector<std::int64_t> sleeps;
  std::function<void()> on_sleep = []() {};
  std::function<void()> on_read_flag = []() {};
  std::function<void()> on_check_context = []() {};
  std::function<void(const WriteLog &)> on_log = [](const WriteLog &) {};
  std::function<void(const WriteLog &)> write_log = [this](const WriteLog & log) {
      logs.push_back((log.level == LogLevel::ERROR ? "ERROR " : "") + log.text);
      on_log(log);
    };
  ShutdownWatch watch{[this]() {return read_flag();}, [this]() {return now_ns;}};
  ServerShell shell{
    RUN_ID, {"robot1", "robot2"},
    ShellPorts{
      bench.kernel, bench.orchestrator.resources().stations(), bench.amr_driver,
      bench.station_driver, bench.timer_port, bench.response_timers, topics, bench.queue,
      bench.recorder, bench.sink},
    ShellHooks{
      [this]() {return watch.check();},
      [this]() {
        on_check_context();
        return bench.has_context;
      },
      write_log}};
};

std::function<void()> fail(const std::string & reason)
{
  return [reason]() {throw std::runtime_error(reason);};
}

/// 抛出异常，并让内存在再分配 count 次之后耗尽。count 为 0 时，停止受理的登记一开始就失败。
void fail_and_exhaust_memory(const std::string & reason, int count)
{
  const std::runtime_error error(reason);  // 构造时要分配内存，所以先构造
  allocations_left = count;
  throw error;
}

/// 日志中以 prefix 开头的条数。
std::size_t count_logs(const LoopBench & loop, const std::string & prefix)
{
  std::size_t total = 0;
  for (const std::string & line : loop.logs) {
    total += line.rfind(prefix, 0) == 0 ? 1 : 0;
  }
  return total;
}

/// 收尾用的核对日志，写在当前用例专用的目录中。
struct LogBench
{
  LogBench()
  : directory(
      std::filesystem::path(WCS_TEST_TMP_DIR) / "server_loop" /
      ::testing::UnitTest::GetInstance()->current_test_info()->name())
  {
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    log.emplace(directory.string(), RUN_ID, system, [](const std::string &) {});
    EXPECT_FALSE(log->open().has_value());
  }

  bool has_file(const std::string & file) const
  {
    return std::filesystem::exists(directory / file);
  }

  std::string read(const std::string & file) const
  {
    std::ifstream stream(directory / file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
  }

  std::filesystem::path directory;
  FaultySystemCalls system;
  std::optional<CheckLog> log;
  CheckRecorder recorder{
    [this](const wcs::server::CheckLogRecord & record) {
      return log->write(record.kind, record.fields);
    }};
};

bool contains(const std::string & text, const std::string & part)
{
  return text.find(part) != std::string::npos;
}

}  // namespace

// ---------- 正常运行 ----------

TEST(ServerLoop, NoFailure_RunsUntilShutdownWithoutWaiting)
{
  LoopBench loop;
  loop.rounds = {[]() {}, []() {}};

  loop.run();

  EXPECT_EQ(loop.spin_times.size(), 3u);
  EXPECT_EQ(loop.sleeps.size(), 0u);
  EXPECT_EQ(loop.logs, Lines{});
  EXPECT_FALSE(loop.shell.is_stopped());
  EXPECT_EQ(loop.topics.triggers, Lines{"ShuttingDown"});
}

TEST(ServerLoop, ShutdownWatch_KeepsFirstTime)
{
  bool is_requested = false;
  std::int64_t now_ns = 100;
  ShutdownWatch watch([&]() {return is_requested;}, [&]() {return now_ns;});

  EXPECT_FALSE(watch.check());
  EXPECT_FALSE(watch.first_seen_ns().has_value());
  is_requested = true;
  EXPECT_TRUE(watch.check());
  now_ns = 200;
  EXPECT_TRUE(watch.check());

  EXPECT_EQ(watch.first_seen_ns().value(), 100);
}

// ---------- 间隔和恢复 ----------

TEST(ServerLoop, SpinFailsThreeTimes_OneSecondFromEndOfHandling)
{
  LoopBench loop;
  loop.rounds = {fail("甲"), fail("乙"), fail("丙")};
  // 处理异常本身耗时 300 ms：间隔从处理完算起，而不是从捕获时算起。
  loop.on_log = [&loop](const WriteLog & log) {
      if (contains(log.text, "执行循环捕获异常")) {
        loop.now_ns += 300 * MS;
      }
    };

  loop.run();

  EXPECT_EQ(
    loop.spin_times, (std::vector<std::int64_t>{0, 1300 * MS, 2600 * MS, 3900 * MS}));
  for (const std::int64_t duration : loop.sleeps) {
    EXPECT_LE(duration, 100 * MS);
  }
  EXPECT_EQ(loop.topics.count("SystemStopped"), 1u);
  EXPECT_EQ(
    loop.topics.last_status.stop_reason, "处理步骤抛出异常：甲");
  EXPECT_EQ(loop.topics.last_status.stop_trigger, "输入“执行循环”，步骤“执行回调”");
}

TEST(ServerLoop, RoundStartFailsThreeTimes_NoSpinAndOneSecondApart)
{
  LoopBench loop;
  std::vector<std::int64_t> start_times;
  loop.on_check_context = [&]() {
      start_times.push_back(loop.now_ns);
      if (start_times.size() <= 3) {
        throw std::runtime_error("甲");
      }
    };

  loop.run();

  EXPECT_EQ(
    start_times, (std::vector<std::int64_t>{0, 1000 * MS, 2000 * MS, 3000 * MS}));
  // 开头失败的三轮都没有执行回调。
  EXPECT_EQ(loop.spin_times, std::vector<std::int64_t>{3000 * MS});
  EXPECT_EQ(loop.topics.last_status.stop_trigger, "输入“执行循环”，步骤“每轮开头的处理”");
}

TEST(ServerLoop, AfterFailure_QueriesAnsweredRequestsRejected)
{
  LoopBench loop;
  Lines replies;
  loop.rounds = {
    fail("甲"),
    [&]() {
      loop.shell.get_order(
        ORDER_1, [&](const OrderView & view) {
          return [&replies, state = view.state]() {replies.push_back(state);};
        });
      loop.shell.cancel_order(
        CancelRequested{ORDER_1}, [&](const ServiceReply & reply) {
          return [&replies, code = reply.reason_code]() {replies.push_back(code);};
        });
    }};

  loop.run();

  EXPECT_EQ(replies, (Lines{"TO_SOURCE", "SYSTEM_STOPPED"}));
}

// 停止没有生效就清队列的话，这条迟到的受理会引出一次定向取消。异常没有附带说明时同样要停止。
TEST(ServerLoop, LateAcceptanceQueuedAtFailure_NoCancelSent)
{
  for (const std::string & text : {std::string("甲"), std::string()}) {
    SCOPED_TRACE("异常说明“" + text + "”");
    LoopBench loop;
    loop.shell.cancel_order(
      CancelRequested{ORDER_1}, [](const ServiceReply &) {return []() {};});
    loop.bench.script.calls.clear();
    loop.rounds = {
      [&]() {
        loop.bench.queue.push(GoalAccepted{NAV_1});
        throw std::runtime_error(text);
      },
      []() {}};

    loop.run();

    EXPECT_TRUE(loop.bench.queue.is_empty());
    EXPECT_EQ(port_calls(loop.bench), Lines{});
    EXPECT_EQ(handle_count(loop.bench), 0u);
    EXPECT_EQ(
      loop.topics.last_status.stop_reason,
      "处理步骤抛出异常：" + (text.empty() ? "异常没有附带说明" : text));
  }
}

// ---------- 关闭请求 ----------

TEST(ServerLoop, ShutdownDuringWait_SeenWithin100MsAndQueueKept)
{
  LoopBench loop;
  loop.rounds = {[&]() {
      loop.bench.queue.push(GoalAccepted{NAV_1});
      throw std::runtime_error("甲");
    }};
  std::int64_t requested_at = 0;
  // 在等待的中途、刚查完标志之后提出。
  loop.on_read_flag = [&]() {
      if (loop.sleeps.size() == 5 && !loop.is_requested && requested_at == 0) {
        requested_at = loop.now_ns + 1;
      }
    };
  loop.on_sleep = [&]() {loop.is_requested = requested_at != 0;};

  loop.run();

  EXPECT_EQ(loop.spin_times.size(), 1u);
  ASSERT_TRUE(loop.watch.first_seen_ns().has_value());
  EXPECT_LE(loop.watch.first_seen_ns().value() - requested_at, 100 * MS);
  EXPECT_EQ(loop.topics.count("ShuttingDown"), 1u);
  EXPECT_TRUE(loop.topics.last_status.is_shutting_down);
  EXPECT_FALSE(loop.bench.queue.is_empty());
}

TEST(ServerLoop, UnrelatedFailureAfterShutdown_StoppedWithoutWaiting)
{
  LoopBench loop;
  loop.rounds = {[&]() {
      loop.is_requested = true;
      throw std::runtime_error("甲");
    }};

  loop.run();

  EXPECT_EQ(loop.sleeps.size(), 0u);
  EXPECT_EQ(loop.spin_times.size(), 1u);
  EXPECT_TRUE(loop.shell.is_stopped());
  EXPECT_EQ(loop.topics.count("ShuttingDown"), 1u);
}

// 外层分不清异常是不是由通信关闭引起，所以通信上下文已经失效时也要停止受理。
TEST(ServerLoop, FailureWithClosedContextAfterShutdown_StillStopped)
{
  LoopBench loop;
  loop.rounds = {[&]() {
      loop.is_requested = true;
      loop.bench.has_context = false;
      throw std::runtime_error("甲");
    }};

  loop.run();

  EXPECT_EQ(loop.sleeps.size(), 0u);
  EXPECT_TRUE(loop.shell.is_stopped());
  EXPECT_EQ(loop.topics.last_status.stop_reason, "处理步骤抛出异常：甲");
}

// ---------- 停止受理自己出错 ----------

TEST(ServerLoop, StopFailsOnce_RetriedBeforeNextRound)
{
  LoopBench loop;
  loop.rounds = {[]() {fail_and_exhaust_memory("甲", 0);}};
  // 第一次登记之后，循环要查一次标志：从这时起恢复，只有第一次失败。
  loop.on_read_flag = []() {allocations_left.reset();};
  std::optional<std::int64_t> stopped_at;
  loop.on_sleep = [&]() {
      if (loop.shell.is_stopped() && !stopped_at.has_value()) {
        stopped_at = loop.now_ns;
      }
    };

  loop.run();

  // 1 秒后重做成功，再等 1 秒才开始下一轮。
  ASSERT_TRUE(stopped_at.has_value());
  EXPECT_GT(stopped_at.value(), 1000 * MS);
  EXPECT_EQ(loop.spin_times, (std::vector<std::int64_t>{0, 2000 * MS}));
  // 重做时原因不变。
  EXPECT_EQ(loop.topics.last_status.stop_reason, "处理步骤抛出异常：甲");
  EXPECT_EQ(loop.logs.back(), "ERROR 执行循环外层一共捕获 2 次异常");
}

TEST(ServerLoop, StopFailsThenShutdown_StoppedBeforeLeaving)
{
  LoopBench loop;
  loop.rounds = {[]() {fail_and_exhaust_memory("甲", 0);}};
  // 第一次登记之后，循环要查一次标志：从这时起恢复，只有第一次失败。
  loop.on_read_flag = []() {allocations_left.reset();};
  loop.on_sleep = [&]() {loop.is_requested = loop.sleeps.size() == 4;};

  loop.run();

  EXPECT_EQ(loop.sleeps.size(), 4u);
  EXPECT_TRUE(loop.shell.is_stopped());
  EXPECT_EQ(loop.topics.last_status.stop_reason, "处理步骤抛出异常：甲");
  EXPECT_EQ(loop.topics.count("ShuttingDown"), 1u);
}

// 登记一直没有成功的，写清单时补登，不能写成“没有停止受理”。
TEST(ServerLoop, StopNeverRegisteredInLoop_ListStillShowsStop)
{
  LoopBench loop;
  LogBench files;
  loop.rounds = {[&]() {
      loop.is_requested = true;
      fail_and_exhaust_memory("甲", 0);
    }};

  loop.run();
  allocations_left.reset();  // 循环返回之后才恢复，循环中的两次登记都失败
  EXPECT_FALSE(loop.shell.is_stopped());

  EXPECT_TRUE(
    finish_check_log(
      loop.shell, *files.log, files.recorder, loop.watch.first_seen_ns(), loop.write_log));
  EXPECT_TRUE(
    contains(files.read(MAIN), R"("stopped":true,"first_reason":"处理步骤抛出异常：甲")"));
}

// 依次推迟内存恢复的时刻，包括“两次登记都失败、发布之前恢复”：不能发布“正在关闭、没有停止”。
TEST(ServerLoop, StopNotRegisteredAtShutdown_NoStatusWithoutStop)
{
  for (int count = 1; count <= 10; ++count) {
    SCOPED_TRACE(count);
    LoopBench loop;
    loop.rounds = {[&]() {
        loop.is_requested = true;
        failures_left = count;
        fail_and_exhaust_memory("甲", 0);
      }};

    loop.run();
    allocations_left.reset();
    failures_left = 0;

    EXPECT_TRUE(!loop.topics.last_status.is_shutting_down || loop.topics.last_status.is_stopped);
  }
}

// ---------- 首个原因和日志 ----------

TEST(ServerLoop, RecordFailureLatchedBefore_IsFirstCause)
{
  LoopBench loop;
  loop.bench.script.failing_record = "GOAL_RESPONSE " + std::string(NAV_1);
  loop.rounds = {[&]() {
      loop.bench.sink.report(GoalAccepted{NAV_1});
      throw std::runtime_error("甲");
    }};

  loop.run();

  EXPECT_EQ(
    loop.topics.last_status.stop_reason, "核对日志写入失败：记录种类 GOAL_RESPONSE");
  EXPECT_EQ(loop.topics.count("SystemStopped"), 1u);
}

// 登记锁存的错误时内存不足：重做时首个原因仍是它，不能换成外层的异常或内存不足。
// 依次推迟内存耗尽的时刻，覆盖“取走锁存的错误之后、登记成功之前”。
void expect_latched_cause_kept(
  const std::function<void(LoopBench &)> & latch_failure, const std::string & reason)
{
  for (int count = 0; count < 20; ++count) {
    SCOPED_TRACE(count);
    LoopBench loop;
    loop.rounds = {[&]() {
        latch_failure(loop);
        fail_and_exhaust_memory("甲", count);
      }};
    loop.on_read_flag = []() {allocations_left.reset();};

    loop.run();

    EXPECT_EQ(loop.topics.last_status.stop_reason, reason);
  }
}

TEST(ServerLoop, RecordFailureNotRegisteredAtOnce_StillFirstCause)
{
  expect_latched_cause_kept(
    [](LoopBench & loop) {
      loop.bench.script.failing_record = "GOAL_RESPONSE " + std::string(NAV_1);
      loop.bench.sink.report(GoalAccepted{NAV_1});
    },
    "核对日志写入失败：记录种类 GOAL_RESPONSE");
}

TEST(ServerLoop, CallbackFailureNotRegisteredAtOnce_StillFirstCause)
{
  expect_latched_cause_kept(
    [](LoopBench & loop) {
      loop.bench.sink.run_callback(CallbackKind::GOAL_RESPONSE, NAV_1, fail("回调出错"));
    },
    "处理步骤抛出异常：回调“受理应答”抛出异常：回调出错；操作 ORD-000001-01-NAV_SOURCE，"
    "订单 ORD-000001；这条事实没有入队，可能缺失");
}

TEST(ServerLoop, SameReasonRepeated_LoggedOnceAndCounted)
{
  LoopBench loop;
  loop.rounds = {fail("甲"), fail("乙"), fail("甲"), []() {throw 7;}, []() {throw 8;}};

  loop.run();

  EXPECT_EQ(
    count_logs(loop, "ERROR 执行循环捕获异常，步骤“执行回调”：甲。同样的说明之后只计数"), 1u);
  EXPECT_EQ(count_logs(loop, "ERROR 执行循环捕获异常，步骤“执行回调”：乙"), 1u);
  EXPECT_EQ(count_logs(loop, "ERROR 执行循环捕获异常，步骤“执行回调”：抛出的不是标准异常"), 1u);
  EXPECT_EQ(count_logs(loop, "ERROR 执行循环捕获异常"), 3u);
  EXPECT_EQ(loop.logs.back(), "ERROR 执行循环外层一共捕获 5 次异常");
}

// ---------- 收尾 ----------

TEST(FinishCheckLog, AfterStop_ListWrittenAndCommitted)
{
  LoopBench loop;
  LogBench files;
  loop.rounds = {fail("甲")};
  loop.run();

  EXPECT_TRUE(
    finish_check_log(
      loop.shell, *files.log, files.recorder, loop.watch.first_seen_ns(), loop.write_log));

  const std::string text = files.read(MAIN);
  EXPECT_TRUE(
    contains(
      text, R"("kind":"VERIFY_BEGIN","replaced":[],"shutdown_mono_ns":1000000000,)"
      R"("stopped":true,"first_reason":"处理步骤抛出异常：甲")"));
  // 订单 1 的导航还在等待受理，清单要列出它。
  EXPECT_TRUE(contains(text, NAV_1));
  EXPECT_LT(text.find("VERIFY_END"), text.find(R"("kind":"END")"));
  EXPECT_TRUE(files.has_file(COMMITTED));
}

TEST(FinishCheckLog, LogAlreadyStopped_NothingWrittenNotCommitted)
{
  LoopBench loop;
  LogBench files;
  files.system.fail_at("write", MAIN, 1, ENOSPC);
  EXPECT_FALSE(files.log->write("START", {}));
  const std::size_t call_count = files.system.calls().size();
  loop.bench.script.calls.clear();

  EXPECT_FALSE(
    finish_check_log(loop.shell, *files.log, files.recorder, std::nullopt, loop.write_log));

  EXPECT_EQ(files.system.calls().size(), call_count);
  EXPECT_EQ(loop.bench.script.calls, Lines{});  // 没有复制内核状态，也就没有生成清单
  EXPECT_FALSE(files.has_file(COMMITTED));
}

TEST(FinishCheckLog, ListFailsHalfway_NoEndNoCommit)
{
  LoopBench loop;
  LogBench files;
  files.system.fail_at("write", MAIN, 2, ENOSPC);

  EXPECT_FALSE(
    finish_check_log(loop.shell, *files.log, files.recorder, std::nullopt, loop.write_log));

  const std::string text = files.read(MAIN);
  EXPECT_TRUE(contains(text, "VERIFY_BEGIN"));
  EXPECT_FALSE(contains(text, "VERIFY_END"));
  EXPECT_FALSE(contains(text, R"("kind":"END")"));
  EXPECT_TRUE(contains(files.read(ERRORS), "NOT_WRITTEN"));
  EXPECT_FALSE(files.has_file(COMMITTED));
  EXPECT_FALSE(loop.shell.is_stopped());
}

TEST(FinishCheckLog, ListCannotBeBuilt_ErrorLoggedNotCommitted)
{
  LoopBench loop;
  LogBench files;
  on_line(loop.bench, "copy before", fail("注入的错误"));

  EXPECT_FALSE(
    finish_check_log(loop.shell, *files.log, files.recorder, std::nullopt, loop.write_log));

  EXPECT_EQ(loop.logs, Lines{"ERROR 收尾时抛出异常，核对日志没有提交：注入的错误"});
  EXPECT_FALSE(files.has_file(COMMITTED));
}
