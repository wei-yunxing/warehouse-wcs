// station_sim 核对日志写入器的测试（07 第 1 节“写入器的 L1”和“结束步骤的故障矩阵”）。
// 文件内容、系统调用顺序和原因文字都精确比对；预期的行直接写成文字，不调用编码函数生成。

#include <fcntl.h>
#include <gtest/gtest.h>
#include <stdlib.h>

#include <algorithm>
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
#include "wcs_sim/check_log.hpp"
#include "wcs_sim/system_calls.hpp"

using wcs::sim::CheckLog;

namespace
{

const char NAME[] = "station_sim.STATION_A";
const char MAIN[] = "station_sim.STATION_A.jsonl";
const char COMMITTED[] = "station_sim.STATION_A.committed";
const char ERRORS[] = "station_sim.STATION_A.errors.jsonl";
const char RUN_ID[] = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char RUN_ID_JSON[] = "\"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b\"";

// 正常流程写出的三行。替身的时钟从 1000 起，每条记录读一次。
const char START_LINE[] =
  R"({"seq":1,"mono_ns":1000,"run_id":null,"kind":"START","replaced":[],)"
  R"("process":"station_sim","station_id":"STATION_A"})" "\n";
const char BIND_LINE[] =
  R"({"seq":2,"mono_ns":1001,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
  R"("kind":"BIND","replaced":[]})" "\n";
const char RECORD_LINE[] =
  R"({"seq":3,"mono_ns":1002,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
  R"("kind":"TRANSFER_ERROR","replaced":[],"op_id":"OP-1","call_no":1,"detail":"超时"})" "\n";

// 在上面三行之后正常结束时写出的一行。
const char END_LINE[] =
  R"({"seq":4,"mono_ns":1003,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
  R"("kind":"END","replaced":[],"total":4})" "\n";

// 正常流程的各步，按执行顺序排列。结束不在 ALL_STEPS 中，由需要它的测试另外调用。
enum class Step { START, START_FLUSH, BIND, RECORD, RECORD_FLUSH, FINISH };
const std::vector<Step> ALL_STEPS = {
  Step::START, Step::START_FLUSH, Step::BIND, Step::RECORD, Step::RECORD_FLUSH};

bool run_step(CheckLog & log, Step step)
{
  switch (step) {
    case Step::START:
      return log.write("START", {{"process", "station_sim"}, {"station_id", "STATION_A"}});
    case Step::BIND:
      return log.bind(RUN_ID);
    case Step::RECORD:
      return log.write(
        "TRANSFER_ERROR", {{"op_id", "OP-1"}, {"call_no", 1}, {"detail", "超时"}});
    case Step::START_FLUSH:
    case Step::RECORD_FLUSH:
      return log.flush();
    case Step::FINISH:
      return log.finish();
  }
  throw std::logic_error("没有处理的步骤");
}

// 一次测试的环境：自己的临时目录、替身和写入器。
struct LogBench
{
  LogBench()
  {
    std::string pattern = std::string(WCS_TEST_TMP_DIR) + "/check_log_XXXXXX";
    if (::mkdtemp(pattern.data()) == nullptr) {
      throw std::runtime_error("不能新建测试用的临时目录");
    }
    directory = pattern;
    log.emplace(
      directory, NAME, system,
      [this](const std::string & message) {reported.push_back(message);});
  }
  ~LogBench()
  {
    log.reset();
    std::filesystem::remove_all(directory);
  }
  LogBench(const LogBench &) = delete;
  LogBench & operator=(const LogBench &) = delete;

