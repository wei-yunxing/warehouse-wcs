// wcs_server 核对日志写入器的测试（07 第 1 节“写入器的 L1”和“结束步骤的故障矩阵”）。
// 文件内容、系统调用次序和原因文字都精确比对；预期的行直接写成文字，不调用编码函数生成。

#include <fcntl.h>
#include <gtest/gtest.h>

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
#include "wcs_server/check_log.hpp"
#include "wcs_server/system_calls.hpp"

using wcs::server::CheckLog;

namespace
{

const char MAIN[] = "wcs_server.jsonl";
const char COMMITTED[] = "wcs_server.committed";
const char ERRORS[] = "wcs_server.errors.jsonl";
const char RUN_ID[] = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";

// 正常流程写出的两行。替身的时钟从 1000 起，每条记录读一次。
const char START_LINE[] =
  R"({"seq":1,"mono_ns":1000,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
  R"("kind":"START","replaced":[],"process":"wcs_server","station_id":null})" "\n";
const char RECORD_LINE[] =
  R"({"seq":2,"mono_ns":1001,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
  R"("kind":"GOAL_RESPONSE","replaced":[],"op_id":"OP-1","accepted":true})" "\n";

// 在上面两行之后正常结束时写出的一行。
const char END_LINE[] =
  R"({"seq":3,"mono_ns":1002,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
  R"("kind":"END","replaced":[],"total":3})" "\n";

// 正常流程的各步，按执行次序排列。结束不在其中，由需要它的测试另外调用。
enum class Step { START, START_FLUSH, RECORD, RECORD_FLUSH };
const std::vector<Step> ALL_STEPS = {
  Step::START, Step::START_FLUSH, Step::RECORD, Step::RECORD_FLUSH};

bool run_step(CheckLog & log, Step step)
{
  switch (step) {
    case Step::START:
      return log.write("START", {{"process", "wcs_server"}, {"station_id", nullptr}});
    case Step::RECORD:
      return log.write("GOAL_RESPONSE", {{"op_id", "OP-1"}, {"accepted", true}});
    case Step::START_FLUSH:
    case Step::RECORD_FLUSH:
      return log.flush();
  }
  throw std::logic_error("没有处理的步骤");
}

// 当前用例专用的目录，开始前清空，可以重复运行。
std::filesystem::path make_case_dir()
{
  const std::filesystem::path directory = std::filesystem::path(WCS_TEST_TMP_DIR) /
    "check_log" / ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  return directory;
}

// 一次测试的环境：目录、替身和写入器。同一个用例中先后使用几个时，每次重新清空目录。
struct LogBench
{
  LogBench()
  : directory(make_case_dir())
  {
    log.emplace(
      directory.string(), RUN_ID, system,
      [this](const std::string & message) {
        reported.push_back(message);
        // 记下报告时的情形，用来核对停写的次序。
        was_stopped_at_report = log->is_stopped();
        call_count_at_report = system.calls().size();
      });
  }
  LogBench(const LogBench &) = delete;
  LogBench & operator=(const LogBench &) = delete;

  std::string path(const std::string & file) const {return (directory / file).string();}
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

