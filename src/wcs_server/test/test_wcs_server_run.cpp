// 主程序所用函数 run_wcs_server 的测试（07 第 1 节“退出码和执行循环”，03 第 7 节“正常关闭”）：
// 在测试进程内调用，启动、执行循环、节点和收尾都用真实的，每次注入一种故障，
// 核对返回值、停止状态和有没有提交标记。不代替真实进程的测试。

#include <gtest/gtest.h>
#include <signal.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "rclcpp/rclcpp.hpp"
#include "wcs_interfaces/msg/system_status.hpp"
#include "wcs_interfaces/srv/cancel_order.hpp"
#include "wcs_interfaces/srv/get_order.hpp"
#include "wcs_interfaces/srv/submit_order.hpp"

#include "device_servers.hpp"
#include "faulty_system_calls.hpp"
#include "log_capture.hpp"
#include "wcs_server/kernel_gateway.hpp"
#include "wcs_server/orchestrator_lock.hpp"
#include "wcs_server/run_id.hpp"
#include "wcs_server/wcs_server_run.hpp"

using nav2_msgs::action::NavigateToPose;
using std::chrono::milliseconds;
using std::chrono::seconds;
using std::chrono::steady_clock;
using wcs::server::CheckRecorder;
using wcs::server::KernelGateway;
using wcs::server::LockLocation;
using wcs::server::NodeSettings;
using wcs::server::OrchestratorLock;
using wcs::server::ProcessInputs;
using wcs::server::ProcessPorts;
using wcs::server::WcsServerNode;
using wcs::server::run_wcs_server;
using wcs_interfaces::msg::SystemStatus;
using wcs_interfaces::srv::CancelOrder;
using wcs_interfaces::srv::GetOrder;
using wcs_interfaces::srv::SubmitOrder;

using Lines = std::vector<std::string>;

namespace
{

const char MAIN[] = "wcs_server.jsonl";
const char COMMITTED[] = "wcs_server.committed";
const char ERRORS[] = "wcs_server.errors.jsonl";
const char DOMAIN_ID[] = "79";  // 与 CMakeLists.txt 中测试环境的域编号一致
const char ORDER_ID[] = "ORD-000001";

// 两个外壳参数互不相同：节点拿错时能看出来。
const char PARAMS[] =
  "nav_max_attempts: 4\n"
  "nav_backoff_sec: 6\n"
  "station_max_attempts: 5\n"
  "station_backoff_sec: 7\n"
  "cancel_timeout_sec: 11\n"
  "goal_response_timeout_sec: 8\n"
  "device_poll_period_sec: 9\n";

const char DEVICES[] =
  "stations:\n"
  "  - id: station_1\n"
  "    role: LOAD\n"
  "    pose: {x: 1.0, y: 2.0, yaw: 0.0}\n"
  "  - id: station_2\n"
  "    role: UNLOAD\n"
  "    pose: {x: 5.0, y: 2.0, yaw: 0.0}\n"
  "amrs:\n"
  "  - id: robot1\n";

/// 驱动回调写 GOAL_RESPONSE 时抛出异常之后，停止受理的首个原因。
const char CALLBACK_REASON[] =
  "处理步骤抛出异常：回调“受理应答”抛出异常：写记录时注入的错误；"
  "操作 ORD-000001-01-NAV_SOURCE，订单 ORD-000001；这条事实没有入队，可能缺失";

/// 一个用例的真实时间上限。到时由关闭标志结束执行循环，由断言报告失败。
constexpr seconds RUN_LIMIT(15);

/// 系统调用替身：时钟是真实的，执行循环等 1 秒才等得完；另能让写出和读时钟抛出异常，
/// 并记下开始写核实清单的时刻。
class RunSystemCalls : public FaultySystemCalls
{
public:
  ssize_t write(int fd, const char * data, std::size_t size) override
  {
    const std::string content(data, size);
    if (content.find("\"kind\":\"VERIFY_BEGIN\"") != std::string::npos) {
      verify_begun_at_ = steady_clock::now();
    }
    if (!throwing_text_.empty() && content.find(throwing_text_) != std::string::npos) {
      throwing_text_.clear();
      has_thrown_ = true;
      throw std::runtime_error("写记录时注入的错误");
    }
    return FaultySystemCalls::write(fd, data, size);
  }

