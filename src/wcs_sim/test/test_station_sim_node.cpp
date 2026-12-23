// 仿真工作站节点的测试：同一进程内用真实的客户端和假的 sim_world 收发，验证名称、消息转换、
// 参数和接线。业务规则由 test_station_sim_core 等覆盖，这里不重复。

#include <gtest/gtest.h>
#include <stdlib.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "wcs_interfaces/action/station_operation.hpp"
#include "wcs_interfaces/srv/query_operation.hpp"
#include "wcs_interfaces/srv/transfer_cargo.hpp"

#include "wcs_sim/station_sim_core.hpp"
#include "wcs_sim/station_sim_node.hpp"
#include "wcs_sim/system_calls.hpp"

using std::chrono::milliseconds;
using std::chrono::steady_clock;
using wcs::sim::StationSimCore;
using wcs::sim::StationSimNode;
using wcs_interfaces::action::StationOperation;
using wcs_interfaces::srv::QueryOperation;
using wcs_interfaces::srv::TransferCargo;

namespace
{

using ActionClient = rclcpp_action::Client<StationOperation>;
using ClientGoalHandle = rclcpp_action::ClientGoalHandle<StationOperation>;
using Parameters = std::vector<rclcpp::Parameter>;
using Result = StationOperation::Result;

const char STATION[] = "STATION_A";
const char RUN[] = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char TRANSFER_SERVICE[] = "/sim_world/transfer_cargo";

/// 等待条件成立的上限。只在出错时才会等这么久。
constexpr std::chrono::seconds WAIT_LIMIT(10);

Parameters make_parameters(
  std::int64_t operation_ms, std::int64_t retry_ms, std::int64_t limit_ms)
{
  return {
    rclcpp::Parameter("operation_time_ms", operation_ms),
    rclcpp::Parameter("transfer_retry_interval_ms", retry_ms),
    rclcpp::Parameter("transfer_time_limit_ms", limit_ms)};
}

/// 与时间无关的用例使用：很快发出移货请求，并且在等待上限之内不会重发、不会到时限。
Parameters make_quick_parameters() {return make_parameters(100, 20000, 30000);}

/// 各字段取互不相同的值，填错字段时比对会失败。
StationOperation::Goal make_goal(
  const std::string & op_id, std::uint8_t op_type = StationOperation::Goal::LOAD)
{
  StationOperation::Goal goal;
  goal.op_id = op_id;
  goal.order_id = "ORDER-1";
  goal.op_type = op_type;
  goal.cargo_id = "CARGO-1";
  goal.amr_id = "AMR-1";
  goal.run_id = RUN;
  return goal;
}

template<typename FutureT>
bool is_ready(const FutureT & future)
{
  return future.wait_for(milliseconds(0)) == std::future_status::ready;
}

/// 已受理的一个目标。客户端只弱引用句柄，这里不保存它就收不到结果。
struct SentGoal
{
  ClientGoalHandle::SharedPtr handle;
  std::shared_future<ClientGoalHandle::WrappedResult> result;
};

/// 假 sim_world 收到的一次请求，应答与否由用例决定。
struct TransferRequest
{
  std::shared_ptr<rmw_request_id_t> header;
  std::shared_ptr<TransferCargo::Request> content;
  steady_clock::time_point received_at;
};

class StationSimNodeTest : public ::testing::Test
{
protected:
  static void SetUpTestSuite() {rclcpp::init(0, nullptr);}
  static void TearDownTestSuite() {rclcpp::shutdown();}

  void SetUp() override
  {
    std::string pattern = std::string(WCS_TEST_TMP_DIR) + "/station_sim_node_XXXXXX";
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    client_node_ = std::make_shared<rclcpp::Node>("test_client");
    executor_.add_node(client_node_);
    transfer_probe_ = client_node_->create_client<TransferCargo>(TRANSFER_SERVICE);
  }

  void TearDown() override
  {
    destroy_node();
    core_.reset();
    std::filesystem::remove_all(directory_);
  }

  /// 新建并启动核心，写出核对日志的开头。
  void start_core(const std::string & station_id = STATION)
  {
    const wcs::sim::DiagnosticLog ignore = {
      [](const std::string &) {}, [](const std::string &) {}};
    core_.emplace(station_id, directory_, system_, ignore);
    ASSERT_EQ(core_->start(), std::nullopt);
  }

  std::shared_ptr<StationSimNode> make_node(
    const std::string & station_id, const Parameters & parameters)
  {
    rclcpp::NodeOptions options;
    options.parameter_overrides(parameters);
    return std::make_shared<StationSimNode>(core_.value(), station_id, options);
  }