  std::filesystem::path directory;
  FaultySystemCalls system;
  std::vector<std::string> reported;
  bool was_stopped_at_report = false;
  std::size_t call_count_at_report = 0;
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

// 错误文件中的一行。failed_seq 传 JSON 文字，才能写 null。
std::string failure_line(
  int mono_ns, const std::string & cause, const std::string & failed_seq,
  const std::string & verify_list = "NOT_WRITTEN")
{
  return "{\"mono_ns\":" + std::to_string(mono_ns) +
         ",\"run_id\":\"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b\",\"kind\":\"LOG_FAILURE\"," + cause +
         ",\"failed_seq\":" + failed_seq + ",\"verify_list\":\"" + verify_list + "\"}\n";
}

const char WRITE_EIO[] = R"("call":"write","errno":5,"error":"Input/output error")";
const char WRITE_ZERO[] = R"("call":"write","errno":0,"error":"write 返回 0")";
const char FSYNC_EIO[] = R"("call":"fsync","errno":5,"error":"Input/output error")";
const char FSYNC_EINTR[] = R"("call":"fsync","errno":4,"error":"Interrupted system call")";
const char CLOSE_EIO[] = R"("call":"close","errno":5,"error":"Input/output error")";
const char COMMIT_EACCES[] = R"("call":"commit","errno":13,"error":"Permission denied")";
const char COMMIT_EEXIST[] = R"("call":"commit","errno":17,"error":"File exists")";
const char WRITE_EIO_MESSAGE[] = "wcs_server 核对日志停写: write 失败: Input/output error";
const char FSYNC_EIO_MESSAGE[] = "wcs_server 核对日志停写: fsync 失败: Input/output error";
const char COMMIT_EACCES_MESSAGE[] = "wcs_server 核对日志停写: commit 失败: Permission denied";

// 停写应当留下的全部痕迹，以及之后不再有任何动作。调用前须已经开始捕获标准错误。
// foreign_marker 有值时，提交标记是别人建立的，内容应原样不变；为空时不应有提交标记。
void check_stopped_traces(
  LogBench & bench, const std::string & main_content, const std::string & error_line,
  const std::string & message, const std::optional<std::string> & foreign_marker = std::nullopt)
{
  // 停写之后的调用都直接返回 false，没有任何系统调用；析构也不再关闭主文件。
  const std::vector<std::string> calls = bench.system.calls();
  EXPECT_FALSE(run_step(*bench.log, Step::RECORD));
  EXPECT_FALSE(bench.log->flush());
  EXPECT_FALSE(bench.log->finish());
  EXPECT_THROW(bench.log->open(), std::logic_error);
  bench.log.reset();
  EXPECT_EQ(bench.system.calls(), calls);
  EXPECT_EQ(bench.count_calls(call_of("close", MAIN)), 1);

  EXPECT_EQ(bench.read(MAIN), main_content);
  EXPECT_EQ(bench.read(ERRORS), error_line);
  EXPECT_EQ(bench.permissions(ERRORS), 0600u);
  if (foreign_marker.has_value()) {
    EXPECT_EQ(bench.read(COMMITTED), foreign_marker.value());
  } else {
    EXPECT_FALSE(bench.has_file(COMMITTED));
  }
  EXPECT_EQ(bench.reported, std::vector<std::string>{message});
  EXPECT_TRUE(bench.was_stopped_at_report);
  EXPECT_EQ(bench.call_count_at_report, calls.size());
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "");
}

// 走到 failing_step 时第一次失败：核对停写留下的全部痕迹，以及之后不再有任何动作。
void check_stop(
  LogBench & bench, Step failing_step, const std::string & main_content,
  const std::string & error_line, const std::string & message)
{
  testing::internal::CaptureStderr();
  EXPECT_EQ(bench.log->open(), std::nullopt);
  for (const Step step : ALL_STEPS) {
    if (step == failing_step) {
      break;
    }
    EXPECT_TRUE(run_step(*bench.log, step));
  }
  EXPECT_FALSE(bench.log->is_stopped());
  EXPECT_FALSE(run_step(*bench.log, failing_step));
  EXPECT_TRUE(bench.log->is_stopped());

  const bool is_write = failing_step == Step::START || failing_step == Step::RECORD;
  EXPECT_EQ(
    last_calls(bench, 7),
    (std::vector<std::string>{
      call_of(is_write ? "write" : "fsync", MAIN), call_of("close", MAIN),
      "read_monotonic_ns", open_errors(), call_of("write", ERRORS), call_of("fsync", ERRORS),
      call_of("close", ERRORS)}));

  check_stopped_traces(bench, main_content, error_line, message);
}

// 正常流程走完之后调用 finish，在其中某一步第一次失败。
// finish_calls 是 finish 中写错误记录之前的全部调用，用来确认次序，以及失败后没有再往下做。
void check_finish_failure(
  LogBench & bench, const std::vector<std::string> & finish_calls,
  const std::string & main_content, const std::string & error_line, const std::string & message,
  const std::optional<std::string> & foreign_marker = std::nullopt)
{
  testing::internal::CaptureStderr();
  bench.run_all_steps();
  if (foreign_marker.has_value()) {
    bench.create(COMMITTED, foreign_marker.value());
  }
  const std::size_t calls_before = bench.system.calls().size();
  EXPECT_FALSE(bench.log->finish());
  EXPECT_TRUE(bench.log->is_stopped());

  std::vector<std::string> expected_calls = finish_calls;
  expected_calls.insert(
    expected_calls.end(),
    {"read_monotonic_ns", open_errors(), call_of("write", ERRORS), call_of("fsync", ERRORS),
      call_of("close", ERRORS)});
  EXPECT_EQ(last_calls(bench, bench.system.calls().size() - calls_before), expected_calls);

  check_stopped_traces(bench, main_content, error_line, message, foreign_marker);
}

// 第一次刷新失败，接着错误文件也出错；错误文件怎样失败由调用方先在 bench 中设好。
void check_error_file_failure(
  LogBench & bench, const std::string & reason, const std::string & error_content,
  const std::vector<std::string> & error_calls)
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
  EXPECT_EQ(bench.read(ERRORS), error_content);
}