  std::string path(const std::string & file) const {return directory + "/" + file;}
  bool has_file(const std::string & file) const
  {
    return std::filesystem::exists(std::filesystem::symlink_status(path(file)));
  }
  std::string read(const std::string & file) const
  {
    std::ifstream stream(path(file), std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
  }
  void create(const std::string & file, const std::string & content) const
  {
    std::ofstream(path(file), std::ios::binary) << content;
  }
  unsigned int permissions(const std::string & file) const
  {
    return static_cast<unsigned int>(std::filesystem::status(path(file)).permissions());
  }
  std::ptrdiff_t count_calls(const std::string & call) const
  {
    return std::count(system.calls().begin(), system.calls().end(), call);
  }
  // 从 open 到最后一步，每一步都应成功。
  void run_all_steps()
  {
    ASSERT_EQ(log->open(), std::nullopt);
    for (const Step step : ALL_STEPS) {
      ASSERT_TRUE(run_step(*log, step));
    }
  }

  std::string directory;
  FaultySystemCalls system;
  std::vector<std::string> reported;
  std::optional<CheckLog> log;
};

std::string call_of(const std::string & call, const std::string & file)
{
  return call + " " + file;
}

std::string open_main()
{
  return FaultySystemCalls::describe_open(
    MAIN, O_WRONLY | O_APPEND | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
}

std::string open_errors()
{
  return FaultySystemCalls::describe_open(
    ERRORS, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
}

std::string open_committed()
{
  return FaultySystemCalls::describe_open(
    COMMITTED, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
}

std::vector<std::string> last_calls(const LogBench & bench, std::size_t count)
{
  const std::vector<std::string> & calls = bench.system.calls();
  const std::size_t skipped = calls.size() - std::min(count, calls.size());
  return {calls.begin() + static_cast<std::ptrdiff_t>(skipped), calls.end()};
}

// 错误文件中的一行。run_id 和 failed_seq 传 JSON 文字，才能写 null。
std::string failure_line(
  int mono_ns, const std::string & run_id, const std::string & cause,
  const std::string & failed_seq)
{
  return "{\"mono_ns\":" + std::to_string(mono_ns) + ",\"run_id\":" + run_id +
         ",\"kind\":\"LOG_FAILURE\"," + cause + ",\"failed_seq\":" + failed_seq +
         ",\"verify_list\":null}\n";
}

const char WRITE_EIO[] = R"("call":"write","errno":5,"error":"Input/output error")";
const char FSYNC_EIO[] = R"("call":"fsync","errno":5,"error":"Input/output error")";
const char WRITE_EIO_MESSAGE[] =
  "station_sim.STATION_A 核对日志停写: write 失败: Input/output error";
const char FSYNC_EIO_MESSAGE[] =
  "station_sim.STATION_A 核对日志停写: fsync 失败: Input/output error";

// 走到 failing_step 时第一次失败，核对停写留下的全部痕迹，以及之后不再有任何动作。
// foreign_marker 有值时，在 open 之后由别人建立内容为它的提交标记，停写后应原样不变。
void check_stop(
  LogBench & bench, Step failing_step, const std::string & main_content,
  const std::string & error_line, const std::string & message,
  const std::optional<std::string> & foreign_marker = std::nullopt)
{
  testing::internal::CaptureStderr();
  EXPECT_EQ(bench.log->open(), std::nullopt);
  if (foreign_marker.has_value()) {
    bench.create(COMMITTED, foreign_marker.value());
  }
  for (const Step step : ALL_STEPS) {
    EXPECT_FALSE(bench.log->is_stopped());
    if (step == failing_step) {
      break;
    }
    EXPECT_TRUE(run_step(*bench.log, step));
  }
  EXPECT_FALSE(bench.log->is_stopped());
  EXPECT_FALSE(run_step(*bench.log, failing_step));
  EXPECT_TRUE(bench.log->is_stopped());

  const std::vector<std::string> calls = bench.system.calls();
  EXPECT_EQ(bench.count_calls(call_of("close", MAIN)), 1);
  EXPECT_EQ(
    last_calls(bench, 4),
    (std::vector<std::string>{
      open_errors(), call_of("write", ERRORS), call_of("fsync", ERRORS),
      call_of("close", ERRORS)}));

  // 停写之后的调用都直接返回 false。
  EXPECT_FALSE(run_step(*bench.log, Step::RECORD));
  EXPECT_FALSE(bench.log->flush());
  EXPECT_FALSE(bench.log->finish());
  if (failing_step < Step::BIND) {
    EXPECT_FALSE(bench.log->bind(RUN_ID));
  }
  bench.log.reset();
  EXPECT_EQ(bench.system.calls(), calls);
  EXPECT_EQ(bench.read(MAIN), main_content);
  EXPECT_EQ(bench.read(ERRORS), error_line);
  EXPECT_EQ(bench.permissions(ERRORS), 0600u);
  if (foreign_marker.has_value()) {
    EXPECT_EQ(bench.read(COMMITTED), foreign_marker.value());
  } else {
    EXPECT_FALSE(bench.has_file(COMMITTED));
  }
  EXPECT_EQ(bench.reported, std::vector<std::string>{message});
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "");
}

// 正常流程走完之后，在结束步骤中失败。end_part 是结束记录已经写进主文件的部分。
void check_finish_failure(
  LogBench & bench, const std::string & end_part, const std::string & error_line,
  const std::string & reason, const std::optional<std::string> & foreign_marker = std::nullopt)
{
  check_stop(
    bench, Step::FINISH, std::string(START_LINE) + BIND_LINE + RECORD_LINE + end_part,
    error_line, "station_sim.STATION_A 核对日志停写: " + reason, foreign_marker);
}

// 第一次刷新失败，接着错误文件也出错；bench 中已设好错误文件的失败。
void check_error_file_failure(
  LogBench & bench, const std::string & reason, const std::vector<std::string> & error_calls)
{
  bench.system.fail_at("fsync", MAIN, 1, EIO);
  testing::internal::CaptureStderr();
  EXPECT_EQ(bench.log->open(), std::nullopt);
  EXPECT_TRUE(run_step(*bench.log, Step::START));
  EXPECT_FALSE(bench.log->flush());
  EXPECT_FALSE(bench.log->flush());  // 第二次不重试，也不再报告
  EXPECT_EQ(
    testing::internal::GetCapturedStderr(),
    std::string(FSYNC_EIO_MESSAGE) + "；错误文件也写不进: " + reason + "\n");
  EXPECT_EQ(bench.reported, std::vector<std::string>{FSYNC_EIO_MESSAGE});
  EXPECT_EQ(last_calls(bench, error_calls.size()), error_calls);
}

// 打开失败：原因精确，没有写过任何内容，没有报告，主文件没有留着不关。
void check_open_refused(
  LogBench & bench, const std::string & reason, const std::vector<std::string> & calls)
{
  EXPECT_EQ(bench.log->open(), std::optional<std::string>(reason));
  EXPECT_THROW(bench.log->flush(), std::logic_error);  // 仍算没有打开
  // 销毁之前就核对：主文件要在 open 失败时当场关闭，不能等到析构。
  EXPECT_EQ(bench.system.calls(), calls);
  bench.log.reset();
  EXPECT_EQ(bench.system.calls(), calls);
  EXPECT_TRUE(bench.reported.empty());
}

std::string same_name_reason(const LogBench & bench, const std::string & file)
{
  return "同名文件已存在，或不能确认它不存在: " + bench.path(file);
}

const std::vector<std::string> COMMITTED_REFUSED_CALLS = {
  open_main(), call_of("lstat", COMMITTED), call_of("close", MAIN)};
const std::vector<std::string> ERRORS_REFUSED_CALLS = {
  open_main(), call_of("lstat", COMMITTED), call_of("lstat", ERRORS), call_of("close", MAIN)};

std::int64_t mono_ns_of(const std::string & line)
{
  const std::string key = "\"mono_ns\":";
  return std::stoll(line.substr(line.find(key) + key.size()));
}

// 不经过被测的换算：libstdc++ 的 steady_clock 在 Linux 上也读 CLOCK_MONOTONIC。
std::int64_t read_reference_clock_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

TEST(CheckLog, NormalFlow_ExactContentAndCalls)
{
  LogBench bench;
  bench.run_all_steps();
  EXPECT_FALSE(bench.log->is_stopped());
  EXPECT_EQ(bench.count_calls(call_of("close", MAIN)), 0);
  bench.log.reset();

  EXPECT_EQ(
    bench.system.calls(),
    (std::vector<std::string>{
    open_main(), call_of("lstat", COMMITTED), call_of("lstat", ERRORS),
    "read_monotonic_ns", call_of("write", MAIN), call_of("fsync", MAIN),
    "read_monotonic_ns", call_of("write", MAIN),
    "read_monotonic_ns", call_of("write", MAIN), call_of("fsync", MAIN),
    call_of("close", MAIN)}));
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + BIND_LINE + RECORD_LINE);
  EXPECT_FALSE(bench.has_file(COMMITTED));
  EXPECT_FALSE(bench.has_file(ERRORS));
  EXPECT_TRUE(bench.reported.empty());
}

TEST(CheckLog, WriteReturned_LineVisibleBeforeFlush)
{
  LogBench bench;
  ASSERT_EQ(bench.log->open(), std::nullopt);
  ASSERT_TRUE(run_step(*bench.log, Step::START));
  EXPECT_EQ(bench.read(MAIN), START_LINE);
  EXPECT_EQ(bench.count_calls(call_of("fsync", MAIN)), 0);
}

TEST(CheckLog, PosixSystemCalls_PermissionsAndClock)
{
  LogBench bench;
  wcs::sim::PosixSystemCalls system;
  CheckLog log(bench.directory, NAME, system, [](const std::string &) {});
  const std::int64_t before_ns = read_reference_clock_ns();
  ASSERT_EQ(log.open(), std::nullopt);
  ASSERT_TRUE(run_step(log, Step::START));
  ASSERT_TRUE(run_step(log, Step::BIND));
  ASSERT_TRUE(log.flush());
  const std::int64_t after_ns = read_reference_clock_ns();

  EXPECT_EQ(bench.permissions(MAIN), 0600u);
  const std::string content = bench.read(MAIN);
  const std::int64_t first_ns = mono_ns_of(content);
  const std::int64_t second_ns = mono_ns_of(content.substr(content.find('\n')));
  EXPECT_LE(before_ns, first_ns);
  EXPECT_LE(first_ns, second_ns);
  EXPECT_LE(second_ns, after_ns);

  // 刷新是否到了磁盘在测试中看不出来，用无效的描述符确认它真的调用了操作系统。
  const int result = system.fsync(-1);
  const int error_number = errno;
  EXPECT_EQ(result, -1);
  EXPECT_EQ(error_number, EBADF);
}

TEST(CheckLog, PartialWrites_OnlyRemainderWritten)
{
  const std::string expected = std::string(START_LINE) + BIND_LINE + RECORD_LINE;
  {
    SCOPED_TRACE("每次只写 1 个字节");
    LogBench bench;
    for (std::size_t nth = 1; nth <= expected.size(); ++nth) {
      bench.system.limit_write(MAIN, static_cast<int>(nth), 1);
    }
    bench.run_all_steps();
    EXPECT_EQ(bench.read(MAIN), expected);
    EXPECT_EQ(
      bench.count_calls(call_of("write", MAIN)), static_cast<std::ptrdiff_t>(expected.size()));
  }
  {
    SCOPED_TRACE("先写 10 个字节，再写剩下的");
    LogBench bench;
    bench.system.limit_write(MAIN, 1, 10);
    bench.run_all_steps();
    EXPECT_EQ(bench.read(MAIN), expected);
    EXPECT_EQ(bench.count_calls(call_of("write", MAIN)), 4);
  }
}

TEST(CheckLog, InterruptedWrites_SamePartRewritten)
{
  // 第 1 次：一个字节没写就被打断；第 2、3 次：写了 10 个字节后被打断。
  LogBench bench;
  bench.system.fail_at("write", MAIN, 1, EINTR);
  bench.system.limit_write(MAIN, 2, 10);
  bench.system.fail_at("write", MAIN, 3, EINTR);
  bench.run_all_steps();
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + BIND_LINE + RECORD_LINE);
  EXPECT_EQ(bench.count_calls(call_of("write", MAIN)), 6);
}

TEST(CheckLog, MainFileExists_NothingTouched)
{
  LogBench bench;
  bench.create(MAIN, "旧主文件");
  bench.create(COMMITTED, "旧标记");
  bench.create(ERRORS, "旧错误");
  check_open_refused(bench, "不能新建 " + bench.path(MAIN) + ": File exists", {open_main()});
  EXPECT_EQ(bench.read(MAIN), "旧主文件");
  EXPECT_EQ(bench.read(COMMITTED), "旧标记");
  EXPECT_EQ(bench.read(ERRORS), "旧错误");
}

TEST(CheckLog, MainFileNotCreatable_Refused)
{
  LogBench bench;
  bench.system.fail_at("open", MAIN, 1, EACCES);
  check_open_refused(
    bench, "不能新建 " + bench.path(MAIN) + ": Permission denied", {open_main()});
  EXPECT_TRUE(std::filesystem::is_empty(bench.directory));
}

TEST(CheckLog, CommittedExists_RefusedEvenIfCloseFails)
{
  for (const bool is_close_failing : {false, true}) {
    SCOPED_TRACE(is_close_failing);
    LogBench bench;
    bench.create(COMMITTED, "旧标记");
    if (is_close_failing) {
      bench.system.fail_at("close", MAIN, 1, EIO);
    }
    check_open_refused(bench, same_name_reason(bench, COMMITTED), COMMITTED_REFUSED_CALLS);
    EXPECT_EQ(bench.read(MAIN), "");
    EXPECT_EQ(bench.read(COMMITTED), "旧标记");
    EXPECT_FALSE(bench.has_file(ERRORS));
  }
}

TEST(CheckLog, ErrorFileExists_Refused)
{
  LogBench bench;
  bench.create(ERRORS, "旧错误");
  check_open_refused(bench, same_name_reason(bench, ERRORS), ERRORS_REFUSED_CALLS);
  EXPECT_EQ(bench.read(MAIN), "");
  EXPECT_EQ(bench.read(ERRORS), "旧错误");
  EXPECT_FALSE(bench.has_file(COMMITTED));
}

TEST(CheckLog, DanglingCommittedLink_Refused)
{
  LogBench bench;
  std::filesystem::create_symlink(bench.path("missing"), bench.path(COMMITTED));
  check_open_refused(bench, same_name_reason(bench, COMMITTED), COMMITTED_REFUSED_CALLS);
  EXPECT_EQ(bench.read(MAIN), "");
  EXPECT_FALSE(bench.has_file("missing"));
}

TEST(CheckLog, LstatFails_Refused)
{
  LogBench committed_bench;
  committed_bench.system.fail_at("lstat", COMMITTED, 1, EACCES);
  check_open_refused(
    committed_bench, same_name_reason(committed_bench, COMMITTED), COMMITTED_REFUSED_CALLS);
  LogBench errors_bench;
  errors_bench.system.fail_at("lstat", ERRORS, 1, EACCES);
  check_open_refused(
    errors_bench, same_name_reason(errors_bench, ERRORS), ERRORS_REFUSED_CALLS);
}

TEST(CheckLog, FirstRecordWriteFails_Stopped)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 1, EIO);
  check_stop(
    bench, Step::START, "", failure_line(1001, "null", WRITE_EIO, "1"), WRITE_EIO_MESSAGE);
}