  /// 启动工作站节点和假 sim_world，等到互相可见。
  void start(const Parameters & parameters, const std::string & station_id = STATION)
  {
    transfer_service_ = client_node_->create_service<TransferCargo>(
      TRANSFER_SERVICE,
      [this](
        const std::shared_ptr<rmw_request_id_t> header,
        const std::shared_ptr<TransferCargo::Request> request) {
        requests_.push_back({header, request, steady_clock::now()});
      });
    start_without_sim_world(parameters, station_id);
    wait_until([this]() {return transfer_probe_->service_is_ready();}, "sim_world 可用");
  }

  void start_without_sim_world(
    const Parameters & parameters, const std::string & station_id = STATION)
  {
    start_core(station_id);
    node_ = make_node(station_id, parameters);
    executor_.add_node(node_);
    const std::string prefix = "/stations/" + station_id;
    action_client_ = rclcpp_action::create_client<StationOperation>(
      client_node_, prefix + "/operate");
    query_client_ = client_node_->create_client<QueryOperation>(prefix + "/query_operation");
    wait_until(
      [this]() {
        return action_client_->action_server_is_ready() && query_client_->service_is_ready();
      }, "工作站可用");
  }

  void destroy_node()
  {
    if (node_) {
      executor_.remove_node(node_);
      node_.reset();
    }
  }

  /// 处理回调直到条件成立。超时抛异常，由 gtest 记为失败并结束这个用例。
  void wait_until(const std::function<bool()> & condition, const std::string & what)
  {
    const auto deadline = steady_clock::now() + WAIT_LIMIT;
    while (!condition()) {
      if (steady_clock::now() >= deadline) {
        throw std::runtime_error("等待超时: " + what);
      }
      executor_.spin_once(milliseconds(10));
    }
  }

  void spin_for(milliseconds duration)
  {
    const auto deadline = steady_clock::now() + duration;
    while (steady_clock::now() < deadline) {
      executor_.spin_once(milliseconds(10));
    }
  }

  /// 发送一个目标，等到受理。
  SentGoal send(const StationOperation::Goal & goal)
  {
    const auto response = action_client_->async_send_goal(goal);
    wait_until([&response]() {return is_ready(response);}, "目标的受理应答");
    const ClientGoalHandle::SharedPtr handle = response.get();
    if (!handle) {
      throw std::runtime_error("目标没有被受理");
    }
    return {handle, action_client_->async_get_result(handle)};
  }

  /// 等到结果，核对外层状态为成功，并精确比对结果体。
  void expect_result(const SentGoal & goal, std::uint8_t code, const std::string & detail)
  {
    wait_until([&goal]() {return is_ready(goal.result);}, "目标的结果");
    EXPECT_EQ(goal.result.get().code, rclcpp_action::ResultCode::SUCCEEDED);
    EXPECT_EQ(goal.result.get().result->code, code);
    EXPECT_EQ(goal.result.get().result->detail, detail);
  }

  void wait_requests(std::size_t count)
  {
    wait_until([this, count]() {return requests_.size() >= count;}, "移货请求");
  }

  /// 应答第 index 次移货请求（从 0 起）。
  void answer(std::size_t index, std::uint8_t result, const std::string & detail)
  {
    TransferCargo::Response response;
    response.result = result;
    response.detail = detail;
    transfer_service_->send_response(*requests_.at(index).header, response);
  }

  void expect_query(const std::string & op_id, std::uint8_t status, const std::string & detail)
  {
    const auto request = std::make_shared<QueryOperation::Request>();
    request->op_id = op_id;
    const auto reply = query_client_->async_send_request(request).future.share();
    wait_until([&reply]() {return is_ready(reply);}, "查询应答");
    EXPECT_EQ(reply.get()->status, status);
    EXPECT_EQ(reply.get()->detail, detail);
  }