// 打开失败：原因精确，没有写过任何内容，没有报告，主文件当场关闭。
void check_open_refused(
  LogBench & bench, const std::string & reason, const std::vector<std::string> & calls)
{
  EXPECT_EQ(bench.log->open(), std::optional<std::string>(reason));
  EXPECT_THROW(bench.log->flush(), std::logic_error);  // 仍算没有打开
  EXPECT_FALSE(bench.log->is_stopped());
  // 销毁之前就核对，才能确认主文件不是等到析构时才关闭的。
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

  EXPECT_EQ(
    bench.system.calls(),
    (std::vector<std::string>{
    open_main(), call_of("lstat", COMMITTED), call_of("lstat", ERRORS),
    "read_monotonic_ns", call_of("write", MAIN), call_of("fsync", MAIN),
    "read_monotonic_ns", call_of("write", MAIN), call_of("fsync", MAIN)}));
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + RECORD_LINE);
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
  wcs::server::PosixSystemCalls system;
  CheckLog log(bench.directory.string(), RUN_ID, system, [](const std::string &) {});
  const std::int64_t before_ns = read_reference_clock_ns();
  ASSERT_EQ(log.open(), std::nullopt);
  ASSERT_TRUE(run_step(log, Step::START));
  ASSERT_TRUE(run_step(log, Step::RECORD));
  ASSERT_TRUE(log.flush());
  const std::int64_t after_ns = read_reference_clock_ns();

  EXPECT_EQ(bench.permissions(MAIN), 0600u);
  const std::string content = bench.read(MAIN);
  const std::int64_t first_ns = mono_ns_of(content);
  const std::int64_t second_ns = mono_ns_of(content.substr(content.find('\n')));
  EXPECT_LE(before_ns, first_ns);
  EXPECT_LE(first_ns, second_ns);
  EXPECT_LE(second_ns, after_ns);
}

TEST(CheckLog, PosixFsyncOnInvalidDescriptor_ReturnsEbadf)
{
  // 数据是否到了磁盘在测试中看不出来，用无效的描述符确认它真的调用了操作系统。
  wcs::server::PosixSystemCalls system;
  const int result = system.fsync(-1);
  const int error_number = errno;
  EXPECT_EQ(result, -1);
  EXPECT_EQ(error_number, EBADF);
}

TEST(CheckLog, OneByteWrites_CompleteContentOnce)
{
  const std::string expected = std::string(START_LINE) + RECORD_LINE;
  LogBench bench;
  for (std::size_t nth = 1; nth <= expected.size(); ++nth) {
    bench.system.limit_write(MAIN, static_cast<int>(nth), 1);
  }
  bench.run_all_steps();
  EXPECT_EQ(bench.read(MAIN), expected);
  EXPECT_EQ(
    bench.count_calls(call_of("write", MAIN)), static_cast<std::ptrdiff_t>(expected.size()));
}