TEST(CheckLog, FirstFlushFails_Stopped)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 1, EIO);
  check_stop(
    bench, Step::START_FLUSH, START_LINE, failure_line(1001, "null", FSYNC_EIO, "null"),
    FSYNC_EIO_MESSAGE);
}

TEST(CheckLog, BindWriteFails_FailureCarriesRunId)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 2, EIO);
  check_stop(
    bench, Step::BIND, START_LINE, failure_line(1002, RUN_ID_JSON, WRITE_EIO, "2"),
    WRITE_EIO_MESSAGE);
}

TEST(CheckLog, RecordWriteFails_StoppedEvenIfCloseFails)
{
  for (const bool is_close_failing : {false, true}) {
    SCOPED_TRACE(is_close_failing);
    LogBench bench;
    bench.system.fail_at("write", MAIN, 3, EIO);
    if (is_close_failing) {
      bench.system.fail_at("close", MAIN, 1, ENOSPC);
    }
    check_stop(
      bench, Step::RECORD, std::string(START_LINE) + BIND_LINE,
      failure_line(1003, RUN_ID_JSON, WRITE_EIO, "3"), WRITE_EIO_MESSAGE);
  }
}

TEST(CheckLog, RecordWriteReturnsZero_Stopped)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 3, 0);
  check_stop(
    bench, Step::RECORD, std::string(START_LINE) + BIND_LINE,
    failure_line(
      1003, RUN_ID_JSON, R"("call":"write","errno":0,"error":"write 返回 0")", "3"),
    "station_sim.STATION_A 核对日志停写: write 失败: write 返回 0");
}