  std::int64_t read_monotonic_ns() override
  {
    if (is_next_clock_read_failing_) {
      is_next_clock_read_failing_ = false;
      throw std::runtime_error("读时钟时注入的错误");
    }
    return clock_.read_monotonic_ns();
  }

  std::string throwing_text_;  // 写出的内容含这段文字时抛出异常，只抛一次；空串表示不抛
  bool has_thrown_ = false;    // 上一项已经抛出过
  bool is_next_clock_read_failing_ = false;
  std::optional<steady_clock::time_point> verify_begun_at_;  // 写出 VERIFY_BEGIN 的时刻

private:
  wcs::server::PosixSystemCalls clock_;
};

/// 处理事件时抛出异常的内核入口，其余照常转给真实的入口。
class ThrowingKernel : public KernelGateway
{
public:
  explicit ThrowingKernel(KernelGateway & kernel)
  : kernel_(kernel)
  {
  }

  wcs::core::CoreStateCopy copy_state() override {return kernel_.copy_state();}

  wcs::core::HandleResult handle(const wcs::core::Event &) override
  {
    throw std::runtime_error("处理事件时注入的错误");
  }

  std::vector<wcs::core::InvariantViolation> check(
    const wcs::core::CoreStateCopy & before, const wcs::core::Event & event,
    const wcs::core::HandleResult & result, const wcs::core::CoreStateCopy & after) override
  {
    return kernel_.check(before, event, result, after);
  }

private:
  KernelGateway & kernel_;
};

rclcpp::ExecutorOptions make_executor_options(const rclcpp::Context::SharedPtr & context)
{
  rclcpp::ExecutorOptions options;
  options.context = context;
  return options;
}

/// 一次运行的环境：专用目录、合法的输入、注入故障的开关，以及测试自己的客户端和动作服务器。
/// 不改任何开关时，执行一次回调之后提出关闭请求。
class RunBench
{
public:
  /// @param context 测试自己的通信上下文。全局默认的那个归 run_wcs_server 初始化和关闭
  explicit RunBench(const rclcpp::Context::SharedPtr & context)
  : root_(
      std::filesystem::path(WCS_TEST_TMP_DIR) / "wcs_server_run" /
      ::testing::UnitTest::GetInstance()->current_test_info()->name()),
    device_node_(
      std::make_shared<rclcpp::Node>("device_node", rclcpp::NodeOptions().context(context))),
    client_node_(
      std::make_shared<rclcpp::Node>("client_node", rclcpp::NodeOptions().context(context))),
    submit_(client_node_->create_client<SubmitOrder>("/wcs/submit_order")),
    cancel_(client_node_->create_client<CancelOrder>("/wcs/cancel_order")),
    query_(client_node_->create_client<GetOrder>("/wcs/get_order")),
    executor_(make_executor_options(context))
  {
    std::filesystem::remove_all(root_);
    std::filesystem::create_directories(root_ / "home");
    std::filesystem::create_directories(root_ / "logs");
    std::ofstream(path("params.yaml"), std::ios::binary) << PARAMS;
    std::ofstream(path("devices.yaml"), std::ios::binary) << DEVICES;
    arguments_ = {
      "wcs_server", "--wcs-params", path("params.yaml"), "--wcs-devices", path("devices.yaml"),
      "--wcs-log-dir", path("logs")};
    executor_.add_node(device_node_);
  }

  std::string path(const std::string & name) const {return (root_ / name).string();}

  /// 调用一次 run_wcs_server，核对返回值，并且不是到了时间上限才结束的。
  void run_and_expect(int exit_code)
  {
    std::vector<char *> argv;
    for (std::string & text : arguments_) {
      argv.push_back(text.data());
    }
    argv.push_back(nullptr);
    const std::string home = path("home");
    deadline_ = steady_clock::now() + RUN_LIMIT;
    const int actual = run_wcs_server(
      ProcessInputs{static_cast<int>(arguments_.size()), argv.data(), home.c_str(), DOMAIN_ID},
      lock_,
      ProcessPorts{
        system_, wcs::server::read_system_random, [this]() {return is_shutdown_requested();},
        [this](
          const NodeSettings & settings, KernelGateway & kernel,
          const std::map<std::string, wcs::core::Station> & stations, CheckRecorder & recorder,
          const std::function<bool()> & is_requested) {
          return make_node(settings, kernel, stations, recorder, is_requested);
        },
        [this](rclcpp::Executor & executor) {spin_once(executor);}});
    EXPECT_EQ(actual, exit_code) << log_text();
    EXPECT_FALSE(is_timed_out_) << "到了时间上限\n" << log_text();
  }

