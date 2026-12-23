// 仿真工作站串接的测试：正常流程、运行编号、07 第 1 节“停写之后的业务行为”中 station_sim 的各行。
// 假端口把每个对外动作和当时核对日志最后一条完整记录的种类写成一行文字（“… @种类”），
// 一次比对就同时证明动作的内容、次数、顺序，以及记录先于它所记的动作写出。

#include <gtest/gtest.h>
#include <stdlib.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "faulty_system_calls.hpp"
#include "wcs_sim/station_sim_core.hpp"

using wcs::sim::StationGoal;
using wcs::sim::StationResult;
using wcs::sim::StationResultCode;
using wcs::sim::StationSimCore;
using Lines = std::vector<std::string>;

namespace
{

const char MAIN[] = "station_sim.STATION_A.jsonl";
const char RUN[] = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char OTHER_RUN[] = "00000000000000000000000000000000";

const char STOPPED[] = "核对日志已停写，本次未执行";
const char NOT_REQUESTED[] = "核对日志已停写，未发出移货请求";
const char MISMATCHED[] = "运行编号不符，须整体重启";
const char MISMATCH_REFUSAL[] =
  "工作站因运行编号不符已进入拒绝状态，须整体重启，本次未执行";
const char CONFLICT_FAULT[] = "操作号已用于不同内容，原操作可能已有效果";
const char UNKNOWN[] = "无法确认货物是否已移动";
const char ABSENT[] = "本工作站的操作表中没有这个操作号";
const char COMMITTED[] = "station_sim.STATION_A.committed";

const char LOG_ERROR[] =
  "ERROR station_sim.STATION_A 核对日志停写: write 失败: Input/output error";
const char STOP_ERROR[] =
  "ERROR station_sim.STATION_A 核对日志停写: write 失败: Input/output error"
  "；工作站进入拒绝状态，须整体停机";
const char MISMATCH_ERROR[] =
  "ERROR 收到不同的运行编号 00000000000000000000000000000000"
  "，本工作站绑定的是 3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b；工作站进入拒绝状态，须整体停机";

// 第一次调用移货在 100 毫秒，之后每 200 毫秒重发，从第一次调用起 1000 毫秒到时限。
const wcs::sim::StationTiming TIMING = {
  std::chrono::milliseconds(100),
  {std::chrono::milliseconds(200), std::chrono::milliseconds(1000)}};

StationGoal make_goal(const std::string & op_id, const std::string & run_id = RUN)
{
  return {op_id, run_id, "ORDER-1", wcs::sim::OP_TYPE_LOAD, "CARGO-1", "AMR-1"};
}

StationGoal make_changed_goal(const std::string & op_id)
{
  StationGoal goal = make_goal(op_id);
  goal.cargo_id = "CARGO-2";
  return goal;
}

std::string describe_result(const StationResult & result)
{
  const std::vector<std::string> names = {"SUCCEEDED", "REJECTED", "FAILED", "FAULT"};
  return names.at(static_cast<std::size_t>(result.code)) + " [" + result.detail + "]";
}

// 一次测试的环境，同时是工作站的假端口。
class StationBench : public wcs::sim::StationPort
{
public:
  StationBench()
  {
    std::string pattern = std::string(WCS_TEST_TMP_DIR) + "/station_sim_core_XXXXXX";
    if (::mkdtemp(pattern.data()) == nullptr) {
      throw std::runtime_error("不能新建测试用的临时目录");
    }
    directory = pattern;
    core.emplace(
      "STATION_A", directory, system,
      wcs::sim::DiagnosticLog{
        [this](const std::string & message) {events.push_back("ERROR " + message);},
        [this](const std::string & message) {infos.push_back(message);}});
  }
  ~StationBench() override
  {
    core.reset();
    std::filesystem::remove_all(directory);
  }
  StationBench(const StationBench &) = delete;
  StationBench & operator=(const StationBench &) = delete;

  bool is_transfer_ready() override {return is_ready;}
  std::optional<std::string> call_transfer(
    const wcs::sim::TransferCall & call, const std::string & run_id) override
  {
    events.push_back(
      "CALL " + call.op_id + " " + std::to_string(call.call_no) + " " + call.cargo_id + " " +
      call.from_location + " " + call.to_location + " " + run_id + " @" + last_kind());
    return call_error;
  }
  void reply_goal(wcs::sim::GoalId goal_id, const StationResult & result) override
  {
    events.push_back(
      "REPLY " + std::to_string(goal_id) + " " + describe_result(result) + " @" + last_kind());
  }

  void run()
  {
    ASSERT_EQ(core->start(), std::nullopt);
    core->begin(*this, TIMING);
  }
  void goal(wcs::sim::GoalId goal_id, const StationGoal & goal, int time_ms = 0)
  {
    core->handle_goal(goal_id, goal, at(time_ms));
  }
  void check(int time_ms) {core->check(at(time_ms));}
  void reply(
    const std::string & op_id, int call_no, std::uint8_t result, const std::string & detail)
  {
    core->handle_transfer_reply(op_id, call_no, result, detail);
  }
  // 启动，执行 OP-1（目标编号 1），并在 100 毫秒发出第一次移货请求。
  void run_until_requested()
  {
    run();
    goal(1, make_goal("OP-1"));
    check(100);
  }
  // 同上，再收到 MOVED，在 OP-1 已成功之后停住。
  void run_until_succeeded()
  {
    run_until_requested();
    reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  }
  // 让从现在起第 skipped + 1 条记录写不进。
  void fail_record_after(int skipped)
  {
    int written = 0;
    for (const std::string & call : system.calls()) {
      written += call == std::string("write ") + MAIN ? 1 : 0;
    }
    system.fail_at("write", MAIN, written + skipped + 1, EIO);
  }

