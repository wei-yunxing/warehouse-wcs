// wcs_server 可执行文件的测试：启动真实进程，核对信号、退出码、标准错误和运行目录中的文件。

#include <fcntl.h>
#include <gtest/gtest.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace
{

using Lines = std::vector<std::string>;

const char MAIN[] = "wcs_server.jsonl";
const char COMMITTED[] = "wcs_server.committed";
const char ERRORS[] = "wcs_server.errors.jsonl";

const char PARAMS[] =
  "nav_max_attempts: 3\n"
  "nav_backoff_sec: 2\n"
  "station_max_attempts: 3\n"
  "station_backoff_sec: 2\n"
  "goal_response_timeout_sec: 5\n"
  "device_poll_period_sec: 1\n";
const char CANCEL_TIMEOUT[] = "cancel_timeout_sec: 10\n";

const char DEVICES[] =
  "stations:\n"
  "  - id: station_1\n"
  "    role: BOTH\n"
  "    pose: {x: 1.0, y: 2.0, yaw: 0.0}\n"
  "amrs:\n"
  "  - id: robot1\n";

/// 等待条件成立的上限，只在出错时才会等这么久。带内存检查的构建启动较慢。
constexpr std::chrono::seconds WAIT_LIMIT(20);

/// 一个 wcs_server 子进程。析构时进程还在就强制结束，不留残余进程。
class ServerProcess
{
public:
  explicit ServerProcess(const Lines & arguments)
  {
    // 要交给 execv 的内容在 fork 之前全部备好，fork 之后的子进程里不再分配内存。
    Lines texts = {WCS_SERVER_PATH};
    texts.insert(texts.end(), arguments.begin(), arguments.end());
    std::vector<char *> argv;
    for (std::string & text : texts) {
      argv.push_back(text.data());
    }
    argv.push_back(nullptr);

    std::array<int, 2> pipe_ends;
    if (::pipe2(pipe_ends.data(), O_CLOEXEC | O_NONBLOCK) != 0) {
      throw std::runtime_error("不能建立管道");
    }
    error_fd_ = pipe_ends[0];
    pid_ = ::fork();
    if (pid_ == 0) {
      ::dup2(pipe_ends[1], STDERR_FILENO);
      // 测试进程意外结束时，内核替它结束子进程。
      ::prctl(PR_SET_PDEATHSIG, SIGKILL);
      ::execv(argv[0], argv.data());
      ::_exit(127);
    }
    ::close(pipe_ends[1]);
    if (pid_ < 0) {
      ::close(error_fd_);
      throw std::runtime_error("不能新建子进程");
    }
  }

  ~ServerProcess()
  {
    if (!has_exited()) {
      ::kill(pid_, SIGKILL);
      ::waitpid(pid_, nullptr, 0);
    }
    ::close(error_fd_);
  }

  ServerProcess(const ServerProcess &) = delete;
  ServerProcess & operator=(const ServerProcess &) = delete;

  void send_signal(int signal_number) {::kill(pid_, signal_number);}

  bool has_exited()
  {
    if (!status_.has_value()) {
      int status = 0;
      if (::waitpid(pid_, &status, WNOHANG) == pid_) {
        status_ = status;
      }
    }
    return status_.has_value();
  }

  /// 退出码；还没有退出，或者是被信号结束的，返回 -1。
  int exit_code() const
  {
    return status_.has_value() && WIFEXITED(*status_) ? WEXITSTATUS(*status_) : -1;
  }

  /// 到目前为止的全部标准错误。ROS 的运行日志也写到这里。
  const std::string & read_errors()
  {
    std::array<char, 4096> buffer;
    ssize_t count = 0;
    while ((count = ::read(error_fd_, buffer.data(), buffer.size())) > 0) {
      errors_.append(buffer.data(), static_cast<std::size_t>(count));
    }
    return errors_;
  }

private:
  pid_t pid_ = -1;
  int error_fd_ = -1;
  std::optional<int> status_;  // 退出并回收之后才有值
  std::string errors_;
};

class WcsServerProcessTest : public ::testing::Test
{
protected:
  void SetUp() override
  {
    std::string pattern = std::string(WCS_TEST_TMP_DIR) + "/wcs_server_process_XXXXXX";
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    root_ = pattern;
    std::filesystem::create_directories(root_ / "home");
    std::filesystem::create_directories(root_ / "logs");
    write("params.yaml", std::string(PARAMS) + CANCEL_TIMEOUT);
    write("devices.yaml", DEVICES);
    // 子进程沿用测试进程的环境变量。换掉主目录，避免碰到真实的锁和 ~/.ros；
    // 后两项会让运行日志写到主目录以外。
    ASSERT_EQ(::setenv("HOME", path("home").c_str(), 1), 0);
    ASSERT_EQ(::unsetenv("ROS_HOME"), 0);
    ASSERT_EQ(::unsetenv("ROS_LOG_DIR"), 0);
  }

  void TearDown() override
  {
    std::filesystem::remove_all(root_);
  }

  std::string path(const std::string & name) const {return (root_ / name).string();}

  void write(const std::string & name, const std::string & content) const
  {
    std::ofstream(path(name), std::ios::binary) << content;
  }

  /// 三个必需的选项，运行目录为 log_dir。
  Lines make_arguments(const std::string & log_dir) const
  {
    return {"--wcs-params", path("params.yaml"), "--wcs-devices", path("devices.yaml"),
      "--wcs-log-dir", path(log_dir)};
  }

  /// 启动进程，等到它自己报告就绪。
  std::unique_ptr<ServerProcess> launch_until_ready() const
  {
    auto process = std::make_unique<ServerProcess>(make_arguments("logs"));
    wait_until(
      *process, [&process]() {
        return process->read_errors().find("编排节点已启动") != std::string::npos;
      }, "进程就绪");
    return process;
  }

  /// 等到条件成立，期间持续读管道，不让子进程因管道写满而卡住。
  /// 超时抛异常，由 gtest 记为失败并结束这个用例。
  static void wait_until(
    ServerProcess & process, const std::function<bool()> & condition, const std::string & what)
  {
    const auto deadline = steady_clock::now() + WAIT_LIMIT;
    while (!condition()) {
      if (steady_clock::now() >= deadline) {
        throw std::runtime_error("等待超时: " + what + "；标准错误: " + process.read_errors());
      }
      process.read_errors();
      std::this_thread::sleep_for(milliseconds(10));
    }
  }

  /// 进程自己退出，退出码符合预期，并且没有内存错误的报告：
  /// AddressSanitizer 报错时的退出码也是 1，只看退出码会当成启动失败。
  static void expect_exit(ServerProcess & process, int exit_code)
  {
    wait_until(process, [&process]() {return process.has_exited();}, "进程退出");
    const std::string & errors = process.read_errors();
    EXPECT_EQ(process.exit_code(), exit_code) << errors;
    EXPECT_EQ(errors.find("Sanitizer"), std::string::npos) << errors;
    EXPECT_EQ(errors.find("runtime error:"), std::string::npos) << errors;
  }

  /// 以 1 退出，标准错误中含指定的文字，运行目录 log_dir 仍是空的。
  void expect_startup_failure(
    ServerProcess & process, const std::string & text, const std::string & log_dir) const
  {
    expect_exit(process, 1);
    EXPECT_NE(process.read_errors().find(text), std::string::npos) << process.read_errors();
    EXPECT_TRUE(std::filesystem::is_empty(root_ / log_dir));
  }

  /// 已提交：标记存在且为空，没有错误文件；有核实清单，最后一行是结束记录，总数等于行数。
  void expect_committed() const
  {
    const std::filesystem::path logs = root_ / "logs";
    ASSERT_TRUE(std::filesystem::exists(logs / COMMITTED));
    EXPECT_EQ(std::filesystem::file_size(logs / COMMITTED), 0u);
    EXPECT_FALSE(std::filesystem::exists(logs / ERRORS));

    std::ifstream stream(logs / MAIN, std::ios::binary);
    Lines lines;
    for (std::string line; std::getline(stream, line); ) {
      lines.push_back(line);
    }
    // 至少有 START、DEVICES、VERIFY_BEGIN、VERIFY_END、END。没有设备也没有订单，清单没有条目。
    ASSERT_GE(lines.size(), 5u);
    const std::size_t count = lines.size();
    EXPECT_NE(lines[count - 3].find("\"kind\":\"VERIFY_BEGIN\""), std::string::npos);
    EXPECT_NE(lines[count - 3].find("\"stopped\":false"), std::string::npos);
    EXPECT_NE(lines[count - 2].find("\"kind\":\"VERIFY_END\""), std::string::npos);
    const std::string end =
      "\"kind\":\"END\",\"replaced\":[],\"total\":" + std::to_string(count) + "}";
    EXPECT_NE(lines[count - 1].find(end), std::string::npos) << lines[count - 1];
  }

  std::filesystem::path root_;
};

}  // namespace