TEST(CheckLog, PartialWrite_OnlyRemainderWritten)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 1, 10);
  bench.run_all_steps();
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + RECORD_LINE);
  EXPECT_EQ(bench.count_calls(call_of("write", MAIN)), 3);
}

TEST(CheckLog, InterruptedBeforeWriting_Rewritten)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 1, EINTR);
  bench.run_all_steps();
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + RECORD_LINE);
  EXPECT_EQ(bench.count_calls(call_of("write", MAIN)), 3);
}

TEST(CheckLog, InterruptedAfterPartialWrite_OnlyRemainderWritten)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 1, 10);
  bench.system.fail_at("write", MAIN, 2, EINTR);
  bench.run_all_steps();
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + RECORD_LINE);
  EXPECT_EQ(bench.count_calls(call_of("write", MAIN)), 4);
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

TEST(CheckLog, CommittedExists_Refused)
{
  LogBench bench;
  bench.create(COMMITTED, "旧标记");
  check_open_refused(bench, same_name_reason(bench, COMMITTED), COMMITTED_REFUSED_CALLS);
  EXPECT_EQ(bench.read(MAIN), "");
  EXPECT_EQ(bench.read(COMMITTED), "旧标记");
  EXPECT_FALSE(bench.has_file(ERRORS));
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
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, CommittedNotCheckable_Refused)
{
  LogBench bench;
  bench.system.fail_at("lstat", COMMITTED, 1, EACCES);
  check_open_refused(bench, same_name_reason(bench, COMMITTED), COMMITTED_REFUSED_CALLS);
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, ErrorFileNotCheckable_Refused)
{
  LogBench bench;
  bench.system.fail_at("lstat", ERRORS, 1, EACCES);
  check_open_refused(bench, same_name_reason(bench, ERRORS), ERRORS_REFUSED_CALLS);
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, FirstRecordWriteFails_Stopped)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 1, EIO);
  check_stop(
    bench, Step::START, "", failure_line(1001, WRITE_EIO, "1"), WRITE_EIO_MESSAGE);
}

TEST(CheckLog, FirstFlushFails_Stopped)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 1, EIO);
  check_stop(
    bench, Step::START_FLUSH, START_LINE, failure_line(1001, FSYNC_EIO, "null"),
    FSYNC_EIO_MESSAGE);
}

TEST(CheckLog, RecordWriteFails_Stopped)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 2, EIO);
  check_stop(
    bench, Step::RECORD, START_LINE, failure_line(1002, WRITE_EIO, "2"), WRITE_EIO_MESSAGE);
}

TEST(CheckLog, RecordWriteFailsMidway_PartialLineLeft)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 2, 10);
  bench.system.fail_at("write", MAIN, 3, EIO);
  check_stop(
    bench, Step::RECORD, std::string(START_LINE) + "{\"seq\":2,\"",
    failure_line(1002, WRITE_EIO, "2"), WRITE_EIO_MESSAGE);
}

TEST(CheckLog, RecordWriteReturnsZero_Stopped)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 2, 0);
  check_stop(
    bench, Step::RECORD, START_LINE, failure_line(1002, WRITE_ZERO, "2"),
    "wcs_server 核对日志停写: write 失败: write 返回 0");
}

TEST(CheckLog, FlushInterrupted_StoppedWithoutRetry)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 2, EINTR);
  check_stop(
    bench, Step::RECORD_FLUSH, std::string(START_LINE) + RECORD_LINE,
    failure_line(1002, FSYNC_EINTR, "null"),
    "wcs_server 核对日志停写: fsync 失败: Interrupted system call");
}

TEST(CheckLog, MainFileCloseFailsWhenStopping_Ignored)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 2, EIO);
  bench.system.fail_at("close", MAIN, 1, ENOSPC);
  check_stop(
    bench, Step::RECORD, START_LINE, failure_line(1002, WRITE_EIO, "2"), WRITE_EIO_MESSAGE);
}