  static std::chrono::steady_clock::time_point at(int time_ms)
  {
    return std::chrono::steady_clock::time_point{std::chrono::hours(5)} +
           std::chrono::milliseconds(time_ms);
  }
  std::string content() const
  {
    std::ifstream stream(directory + "/" + MAIN, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
  }
  // 主文件中 START 之后的各条完整记录，写成“种类 字段”；序号和时间由整份比对的测试核对。
  Lines records() const
  {
    const std::string kind_key = "\"kind\":\"";
    const std::string replaced = "\",\"replaced\":[]";
    Lines lines;
    std::string rest = content();
    for (std::size_t end = rest.find('\n'); end != std::string::npos; end = rest.find('\n')) {
      std::string line = rest.substr(rest.find(kind_key) + kind_key.size());
      line = line.substr(0, line.find('\n') - 1);  // 去掉末尾的 }
      const std::size_t split = line.find(replaced);
      const std::string kind = line.substr(0, split);
      const std::string fields = line.substr(split + replaced.size());
      lines.push_back(fields.empty() ? kind : kind + " " + fields.substr(1));
      rest = rest.substr(end + 1);
    }
    return lines.empty() ? lines : Lines(lines.begin() + 1, lines.end());
  }
  std::string last_kind() const
  {
    const Lines lines = records();
    return lines.empty() ? "START" : lines.back().substr(0, lines.back().find(' '));
  }

  std::string directory;
  FaultySystemCalls system;
  bool is_ready = true;
  std::optional<std::string> call_error;  // 有值时，每次 call_transfer 都报这个错
  Lines events;                           // 对外动作和错误级日志，按发生顺序
  Lines infos;
  std::optional<StationSimCore> core;
};

std::string field(const std::string & name, const std::string & value)
{
  return "\"" + name + "\":\"" + value + "\"";
}

std::string goal_fields(const StationGoal & goal)
{
  return field("order_id", goal.order_id) + "," + field("op_type", "LOAD") + "," +
         field("cargo_id", goal.cargo_id) + "," + field("amr_id", goal.amr_id);
}

std::string received(const StationGoal & goal)
{
  return "GOAL_RECEIVED " + field("op_id", goal.op_id) + "," +
         field("request_run_id", goal.run_id) + "," + goal_fields(goal);
}

std::string exec_start(const std::string & op_id)
{
  return "EXEC_START " + field("op_id", op_id) + "," + goal_fields(make_goal(op_id));
}

std::string transfer_call(int call_no, const std::string & op_id = "OP-1")
{
  return "TRANSFER_CALL " + field("op_id", op_id) + ",\"call_no\":" + std::to_string(call_no) +
         "," + field("cargo_id", "CARGO-1") + "," + field("from_location", "STATION_A") + "," +
         field("to_location", "AMR-1");
}

std::string transfer_reply(int call_no, int result, const std::string & detail)
{
  return "TRANSFER_REPLY " + field("op_id", "OP-1") + ",\"call_no\":" +
         std::to_string(call_no) + ",\"result\":" + std::to_string(result) + "," +
         field("detail", detail);
}

// RESULT 或 OLD_RESULT。
std::string result_record(
  const std::string & kind, const std::string & op_id, const std::string & code,
  const std::string & detail)
{
  return kind + " " + field("op_id", op_id) + "," + field("code", code) + "," +
         field("detail", detail);
}

std::string conflict(const StationGoal & goal, const std::string & code, const std::string & detail)
{
  return "CONFLICT " + field("op_id", goal.op_id) + "," + goal_fields(goal) + "," +
         field("code", code) + "," + field("detail", detail);
}

std::string reject_run_id(const StationGoal & goal, const std::string & detail)
{
  return "REJECT_RUN_ID " + field("op_id", goal.op_id) + "," +
         field("request_run_id", goal.run_id) + "," + field("detail", detail);
}

std::string call_event(
  int call_no, const std::string & last_kind = "TRANSFER_CALL",
  const std::string & op_id = "OP-1")
{
  return "CALL " + op_id + " " + std::to_string(call_no) + " CARGO-1 STATION_A AMR-1 " + RUN +
         " @" + last_kind;
}

std::string reply_event(int goal_id, const std::string & result, const std::string & last_kind)
{
  return "REPLY " + std::to_string(goal_id) + " " + result + " @" + last_kind;
}

std::string not_executed(const std::string & op_id, const std::string & detail)
{
  return "没有执行目标 " + op_id + ": " + detail;
}

Lines join(Lines first, const Lines & second)
{
  first.insert(first.end(), second.begin(), second.end());
  return first;
}

// OP-1 作为第一个目标开始执行、发出请求、成功时的记录。
const Lines EXECUTING = {received(make_goal("OP-1")), "BIND", exec_start("OP-1")};
const Lines REQUESTED = join(EXECUTING, {transfer_call(1)});
const Lines SUCCEEDED_RECORDS = join(
  REQUESTED, {
    transfer_reply(1, 1, "已移动"), result_record("RESULT", "OP-1", "SUCCEEDED", "已移动")});
const Lines SUCCEEDED_EVENTS = {call_event(1), reply_event(1, "SUCCEEDED [已移动]", "RESULT")};

// 每个测试最后都核对整个过程的全部动作、记录和普通日志，多一次、少一次都不行。
void expect_all(
  const StationBench & bench, const Lines & events, const Lines & records,
  const Lines & infos = {})
{
  EXPECT_EQ(bench.events, events);
  EXPECT_EQ(bench.records(), records);
  EXPECT_EQ(bench.infos, infos);
}

// 查询并核对答复；查询不得有对外动作、不得写日志。
void expect_query(
  const StationBench & bench, const std::string & op_id, wcs::sim::StationQueryStatus status,
  const std::string & text, const std::string & run_id = RUN)
{
  SCOPED_TRACE(op_id);
  const Lines events = bench.events;
  const Lines infos = bench.infos;
  const Lines calls = bench.system.calls();
  const wcs::sim::StationQueryReply reply = bench.core->query(op_id);
  EXPECT_EQ(reply.status, status);
  EXPECT_EQ(reply.detail, text + "；绑定的运行编号: " + run_id);
  EXPECT_EQ(bench.events, events);
  EXPECT_EQ(bench.infos, infos);
  EXPECT_EQ(bench.system.calls(), calls);
}

}  // namespace

TEST(StationSimCore, LoadSucceeded_WholeFileExact)
{
  StationBench bench;
  bench.run_until_succeeded();
  EXPECT_EQ(
    bench.content(),
    R"({"seq":1,"mono_ns":1000,"run_id":null,"kind":"START","replaced":[],)"
    R"("process":"station_sim","station_id":"STATION_A"})" "\n"
    R"({"seq":2,"mono_ns":1001,"run_id":null,"kind":"GOAL_RECEIVED","replaced":[],)"
    R"("op_id":"OP-1","request_run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("order_id":"ORDER-1","op_type":"LOAD","cargo_id":"CARGO-1","amr_id":"AMR-1"})" "\n"
    R"({"seq":3,"mono_ns":1002,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"BIND","replaced":[]})" "\n"
    R"({"seq":4,"mono_ns":1003,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"EXEC_START","replaced":[],"op_id":"OP-1","order_id":"ORDER-1",)"
    R"("op_type":"LOAD","cargo_id":"CARGO-1","amr_id":"AMR-1"})" "\n"
    R"({"seq":5,"mono_ns":1004,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"TRANSFER_CALL","replaced":[],"op_id":"OP-1","call_no":1,)"
    R"("cargo_id":"CARGO-1","from_location":"STATION_A","to_location":"AMR-1"})" "\n"
    R"({"seq":6,"mono_ns":1005,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"TRANSFER_REPLY","replaced":[],"op_id":"OP-1","call_no":1,)"
    R"("result":1,"detail":"已移动"})" "\n"
    R"({"seq":7,"mono_ns":1006,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"RESULT","replaced":[],"op_id":"OP-1","code":"SUCCEEDED","detail":"已移动"})" "\n");
  expect_all(bench, SUCCEEDED_EVENTS, SUCCEEDED_RECORDS);
}