TEST(CheckLog, RecordWriteFailsMidway_PartialLineLeft)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 3, 10);
  bench.system.fail_at("write", MAIN, 4, EIO);
  check_stop(
    bench, Step::RECORD, std::string(START_LINE) + BIND_LINE + "{\"seq\":3,\"",
    failure_line(1003, RUN_ID_JSON, WRITE_EIO, "3"), WRITE_EIO_MESSAGE);
}

TEST(CheckLog, RecordFlushInterrupted_Stopped)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 2, EINTR);
  check_stop(
    bench, Step::RECORD_FLUSH, std::string(START_LINE) + BIND_LINE + RECORD_LINE,
    failure_line(
      1003, RUN_ID_JSON, R"("call":"fsync","errno":4,"error":"Interrupted system call")",
      "null"),
    "station_sim.STATION_A 核对日志停写: fsync 失败: Interrupted system call");
}

TEST(CheckLog, ErrorFileNotOpened_ReportedToStderr)
{
  LogBench bench;
  bench.system.fail_at("open", ERRORS, 1, EACCES);
  check_error_file_failure(bench, "Permission denied", {"read_monotonic_ns", open_errors()});
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, ErrorFileWriteFails_FirstErrorReported)
{
  const std::vector<std::string> error_calls = {
    open_errors(), call_of("write", ERRORS), call_of("close", ERRORS)};
  for (const bool is_close_failing : {false, true}) {
    SCOPED_TRACE(is_close_failing);
    LogBench bench;
    bench.system.fail_at("write", ERRORS, 1, ENOSPC);
    if (is_close_failing) {
      bench.system.fail_at("close", ERRORS, 1, EIO);
    }
    check_error_file_failure(bench, "No space left on device", error_calls);
  }
  LogBench bench;
  bench.system.limit_write(ERRORS, 1, 0);
  check_error_file_failure(bench, "write 返回 0", error_calls);
}