  /// 建立一辆车和两个工作站的动作服务器，轮询周期改成 1 秒，使它们很快上线。
  void add_devices()
  {
    nav_server_ = std::make_unique<NavServer>(*device_node_, "robot1");
    source_server_ = std::make_unique<OperateServer>(*device_node_, "station_1");
    dest_server_ = std::make_unique<OperateServer>(*device_node_, "station_2");
    poll_period_ = seconds(1);
  }

  /// 下面三个函数各发送一次请求：服务还看不到时不发，已经发过时不再发，可以每次收发后都调用。
  void submit_once()
  {
    SubmitOrder::Request request;
    request.client_request_id = "request-1";
    request.source_station = "station_1";
    request.dest_station = "station_2";
    request.cargo_id = "cargo_1";
    send_once<SubmitOrder>(*submit_, request, is_submit_sent_);
  }

  void cancel_once()
  {
    CancelOrder::Request request;
    request.order_id = ORDER_ID;
    send_once<CancelOrder>(*cancel_, request, is_cancel_sent_);
  }

  void query_once()
  {
    GetOrder::Request request;
    request.order_id = ORDER_ID;
    send_once<GetOrder>(*query_, request, is_query_sent_);
  }

  /// 运行目录中恰好有主文件和提交标记，主文件以结束记录收尾。
  void expect_committed() const
  {
    EXPECT_EQ(log_files(), (Lines{COMMITTED, MAIN}));
    const Lines lines = read_lines(MAIN);
    ASSERT_FALSE(lines.empty());
    const std::string end =
      "\"kind\":\"END\",\"replaced\":[],\"total\":" + std::to_string(lines.size()) + "}";
    EXPECT_NE(lines.back().find(end), std::string::npos) << lines.back();
  }

  /// 停写：没有提交标记，错误文件恰好一条，写明失败的调用和核实清单有没有写完。
  void expect_log_failure(const std::string & call, const std::string & verify_list) const
  {
    EXPECT_EQ(log_files(), (Lines{ERRORS, MAIN}));
    const Lines lines = read_lines(ERRORS);
    ASSERT_EQ(lines.size(), 1u);
    for (const std::string & field : {"\"kind\":\"LOG_FAILURE\",\"call\":\"" + call + "\"",
        "\"verify_list\":\"" + verify_list + "\""})
    {
      EXPECT_NE(lines[0].find(field), std::string::npos) << lines[0];
    }
  }

  /// 核实清单开头写的关闭时间、停止状态和首个原因（06 第 7.4 节）。
  /// @param has_shutdown_time 关闭时间不是 null；具体数值不核对
  /// @param first_reason      停止受理的首个原因，空串表示没有停止受理
  void expect_verify_begin(bool has_shutdown_time, const std::string & first_reason) const
  {
    const std::string expected =
      std::string("\"shutdown_mono_ns\":") + (has_shutdown_time ? "N" : "null") +
      (first_reason.empty() ? ",\"stopped\":false,\"first_reason\":null}" :
      ",\"stopped\":true,\"first_reason\":\"" + first_reason + "\"}");
    Lines found;
    for (const std::string & line : read_lines(MAIN)) {
      if (line.find("\"kind\":\"VERIFY_BEGIN\"") != std::string::npos) {
        const std::string fields = line.substr(line.find("\"shutdown_mono_ns\""));
        found.push_back(
          std::regex_replace(fields, std::regex("^(\"shutdown_mono_ns\":)[0-9]+"), "$1N"));
      }
    }
    EXPECT_EQ(found, Lines{expected}) << log_text();
  }