TEST(CheckLog, WriteFailsAfterVerifyEnd_VerifyListWritten)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 2, EIO);
  ASSERT_EQ(bench.log->open(), std::nullopt);
  EXPECT_TRUE(bench.log->write("VERIFY_END", {{"items", 0}}));
  EXPECT_FALSE(run_step(*bench.log, Step::RECORD));
  EXPECT_EQ(bench.read(ERRORS), failure_line(1002, WRITE_EIO, "2", "WRITTEN"));
}

TEST(CheckLog, VerifyEndWriteFails_VerifyListNotWritten)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 1, 10);
  bench.system.fail_at("write", MAIN, 2, EIO);
  ASSERT_EQ(bench.log->open(), std::nullopt);
  EXPECT_FALSE(bench.log->write("VERIFY_END", {{"items", 0}}));
  EXPECT_EQ(bench.read(ERRORS), failure_line(1001, WRITE_EIO, "1", "NOT_WRITTEN"));
}

TEST(CheckLog, FlushFailsAfterVerifyEnd_VerifyListWritten)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 1, EIO);
  ASSERT_EQ(bench.log->open(), std::nullopt);
  EXPECT_TRUE(bench.log->write("VERIFY_END", {{"items", 0}}));
  EXPECT_FALSE(bench.log->flush());
  EXPECT_EQ(bench.read(ERRORS), failure_line(1001, FSYNC_EIO, "null", "WRITTEN"));
}

TEST(CheckLog, ErrorFileNotOpened_ReportedToStderr)
{
  LogBench bench;
  bench.system.fail_at("open", ERRORS, 1, EACCES);
  check_error_file_failure(
    bench, "Permission denied", "",
    {call_of("close", MAIN), "read_monotonic_ns", open_errors()});
  EXPECT_FALSE(bench.has_file(ERRORS));
}

// 写失败之后不再刷新，但仍要关闭。
const std::vector<std::string> ERROR_WRITE_FAILED_CALLS = {
  open_errors(), call_of("write", ERRORS), call_of("close", ERRORS)};
const std::vector<std::string> ERROR_ALL_CALLS = {
  open_errors(), call_of("write", ERRORS), call_of("fsync", ERRORS), call_of("close", ERRORS)};

TEST(CheckLog, ErrorFileWriteFails_ReportedToStderr)
{
  LogBench bench;
  bench.system.fail_at("write", ERRORS, 1, ENOSPC);
  check_error_file_failure(bench, "No space left on device", "", ERROR_WRITE_FAILED_CALLS);
}

TEST(CheckLog, ErrorFileWriteReturnsZero_ReportedToStderr)
{
  LogBench bench;
  bench.system.limit_write(ERRORS, 1, 0);
  check_error_file_failure(bench, "write 返回 0", "", ERROR_WRITE_FAILED_CALLS);
}

TEST(CheckLog, ErrorFileFlushFails_ReportedToStderr)
{
  LogBench bench;
  bench.system.fail_at("fsync", ERRORS, 1, ENOSPC);
  check_error_file_failure(
    bench, "No space left on device", failure_line(1001, FSYNC_EIO, "null"), ERROR_ALL_CALLS);
}

TEST(CheckLog, ErrorFileCloseFails_ReportedToStderr)
{
  LogBench bench;
  bench.system.fail_at("close", ERRORS, 1, ENOSPC);
  check_error_file_failure(
    bench, "No space left on device", failure_line(1001, FSYNC_EIO, "null"), ERROR_ALL_CALLS);
}

TEST(CheckLog, ErrorFileWriteAndCloseFail_FirstErrorReported)
{
  LogBench bench;
  bench.system.fail_at("write", ERRORS, 1, ENOSPC);
  bench.system.fail_at("close", ERRORS, 1, EACCES);
  check_error_file_failure(bench, "No space left on device", "", ERROR_WRITE_FAILED_CALLS);
}