TEST(CheckLog, ErrorFileFlushOrCloseFails_ReportedToStderr)
{
  const std::vector<std::string> error_calls = {
    open_errors(), call_of("write", ERRORS), call_of("fsync", ERRORS),
    call_of("close", ERRORS)};
  for (const std::string call : {"fsync", "close"}) {
    SCOPED_TRACE(call);
    LogBench bench;
    bench.system.fail_at(call, ERRORS, 1, ENOSPC);
    check_error_file_failure(bench, "No space left on device", error_calls);
  }
}

TEST(CheckLog, ErrorFilePartialAndInterruptedWrites_CompleteLine)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 1, EIO);
  bench.system.fail_at("write", ERRORS, 1, EINTR);
  bench.system.limit_write(ERRORS, 2, 10);
  bench.system.fail_at("write", ERRORS, 3, EINTR);
  testing::internal::CaptureStderr();
  ASSERT_EQ(bench.log->open(), std::nullopt);
  EXPECT_TRUE(run_step(*bench.log, Step::START));
  EXPECT_FALSE(bench.log->flush());
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "");
  EXPECT_EQ(bench.read(ERRORS), failure_line(1001, "null", FSYNC_EIO, "null"));
  EXPECT_EQ(bench.count_calls(call_of("write", ERRORS)), 4);
}