  /// 总共只发出一个导航目标，没有取消，也没有装卸目标。先再收发一段时间，等可能多发的到达。
  void expect_only_first_goal_sent()
  {
    const auto end = steady_clock::now() + milliseconds(300);
    while (steady_clock::now() < end) {
      executor_.spin_once(milliseconds(10));
    }
    EXPECT_EQ(nav_server_->goals_.size(), 1u);
    EXPECT_EQ(nav_server_->canceled_ids_.size(), 0u);
    EXPECT_EQ(source_server_->goals_.size(), 0u);
    EXPECT_EQ(dest_server_->goals_.size(), 0u);
    EXPECT_EQ(count_records("SEND_BEGIN"), 1);
  }

  void expect_error_log(const std::string & text) const
  {
    const auto & lines = capture_.lines();
    EXPECT_TRUE(
      std::any_of(
        lines.begin(), lines.end(), [&text](const LogLine & line) {
          return line.severity == RCUTILS_LOG_SEVERITY_ERROR &&
          line.text.find(text) != std::string::npos;
        })) << log_text();
  }

  /// 运行目录中的文件名，按字母次序。
  Lines log_files() const
  {
    Lines names;
    for (const auto & entry : std::filesystem::directory_iterator(root_ / "logs")) {
      names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
  }

  int count_records(const std::string & kind) const
  {
    const Lines lines = read_lines(MAIN);
    return static_cast<int>(std::count_if(
             lines.begin(), lines.end(), [&kind](const std::string & line) {
               return line.find("\"kind\":\"" + kind + "\"") != std::string::npos;
             }));
  }

private:
  std::filesystem::path root_;
  LogCapture capture_;
  steady_clock::time_point deadline_;
  std::unique_ptr<ThrowingKernel> throwing_kernel_;
  bool is_submit_sent_ = false;
  bool is_cancel_sent_ = false;
  bool is_query_sent_ = false;

public:
  // 注入故障的开关，在 run_and_expect 之前设置。
  Lines arguments_;
  RunSystemCalls system_;
  OrchestratorLock lock_;
  bool is_shutdown_ = false;
  std::optional<seconds> poll_period_;  // 有值时代替参数文件中的轮询周期
  bool is_kernel_throwing_ = false;     // 换成 ThrowingKernel
  bool is_node_throwing_ = false;       // 构造节点时抛出异常
  std::function<void()> before_spin_ = []() {};  // 执行回调之前调用，可以抛出异常
  std::function<void()> after_spin_ = [this]() {is_shutdown_ = true;};  // 之后调用，同上

  // 运行中记下的内容。
  int node_count_ = 0;
  int spin_count_ = 0;
  std::optional<NodeSettings> settings_;  // 交给节点的设置
  std::optional<SubmitOrder::Response> submit_reply_;
  std::optional<CancelOrder::Response> cancel_reply_;
  std::optional<GetOrder::Response> query_reply_;

  rclcpp::Node::SharedPtr device_node_;
  std::unique_ptr<NavServer> nav_server_;
  std::unique_ptr<OperateServer> source_server_;
  std::unique_ptr<OperateServer> dest_server_;

private:
  bool is_shutdown_requested()
  {
    if (!is_shutdown_ && steady_clock::now() >= deadline_) {
      is_timed_out_ = true;
      is_shutdown_ = true;
    }
    return is_shutdown_;
  }

  std::shared_ptr<WcsServerNode> make_node(
    const NodeSettings & settings, KernelGateway & kernel,
    const std::map<std::string, wcs::core::Station> & stations, CheckRecorder & recorder,
    const std::function<bool()> & is_requested)
  {
    ++node_count_;
    settings_ = settings;
    if (is_node_throwing_) {
      throw std::runtime_error("构造节点时注入的错误");
    }
    NodeSettings used = settings;
    used.device_poll_period = poll_period_.value_or(settings.device_poll_period);
    throwing_kernel_ = std::make_unique<ThrowingKernel>(kernel);
    KernelGateway & used_kernel = is_kernel_throwing_ ? *throwing_kernel_ : kernel;
    return wcs::server::make_server_node(used, used_kernel, stations, recorder, is_requested);
  }

  void spin_once(rclcpp::Executor & executor)
  {
    ++spin_count_;
    before_spin_();
    wcs::server::spin_executor_once(executor);
    executor_.spin_some();
    take_reply<SubmitOrder>(*submit_, submit_reply_);
    take_reply<CancelOrder>(*cancel_, cancel_reply_);
    take_reply<GetOrder>(*query_, query_reply_);
    after_spin_();
  }

  template<typename ServiceT>
  static void send_once(
    rclcpp::Client<ServiceT> & client, const typename ServiceT::Request & request, bool & is_sent)
  {
    if (!is_sent && client.service_is_ready()) {
      is_sent = true;
      client.async_send_request(std::make_shared<typename ServiceT::Request>(request));
    }
  }

  /// 还没有取到应答时试着取一次。
  template<typename ServiceT>
  static void take_reply(
    rclcpp::Client<ServiceT> & client, std::optional<typename ServiceT::Response> & reply)
  {
    typename ServiceT::Response response;
    rmw_request_id_t header;
    if (!reply.has_value() && client.take_response(response, header)) {
      reply = response;
    }
  }

  Lines read_lines(const std::string & file) const
  {
    std::ifstream stream(root_ / "logs" / file, std::ios::binary);
    Lines lines;
    for (std::string line; std::getline(stream, line); ) {
      lines.push_back(line);
    }
    return lines;
  }

  /// 截取到的全部运行日志，断言失败时输出。
  std::string log_text() const
  {
    std::string text = "运行日志：\n";
    for (const LogLine & line : capture_.lines()) {
      text += line.text + "\n";
    }
    return text;
  }

  bool is_timed_out_ = false;
  rclcpp::Node::SharedPtr client_node_;  // 不加入执行器，应答只由 take_reply 取走
  rclcpp::Client<SubmitOrder>::SharedPtr submit_;
  rclcpp::Client<CancelOrder>::SharedPtr cancel_;
  rclcpp::Client<GetOrder>::SharedPtr query_;
  rclcpp::executors::SingleThreadedExecutor executor_;  // 声明在最后，先于节点释放
};

/// 当前的信号处理函数：中断信号和终止信号各一个。
std::vector<sighandler_t> read_signal_handlers()
{
  std::vector<sighandler_t> handlers;
  for (const int signal_number : {SIGINT, SIGTERM}) {
    struct sigaction current = {};
    EXPECT_EQ(::sigaction(signal_number, nullptr, &current), 0);
    handlers.push_back(current.sa_handler);
  }
  return handlers;
}

class WcsServerRunTest : public ::testing::Test
{
protected:
  /// 测试的上下文初始化日志，之后 run_wcs_server 初始化时不再重设日志的处理函数，
  /// 从启动到清理的日志才都截取得到。
  static void SetUpTestSuite()
  {
    context_ = std::make_shared<rclcpp::Context>();
    context_->init(0, nullptr);
  }