TEST(StationSimCore, Unload_CalledFromAmrToStation)
{
  StationBench bench;
  bench.run();
  StationGoal goal = make_goal("OP-1");
  goal.op_type = wcs::sim::OP_TYPE_UNLOAD;
  bench.goal(1, goal);
  bench.check(100);
  EXPECT_EQ(
    bench.events,
    Lines{std::string("CALL OP-1 1 CARGO-1 AMR-1 STATION_A ") + RUN + " @TRANSFER_CALL"});
}

TEST(StationSimCore, OperationTime_FirstCallExactlyWhenReached)
{
  StationBench bench;
  bench.run();
  bench.check(0);  // 没有操作在执行
  bench.goal(1, make_goal("OP-1"), 1000);
  bench.check(1099);
  expect_all(bench, {}, EXECUTING);
  bench.check(1100);
  expect_all(bench, {call_event(1)}, REQUESTED);
}

TEST(StationSimCore, SameGoalWhileExecuting_AllRepliedInOrder)
{
  StationBench bench;
  bench.run_until_requested();
  bench.goal(7, make_goal("OP-1"));
  bench.goal(3, make_goal("OP-1"));
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  const std::string again = received(make_goal("OP-1"));
  expect_all(
    bench,
    {call_event(1), reply_event(1, "SUCCEEDED [已移动]", "RESULT"),
      reply_event(7, "SUCCEEDED [已移动]", "RESULT"),
      reply_event(3, "SUCCEEDED [已移动]", "RESULT")},
    join(
      REQUESTED, {again, again, transfer_reply(1, 1, "已移动"),
        result_record("RESULT", "OP-1", "SUCCEEDED", "已移动")}));
}

