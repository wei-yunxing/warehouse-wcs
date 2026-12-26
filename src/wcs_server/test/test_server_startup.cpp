// 启动准备的测试（04 第 4.7 节“单实例锁”、第 8 节，06 第 8.2 节，07 第 1 节“启动参数的测试”）。
// 各步自己的规则由各自的测试覆盖，这里核对次序、失败时停在哪一步、留下哪些文件。

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "faulty_system_calls.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"
#include "wcs_server/orchestrator_lock.hpp"
#include "wcs_server/run_id.hpp"
#include "wcs_server/server_startup.hpp"

using wcs::server::LockLocation;
using wcs::server::OrchestratorLock;
using wcs::server::PreparedServer;
using wcs::server::RUN_ID_BYTE_COUNT;
using wcs::server::StartupFailure;
using wcs::server::StartupInputs;
using wcs::server::prepare_server;

using Lines = std::vector<std::string>;

namespace
{

const char MAIN[] = "wcs_server.jsonl";
const char COMMITTED[] = "wcs_server.committed";
const char ERRORS[] = "wcs_server.errors.jsonl";
const char RUN_ID[] = "000102030405060708090a0b0c0d0e0f";

// 七项互不相同，也都不等于默认值：漏传或传错位置时能看出来。
const char PARAMS[] =
  "nav_max_attempts: 4\n"
  "nav_backoff_sec: 6\n"
  "station_max_attempts: 5\n"
  "station_backoff_sec: 7\n"
  "cancel_timeout_sec: 11\n"
  "goal_response_timeout_sec: 8\n"
  "device_poll_period_sec: 9\n";

// 编号故意不按字母次序排列。
const char DEVICES[] =
  "stations:\n"
  "  - id: station_b\n"
  "    role: UNLOAD\n"
  "    pose: {x: 5.0, y: 2.0, yaw: 0.0}\n"
  "  - id: station_a\n"
  "    role: LOAD\n"
  "    pose: {x: 1.0, y: 2.0, yaw: 0.0}\n"
  "amrs:\n"
  "  - id: robot2\n"
  "  - id: robot1\n";

// 替身的时钟从 1000 起，每条记录读一次。
const char OPENING_LINES[] =
  R"({"seq":1,"mono_ns":1000,"run_id":"000102030405060708090a0b0c0d0e0f",)"
  R"("kind":"START","replaced":[],"process":"wcs_server","station_id":null})" "\n"
  R"({"seq":2,"mono_ns":1001,"run_id":"000102030405060708090a0b0c0d0e0f",)"
  R"("kind":"DEVICES","replaced":[],"stations":["station_a","station_b"],)"
  R"("amrs":["robot1","robot2"]})" "\n";

/// 一次启动的环境：假主目录、运行目录、两份配置和全部输入。默认的输入能启动成功。
struct StartupBench
{
  StartupBench()
  : root(
      std::filesystem::path(WCS_TEST_TMP_DIR) / "server_startup" /
      ::testing::UnitTest::GetInstance()->current_test_info()->name())
  {
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "home");
    std::filesystem::create_directories(root / "logs");
    write("params.yaml", PARAMS);
    write("devices.yaml", DEVICES);
    arguments = {
      "--wcs-params", path("params.yaml"), "--wcs-devices", path("devices.yaml"),
      "--wcs-log-dir", path("logs")};
  }

  std::string path(const std::string & name) const {return (root / name).string();}

  void write(const std::string & name, const std::string & content) const
  {
    std::ofstream(path(name), std::ios::binary) << content;
  }