TEST(CheckLog, ErrorFilePartialAndInterruptedWrites_OneCompleteLine)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 1, EIO);
  bench.system.fail_at("write", ERRORS, 1, EINTR);
  bench.system.limit_write(ERRORS, 2, 10);
  bench.system.fail_at("write", ERRORS, 3, EINTR);
  testing::internal::CaptureStderr();
  EXPECT_EQ(bench.log->open(), std::nullopt);
  EXPECT_TRUE(run_step(*bench.log, Step::START));
  EXPECT_FALSE(bench.log->flush());
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "");
  EXPECT_EQ(bench.read(ERRORS), failure_line(1001, FSYNC_EIO, "null"));
  EXPECT_EQ(bench.count_calls(call_of("write", ERRORS)), 4);
}

TEST(CheckLog, UsedBeforeOpen_Throws)
{
  LogBench bench;
  EXPECT_THROW(run_step(*bench.log, Step::START), std::logic_error);
  EXPECT_THROW(bench.log->flush(), std::logic_error);
  bench.log.reset();  // 没有打开过，析构也不关闭任何文件
  EXPECT_TRUE(bench.system.calls().empty());
}

TEST(CheckLog, OpenedTwice_Throws)
{
  LogBench bench;
  ASSERT_EQ(bench.log->open(), std::nullopt);
  const std::vector<std::string> calls = bench.system.calls();
  EXPECT_THROW(bench.log->open(), std::logic_error);
  EXPECT_EQ(bench.system.calls(), calls);
  EXPECT_TRUE(run_step(*bench.log, Step::START));  // 原来的主文件仍可写
}

TEST(CheckLog, DestroyedWhileOpen_ClosedOnceWithoutMarker)
{
  LogBench bench;
  bench.run_all_steps();
  std::vector<std::string> expected_calls = bench.system.calls();
  expected_calls.push_back(call_of("close", MAIN));
  bench.log.reset();
  EXPECT_EQ(bench.system.calls(), expected_calls);
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + RECORD_LINE);
  EXPECT_FALSE(bench.has_file(COMMITTED));
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, Finish_ExactContentCallsAndMarker)
{
  LogBench bench;
  testing::internal::CaptureStderr();
  bench.run_all_steps();
  const std::size_t calls_before = bench.system.calls().size();
  EXPECT_TRUE(bench.log->finish());
  EXPECT_FALSE(bench.log->is_stopped());

  EXPECT_EQ(
    last_calls(bench, bench.system.calls().size() - calls_before),
    (std::vector<std::string>{
    call_of("fsync", MAIN), "read_monotonic_ns", call_of("write", MAIN),
    call_of("fsync", MAIN), call_of("close", MAIN), open_committed(),
    call_of("close", COMMITTED)}));
  const std::vector<std::string> calls = bench.system.calls();
  bench.log.reset();  // 已提交之后析构没有任何调用
  EXPECT_EQ(bench.system.calls(), calls);

  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + RECORD_LINE + END_LINE);
  EXPECT_TRUE(bench.has_file(COMMITTED));
  EXPECT_EQ(bench.read(COMMITTED), "");
  EXPECT_EQ(bench.permissions(COMMITTED), 0600u);
  EXPECT_FALSE(bench.has_file(ERRORS));
  EXPECT_TRUE(bench.reported.empty());
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "");
}

TEST(CheckLog, FinishAfterStartOnly_TotalTwo)
{
  LogBench bench;
  ASSERT_EQ(bench.log->open(), std::nullopt);
  ASSERT_TRUE(run_step(*bench.log, Step::START));
  EXPECT_TRUE(bench.log->finish());
  EXPECT_EQ(
    bench.read(MAIN),
    std::string(START_LINE) +
    R"({"seq":2,"mono_ns":1001,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",)"
    R"("kind":"END","replaced":[],"total":2})" "\n");
  EXPECT_TRUE(bench.has_file(COMMITTED));
}