TEST(StationSimCore, GoalsNotExecuted_RecordedAndReplied)
{
  StationBench bench;
  bench.run_until_succeeded();
  const StationGoal changed = make_changed_goal("OP-1");
  StationGoal invalid = make_goal("OP-2");
  invalid.op_type = 0;
  bench.goal(2, make_goal("OP-1"));
  bench.goal(3, changed);
  bench.goal(4, invalid);
  bench.goal(5, make_goal("OP-3"));
  bench.goal(6, make_goal("OP-4"));
  const std::string invalid_type = "操作类型不合法，本次未执行";
  const std::string busy = "工作站正在执行其他操作，本次未执行";
  std::string invalid_received = received(invalid);
  invalid_received.replace(invalid_received.find("\"LOAD\""), 6, "\"INVALID_0\"");
  expect_all(
    bench,
    join(
      SUCCEEDED_EVENTS, {
    reply_event(2, "SUCCEEDED [已移动]", "OLD_RESULT"),
    reply_event(3, std::string("FAULT [") + CONFLICT_FAULT + "]", "CONFLICT"),
    reply_event(4, "REJECTED [" + invalid_type + "]", "RESULT"),
    reply_event(6, "REJECTED [" + busy + "]", "RESULT")}),
    join(
      SUCCEEDED_RECORDS, {
    received(make_goal("OP-1")), result_record("OLD_RESULT", "OP-1", "SUCCEEDED", "已移动"),
    received(changed), conflict(changed, "FAULT", CONFLICT_FAULT),
    invalid_received, result_record("RESULT", "OP-2", "REJECTED", invalid_type),
    received(make_goal("OP-3")), exec_start("OP-3"),
    received(make_goal("OP-4")), result_record("RESULT", "OP-4", "REJECTED", busy)}),
    {not_executed("OP-1", CONFLICT_FAULT), not_executed("OP-2", invalid_type),
      not_executed("OP-4", busy)});
}

TEST(StationSimCore, NoReply_ResentThenFaultThenLateReplyOnlyRecorded)
{
  StationBench bench;
  bench.run_until_requested();
  bench.check(299);
  bench.check(300);
  bench.check(1100);
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  bench.check(5000);
  bench.goal(2, make_goal("OP-1"));  // 结果没有被迟到的应答改掉
  expect_all(
    bench,
    {call_event(1), call_event(2), reply_event(1, std::string("FAULT [") + UNKNOWN + "]", "RESULT"),
      reply_event(2, std::string("FAULT [") + UNKNOWN + "]", "OLD_RESULT")},
    join(
      REQUESTED, {
    transfer_call(2), result_record("RESULT", "OP-1", "FAULT", UNKNOWN),
    transfer_reply(1, 1, "已移动"), received(make_goal("OP-1")),
    result_record("OLD_RESULT", "OP-1", "FAULT", UNKNOWN)}));
}

TEST(StationSimCore, ServiceUnavailableAtFirst_FailedWithoutCall)
{
  StationBench bench;
  bench.is_ready = false;
  bench.run_until_requested();
  const std::string detail = "sim_world 不可用，未发出移货请求";
  expect_all(
    bench, {reply_event(1, "FAILED [" + detail + "]", "RESULT")},
    join(EXECUTING, {result_record("RESULT", "OP-1", "FAILED", detail)}));
}

TEST(StationSimCore, CallReportsError_RecordedAndResentAfterInterval)
{
  StationBench bench;
  bench.call_error = "发送出错";
  bench.run_until_requested();
  bench.call_error.reset();
  bench.check(299);
  bench.check(300);
  const std::string error =
    "TRANSFER_ERROR " + field("op_id", "OP-1") + ",\"call_no\":1," + field("detail", "发送出错");
  expect_all(
    bench, {call_event(1), call_event(2)}, join(REQUESTED, {error, transfer_call(2)}));
}

TEST(StationSimCore, NotMoved_ErrorLoggedBeforeReply)
{
  StationBench bench;
  bench.run_until_requested();
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_NOT_MOVED, "货物实际在 STATION_B");
  expect_all(
    bench,
    {call_event(1), "ERROR 操作 OP-1 没有移动货物: 货物实际在 STATION_B",
      reply_event(1, "FAILED [货物实际在 STATION_B]", "RESULT")},
    join(
      REQUESTED, {
    transfer_reply(1, 2, "货物实际在 STATION_B"),
    result_record("RESULT", "OP-1", "FAILED", "货物实际在 STATION_B")}));
}

TEST(StationSimCore, LateReplyOfPreviousOperation_CurrentUnaffected)
{
  StationBench bench;
  bench.run_until_succeeded();
  bench.goal(2, make_goal("OP-2"));
  bench.check(100);
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_NOT_MOVED, "迟到");
  bench.check(300);
  expect_all(
    bench,
    join(
      SUCCEEDED_EVENTS,
      {call_event(1, "TRANSFER_CALL", "OP-2"), call_event(2, "TRANSFER_CALL", "OP-2")}),
    join(
      SUCCEEDED_RECORDS, {
    received(make_goal("OP-2")), exec_start("OP-2"), transfer_call(1, "OP-2"),
    transfer_reply(1, 2, "迟到"), transfer_call(2, "OP-2")}));
}