  std::string read(const std::string & name) const
  {
    std::ifstream stream(path(name), std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
  }

  /// 运行目录中的文件名，按字母次序。
  Lines log_files() const
  {
    Lines names;
    for (const auto & entry : std::filesystem::directory_iterator(root / "logs")) {
      names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
  }

  /// 编排器锁能不能再取得。能取得时马上放开。
  bool is_lock_free() const
  {
    OrchestratorLock other;
    return !other.acquire(LockLocation{path("home"), "79"}).has_value();
  }

  /// 执行一次启动准备，结果留在 prepared 或 reasons 中。
  void run()
  {
    const std::string home = path("home");
    const auto source = [this](std::array<std::uint8_t, RUN_ID_BYTE_COUNT> & bytes) {
        for (std::size_t i = 0; i < bytes.size(); ++i) {
          bytes[i] = static_cast<std::uint8_t>(i);
        }
        ++random_count;
        return random_error;
      };
    auto result = prepare_server(
      StartupInputs{arguments, home.c_str(), domain_id}, lock, source, system,
      [this](const std::string & message) {reported.push_back(message);});
    if (auto * failure = std::get_if<StartupFailure>(&result)) {
      reasons = failure->reasons;
    } else {
      prepared = std::get<std::unique_ptr<PreparedServer>>(std::move(result));
    }
  }

  std::filesystem::path root;
  Lines arguments;
  const char * domain_id = "79";
  int random_error = 0;
  int random_count = 0;
  FaultySystemCalls system;
  OrchestratorLock lock;
  Lines reported;
  Lines reasons;
  std::unique_ptr<PreparedServer> prepared;  // 声明在最后：析构时还要用 system
};

/// 在 run 之前安排好的失败：停在加锁之后、新建核对日志之前。
void expect_failed_before_log(const StartupBench & bench)
{
  EXPECT_EQ(bench.prepared, nullptr);
  EXPECT_EQ(bench.system.calls(), Lines{});
  EXPECT_EQ(bench.log_files(), Lines{});
  EXPECT_EQ(bench.reported, Lines{});
}

/// 写开头的记录或刷新失败：启动失败，错误文件由写入器写好，没有提交标记。
void check_opening_failure(
  const std::string & call, int nth, const std::string & reason, const std::string & content)
{
  StartupBench bench;
  bench.system.fail_at(call, MAIN, nth, ENOSPC);

  bench.run();

  EXPECT_EQ(bench.prepared, nullptr);
  EXPECT_EQ(bench.reasons, Lines{reason});
  EXPECT_EQ(bench.reported.size(), 1u);
  EXPECT_EQ(bench.log_files(), (Lines{ERRORS, MAIN}));
  EXPECT_EQ(bench.read(std::string("logs/") + MAIN), content);
}

}  // namespace

// ---------- 成功 ----------

TEST(ServerStartup, ValidInputs_EverythingPrepared)
{
  StartupBench bench;

  bench.run();

  ASSERT_NE(bench.prepared, nullptr) << (bench.reasons.empty() ? "" : bench.reasons[0]);
  PreparedServer & prepared = *bench.prepared;
  EXPECT_EQ(prepared.run_id, RUN_ID);
  EXPECT_EQ(prepared.arguments.params_path, bench.path("params.yaml"));
  EXPECT_EQ(prepared.params.goal_response_timeout_sec, 8);
  EXPECT_EQ(prepared.params.device_poll_period_sec, 9);
  EXPECT_EQ(prepared.devices.amr_ids, (Lines{"robot2", "robot1"}));

  const wcs::core::CoreParams & kernel = prepared.orchestrator.params();
  EXPECT_EQ(kernel.nav_max_attempts, 4);
  EXPECT_EQ(kernel.nav_backoff_sec, 6);
  EXPECT_EQ(kernel.station_max_attempts, 5);
  EXPECT_EQ(kernel.station_backoff_sec, 7);
  EXPECT_EQ(kernel.cancel_timeout_sec, 11);
  const wcs::core::ResourceManager & resources = prepared.orchestrator.resources();
  const auto & stations = resources.stations();
  EXPECT_EQ(stations.size(), 2u);
  EXPECT_EQ(stations.count("station_a"), 1u);
  EXPECT_EQ(stations.count("station_b"), 1u);
  EXPECT_EQ(resources.vehicles().size(), 2u);
  EXPECT_EQ(resources.vehicles().count("robot1"), 1u);
  EXPECT_EQ(resources.vehicles().count("robot2"), 1u);
  EXPECT_FALSE(bench.is_lock_free());
}

TEST(ServerStartup, ValidInputs_OpeningRecordsWrittenThenFlushed)
{
  StartupBench bench;

  bench.run();

  ASSERT_NE(bench.prepared, nullptr);
  EXPECT_EQ(bench.log_files(), Lines{MAIN});
  EXPECT_EQ(bench.read(std::string("logs/") + MAIN), OPENING_LINES);
  // 两次写出之后刷新恰好一次，并且是最后一次调用。
  const Lines & calls = bench.system.calls();
  EXPECT_EQ(calls.back(), std::string("fsync ") + MAIN);
  EXPECT_EQ(std::count(calls.begin(), calls.end(), std::string("fsync ") + MAIN), 1);
  EXPECT_EQ(bench.reported, Lines{});
}

TEST(ServerStartup, Recorder_WritesToTheSameLog)
{
  StartupBench bench;
  bench.run();
  ASSERT_NE(bench.prepared, nullptr);
  bench.system.fail_at("write", MAIN, 4, ENOSPC);

  EXPECT_TRUE(
    bench.prepared->recorder.write({"GOAL_RESPONSE", {{"op_id", "OP-1"}}}, "OP-1"));
  EXPECT_FALSE(
    bench.prepared->recorder.write({"GOAL_RESPONSE", {{"op_id", "OP-2"}}}, "OP-2"));

  EXPECT_EQ(
    bench.read(std::string("logs/") + MAIN),
    std::string(OPENING_LINES) +
    R"({"seq":3,"mono_ns":1002,"run_id":"000102030405060708090a0b0c0d0e0f",)"
    R"("kind":"GOAL_RESPONSE","replaced":[],"op_id":"OP-1"})" "\n");
  EXPECT_TRUE(bench.prepared->log.is_stopped());
  const auto failure = bench.prepared->recorder.take_failure();
  ASSERT_TRUE(failure.has_value());
  EXPECT_EQ(failure->op_id, "OP-2");
}

// ---------- 命令行和锁 ----------

TEST(ServerStartup, CommandLineError_NothingTouched)
{
  StartupBench bench;
  bench.arguments = {"--wcs-params", bench.path("params.yaml")};

  bench.run();

  EXPECT_EQ(bench.reasons, Lines{"缺少 --wcs-devices"});
  expect_failed_before_log(bench);
  // 连锁目录也没有建立。
  EXPECT_TRUE(std::filesystem::is_empty(bench.root / "home"));
}

TEST(ServerStartup, InvalidDomainId_Rejected)
{
  StartupBench bench;
  bench.domain_id = "08";

  bench.run();

  EXPECT_EQ(
    bench.reasons,
    Lines{"环境变量 ROS_DOMAIN_ID 不合规（须为 0，或 1–232 且不以 0 开头的十进制数）：08"});
  expect_failed_before_log(bench);
  EXPECT_TRUE(std::filesystem::is_empty(bench.root / "home"));
}

TEST(ServerStartup, LockOccupied_ConfigNotRead)
{
  StartupBench bench;
  OrchestratorLock running;
  ASSERT_FALSE(running.acquire(LockLocation{bench.path("home"), "79"}).has_value());
  // 配置文件不存在：读了就会多报一条。
  std::filesystem::remove(bench.path("params.yaml"));

  bench.run();

  EXPECT_EQ(
    bench.reasons,
    Lines{
    "已有编排节点在运行，锁文件被占用：" +
    bench.path("home/.local/state/wcs/locks/orchestrator.domain-79.lock")});
  expect_failed_before_log(bench);
}

// ---------- 配置 ----------

TEST(ServerStartup, BothConfigsWrong_AllErrorsReportedWithPosition)
{
  StartupBench bench;
  bench.write("params.yaml", std::string("speed: 1\n") + PARAMS);
  std::string devices = DEVICES;
  devices.replace(devices.find("UNLOAD"), 6, "BOOK");
  bench.write("devices.yaml", devices);

  bench.run();

  EXPECT_EQ(
    bench.reasons,
    (Lines{
    bench.path("params.yaml") + ":1:1：speed：未定义的参数名",
    bench.path("devices.yaml") + ":3：role 只能是 LOAD、UNLOAD、BOTH：BOOK"}));
  expect_failed_before_log(bench);
  EXPECT_EQ(bench.random_count, 0);
}

TEST(ServerStartup, ConfigFilesMissing_BothReported)
{
  StartupBench bench;
  std::filesystem::remove(bench.path("params.yaml"));
  std::filesystem::remove(bench.path("devices.yaml"));

  bench.run();

  EXPECT_EQ(
    bench.reasons,
    (Lines{
    bench.path("params.yaml") + "：文件不存在", bench.path("devices.yaml") + "：文件不存在"}));
  expect_failed_before_log(bench);
}

TEST(ServerStartup, ParameterMissing_NameReported)
{
  StartupBench bench;
  std::string params = PARAMS;
  params.erase(params.find("cancel_timeout_sec: 11\n"), 23);
  bench.write("params.yaml", params);

  bench.run();

  EXPECT_EQ(
    bench.reasons, Lines{bench.path("params.yaml") + "：cancel_timeout_sec：缺少这个参数"});
  expect_failed_before_log(bench);
}

// ---------- 运行编号和核对日志 ----------

TEST(ServerStartup, RandomSourceFails_NoLogCreated)
{
  StartupBench bench;
  bench.random_error = EIO;

  bench.run();

  ASSERT_EQ(bench.reasons.size(), 1u);
  EXPECT_EQ(bench.reasons[0].rfind("不能从操作系统取得随机数：", 0), 0u);
  expect_failed_before_log(bench);
}

TEST(ServerStartup, MainFileExists_KeptUnchanged)
{
  StartupBench bench;
  bench.write(std::string("logs/") + MAIN, "旧运行的证据\n");

  bench.run();

  ASSERT_EQ(bench.reasons.size(), 1u);
  EXPECT_EQ(bench.reasons[0].rfind("不能新建 " + bench.path("logs/") + MAIN, 0), 0u);
  EXPECT_EQ(bench.prepared, nullptr);
  EXPECT_EQ(bench.log_files(), Lines{MAIN});
  EXPECT_EQ(bench.read(std::string("logs/") + MAIN), "旧运行的证据\n");
}

TEST(ServerStartup, CommitMarkExists_NothingWritten)
{
  StartupBench bench;
  bench.write(std::string("logs/") + COMMITTED, "");

  bench.run();

  EXPECT_EQ(
    bench.reasons,
    Lines{"同名文件已存在，或不能确认它不存在: " + bench.path("logs/") + COMMITTED});
  EXPECT_EQ(bench.prepared, nullptr);
  EXPECT_EQ(bench.log_files(), (Lines{COMMITTED, MAIN}));
  EXPECT_EQ(bench.read(std::string("logs/") + MAIN), "");
}

TEST(ServerStartup, StartRecordFails_ErrorFileWritten)
{
  check_opening_failure("write", 1, "核对日志写不进开头的记录 START", "");
}

TEST(ServerStartup, DevicesRecordFails_ErrorFileWritten)
{
  const std::string lines = OPENING_LINES;
  check_opening_failure(
    "write", 2, "核对日志写不进开头的记录 DEVICES", lines.substr(0, lines.find('\n') + 1));
}

TEST(ServerStartup, FirstFlushFails_ErrorFileWritten)
{
  check_opening_failure("fsync", 1, "核对日志开头的记录刷新失败", OPENING_LINES);
}