TEST(CheckLog, EndPartialAndInterruptedWrites_Committed)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 3, EINTR);
  bench.system.limit_write(MAIN, 4, 10);
  bench.system.fail_at("write", MAIN, 5, EINTR);
  bench.run_all_steps();
  EXPECT_TRUE(bench.log->finish());
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + RECORD_LINE + END_LINE);
  EXPECT_EQ(bench.count_calls(call_of("write", MAIN)), 6);
  EXPECT_TRUE(bench.has_file(COMMITTED));
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, MarkerCloseFails_StillCommitted)
{
  LogBench bench;
  bench.system.fail_at("close", COMMITTED, 1, EIO);
  bench.run_all_steps();
  testing::internal::CaptureStderr();
  EXPECT_TRUE(bench.log->finish());
  EXPECT_FALSE(bench.log->is_stopped());

  const std::string message = "wcs_server 核对日志已提交，关闭提交标记出错: Input/output error";
  EXPECT_EQ(testing::internal::GetCapturedStderr(), message + "\n");
  EXPECT_EQ(bench.reported, std::vector<std::string>{message});
  EXPECT_FALSE(bench.was_stopped_at_report);
  EXPECT_EQ(bench.call_count_at_report, bench.system.calls().size());
  EXPECT_EQ(bench.count_calls(call_of("close", COMMITTED)), 1);
  EXPECT_EQ(bench.read(MAIN), std::string(START_LINE) + RECORD_LINE + END_LINE);
  EXPECT_TRUE(bench.has_file(COMMITTED));
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, FlushBeforeEndFails_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 3, EIO);
  check_finish_failure(
    bench, {call_of("fsync", MAIN), call_of("close", MAIN)},
    std::string(START_LINE) + RECORD_LINE, failure_line(1002, FSYNC_EIO, "null"),
    FSYNC_EIO_MESSAGE);
}

TEST(CheckLog, EndWriteFails_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 3, EIO);
  check_finish_failure(
    bench,
    {call_of("fsync", MAIN), "read_monotonic_ns", call_of("write", MAIN), call_of("close", MAIN)},
    std::string(START_LINE) + RECORD_LINE, failure_line(1003, WRITE_EIO, "3"), WRITE_EIO_MESSAGE);
}

TEST(CheckLog, EndWriteFailsMidway_PartialLineLeft)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 3, 10);
  bench.system.fail_at("write", MAIN, 4, EIO);
  check_finish_failure(
    bench,
    {call_of("fsync", MAIN), "read_monotonic_ns", call_of("write", MAIN),
      call_of("write", MAIN), call_of("close", MAIN)},
    std::string(START_LINE) + RECORD_LINE + "{\"seq\":3,\"",
    failure_line(1003, WRITE_EIO, "3"), WRITE_EIO_MESSAGE);
}

TEST(CheckLog, EndWriteReturnsZero_NotCommitted)
{
  LogBench bench;
  bench.system.limit_write(MAIN, 3, 0);
  check_finish_failure(
    bench,
    {call_of("fsync", MAIN), "read_monotonic_ns", call_of("write", MAIN), call_of("close", MAIN)},
    std::string(START_LINE) + RECORD_LINE, failure_line(1003, WRITE_ZERO, "3"),
    "wcs_server 核对日志停写: write 失败: write 返回 0");
}

TEST(CheckLog, FlushAfterEndFails_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 4, EIO);
  check_finish_failure(
    bench,
    {call_of("fsync", MAIN), "read_monotonic_ns", call_of("write", MAIN),
      call_of("fsync", MAIN), call_of("close", MAIN)},
    std::string(START_LINE) + RECORD_LINE + END_LINE, failure_line(1003, FSYNC_EIO, "null"),
    FSYNC_EIO_MESSAGE);
}

TEST(CheckLog, MainFileCloseFails_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("close", MAIN, 1, EIO);
  check_finish_failure(
    bench,
    {call_of("fsync", MAIN), "read_monotonic_ns", call_of("write", MAIN),
      call_of("fsync", MAIN), call_of("close", MAIN)},
    std::string(START_LINE) + RECORD_LINE + END_LINE, failure_line(1003, CLOSE_EIO, "null"),
    "wcs_server 核对日志停写: close 失败: Input/output error");
}