TEST(StationSimCore, InvalidRunId_RejectedWithoutBindingOrTable)
{
  StationBench bench;
  bench.run();
  const StationGoal invalid = make_goal("OP-1", "ABC");
  bench.goal(9, invalid);
  bench.goal(1, make_goal("OP-1"));  // 同号、编号有效：照常绑定并执行
  bench.check(100);
  expect_all(
    bench, {reply_event(9, "REJECTED [运行编号无效]", "REJECT_RUN_ID"), call_event(1)},
    join({received(invalid), reject_run_id(invalid, "运行编号无效")}, REQUESTED),
    {not_executed("OP-1", "运行编号无效")});
}

TEST(StationSimCore, DifferentRunId_NewGoalsRefusedKnownGoalsUnaffected)
{
  StationBench bench;
  bench.run_until_requested();
  const StationGoal other = make_goal("OP-2", OTHER_RUN);
  bench.goal(2, other);
  bench.goal(3, other);
  bench.goal(4, make_goal("OP-2"));  // 不在操作表中，所以按新操作拒绝
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  bench.goal(5, make_goal("OP-1"));
  const std::string rejected = std::string("REJECTED [") + MISMATCHED + "]";
  expect_all(
    bench,
    {call_event(1), MISMATCH_ERROR, reply_event(2, rejected, "REJECT_RUN_ID"),
      reply_event(3, rejected, "REJECT_RUN_ID"),
      reply_event(4, std::string("REJECTED [") + MISMATCH_REFUSAL + "]", "RESULT"),
      reply_event(1, "SUCCEEDED [已移动]", "RESULT"),
      reply_event(5, "SUCCEEDED [已移动]", "OLD_RESULT")},
    join(
      REQUESTED, {
    received(other), reject_run_id(other, MISMATCHED),
    received(other), reject_run_id(other, MISMATCHED),
    received(make_goal("OP-2")),
    result_record("RESULT", "OP-2", "REJECTED", MISMATCH_REFUSAL),
    transfer_reply(1, 1, "已移动"), result_record("RESULT", "OP-1", "SUCCEEDED", "已移动"),
    received(make_goal("OP-1")),
    result_record("OLD_RESULT", "OP-1", "SUCCEEDED", "已移动")}),
    {not_executed("OP-2", MISMATCHED), not_executed("OP-2", MISMATCH_REFUSAL)});
}

TEST(StationSimCore, BindNotWritten_StillBound)
{
  StationBench bench;
  bench.run();
  bench.fail_record_after(1);
  bench.goal(1, make_goal("OP-1"));
  bench.goal(2, make_goal("OP-2", OTHER_RUN));
  bench.goal(3, make_goal("OP-3"));
  bench.check(5000);
  const std::string refused = std::string("REJECTED [") + STOPPED + "]";
  expect_all(
    bench,
    {STOP_ERROR, reply_event(1, refused, "GOAL_RECEIVED"), MISMATCH_ERROR,
      reply_event(2, std::string("REJECTED [") + MISMATCHED + "]", "GOAL_RECEIVED"),
      reply_event(3, refused, "GOAL_RECEIVED")},
    {received(make_goal("OP-1"))},
    {not_executed("OP-1", STOPPED), not_executed("OP-3", STOPPED)});
}

TEST(StationSimCore, GoalReceivedNotWritten_NewGoalRejected)
{
  StationBench bench;
  bench.run();
  bench.fail_record_after(0);
  bench.goal(1, make_goal("OP-1"));
  bench.check(5000);
  expect_all(
    bench, {STOP_ERROR, reply_event(1, std::string("REJECTED [") + STOPPED + "]", "START")}, {},
    {not_executed("OP-1", STOPPED)});
}

TEST(StationSimCore, GoalReceivedNotWritten_SameContentUnaffected)
{
  StationBench executing;
  executing.run_until_requested();
  executing.fail_record_after(0);
  executing.goal(2, make_goal("OP-1"));
  executing.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  expect_all(
    executing,
    {call_event(1), STOP_ERROR, reply_event(1, "SUCCEEDED [已移动]", "TRANSFER_CALL"),
      reply_event(2, "SUCCEEDED [已移动]", "TRANSFER_CALL")},
    REQUESTED);

  StationBench finished;
  finished.run_until_succeeded();
  finished.fail_record_after(0);
  finished.goal(2, make_goal("OP-1"));
  expect_all(
    finished,
    join(SUCCEEDED_EVENTS, {STOP_ERROR, reply_event(2, "SUCCEEDED [已移动]", "RESULT")}),
    SUCCEEDED_RECORDS);
}

TEST(StationSimCore, GoalReceivedNotWritten_ConflictUnaffected)
{
  StationBench bench;
  bench.run_until_requested();
  bench.fail_record_after(0);
  bench.goal(2, make_changed_goal("OP-1"));
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");  // 原操作照常做完
  expect_all(
    bench,
    {call_event(1), STOP_ERROR,
      reply_event(2, std::string("FAULT [") + CONFLICT_FAULT + "]", "TRANSFER_CALL"),
      reply_event(1, "SUCCEEDED [已移动]", "TRANSFER_CALL")},
    REQUESTED, {not_executed("OP-1", CONFLICT_FAULT)});
}