TEST_F(WcsServerProcessTest, Interrupted_ExitsZeroAndCommitted)
{
  const auto process = launch_until_ready();
  process->send_signal(SIGINT);
  expect_exit(*process, 0);
  expect_committed();
}

TEST_F(WcsServerProcessTest, Terminated_ExitsZeroAndCommitted)
{
  const auto process = launch_until_ready();
  process->send_signal(SIGTERM);
  expect_exit(*process, 0);
  expect_committed();
}

TEST_F(WcsServerProcessTest, MissingArgument_ExitsOneAndNoFiles)
{
  ServerProcess process({"--wcs-params", path("params.yaml"), "--wcs-log-dir", path("logs")});
  expect_startup_failure(process, "缺少 --wcs-devices", "logs");
}

TEST_F(WcsServerProcessTest, UnknownRosOption_ExitsOneAndNoFiles)
{
  Lines arguments = make_arguments("logs");
  arguments.insert(arguments.end(), {"--ros-args", "--no-such-flag"});
  ServerProcess process(arguments);
  expect_startup_failure(process, "--no-such-flag", "logs");
}

TEST_F(WcsServerProcessTest, InvalidParams_ExitsOneAndNoFiles)
{
  write("params.yaml", PARAMS);
  ServerProcess process(make_arguments("logs"));
  expect_startup_failure(
    process, path("params.yaml") + "：cancel_timeout_sec：缺少这个参数", "logs");
}

TEST_F(WcsServerProcessTest, SecondInstance_ExitsOneAndFirstKeepsRunning)
{
  const auto first = launch_until_ready();
  std::filesystem::create_directories(root_ / "second_logs");
  ServerProcess second(make_arguments("second_logs"));
  expect_startup_failure(second, "已有编排节点在运行", "second_logs");

  EXPECT_FALSE(first->has_exited());
  first->send_signal(SIGINT);
  expect_exit(*first, 0);
  expect_committed();
}