TEST(CheckLog, WrongCallOrder_Throws)
{
  LogBench bench;
  EXPECT_THROW(bench.log->write("START", {}), std::logic_error);
  EXPECT_THROW(bench.log->bind(RUN_ID), std::logic_error);
  EXPECT_THROW(bench.log->flush(), std::logic_error);
  EXPECT_TRUE(bench.system.calls().empty());

  bench.run_all_steps();
  EXPECT_THROW(bench.log->open(), std::logic_error);
  EXPECT_THROW(bench.log->bind(RUN_ID), std::logic_error);
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + BIND_LINE + RECORD_LINE);
}

TEST(CheckLog, Finish_ExactContentCallsAndMarker)
{
  LogBench bench;
  bench.run_all_steps();
  const std::size_t calls_before = bench.system.calls().size();
  EXPECT_TRUE(bench.log->finish());
  EXPECT_FALSE(bench.log->is_stopped());
  bench.log.reset();  // 析构不再有任何调用，所以放在比对调用之前

  EXPECT_EQ(
    last_calls(bench, bench.system.calls().size() - calls_before),
    (std::vector<std::string>{
    call_of("fsync", MAIN), "read_monotonic_ns", call_of("write", MAIN),
    call_of("fsync", MAIN), call_of("close", MAIN),
    open_committed(), call_of("close", COMMITTED)}));
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + BIND_LINE + RECORD_LINE + END_LINE);
  EXPECT_TRUE(bench.has_file(COMMITTED));
  EXPECT_EQ(bench.read(COMMITTED), "");
  EXPECT_EQ(bench.permissions(COMMITTED), 0600u);
  EXPECT_FALSE(bench.has_file(ERRORS));
  EXPECT_TRUE(bench.reported.empty());
}