TEST(StationSimCore, GoalReceivedNotWritten_RunIdRejectionsUnaffected)
{
  StationBench different;
  different.run_until_succeeded();
  different.fail_record_after(0);
  different.goal(2, make_goal("OP-2", OTHER_RUN));
  expect_all(
    different,
    join(
      SUCCEEDED_EVENTS, {
    STOP_ERROR, MISMATCH_ERROR,
    reply_event(2, std::string("REJECTED [") + MISMATCHED + "]", "RESULT")}),
    SUCCEEDED_RECORDS);

  StationBench invalid;
  invalid.run_until_succeeded();
  invalid.fail_record_after(0);
  invalid.goal(2, make_goal("OP-2", ""));
  expect_all(
    invalid,
    join(SUCCEEDED_EVENTS, {STOP_ERROR, reply_event(2, "REJECTED [运行编号无效]", "RESULT")}),
    SUCCEEDED_RECORDS, {not_executed("OP-2", "运行编号无效")});
}

TEST(StationSimCore, RejectRunIdNotWritten_BothCausesReportedOnce)
{
  StationBench bench;
  bench.run_until_succeeded();
  bench.fail_record_after(1);
  const StationGoal other = make_goal("OP-2", OTHER_RUN);
  bench.goal(2, other);
  bench.goal(3, make_goal("OP-2"));  // 没有写进操作表，所以按新操作拒绝；两个原因都有，写停写的
  expect_all(
    bench,
    join(
      SUCCEEDED_EVENTS, {
    STOP_ERROR, MISMATCH_ERROR,
    reply_event(2, std::string("REJECTED [") + MISMATCHED + "]", "GOAL_RECEIVED"),
    reply_event(3, std::string("REJECTED [") + STOPPED + "]", "GOAL_RECEIVED")}),
    join(SUCCEEDED_RECORDS, {received(other)}), {not_executed("OP-2", STOPPED)});
}

TEST(StationSimCore, ExecStartNotWritten_RejectedWithoutExecution)
{
  StationBench bench;
  bench.run();
  bench.fail_record_after(2);
  bench.goal(1, make_goal("OP-1"));
  bench.check(100);
  bench.goal(2, make_goal("OP-1"));
  bench.check(5000);
  const std::string refused = std::string("REJECTED [") + STOPPED + "]";
  expect_all(
    bench, {STOP_ERROR, reply_event(1, refused, "BIND"), reply_event(2, refused, "BIND")},
    {received(make_goal("OP-1")), "BIND"});
}

TEST(StationSimCore, FirstTransferCallNotWritten_FailedWithoutCall)
{
  StationBench bench;
  bench.run();
  bench.goal(1, make_goal("OP-1"));
  bench.goal(2, make_goal("OP-1"));
  bench.fail_record_after(0);
  bench.check(100);
  bench.check(5000);
  const std::string failed = std::string("FAILED [") + NOT_REQUESTED + "]";
  expect_all(
    bench,
    {STOP_ERROR, reply_event(1, failed, "GOAL_RECEIVED"), reply_event(2, failed, "GOAL_RECEIVED")},
    join(EXECUTING, {received(make_goal("OP-1"))}));
}

TEST(StationSimCore, StoppedByOtherGoalBeforeRequest_FailedAtNextCheck)
{
  StationBench bench;
  bench.run();
  bench.goal(1, make_goal("OP-1"));
  bench.goal(2, make_goal("OP-1"));
  bench.fail_record_after(0);
  bench.goal(3, make_goal("OP-2"));
  bench.check(1);  // 还没到 100 毫秒，也要立刻给出结果
  EXPECT_EQ(bench.events.size(), 4U);
  bench.check(5000);
  const std::string failed = std::string("FAILED [") + NOT_REQUESTED + "]";
  expect_all(
    bench,
    {STOP_ERROR, reply_event(3, std::string("REJECTED [") + STOPPED + "]", "GOAL_RECEIVED"),
      reply_event(1, failed, "GOAL_RECEIVED"), reply_event(2, failed, "GOAL_RECEIVED")},
    join(EXECUTING, {received(make_goal("OP-1"))}), {not_executed("OP-2", STOPPED)});
}

TEST(StationSimCore, StoppedAfterRequest_InquiryContinues)
{
  // 三个失败位置，各自再走两种结局：重发得到 MOVED，或一直查不明到时限。
  for (const std::string position : {"TRANSFER_CALL", "TRANSFER_REPLY", "TRANSFER_ERROR"}) {
    for (const bool is_moved : {true, false}) {
      SCOPED_TRACE(position + (is_moved ? " MOVED" : " 到时限"));
      StationBench bench;
      bench.run();
      bench.goal(1, make_goal("OP-1"));
      if (position == "TRANSFER_ERROR") {
        bench.call_error = "发送出错";
        bench.fail_record_after(1);
      }
      bench.check(100);
      bench.call_error.reset();
      if (position != "TRANSFER_ERROR") {
        bench.fail_record_after(0);
      }
      if (position == "TRANSFER_REPLY") {
        bench.reply("OP-1", 1, 0, "没有结论");
      }
      bench.check(300);
      if (is_moved) {
        bench.reply("OP-1", 2, wcs::sim::TRANSFER_MOVED, "已移动");
      }
      bench.check(1100);
      bench.check(5000);
      const std::string result =
        is_moved ? "SUCCEEDED [已移动]" : std::string("FAULT [") + UNKNOWN + "]";
      expect_all(
        bench,
        {call_event(1), STOP_ERROR, call_event(2), reply_event(1, result, "TRANSFER_CALL")},
        REQUESTED);
    }
  }
}