  /// 核对日志中是否有一条记录，从 kind 起到行尾与 text 相同。
  bool has_record(const std::string & text) const
  {
    std::ifstream stream(
      directory_ + "/station_sim." + STATION + ".jsonl", std::ios::binary);
    const std::string content{
      std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    return content.find("," + text + "}\n") != std::string::npos;
  }

  /// 在指定编号的工作站上完成一次装货。
  void expect_operation_works(const std::string & station_id)
  {
    start(make_quick_parameters(), station_id);
    const SentGoal goal = send(make_goal("OP-1"));
    wait_requests(1);
    EXPECT_EQ(requests_.at(0).content->from_location, station_id);
    answer(0, TransferCargo::Response::MOVED, "已移动");
    expect_result(goal, Result::SUCCEEDED, "已移动");
    expect_query(
      "OP-1", QueryOperation::Request::SUCCEEDED,
      std::string("已成功: 已移动；绑定的运行编号: ") + RUN);
  }

  bool is_action_visible(const std::string & station_id) const
  {
    const auto services = client_node_->get_service_names_and_types();
    return services.count("/stations/" + station_id + "/operate/_action/send_goal") > 0;
  }

  wcs::sim::PosixSystemCalls system_;
  std::string directory_;
  std::optional<StationSimCore> core_;  // 声明在节点之前：它必须比节点活得久
  std::vector<TransferRequest> requests_;
  rclcpp::executors::SingleThreadedExecutor executor_;
  rclcpp::Node::SharedPtr client_node_;
  // 只用来判断 sim_world 是否可见。所有节点共用一个通信参与者，它看到的与工作站看到的相同。
  rclcpp::Client<TransferCargo>::SharedPtr transfer_probe_;
  rclcpp::Service<TransferCargo>::SharedPtr transfer_service_;
  std::shared_ptr<StationSimNode> node_;
  ActionClient::SharedPtr action_client_;
  rclcpp::Client<QueryOperation>::SharedPtr query_client_;
};

}  // namespace

// 动作时长取得比默认值 1000 长：参数若没有生效，请求会提前到达。
TEST_F(StationSimNodeTest, Load_SucceedsAfterOperationTime)
{
  start(make_parameters(1300, 20000, 30000));
  const auto sent_at = steady_clock::now();
  const SentGoal goal = send(make_goal("OP-1"));
  wait_requests(1);
  EXPECT_GE(requests_.at(0).received_at - sent_at, milliseconds(1300));
  const TransferCargo::Request & request = *requests_.at(0).content;
  EXPECT_EQ(request.op_id, "OP-1");
  EXPECT_EQ(request.run_id, RUN);
  EXPECT_EQ(request.cargo_id, "CARGO-1");
  EXPECT_EQ(request.from_location, STATION);
  EXPECT_EQ(request.to_location, "AMR-1");

  answer(0, TransferCargo::Response::MOVED, "已移动");
  expect_result(goal, Result::SUCCEEDED, "已移动");
  EXPECT_EQ(requests_.size(), 1U);
  // 订单号不进移货请求，从核对日志看它有没有原样交给核心。
  EXPECT_TRUE(
    has_record(
      std::string("\"kind\":\"GOAL_RECEIVED\",\"replaced\":[],\"op_id\":\"OP-1\"") +
      ",\"request_run_id\":\"" + RUN + "\",\"order_id\":\"ORDER-1\",\"op_type\":\"LOAD\"" +
      ",\"cargo_id\":\"CARGO-1\",\"amr_id\":\"AMR-1\""));
}

TEST_F(StationSimNodeTest, Unload_FromAmrToStation)
{
  start(make_quick_parameters());
  const SentGoal goal = send(make_goal("OP-1", StationOperation::Goal::UNLOAD));
  wait_requests(1);
  EXPECT_EQ(requests_.at(0).content->from_location, "AMR-1");
  EXPECT_EQ(requests_.at(0).content->to_location, STATION);
  answer(0, TransferCargo::Response::MOVED, "已移动");
  expect_result(goal, Result::SUCCEEDED, "已移动");
}

TEST_F(StationSimNodeTest, NotMoved_FailedWithOriginalDetail)
{
  start(make_quick_parameters());
  const SentGoal goal = send(make_goal("OP-1"));
  wait_requests(1);
  const std::string detail = "货物不在来源位置，实际在 \"STATION_B\"\n";
  answer(0, TransferCargo::Response::NOT_MOVED, detail);
  expect_result(goal, Result::FAILED, detail);
}

// 在受理回调中当场答复，客户端仍能收到结果。
TEST_F(StationSimNodeTest, InvalidRunId_RejectedImmediately)
{
  start(make_quick_parameters());
  StationOperation::Goal invalid_goal = make_goal("OP-1");
  invalid_goal.run_id = "not-a-run-id";
  expect_result(send(invalid_goal), Result::REJECTED, "运行编号无效");

  // 再完整执行一个操作。它的请求都到了，前一个目标若发过请求，也一定已经收到。
  const SentGoal valid_goal = send(make_goal("OP-2"));
  wait_requests(1);
  answer(0, TransferCargo::Response::MOVED, "已移动");
  expect_result(valid_goal, Result::SUCCEEDED, "已移动");
  ASSERT_EQ(requests_.size(), 1U);
  EXPECT_EQ(requests_.at(0).content->op_id, "OP-2");
}

TEST_F(StationSimNodeTest, SameGoalWhileExecuting_BothGetSameResult)
{
  start(make_quick_parameters());
  const SentGoal first_goal = send(make_goal("OP-1"));
  wait_requests(1);
  const SentGoal second_goal = send(make_goal("OP-1"));
  EXPECT_FALSE(is_ready(first_goal.result));
  answer(0, TransferCargo::Response::MOVED, "已移动");
  expect_result(first_goal, Result::SUCCEEDED, "已移动");
  expect_result(second_goal, Result::SUCCEEDED, "已移动");
  EXPECT_EQ(requests_.size(), 1U);
}

// 后到的目标先答复：两个结果各自交给自己的目标，没有对调。
TEST_F(StationSimNodeTest, OtherGoalWhileExecuting_EachGetsItsOwnResult)
{
  start(make_quick_parameters());
  const SentGoal first_goal = send(make_goal("OP-1"));
  wait_requests(1);
  const SentGoal other_goal = send(make_goal("OP-2"));
  expect_result(other_goal, Result::REJECTED, "工作站正在执行其他操作，本次未执行");
  EXPECT_FALSE(is_ready(first_goal.result));
  answer(0, TransferCargo::Response::MOVED, "已移动");
  expect_result(first_goal, Result::SUCCEEDED, "已移动");
  EXPECT_EQ(requests_.size(), 1U);
}

// 重发间隔取得比默认值 1000 长：参数若没有生效，第二次请求会提前到达。
TEST_F(StationSimNodeTest, FirstRequestUnanswered_RetriedAndLateReplyLogged)
{
  start(make_parameters(100, 1300, 20000));
  const auto sent_at = steady_clock::now();
  const SentGoal goal = send(make_goal("OP-1"));
  wait_requests(2);
  // 从发送目标算起，包括动作时长：两次请求在路上的时间不同，直接相减可能略小于间隔。
  EXPECT_GE(requests_.at(1).received_at - sent_at, milliseconds(100 + 1300));
  EXPECT_EQ(*requests_.at(0).content, *requests_.at(1).content);

  answer(1, TransferCargo::Response::MOVED, "第二次的应答");
  expect_result(goal, Result::SUCCEEDED, "第二次的应答");

  answer(0, TransferCargo::Response::NOT_MOVED, "第一次的应答");
  const std::string reply_record =
    "\"kind\":\"TRANSFER_REPLY\",\"replaced\":[],\"op_id\":\"OP-1\"";
  wait_until(
    [this, &reply_record]() {
      return has_record(
        reply_record + ",\"call_no\":1,\"result\":2,\"detail\":\"第一次的应答\"");
    }, "第 1 次调用的应答记录");
  EXPECT_TRUE(
    has_record(reply_record + ",\"call_no\":2,\"result\":1,\"detail\":\"第二次的应答\""));
  // 重发同一个目标，得到的是保存下来的结果，由此看出它没有被迟到的应答改动。
  expect_result(send(make_goal("OP-1")), Result::SUCCEEDED, "第二次的应答");
}

// 时限取得比默认值 5000 短：参数若没有生效，结果会晚到。
TEST_F(StationSimNodeTest, NeverAnswered_FaultAfterTimeLimit)
{
  start(make_parameters(100, 400, 1500));
  const auto sent_at = steady_clock::now();
  expect_result(send(make_goal("OP-1")), Result::FAULT, "无法确认货物是否已移动");
  const auto elapsed = steady_clock::now() - sent_at;
  EXPECT_GE(elapsed, milliseconds(100 + 1500));
  EXPECT_LT(elapsed, milliseconds(5000));
}

TEST_F(StationSimNodeTest, NoSimWorld_FailedWithoutRequest)
{
  // 前一个用例的假服务可能还没有从通信图中消失。
  wait_until([this]() {return !transfer_probe_->service_is_ready();}, "sim_world 消失");
  start_without_sim_world(make_quick_parameters());
  expect_result(
    send(make_goal("OP-1")), Result::FAILED, "sim_world 不可用，未发出移货请求");
}

TEST_F(StationSimNodeTest, CancelWhileExecuting_RejectedAndOperationContinues)
{
  start(make_quick_parameters());
  const SentGoal goal = send(make_goal("OP-1"));
  wait_requests(1);
  const auto response = action_client_->async_cancel_goal(goal.handle);
  wait_until([&response]() {return is_ready(response);}, "取消应答");
  EXPECT_EQ(response.get()->return_code, ActionClient::CancelResponse::ERROR_REJECTED);
  EXPECT_FALSE(is_ready(goal.result));
  answer(0, TransferCargo::Response::MOVED, "已移动");
  expect_result(goal, Result::SUCCEEDED, "已移动");
}

TEST_F(StationSimNodeTest, Query_FollowsOperation)
{
  start(make_quick_parameters());
  const std::string bound = std::string("；绑定的运行编号: ") + RUN;
  const SentGoal goal = send(make_goal("OP-1"));
  wait_requests(1);
  expect_query("OP-1", QueryOperation::Request::RUNNING, "正在执行" + bound);
  answer(0, TransferCargo::Response::MOVED, "已移动");
  expect_result(goal, Result::SUCCEEDED, "已移动");
  expect_query("OP-1", QueryOperation::Request::SUCCEEDED, "已成功: 已移动" + bound);
  expect_query(
    "OP-2", QueryOperation::Request::NOT_FOUND, "本工作站的操作表中没有这个操作号" + bound);
}

// 只有核对日志中的写法被替换，发给 sim_world 的操作号保持收到的原字节。
TEST_F(StationSimNodeTest, InvalidUtf8OpId_ReplacedInLogOnly)
{
  start(make_quick_parameters());
  const std::string op_id = "OP\xFF";
  const SentGoal goal = send(make_goal(op_id));
  wait_requests(1);
  EXPECT_EQ(requests_.at(0).content->op_id, op_id);
  EXPECT_TRUE(
    has_record(
      std::string("\"kind\":\"GOAL_RECEIVED\",\"replaced\":[\"op_id\"]") +
      ",\"op_id\":\"OP\xEF\xBF\xBD\",\"request_run_id\":\"" + RUN +
      "\",\"order_id\":\"ORDER-1\",\"op_type\":\"LOAD\"" +
      ",\"cargo_id\":\"CARGO-1\",\"amr_id\":\"AMR-1\""));
  answer(0, TransferCargo::Response::MOVED, "已移动");
  expect_result(goal, Result::SUCCEEDED, "已移动");
}

// 进程退出时，调用方应当看到“已受理没有结果”（04 第 4.7 节）。
TEST_F(StationSimNodeTest, DestroyedWhileExecuting_NoResultSent)
{
  // 动作时长同时留出时间，让取结果的请求先到达动作服务器：没有到达时，补发的结果不会发出，
  // 这个用例会误通过。
  start(make_parameters(300, 20000, 30000));
  const SentGoal goal = send(make_goal("OP-1"));
  wait_requests(1);
  ASSERT_FALSE(is_ready(goal.result));

  const std::weak_ptr<StationSimNode> destroyed_node = node_;
  destroy_node();
  ASSERT_TRUE(destroyed_node.expired());
  spin_for(milliseconds(1000));
  EXPECT_FALSE(is_ready(goal.result));
}

TEST_F(StationSimNodeTest, InvalidParameter_ConstructionThrowsAndStationNotVisible)
{
  start_core();
  for (const std::string name :
    {"operation_time_ms", "transfer_retry_interval_ms", "transfer_time_limit_ms"})
  {
    for (const std::int64_t value : {0, 3600001}) {
      EXPECT_THROW(
        make_node(STATION, {rclcpp::Parameter(name, value)}),
        rclcpp::exceptions::InvalidParameterValueException) << name << "=" << value;
    }
    EXPECT_THROW(
      make_node(STATION, {rclcpp::Parameter(name, std::string("1000"))}),
      rclcpp::exceptions::InvalidParameterTypeException) << name;
  }
  spin_for(milliseconds(200));
  EXPECT_FALSE(is_action_visible(STATION));

  // 对照：同一个核心还能用来建立合法的节点，并且这时能在通信图中看到它。
  node_ = make_node(STATION, {});
  executor_.add_node(node_);
  wait_until([this]() {return is_action_visible(STATION);}, "动作服务出现");
}

TEST_F(StationSimNodeTest, ParametersNotSet_DefaultsUsedAndReadOnly)
{
  start_core();
  const auto node = make_node(STATION, {});
  const Parameters defaults = make_parameters(1000, 1000, 5000);
  for (const rclcpp::Parameter & expected : defaults) {
    const std::string name = expected.get_name();
    EXPECT_EQ(node->get_parameter(name), expected) << name;
    EXPECT_FALSE(node->set_parameter(rclcpp::Parameter(name, 2000)).successful) << name;
    EXPECT_EQ(node->get_parameter(name), expected) << name;
  }
}

TEST_F(StationSimNodeTest, ShortestStationId_OperationWorks)
{
  expect_operation_works("_");
}

TEST_F(StationSimNodeTest, LongestStationId_OperationWorks)
{
  expect_operation_works(std::string(64, 'S'));
}