TEST(CheckLog, FinishWithoutBind_RunIdNull)
{
  LogBench bench;
  ASSERT_EQ(bench.log->open(), std::nullopt);
  ASSERT_TRUE(run_step(*bench.log, Step::START));
  EXPECT_TRUE(bench.log->finish());
  EXPECT_EQ(
    bench.read(MAIN),
    std::string(START_LINE) +
    R"({"seq":2,"mono_ns":1001,"run_id":null,"kind":"END","replaced":[],"total":2})" "\n");
  EXPECT_TRUE(bench.has_file(COMMITTED));
}

TEST(CheckLog, FlushBeforeEndFails_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 3, EIO);
  check_finish_failure(
    bench, "", failure_line(1003, RUN_ID_JSON, FSYNC_EIO, "null"),
    "fsync 失败: Input/output error");
}

TEST(CheckLog, EndWriteFails_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 4, EIO);
  check_finish_failure(
    bench, "", failure_line(1004, RUN_ID_JSON, WRITE_EIO, "4"),
    "write 失败: Input/output error");
}

TEST(CheckLog, EndWriteReturnsZero_NotCommitted)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 4, 0);
  check_finish_failure(
    bench, "",
    failure_line(
      1004, RUN_ID_JSON, R"("call":"write","errno":0,"error":"write 返回 0")", "4"),
    "write 失败: write 返回 0");
}

TEST(CheckLog, EndWriteFailsMidway_PartialLineLeft)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 4, 10);
  bench.system.fail_at("write", MAIN, 5, EIO);
  check_finish_failure(
    bench, "{\"seq\":4,\"", failure_line(1004, RUN_ID_JSON, WRITE_EIO, "4"),
    "write 失败: Input/output error");
}

TEST(CheckLog, FlushAfterEndFails_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 4, EIO);
  check_finish_failure(
    bench, END_LINE, failure_line(1004, RUN_ID_JSON, FSYNC_EIO, "null"),
    "fsync 失败: Input/output error");
}