TEST(StationSimCore, MovedReplyNotWritten_StillSucceeded)
{
  StationBench bench;
  bench.run_until_requested();
  bench.fail_record_after(0);
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  expect_all(
    bench,
    {call_event(1), STOP_ERROR, reply_event(1, "SUCCEEDED [已移动]", "TRANSFER_CALL")},
    REQUESTED);
}

TEST(StationSimCore, ResultNotWritten_ReplyAndTableUnchanged)
{
  StationBench bench;
  bench.run_until_requested();
  bench.fail_record_after(1);
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  bench.goal(2, make_goal("OP-1"));
  bench.check(5000);
  const std::string result = "SUCCEEDED [已移动]";
  expect_all(
    bench,
    {call_event(1), STOP_ERROR, reply_event(1, result, "TRANSFER_REPLY"),
      reply_event(2, result, "TRANSFER_REPLY")},
    join(REQUESTED, {transfer_reply(1, 1, "已移动")}));
}

TEST(StationSimCore, OldResultOrConflictNotWritten_ReplyUnchanged)
{
  StationBench old_result;
  old_result.run_until_succeeded();
  old_result.fail_record_after(1);
  old_result.goal(2, make_goal("OP-1"));
  old_result.check(5000);
  expect_all(
    old_result,
    join(SUCCEEDED_EVENTS, {STOP_ERROR, reply_event(2, "SUCCEEDED [已移动]", "GOAL_RECEIVED")}),
    join(SUCCEEDED_RECORDS, {received(make_goal("OP-1"))}));

  StationBench conflicting;
  conflicting.run_until_succeeded();
  conflicting.fail_record_after(1);
  conflicting.goal(2, make_changed_goal("OP-1"));
  conflicting.goal(3, make_goal("OP-1"));  // 原记录没有被改掉
  conflicting.check(5000);
  expect_all(
    conflicting,
    join(
      SUCCEEDED_EVENTS, {
    STOP_ERROR, reply_event(2, std::string("FAULT [") + CONFLICT_FAULT + "]", "GOAL_RECEIVED"),
    reply_event(3, "SUCCEEDED [已移动]", "GOAL_RECEIVED")}),
    join(SUCCEEDED_RECORDS, {received(make_changed_goal("OP-1"))}),
    {not_executed("OP-1", CONFLICT_FAULT)});
}

TEST(StationSimCore, LateReplyNotWritten_FaultUnchangedAndNotResent)
{
  StationBench bench;
  bench.run_until_requested();
  bench.check(1100);
  bench.fail_record_after(0);
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  bench.check(5000);
  bench.goal(2, make_goal("OP-1"));
  const std::string fault = std::string("FAULT [") + UNKNOWN + "]";
  expect_all(
    bench,
    {call_event(1), reply_event(1, fault, "RESULT"), STOP_ERROR, reply_event(2, fault, "RESULT")},
    join(REQUESTED, {result_record("RESULT", "OP-1", "FAULT", UNKNOWN)}));
}

TEST(StationSimCore, StartFails_ReasonReturnedAndBeginRefused)
{
  const std::string log_reason = "核对日志开头的记录写出或刷新失败";
  for (const std::string position : {"open", "write", "fsync"}) {
    SCOPED_TRACE(position);
    StationBench bench;
    const std::string path = bench.directory + "/" + MAIN;
    if (position == "open") {
      std::ofstream(path) << "旧主文件\n";
    } else {
      bench.system.fail_at(position, MAIN, 1, EIO);
    }
    EXPECT_EQ(
      bench.core->start(),
      std::optional<std::string>(
        position == "open" ? "不能新建 " + path + ": File exists" : log_reason));
    EXPECT_THROW(bench.core->begin(bench, TIMING), std::logic_error);
    std::string error = LOG_ERROR;
    if (position == "fsync") {
      error.replace(error.find("write"), 5, "fsync");
    }
    EXPECT_EQ(bench.events, position == "open" ? Lines{} : Lines{error});
    EXPECT_TRUE(bench.infos.empty());
  }
}

TEST(StationSimCore, WrongStage_ThrowsWithoutAnyAction)
{
  StationBench bench;
  const auto expect_running_calls_throw = [&bench]() {
      EXPECT_THROW(bench.goal(1, make_goal("OP-1")), std::logic_error);
      EXPECT_THROW(bench.check(0), std::logic_error);
      EXPECT_THROW(bench.reply("OP-1", 1, 1, ""), std::logic_error);
      EXPECT_THROW(bench.core->query("OP-1"), std::logic_error);
      EXPECT_THROW(bench.core->finish(), std::logic_error);
    };
  expect_running_calls_throw();
  EXPECT_THROW(bench.core->begin(bench, TIMING), std::logic_error);
  EXPECT_TRUE(bench.system.calls().empty());

  ASSERT_EQ(bench.core->start(), std::nullopt);
  expect_running_calls_throw();
  EXPECT_THROW(bench.core->start(), std::logic_error);

  bench.core->begin(bench, TIMING);
  EXPECT_THROW(bench.core->start(), std::logic_error);
  EXPECT_THROW(bench.core->begin(bench, TIMING), std::logic_error);
  expect_all(bench, {}, {});

  EXPECT_TRUE(bench.core->finish());
  expect_running_calls_throw();
  EXPECT_THROW(bench.core->start(), std::logic_error);
  EXPECT_THROW(bench.core->begin(bench, TIMING), std::logic_error);
  expect_all(bench, {}, {"END \"total\":2"});
}

