// station_sim 可执行文件的测试：启动真实进程，核对收发、信号、退出码、标准错误和核对日志的文件。

#include <fcntl.h>
#include <gtest/gtest.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "wcs_interfaces/action/station_operation.hpp"
#include "wcs_interfaces/srv/transfer_cargo.hpp"

using std::chrono::milliseconds;
using std::chrono::steady_clock;
using wcs_interfaces::action::StationOperation;
using wcs_interfaces::srv::TransferCargo;

namespace
{

using ClientGoalHandle = rclcpp_action::ClientGoalHandle<StationOperation>;
using Lines = std::vector<std::string>;

const char MAIN[] = "station_sim.STATION_A.jsonl";
const char COMMITTED[] = "station_sim.STATION_A.committed";
const char ERRORS[] = "station_sim.STATION_A.errors.jsonl";

/// 等待条件成立的上限。只在出错时才会等这么久。
constexpr std::chrono::seconds WAIT_LIMIT(10);

/// 一个 station_sim 子进程。析构时进程还在就强制结束，不留残余进程。
class StationProcess
{
public:
  explicit StationProcess(const Lines & arguments)
  {
    // 要交给 execv 的内容在 fork 之前全部备好：测试进程有多个线程，
    // fork 之后的子进程里不能再分配内存，否则可能死锁。
    Lines texts = {STATION_SIM_PATH};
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

  ~StationProcess()
  {
    if (!has_exited()) {
      ::kill(pid_, SIGKILL);
      ::waitpid(pid_, nullptr, 0);
    }
    ::close(error_fd_);
  }

  StationProcess(const StationProcess &) = delete;
  StationProcess & operator=(const StationProcess &) = delete;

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

class StationSimProcessTest : public ::testing::Test
{
protected:
  static void SetUpTestSuite() {rclcpp::init(0, nullptr);}
  static void TearDownTestSuite() {rclcpp::shutdown();}

  void SetUp() override
  {
    std::string pattern = std::string(WCS_TEST_TMP_DIR) + "/station_sim_process_XXXXXX";
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
  }

  void TearDown() override
  {
    process_.reset();
    std::filesystem::remove_all(directory_);
  }

  void launch(const Lines & arguments) {process_ = std::make_unique<StationProcess>(arguments);}

  /// 命令行：两个必需的选项，后面接 ROS 参数。动作时长之外的时间取得足够长，用例中不会重发。
  Lines make_arguments(const Lines & ros_arguments = {}) const
  {
    Lines arguments = {
      "--wcs-station-id", "STATION_A", "--wcs-log-dir", directory_, "--ros-args",
      "-p", "operation_time_ms:=300", "-p", "transfer_retry_interval_ms:=20000",
      "-p", "transfer_time_limit_ms:=30000"};
    arguments.insert(arguments.end(), ros_arguments.begin(), ros_arguments.end());
    return arguments;
  }

  /// 启动进程，等到它自己报告就绪。
  void launch_until_ready(const Lines & ros_arguments = {})
  {
    launch(make_arguments(ros_arguments));
    wait_until(
      [this]() {
        return process_->read_errors().find("仿真工作站已启动") != std::string::npos;
      }, "进程就绪");
  }

  /// 建立假 sim_world 和动作客户端，等到工作站可见。
  void connect()
  {
    node_ = std::make_shared<rclcpp::Node>("test_client");
    executor_.add_node(node_);
    // 服务先于动作客户端建立，工作站也就先发现服务：它能受理目标时，一定已经看得到 sim_world。
    transfer_service_ = node_->create_service<TransferCargo>(
      "/sim_world/transfer_cargo",
      [this](
        const std::shared_ptr<rmw_request_id_t> header,
        const std::shared_ptr<TransferCargo::Request>) {request_header_ = header;});
    client_ = rclcpp_action::create_client<StationOperation>(
      node_, "/stations/STATION_A/operate");
    wait_until([this]() {return client_->action_server_is_ready();}, "工作站可见");
  }

  /// 发送一次装货，等到工作站发出移货请求。
  void send_goal_until_requested()
  {
    StationOperation::Goal goal;
    goal.op_id = "OP-1";
    goal.order_id = "ORDER-1";
    goal.op_type = StationOperation::Goal::LOAD;
    goal.cargo_id = "CARGO-1";
    goal.amr_id = "AMR-1";
    goal.run_id = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
    const auto response = client_->async_send_goal(goal);
    wait_until(
      [&response]() {return response.wait_for(milliseconds(0)) == std::future_status::ready;},
      "目标的受理应答");
    goal_handle_ = response.get();
    if (!goal_handle_) {
      throw std::runtime_error("目标没有被受理");
    }
    result_ = client_->async_get_result(goal_handle_);
    wait_until([this]() {return request_header_ != nullptr;}, "移货请求");
  }

  /// 完整做一次装货，核对客户端收到的结果。
  void complete_operation()
  {
    connect();
    send_goal_until_requested();
    TransferCargo::Response response;
    response.result = TransferCargo::Response::MOVED;
    response.detail = "已移动";
    transfer_service_->send_response(*request_header_, response);
    wait_until([this]() {return has_result();}, "目标的结果");
    EXPECT_EQ(result_.get().code, rclcpp_action::ResultCode::SUCCEEDED);
    EXPECT_EQ(result_.get().result->code, StationOperation::Result::SUCCEEDED);
    EXPECT_EQ(result_.get().result->detail, "已移动");
  }

  bool has_result() const
  {
    return result_.wait_for(milliseconds(0)) == std::future_status::ready;
  }

  /// 处理回调直到条件成立。超时抛异常，由 gtest 记为失败并结束这个用例。
  void wait_until(const std::function<bool()> & condition, const std::string & what)
  {
    const auto deadline = steady_clock::now() + WAIT_LIMIT;
    while (!condition()) {
      if (steady_clock::now() >= deadline) {
        throw std::runtime_error("等待超时: " + what + "；标准错误: " + process_->read_errors());
      }
      executor_.spin_once(milliseconds(10));
    }
  }

  void expect_exit(int exit_code)
  {
    wait_until([this]() {return process_->has_exited();}, "进程退出");
    EXPECT_EQ(process_->exit_code(), exit_code) << process_->read_errors();
  }

  /// 进程以 1 退出，标准错误中含指定的文字。
  void expect_startup_failure(const std::string & text)
  {
    expect_exit(1);
    EXPECT_NE(process_->read_errors().find(text), std::string::npos) << process_->read_errors();
  }

  /// 已提交：标记存在且为空，没有错误文件，主文件最后一行是结束记录，总数等于行数。
  void expect_committed() const
  {
    ASSERT_TRUE(has_file(COMMITTED));
    EXPECT_EQ(std::filesystem::file_size(directory_ + "/" + COMMITTED), 0U);
    EXPECT_FALSE(has_file(ERRORS));
    const Lines lines = read_main_file();
    ASSERT_FALSE(lines.empty());
    const std::string end =
      "\"kind\":\"END\",\"replaced\":[],\"total\":" + std::to_string(lines.size()) + "}";
    EXPECT_NE(lines.back().find(end), std::string::npos) << lines.back();
  }

  bool has_file(const std::string & name) const
  {
    return std::filesystem::exists(directory_ + "/" + name);
  }

  Lines read_main_file() const
  {
    std::ifstream stream(directory_ + "/" + MAIN, std::ios::binary);
    Lines lines;
    for (std::string line; std::getline(stream, line); ) {
      lines.push_back(line);
    }
    return lines;
  }

  /// 主文件中指定种类的记录有几条。
  int count_records(const std::string & kind) const
  {
    int count = 0;
    for (const std::string & line : read_main_file()) {
      count += line.find("\"kind\":\"" + kind + "\"") != std::string::npos ? 1 : 0;
    }
    return count;
  }

  std::string directory_;
  std::unique_ptr<StationProcess> process_;
  rclcpp::executors::SingleThreadedExecutor executor_;
  rclcpp::Node::SharedPtr node_;
  std::shared_ptr<rmw_request_id_t> request_header_;  // 收到移货请求之后才有值
  rclcpp::Service<TransferCargo>::SharedPtr transfer_service_;
  rclcpp_action::Client<StationOperation>::SharedPtr client_;
  ClientGoalHandle::SharedPtr goal_handle_;  // 不保存它就收不到结果
  std::shared_future<ClientGoalHandle::WrappedResult> result_;
};

}  // namespace

TEST_F(StationSimProcessTest, InterruptedAfterOperation_ExitsNormallyAndCommitted)
{
  launch_until_ready();
  complete_operation();
  process_->send_signal(SIGINT);
  expect_exit(0);
  expect_committed();
  EXPECT_EQ(count_records("RESULT"), 1);
}

TEST_F(StationSimProcessTest, TerminatedWhileIdle_ExitsNormallyAndCommitted)
{
  launch_until_ready();
  process_->send_signal(SIGTERM);
  expect_exit(0);
  expect_committed();
}

// 还不知道货物有没有移动，不能编造结果：日志中没有结果记录，客户端也收不到答复。
TEST_F(StationSimProcessTest, InterruptedWhileExecuting_CommittedWithoutResult)
{
  launch_until_ready();
  connect();
  send_goal_until_requested();
  process_->send_signal(SIGINT);
  expect_exit(0);
  expect_committed();
  EXPECT_EQ(count_records("EXEC_START"), 1);
  EXPECT_EQ(count_records("RESULT"), 0);
  const auto deadline = steady_clock::now() + milliseconds(1000);
  while (steady_clock::now() < deadline) {
    executor_.spin_once(milliseconds(10));
  }
  EXPECT_FALSE(has_result());
}

TEST_F(StationSimProcessTest, MissingStationId_ExitsWithErrorAndNoFiles)
{
  launch({"--wcs-log-dir", directory_});
  expect_startup_failure("--wcs-station-id");
  EXPECT_TRUE(std::filesystem::is_empty(directory_));
}

TEST_F(StationSimProcessTest, UnknownArgument_ExitsWithErrorAndNoFiles)
{
  launch({"--wcs-station-id", "STATION_A", "--wcs-log-dir", directory_, "--wcs-unknown", "1"});
  expect_startup_failure("--wcs-unknown");
  EXPECT_TRUE(std::filesystem::is_empty(directory_));
}

TEST_F(StationSimProcessTest, UnknownRosOption_ExitsWithErrorAndNoFiles)
{
  launch(make_arguments({"--no-such-flag"}));
  expect_startup_failure("--no-such-flag");
  EXPECT_TRUE(std::filesystem::is_empty(directory_));
}

TEST_F(StationSimProcessTest, MainFileExists_ExitsWithErrorAndFileUnchanged)
{
  std::ofstream(directory_ + "/" + MAIN) << "旧运行的证据\n";
  launch(make_arguments());
  expect_startup_failure(MAIN);
  EXPECT_EQ(read_main_file(), Lines({"旧运行的证据"}));
  EXPECT_FALSE(has_file(COMMITTED));
  EXPECT_FALSE(has_file(ERRORS));
}

TEST_F(StationSimProcessTest, InvalidOperationTime_ExitsWithErrorAndNotCommitted)
{
  launch(
    {"--wcs-station-id", "STATION_A", "--wcs-log-dir", directory_, "--ros-args", "-p",
      "operation_time_ms:=0"});
  expect_startup_failure("operation_time_ms");
  EXPECT_FALSE(has_file(COMMITTED));
}

TEST_F(StationSimProcessTest, NamespaceRemapped_NamesUnchanged)
{
  launch_until_ready({"-r", "__ns:=/other"});
  complete_operation();
}