TEST(CheckLog, MainFileCloseFails_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("close", MAIN, 1, EIO);
  check_finish_failure(
    bench, END_LINE,
    failure_line(
      1004, RUN_ID_JSON, R"("call":"close","errno":5,"error":"Input/output error")", "null"),
    "close 失败: Input/output error");
}

TEST(CheckLog, MarkerNotCreatable_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("open", COMMITTED, 1, EACCES);
  check_finish_failure(
    bench, END_LINE,
    failure_line(
      1004, RUN_ID_JSON, R"("call":"commit","errno":13,"error":"Permission denied")", "null"),
    "commit 失败: Permission denied");
}

TEST(CheckLog, MarkerCreatedByOthers_NotCommitted)
{
  LogBench bench;
  check_finish_failure(
    bench, END_LINE,
    failure_line(
      1004, RUN_ID_JSON, R"("call":"commit","errno":17,"error":"File exists")", "null"),
    "commit 失败: File exists", "别人的标记");
}

TEST(CheckLog, MarkerCloseFails_StillCommitted)
{
  LogBench bench;
  bench.system.fail_at("close", COMMITTED, 1, EIO);
  bench.run_all_steps();
  testing::internal::CaptureStderr();
  EXPECT_TRUE(bench.log->finish());
  EXPECT_FALSE(bench.log->is_stopped());
  bench.log.reset();

  const std::string message =
    "station_sim.STATION_A 核对日志已提交，关闭提交标记出错: Input/output error";
  EXPECT_EQ(testing::internal::GetCapturedStderr(), message + "\n");
  EXPECT_EQ(bench.reported, std::vector<std::string>{message});
  EXPECT_EQ(bench.count_calls(call_of("close", COMMITTED)), 1);
  EXPECT_TRUE(bench.has_file(COMMITTED));
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, EndPartialAndInterruptedWrites_Committed)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 4, EINTR);
  bench.system.limit_write(MAIN, 5, 10);
  bench.system.fail_at("write", MAIN, 6, EINTR);
  bench.run_all_steps();
  EXPECT_TRUE(bench.log->finish());
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + BIND_LINE + RECORD_LINE + END_LINE);
  EXPECT_EQ(bench.count_calls(call_of("write", MAIN)), 7);
  EXPECT_TRUE(bench.has_file(COMMITTED));
}

TEST(CheckLog, MarkerAndErrorFileNotCreatable_ReportedToStderr)
{
  LogBench bench;
  bench.system.fail_at("open", COMMITTED, 1, EACCES);
  bench.system.fail_at("open", ERRORS, 1, ENOSPC);
  bench.run_all_steps();
  testing::internal::CaptureStderr();
  EXPECT_FALSE(bench.log->finish());
  const std::string message =
    "station_sim.STATION_A 核对日志停写: commit 失败: Permission denied";
  EXPECT_EQ(
    testing::internal::GetCapturedStderr(),
    message + "；错误文件也写不进: No space left on device\n");
  EXPECT_EQ(bench.reported, std::vector<std::string>{message});
  EXPECT_FALSE(bench.has_file(COMMITTED));
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, FinishBeforeOpen_Throws)
{
  LogBench bench;
  EXPECT_THROW(bench.log->finish(), std::logic_error);
  EXPECT_TRUE(bench.system.calls().empty());
}

TEST(CheckLog, AnyCallAfterCommit_Throws)
{
  LogBench bench;
  ASSERT_EQ(bench.log->open(), std::nullopt);
  ASSERT_TRUE(run_step(*bench.log, Step::START));
  ASSERT_TRUE(bench.log->finish());
  const std::vector<std::string> calls = bench.system.calls();
  EXPECT_THROW(bench.log->open(), std::logic_error);
  EXPECT_THROW(run_step(*bench.log, Step::RECORD), std::logic_error);
  EXPECT_THROW(bench.log->bind(RUN_ID), std::logic_error);  // 没有绑定过，抛出只因为已提交
  EXPECT_THROW(bench.log->flush(), std::logic_error);
  EXPECT_THROW(bench.log->finish(), std::logic_error);
  EXPECT_EQ(bench.system.calls(), calls);
}