TEST(StationSimCore, Query_AnsweredFromOperationTable)
{
  using Status = wcs::sim::StationQueryStatus;
  StationBench bench;
  bench.run();
  expect_query(bench, "OP-1", Status::NOT_FOUND, ABSENT, "尚未收到");
  bench.goal(9, make_goal("OP-1", "ABC"));
  expect_query(bench, "OP-1", Status::NOT_FOUND, ABSENT, "尚未收到");
  bench.goal(1, make_goal("OP-1"));
  expect_query(bench, "OP-1", Status::RUNNING, "正在执行");
  bench.check(100);
  expect_query(bench, "OP-1", Status::RUNNING, "正在执行");
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  expect_query(bench, "OP-1", Status::SUCCEEDED, "已成功: 已移动");

  StationGoal invalid = make_goal("OP-2");
  invalid.op_type = 0;
  bench.goal(2, invalid, 200);
  expect_query(bench, "OP-2", Status::FAILED, "已拒绝，未执行: 操作类型不合法，本次未执行");

  bench.goal(3, make_goal("OP-3"), 1000);
  bench.check(1100);
  bench.reply("OP-3", 1, wcs::sim::TRANSFER_NOT_MOVED, "货物实际在 STATION_B");
  expect_query(bench, "OP-3", Status::FAILED, "已失败: 货物实际在 STATION_B");

  bench.goal(4, make_goal("OP-4"), 2000);
  bench.check(2100);
  bench.check(3100);
  expect_query(bench, "OP-4", Status::FAULT, std::string("结果为 FAULT: ") + UNKNOWN);
  expect_query(bench, "OP-9", Status::NOT_FOUND, ABSENT);
}

TEST(StationSimCore, QueryAfterStoppedBeforeBind_FirstValidRunIdShown)
{
  using Status = wcs::sim::StationQueryStatus;
  StationBench bench;
  bench.run();
  bench.fail_record_after(0);
  bench.goal(1, make_goal("OP-1"));
  bench.goal(2, make_goal("OP-2", OTHER_RUN));
  expect_query(bench, "OP-1", Status::FAILED, std::string("已拒绝，未执行: ") + STOPPED);
  expect_query(bench, "OP-2", Status::NOT_FOUND, ABSENT);
}

TEST(StationSimCore, FinishWhileExecuting_CommittedWithoutResult)
{
  StationBench bench;
  bench.run_until_requested();
  EXPECT_TRUE(bench.core->finish());
  EXPECT_TRUE(std::filesystem::exists(bench.directory + "/" + COMMITTED));
  expect_all(bench, {call_event(1)}, join(REQUESTED, {"END \"total\":6"}));
}

TEST(StationSimCore, FinishAfterStopped_NotCommittedNothingDone)
{
  StationBench bench;
  bench.run_until_requested();
  bench.fail_record_after(0);
  bench.reply("OP-1", 1, wcs::sim::TRANSFER_MOVED, "已移动");
  const Lines calls = bench.system.calls();
  EXPECT_FALSE(bench.core->finish());
  EXPECT_EQ(bench.system.calls(), calls);
  EXPECT_FALSE(std::filesystem::exists(bench.directory + "/" + COMMITTED));
  expect_all(
    bench,
    {call_event(1), STOP_ERROR, reply_event(1, "SUCCEEDED [已移动]", "TRANSFER_CALL")},
    REQUESTED);
}

TEST(StationSimCore, FinishFlushFails_OriginalMessageOnly)
{
  StationBench bench;
  bench.run_until_succeeded();
  bench.system.fail_at("fsync", MAIN, 2, EIO);  // 第 1 次在 start 中
  EXPECT_FALSE(bench.core->finish());
  EXPECT_FALSE(std::filesystem::exists(bench.directory + "/" + COMMITTED));
  std::string error = LOG_ERROR;
  error.replace(error.find("write"), 5, "fsync");
  expect_all(bench, join(SUCCEEDED_EVENTS, {error}), SUCCEEDED_RECORDS);
}

TEST(StationSimCore, FinishMarkerCloseFails_StillCommitted)
{
  StationBench bench;
  bench.run();
  bench.system.fail_at("close", COMMITTED, 1, EIO);
  testing::internal::CaptureStderr();
  EXPECT_TRUE(bench.core->finish());
  testing::internal::GetCapturedStderr();  // 内容由 test_check_log 核对
  EXPECT_TRUE(std::filesystem::exists(bench.directory + "/" + COMMITTED));
  expect_all(
    bench,
    {"ERROR station_sim.STATION_A 核对日志已提交，关闭提交标记出错: Input/output error"},
    {"END \"total\":2"});
}

TEST(StationSimCore, ReplyOfNeverSentCall_RecordedThenThrows)
{
  StationBench bench;
  bench.run_until_requested();
  EXPECT_THROW(
    bench.reply("OP-1", 2, wcs::sim::TRANSFER_MOVED, "已移动"), std::logic_error);
  expect_all(bench, {call_event(1)}, join(REQUESTED, {transfer_reply(2, 1, "已移动")}));
}