TEST(CheckLog, MarkerNotCreatable_NotCommitted)
{
  LogBench bench;
  bench.system.fail_at("open", COMMITTED, 1, EACCES);
  check_finish_failure(
    bench,
    {call_of("fsync", MAIN), "read_monotonic_ns", call_of("write", MAIN),
      call_of("fsync", MAIN), call_of("close", MAIN), open_committed()},
    std::string(START_LINE) + RECORD_LINE + END_LINE,
    failure_line(1003, COMMIT_EACCES, "null"), COMMIT_EACCES_MESSAGE);
}

TEST(CheckLog, MarkerCreatedByOthers_NotCommitted)
{
  LogBench bench;
  check_finish_failure(
    bench,
    {call_of("fsync", MAIN), "read_monotonic_ns", call_of("write", MAIN),
      call_of("fsync", MAIN), call_of("close", MAIN), open_committed()},
    std::string(START_LINE) + RECORD_LINE + END_LINE,
    failure_line(1003, COMMIT_EEXIST, "null"),
    "wcs_server 核对日志停写: commit 失败: File exists", "别人的标记");
}

TEST(CheckLog, MarkerAndErrorFileNotCreatable_ReportedToStderr)
{
  LogBench bench;
  bench.system.fail_at("open", COMMITTED, 1, EACCES);
  bench.system.fail_at("open", ERRORS, 1, ENOSPC);
  bench.run_all_steps();
  testing::internal::CaptureStderr();
  EXPECT_FALSE(bench.log->finish());
  EXPECT_TRUE(bench.log->is_stopped());
  EXPECT_EQ(
    testing::internal::GetCapturedStderr(),
    std::string(COMMIT_EACCES_MESSAGE) + "；错误文件也写不进: No space left on device\n");
  EXPECT_EQ(bench.reported, std::vector<std::string>{COMMIT_EACCES_MESSAGE});
  EXPECT_FALSE(bench.has_file(COMMITTED));
  EXPECT_FALSE(bench.has_file(ERRORS));
}

TEST(CheckLog, FlushBeforeEndFailsAfterVerifyEnd_VerifyListWritten)
{
  LogBench bench;
  bench.system.fail_at("fsync", MAIN, 1, EIO);
  ASSERT_EQ(bench.log->open(), std::nullopt);
  EXPECT_TRUE(bench.log->write("VERIFY_END", {{"items", 0}}));
  EXPECT_FALSE(bench.log->finish());
  EXPECT_EQ(bench.read(ERRORS), failure_line(1001, FSYNC_EIO, "null", "WRITTEN"));
  EXPECT_FALSE(bench.has_file(COMMITTED));
}

TEST(CheckLog, MarkerNotCreatableAfterVerifyEnd_VerifyListWritten)
{
  LogBench bench;
  bench.system.fail_at("open", COMMITTED, 1, EACCES);
  ASSERT_EQ(bench.log->open(), std::nullopt);
  EXPECT_TRUE(bench.log->write("VERIFY_END", {{"items", 0}}));
  EXPECT_FALSE(bench.log->finish());
  EXPECT_EQ(bench.read(ERRORS), failure_line(1002, COMMIT_EACCES, "null", "WRITTEN"));
  EXPECT_FALSE(bench.has_file(COMMITTED));
}

TEST(CheckLog, FinishAfterStopped_ReturnsFalseWithoutCalls)
{
  LogBench bench;
  bench.system.fail_at("write", MAIN, 1, EIO);
  ASSERT_EQ(bench.log->open(), std::nullopt);
  EXPECT_FALSE(run_step(*bench.log, Step::START));
  const std::vector<std::string> calls = bench.system.calls();
  EXPECT_FALSE(bench.log->finish());
  EXPECT_EQ(bench.system.calls(), calls);
  EXPECT_EQ(bench.reported, std::vector<std::string>{WRITE_EIO_MESSAGE});
  EXPECT_FALSE(bench.has_file(COMMITTED));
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
  EXPECT_THROW(bench.log->flush(), std::logic_error);
  EXPECT_THROW(bench.log->finish(), std::logic_error);
  EXPECT_FALSE(bench.log->is_stopped());
  EXPECT_EQ(bench.system.calls(), calls);
}