  static void TearDownTestSuite()
  {
    context_->shutdown("测试结束");
    // Humble 的 rclcpp 中，上下文和它内部的对象互相持有，shutdown 不解开；
    // 再次 init 会先清掉这些内部对象，之后 reset 才能真正释放。
    // 这是 Humble 的行为；它不再成立时，Sanitizer 检查会在这里报出泄漏。
    context_->init(0, nullptr);
    context_->shutdown("解开循环引用");
    context_.reset();
  }

  inline static rclcpp::Context::SharedPtr context_;
};

}  // namespace

// ---------- 返回 0 ----------

TEST_F(WcsServerRunTest, NormalShutdown_ZeroAndCommitted)
{
  RunBench bench(context_);
  std::vector<SystemStatus> statuses;
  const auto subscription = bench.device_node_->create_subscription<SystemStatus>(
    "/wcs/system_status", rclcpp::QoS(1).reliable().transient_local(),
    [&statuses](const SystemStatus & message) {statuses.push_back(message);});
  const std::vector<sighandler_t> handlers = read_signal_handlers();
  std::vector<sighandler_t> handlers_in_loop;
  bench.after_spin_ = [&]() {
      handlers_in_loop = read_signal_handlers();
      bench.is_shutdown_ = !statuses.empty();
    };

  bench.run_and_expect(0);

  bench.expect_committed();
  bench.expect_verify_begin(true, "");
  // 启动参数交给了节点，启动时发布了系统状态。
  ASSERT_TRUE(bench.settings_.has_value());
  EXPECT_EQ(bench.settings_->goal_response_timeout, seconds(8));
  EXPECT_EQ(bench.settings_->device_poll_period, seconds(9));
  ASSERT_FALSE(statuses.empty());
  EXPECT_EQ(statuses[0].run_id, bench.settings_->run_id);
  EXPECT_FALSE(statuses[0].shutting_down);
  // 信号处理函数没有被换掉。
  EXPECT_EQ(handlers_in_loop, handlers);
  EXPECT_EQ(read_signal_handlers(), handlers);
  // 锁仍由传入的对象持有。
  OrchestratorLock other;
  EXPECT_TRUE(other.acquire(LockLocation{bench.path("home"), DOMAIN_ID}).has_value());
}

TEST_F(WcsServerRunTest, StoppedThenShutdown_Zero)
{
  RunBench bench(context_);
  bench.is_kernel_throwing_ = true;
  bench.after_spin_ = [&bench]() {
      bench.submit_once();
      bench.is_shutdown_ = bench.submit_reply_.has_value();
    };

  bench.run_and_expect(0);

  bench.expect_committed();
  bench.expect_verify_begin(true, "处理步骤抛出异常：处理事件时注入的错误");
  ASSERT_TRUE(bench.submit_reply_.has_value());
  EXPECT_EQ(bench.submit_reply_->reason_code, "STOPPED_DURING_PROCESSING");
}

TEST_F(WcsServerRunTest, SpinAlwaysThrows_ZeroAfterRequest)
{
  RunBench bench(context_);
  bench.before_spin_ = [&bench]() {
      bench.is_shutdown_ = bench.spin_count_ >= 3;
      throw std::runtime_error("第 " + std::to_string(bench.spin_count_) + " 次异常");
    };

  bench.run_and_expect(0);

  EXPECT_EQ(bench.spin_count_, 3);
  bench.expect_committed();
  bench.expect_verify_begin(true, "处理步骤抛出异常：第 1 次异常");
}

TEST_F(WcsServerRunTest, SpinThrowsOnce_AnswersAgainThenZero)
{
  RunBench bench(context_);
  bench.before_spin_ = [&bench]() {
      if (bench.spin_count_ == 1) {
        throw std::runtime_error("只出现一次的异常");
      }
    };
  bench.after_spin_ = [&bench]() {
      bench.query_once();
      bench.cancel_once();
      bench.is_shutdown_ = bench.query_reply_.has_value() && bench.cancel_reply_.has_value();
    };

  bench.run_and_expect(0);

  bench.expect_committed();
  bench.expect_verify_begin(true, "处理步骤抛出异常：只出现一次的异常");
  ASSERT_TRUE(bench.query_reply_.has_value());
  EXPECT_FALSE(bench.query_reply_->found);
  ASSERT_TRUE(bench.cancel_reply_.has_value());
  EXPECT_EQ(bench.cancel_reply_->reason_code, "SYSTEM_STOPPED");
}

TEST_F(WcsServerRunTest, SpinThrowsAfterRequest_Zero)
{
  RunBench bench(context_);
  steady_clock::time_point thrown_at;
  bench.before_spin_ = [&]() {
      bench.is_shutdown_ = true;
      thrown_at = steady_clock::now();
      throw std::runtime_error("关闭请求之后的异常");
    };

  bench.run_and_expect(0);

  // 没有等 1 秒。只量到开始写核实清单，不把刷新磁盘、销毁节点和关闭通信的耗时算进来。
  ASSERT_TRUE(bench.system_.verify_begun_at_.has_value());
  EXPECT_LT(*bench.system_.verify_begun_at_ - thrown_at, seconds(1));
  EXPECT_EQ(bench.spin_count_, 1);
  bench.expect_committed();
  bench.expect_verify_begin(true, "处理步骤抛出异常：关闭请求之后的异常");
}

TEST_F(WcsServerRunTest, CommitMarkCloseFails_Zero)
{
  RunBench bench(context_);
  bench.system_.fail_at("close", COMMITTED, 1, EIO);
  bench.run_and_expect(0);
  bench.expect_committed();
  bench.expect_error_log("关闭提交标记出错");
}

TEST_F(WcsServerRunTest, RequestedBeforeLoop_Zero)
{
  RunBench bench(context_);
  bench.is_shutdown_ = true;
  bench.run_and_expect(0);
  EXPECT_EQ(bench.node_count_, 1);
  EXPECT_EQ(bench.spin_count_, 0);
  bench.expect_committed();
  bench.expect_verify_begin(true, "");
}

// ---------- 驱动回调抛出异常 ----------

TEST_F(WcsServerRunTest, CallbackThrowsThenRequest_StoppedFirst)
{
  RunBench bench(context_);
  bench.add_devices();
  bench.system_.throwing_text_ = "\"kind\":\"GOAL_RESPONSE\"";
  bench.after_spin_ = [&bench]() {
      bench.submit_once();
      if (bench.system_.has_thrown_) {
        bench.cancel_once();
      }
      bench.is_shutdown_ = bench.cancel_reply_.has_value();
    };

  bench.run_and_expect(0);

  bench.expect_committed();
  bench.expect_verify_begin(true, CALLBACK_REASON);
  ASSERT_TRUE(bench.cancel_reply_.has_value());
  EXPECT_EQ(bench.cancel_reply_->reason_code, "SYSTEM_STOPPED");
  bench.expect_only_first_goal_sent();
}

TEST_F(WcsServerRunTest, CallbackThrowsAfterShutdownRequest_StoppedFirst)
{
  RunBench bench(context_);
  bench.add_devices();
  bench.system_.throwing_text_ = "\"kind\":\"GOAL_RESPONSE\"";
  bench.after_spin_ = [&bench]() {
      bench.submit_once();
      // 与抛出异常在同一次执行中，执行循环还没有开始下一轮。
      bench.is_shutdown_ = bench.system_.has_thrown_;
    };

  bench.run_and_expect(0);

  bench.expect_committed();
  bench.expect_verify_begin(true, CALLBACK_REASON);
  bench.expect_only_first_goal_sent();
}

TEST_F(WcsServerRunTest, CallbackThrowsThenSpinThrows_CallbackIsFirstCause)
{
  RunBench bench(context_);
  bench.add_devices();
  bench.system_.throwing_text_ = "\"kind\":\"GOAL_RESPONSE\"";
  bool is_spin_thrown = false;
  bench.after_spin_ = [&]() {
      bench.submit_once();
      if (!bench.system_.has_thrown_) {
        return;
      }
      if (!is_spin_thrown) {
        is_spin_thrown = true;
        throw std::runtime_error("随后的异常");
      }
      // 继续之后让导航成功：没有停止受理时，这个结果会引出装货目标。
      const auto & handle = bench.nav_server_->handles_.at(0);
      if (handle->is_active()) {
        handle->succeed(std::make_shared<NavigateToPose::Result>());
      }
      bench.is_shutdown_ = bench.count_records("RAW_RESULT") == 1;
    };

  bench.run_and_expect(0);

  EXPECT_TRUE(is_spin_thrown);
  bench.expect_committed();
  bench.expect_verify_begin(true, CALLBACK_REASON);
  bench.expect_only_first_goal_sent();
}

// ---------- 返回 1 ----------

TEST_F(WcsServerRunTest, ParameterMissing_NoNodeBuilt)
{
  RunBench bench(context_);
  bench.arguments_ = {
    "wcs_server", "--wcs-params", bench.path("params.yaml"), "--wcs-log-dir", bench.path("logs")};
  bench.run_and_expect(1);
  EXPECT_EQ(bench.node_count_, 0);
  EXPECT_EQ(bench.spin_count_, 0);
  bench.expect_error_log("wcs_server 启动失败：缺少 --wcs-devices");
  EXPECT_EQ(bench.log_files(), Lines{});
}

TEST_F(WcsServerRunTest, NodeConstructionThrows_One)
{
  {
    RunBench bench(context_);
    bench.is_node_throwing_ = true;
    bench.run_and_expect(1);
    EXPECT_EQ(bench.spin_count_, 0);
    bench.expect_error_log("wcs_server 因异常退出：构造节点时注入的错误");
    EXPECT_EQ(bench.log_files(), Lines{MAIN});
  }
  // 通信上下文已经关闭：再运行一次时能重新初始化。
  RunBench bench(context_);
  bench.run_and_expect(0);
  bench.expect_committed();
}

TEST_F(WcsServerRunTest, PollTimerFails_OneAndNoLoop)
{
  RunBench bench(context_);
  bench.poll_period_ = seconds(-1);
  bench.run_and_expect(1);
  EXPECT_EQ(bench.node_count_, 1);
  EXPECT_EQ(bench.spin_count_, 0);
  bench.expect_error_log(
    "wcs_server 启动失败：" + bench.path("params.yaml") +
    "：device_poll_period_sec：设备轮询定时器创建失败：");
  EXPECT_EQ(bench.log_files(), Lines{MAIN});
}

TEST_F(WcsServerRunTest, RecordFailsWhileRunning_One)
{
  RunBench bench(context_);
  bench.system_.fail_at("write", MAIN, 3, ENOSPC);  // 前两条是开头的记录
  bench.after_spin_ = [&bench]() {
      bench.submit_once();
      if (bench.submit_reply_.has_value()) {
        bench.query_once();
      }
      bench.is_shutdown_ = bench.query_reply_.has_value();
    };

  bench.run_and_expect(1);

  bench.expect_log_failure("write", "NOT_WRITTEN");
  EXPECT_EQ(bench.count_records("VERIFY_BEGIN"), 0);
  ASSERT_TRUE(bench.submit_reply_.has_value());
  EXPECT_EQ(bench.submit_reply_->reason_code, "STOPPED_DURING_PROCESSING");
  ASSERT_TRUE(bench.query_reply_.has_value());
  EXPECT_TRUE(bench.query_reply_->found);
}

TEST_F(WcsServerRunTest, VerifyListFailsHalfway_One)
{
  RunBench bench(context_);
  bench.system_.fail_at("write", MAIN, 4, ENOSPC);  // START、DEVICES、VERIFY_BEGIN 之后
  bench.run_and_expect(1);
  bench.expect_log_failure("write", "NOT_WRITTEN");
  EXPECT_EQ(bench.count_records("VERIFY_BEGIN"), 1);
  EXPECT_EQ(bench.count_records("VERIFY_END"), 0);
  EXPECT_EQ(bench.count_records("END"), 0);
  bench.expect_error_log("核对日志没有提交，本次运行的日志按不完整处理");
}

TEST_F(WcsServerRunTest, CommitMarkFails_One)
{
  RunBench bench(context_);
  bench.system_.fail_at("open", COMMITTED, 1, EACCES);
  bench.run_and_expect(1);
  bench.expect_log_failure("commit", "WRITTEN");
  EXPECT_EQ(bench.count_records("END"), 1);
}

TEST_F(WcsServerRunTest, ClockFailsWhenRequestFirstSeen_ListWrittenButOne)
{
  RunBench bench(context_);
  // 停止受理之后第一次看到关闭请求时，要记下时间。
  bench.before_spin_ = [&bench]() {
      bench.is_shutdown_ = true;
      bench.system_.is_next_clock_read_failing_ = true;
      throw std::runtime_error("执行回调时的异常");
    };

  bench.run_and_expect(1);

  EXPECT_EQ(bench.spin_count_, 1);
  bench.expect_error_log("执行循环因异常结束：读时钟时注入的错误");
  bench.expect_committed();
  EXPECT_EQ(bench.count_records("VERIFY_END"), 1);
  bench.expect_verify_begin(false, "处理步骤抛出异常：执行回调时的异常");
}

// 放在最后：回调抛出异常之后，rclcpp 的关闭步骤没有做完。
TEST_F(WcsServerRunTest, ShutdownThrowsAfterCommit_OneAndMarkKept)
{
  RunBench bench(context_);
  const auto default_context = rclcpp::contexts::get_global_default_context();
  const auto handle = default_context->add_on_shutdown_callback(
    []() {throw std::runtime_error("关闭通信时注入的错误");});
  bench.run_and_expect(1);
  EXPECT_TRUE(default_context->remove_on_shutdown_callback(handle));
  bench.expect_error_log("wcs_server 关闭通信时出错：关闭通信时注入的错误");
  bench.expect_committed();
}
