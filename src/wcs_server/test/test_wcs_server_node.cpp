// 编排节点的测试：同一进程内用真实的客户端、订阅端和动作服务器收发（07 第 1 节“单节点”）。
// 核对名称、QoS、消息转换和接线；业务规则由不依赖 ROS 的测试覆盖。不代替集成测试（L3）。

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "rclcpp/rclcpp.hpp"
#include "wcs_interfaces/action/station_operation.hpp"
#include "wcs_interfaces/msg/device_status.hpp"
#include "wcs_interfaces/msg/order_event.hpp"
#include "wcs_interfaces/msg/system_status.hpp"
#include "wcs_interfaces/srv/cancel_order.hpp"
#include "wcs_interfaces/srv/get_amr.hpp"
#include "wcs_interfaces/srv/get_order.hpp"
#include "wcs_interfaces/srv/release_amr.hpp"
#include "wcs_interfaces/srv/resolve_order.hpp"
#include "wcs_interfaces/srv/submit_order.hpp"

#include "device_servers.hpp"
#include "driver_test_bench.hpp"
#include "event_processor_bench.hpp"
#include "fake_ports.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_server/device_config.hpp"
#include "wcs_server/server_loop.hpp"
#include "wcs_server/wcs_server_node.hpp"

using nav2_msgs::action::NavigateToPose;
using std::chrono::milliseconds;
using std::chrono::seconds;
using std::chrono::steady_clock;
using wcs::core::StationRole;
using wcs::server::LoopPorts;
using wcs::server::NodeSettings;
using wcs::server::StationConfig;
using wcs::server::StationPose;
using wcs::server::WcsServerNode;
using wcs::server::WriteLog;
using wcs_interfaces::action::StationOperation;
using wcs_interfaces::msg::DeviceStatus;
using wcs_interfaces::msg::OrderEvent;
using wcs_interfaces::msg::SystemStatus;
using wcs_interfaces::srv::CancelOrder;
using wcs_interfaces::srv::GetAmr;
using wcs_interfaces::srv::GetOrder;
using wcs_interfaces::srv::ReleaseAmr;
using wcs_interfaces::srv::ResolveOrder;
using wcs_interfaces::srv::SubmitOrder;

namespace
{

const char RUN_ID[] = "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b";
const char MISSING_ORDER[] = "ORD-000009";

/// 确认“没有发生”时的收发时长。
constexpr milliseconds QUIET_TIME(300);

/// 确认“没有轮询”的时长，比默认的 1 秒轮询周期长。
constexpr milliseconds MORE_THAN_ONE_PERIOD(1200);

/// 一条运行日志。
struct LogLine
{
  int severity;
  std::string text;
};

/// 在它存在期间截取日志器 wcs_server 的日志，析构时换回原来的处理函数。
/// 处理函数只能是普通函数，所以内容放在静态成员里；同一时刻只能有一个本类的对象。
class LogCapture
{
public:
  LogCapture()
  : previous_(rcutils_logging_get_output_handler())
  {
    lines_.clear();
    rcutils_logging_set_output_handler(&LogCapture::handle);
  }

  ~LogCapture()
  {
    rcutils_logging_set_output_handler(previous_);
  }

  LogCapture(const LogCapture &) = delete;
  LogCapture & operator=(const LogCapture &) = delete;

  const std::vector<LogLine> & lines() const {return lines_;}

private:
  static void handle(
    const rcutils_log_location_t *, int severity, const char * name,
    rcutils_time_point_value_t, const char * format, va_list * arguments)
  {
    if (std::string(name) != "wcs_server") {
      return;
    }
    // vsnprintf 会用掉参数列表，先量长度的那一次用副本。
    va_list copy;
    va_copy(copy, *arguments);
    const int length = std::vsnprintf(nullptr, 0, format, copy);
    va_end(copy);
    std::vector<char> buffer(static_cast<std::size_t>(length) + 1);
    std::vsnprintf(buffer.data(), buffer.size(), format, *arguments);
    lines_.push_back(LogLine{severity, std::string(buffer.data())});
  }

  static std::vector<LogLine> lines_;
  rcutils_logging_output_handler_t previous_;
};

std::vector<LogLine> LogCapture::lines_;

bool starts_with(const std::string & text, const std::string & prefix)
{
  return text.rfind(prefix, 0) == 0;
}

/// ROS 定时器所用时钟的读数，理由同 test_ros_timer_ports：steady_clock 会受系统校时微调。
std::chrono::nanoseconds ros_steady_now()
{
  return std::chrono::nanoseconds(rclcpp::Clock(RCL_STEADY_TIME).now().nanoseconds());
}

SubmitOrder::Request make_submit_request()
{
  SubmitOrder::Request request;
  request.client_request_id = "request-1";
  request.source_station = "station_1";
  request.dest_station = "station_2";
  request.cargo_id = "cargo_1";
  return request;
}

GetOrder::Request make_order_query(const std::string & order_id)
{
  GetOrder::Request request;
  request.order_id = order_id;
  return request;
}

ReleaseAmr::Request make_release_request()
{
  ReleaseAmr::Request request;
  request.amr_id = "robot1";
  return request;
}

/// 核验 MISSING_ORDER。
ResolveOrder::Request make_missing_resolve()
{
  ResolveOrder::Request request;
  request.order_id = MISSING_ORDER;
  request.cargo_location = ResolveOrder::Request::CARGO_AT_SOURCE;
  request.device_stopped = true;
  return request;
}

/// 夹具。每个用例先按需要修改 settings_、options_，再调用 start_node。
///
/// 销毁的次序是：执行器（基类的 TearDown）、被测节点、动作服务器、其余成员。
class WcsServerNodeTest : public DriverTestBench
{
protected:
  WcsServerNodeTest()
  : kernel_(orchestrator_, script_),
    settings_{RUN_ID, {}, seconds(1), seconds(1)},
    client_node_(std::make_shared<rclcpp::Node>("client_node")),
    silent_node_(std::make_shared<rclcpp::Node>("silent_node"))
  {
    settings_.devices.stations = {
      StationConfig{"station_1", StationRole{true, false}, StationPose{1.5, -2.25, 0.8}},
      StationConfig{"station_2", StationRole{false, true}, StationPose{-4.0, 7.5, -2.1}}};
    settings_.devices.amr_ids = {"robot1"};
    wcs::core::CoreParams params;
    params.nav_backoff_sec = 1;
    EXPECT_TRUE(orchestrator_.configure(params));
    EXPECT_FALSE(
      wcs::server::register_devices(orchestrator_, settings_.devices).has_value());

    submit_ = client_node_->create_client<SubmitOrder>("/wcs/submit_order");
    cancel_ = client_node_->create_client<CancelOrder>("/wcs/cancel_order");
    resolve_ = client_node_->create_client<ResolveOrder>("/wcs/resolve_order");
    release_ = client_node_->create_client<ReleaseAmr>("/wcs/release_amr");
    get_order_ = client_node_->create_client<GetOrder>("/wcs/get_order");
    get_amr_ = client_node_->create_client<GetAmr>("/wcs/get_amr");

    // 深度大于发布端，一次处理中连续的几条都能收到。
    const rclcpp::QoS stream_qos = rclcpp::QoS(100).reliable();
    event_subscription_ = server_node_->create_subscription<OrderEvent>(
      "/wcs/order_events", stream_qos,
      [this](const OrderEvent & message) {events_.push_back(message);});
    device_subscription_ = server_node_->create_subscription<DeviceStatus>(
      "/wcs/device_status", stream_qos,
      [this](const DeviceStatus & message) {device_statuses_.push_back(message);});
  }

  void start_node()
  {
    node_ = std::make_shared<WcsServerNode>(
      settings_, kernel_, orchestrator_.resources().stations(), recorder_,
      [this]() {on_read_flag_(); return is_shutdown_;}, options_);
    executor_.add_node(node_);
  }

  /// 订阅系统状态，与发布端使用相同的 QoS（05 第 1.3 节）。
  void subscribe_system_status()
  {
    status_subscription_ = server_node_->create_subscription<SystemStatus>(
      "/wcs/system_status", rclcpp::QoS(1).reliable().transient_local(),
      [this](const SystemStatus & message) {system_statuses_.push_back(message);});
  }

  /// 按执行循环的做法收发，直到条件成立；超过上限返回 false。
  bool run_until(const std::function<bool()> & condition)
  {
    return spin_until(
      [this, &condition]() {
        node_->run_between_callbacks();
        return condition();
      });
  }

  /// 按执行循环的做法收发一段固定的时间。
  void run_for(milliseconds duration)
  {
    const auto deadline = steady_clock::now() + duration;
    while (steady_clock::now() < deadline) {
      node_->run_between_callbacks();
      executor_.spin_once(milliseconds(10));
    }
  }

  /// 发送一个请求，不等应答。
  template<typename ServiceT>
  void send(rclcpp::Client<ServiceT> & client, const typename ServiceT::Request & request)
  {
    ASSERT_TRUE(run_until([&client]() {return client.service_is_ready();}));
    client.async_send_request(std::make_shared<typename ServiceT::Request>(request));
  }

  /// 取一个应答，没有时返回 std::nullopt。客户端的节点不在执行器中，应答只会从这里取走，
  /// 所以取到几次就是服务端发了几次。
  template<typename ServiceT>
  std::optional<typename ServiceT::Response> take_reply(rclcpp::Client<ServiceT> & client)
  {
    typename ServiceT::Response response;
    rmw_request_id_t header;
    if (!client.take_response(response, header)) {
      return std::nullopt;
    }
    return response;
  }

  /// 发送一个请求并等到应答。没有等到时记为失败，返回空的应答。
  template<typename ServiceT>
  typename ServiceT::Response call(
    rclcpp::Client<ServiceT> & client, const typename ServiceT::Request & request)
  {
    send<ServiceT>(client, request);
    std::optional<typename ServiceT::Response> reply;
    EXPECT_TRUE(
      run_until(
        [this, &client, &reply]() {
          reply = take_reply<ServiceT>(client);
          return reply.has_value();
        })) << client.get_service_name();
    return reply.value_or(typename ServiceT::Response());
  }

  /// 等到事件话题的订阅已经匹配：匹配之前发布的事件会丢。
  /// 解除一台不在隔离中的车，每次产生一条事件；收到第一条之后清空列表。
  void wait_event_flow()
  {
    const auto deadline = steady_clock::now() + seconds(10);
    while (events_.empty()) {
      ASSERT_LT(steady_clock::now(), deadline);
      call<ReleaseAmr>(*release_, make_release_request());
      run_for(milliseconds(100));
    }
    events_.clear();
  }

  /// 启动三个动作服务器和轮询，等到三台设备都在线。
  /// @param nav_node 导航服务器所在的节点
  void bring_up_devices(rclcpp::Node & nav_node)
  {
    nav_server_ = std::make_unique<NavServer>(nav_node, "robot1");
    source_server_ = std::make_unique<OperateServer>(*server_node_, "station_1");
    dest_server_ = std::make_unique<OperateServer>(*server_node_, "station_2");
    node_->start_polling();
    ASSERT_TRUE(
      run_until(
        [this]() {
          return is_online("robot1") && is_online("station_1") && is_online("station_2");
        }));
  }

  /// 最近一次收到的设备状态，没有收到过时为空。
  std::optional<DeviceStatus> last_status(const std::string & device_id) const
  {
    std::optional<DeviceStatus> last;
    for (const DeviceStatus & status : device_statuses_) {
      if (status.device_id == device_id) {
        last = status;
      }
    }
    return last;
  }

  bool is_online(const std::string & device_id) const
  {
    const std::optional<DeviceStatus> status = last_status(device_id);
    return status.has_value() && status->online;
  }

  /// 收到的事件中，触发源为 trigger 的。
  std::vector<OrderEvent> events_of(const std::string & trigger) const
  {
    std::vector<OrderEvent> found;
    for (const OrderEvent & event : events_) {
      if (event.trigger == trigger) {
        found.push_back(event);
      }
    }
    return found;
  }

  /// 从现在起第二次“copy before”开始，复制内核状态都抛出异常。处理一个核验请求时，
  /// 前两次复制是处理前、处理后，第三次（第二个“copy before”）是为应答读取订单。
  void fail_from_second_copy_before()
  {
    script_.on_call = [this, count = 0](const std::string & line) mutable {
        if (line == "copy before" && ++count >= 2) {
          throw std::runtime_error("注入的错误");
        }
      };
  }

  void stop_failing()
  {
    script_.on_call = [](const std::string &) {};
  }

  wcs::core::Orchestrator orchestrator_;
  PortScript script_;
  FakeKernel kernel_;
  bool is_shutdown_ = false;
  std::function<void()> on_read_flag_ = []() {};  // 每次读关闭标志时调用
  NodeSettings settings_;
  rclcpp::NodeOptions options_;

  std::vector<OrderEvent> events_;
  std::vector<DeviceStatus> device_statuses_;
  std::vector<SystemStatus> system_statuses_;
  rclcpp::Subscription<OrderEvent>::SharedPtr event_subscription_;
  rclcpp::Subscription<DeviceStatus>::SharedPtr device_subscription_;
  rclcpp::Subscription<SystemStatus>::SharedPtr status_subscription_;

  rclcpp::Node::SharedPtr client_node_;  // 不加入执行器，理由见 take_reply
  rclcpp::Client<SubmitOrder>::SharedPtr submit_;
  rclcpp::Client<CancelOrder>::SharedPtr cancel_;
  rclcpp::Client<ResolveOrder>::SharedPtr resolve_;
  rclcpp::Client<ReleaseAmr>::SharedPtr release_;
  rclcpp::Client<GetOrder>::SharedPtr get_order_;
  rclcpp::Client<GetAmr>::SharedPtr get_amr_;

  rclcpp::Node::SharedPtr silent_node_;  // 不加入执行器：上面的服务器看得到，但不应答
  std::unique_ptr<NavServer> nav_server_;
  std::unique_ptr<OperateServer> source_server_;
  std::unique_ptr<OperateServer> dest_server_;
  std::shared_ptr<WcsServerNode> node_;  // 声明在最后，先于动作服务器释放
};

}  // namespace

TEST_F(WcsServerNodeTest, Endpoints_NamesTypesAndQos)
{
  start_node();

  // 只查被测节点提供的服务：测试自己的客户端也会让服务名出现在全局列表中。
  std::map<std::string, std::vector<std::string>> services;
  ASSERT_TRUE(
    spin_until(
      [this, &services]() {
        services.clear();
        for (const auto & entry :
        client_node_->get_service_names_and_types_by_node("wcs_server", "/"))
        {
          if (starts_with(entry.first, "/wcs/")) {
            services.insert(entry);
          }
        }
        return services.size() >= 6u;
      }));
  const std::map<std::string, std::vector<std::string>> expected_services = {
    {"/wcs/submit_order", {"wcs_interfaces/srv/SubmitOrder"}},
    {"/wcs/cancel_order", {"wcs_interfaces/srv/CancelOrder"}},
    {"/wcs/resolve_order", {"wcs_interfaces/srv/ResolveOrder"}},
    {"/wcs/release_amr", {"wcs_interfaces/srv/ReleaseAmr"}},
    {"/wcs/get_order", {"wcs_interfaces/srv/GetOrder"}},
    {"/wcs/get_amr", {"wcs_interfaces/srv/GetAmr"}}};
  EXPECT_EQ(services, expected_services);

  struct TopicCase
  {
    std::string name;
    std::string type;
    rclcpp::DurabilityPolicy durability;
  };
  const std::vector<TopicCase> topics = {
    {"/wcs/order_events", "wcs_interfaces/msg/OrderEvent", rclcpp::DurabilityPolicy::Volatile},
    {"/wcs/device_status", "wcs_interfaces/msg/DeviceStatus",
      rclcpp::DurabilityPolicy::Volatile},
    {"/wcs/system_status", "wcs_interfaces/msg/SystemStatus",
      rclcpp::DurabilityPolicy::TransientLocal}};
  for (const TopicCase & topic : topics) {
    SCOPED_TRACE(topic.name);
    ASSERT_TRUE(
      spin_until(
        [this, &topic]() {return client_node_->count_publishers(topic.name) >= 1u;}));
    const auto publishers = client_node_->get_publishers_info_by_topic(topic.name);
    ASSERT_EQ(publishers.size(), 1u);
    EXPECT_EQ(publishers[0].node_name(), "wcs_server");
    EXPECT_EQ(publishers[0].topic_type(), topic.type);
    EXPECT_EQ(publishers[0].qos_profile().reliability(), rclcpp::ReliabilityPolicy::Reliable);
    EXPECT_EQ(publishers[0].qos_profile().durability(), topic.durability);
  }
}

TEST_F(WcsServerNodeTest, SixServices_EachRepliedExactlyOnce)
{
  start_node();

  const auto submitted = call<SubmitOrder>(*submit_, make_submit_request());
  EXPECT_EQ(submitted.outcome, SubmitOrder::Response::OUTCOME_PROCESSED);
  EXPECT_TRUE(submitted.accepted);
  EXPECT_EQ(submitted.reason_code, "NONE");
  EXPECT_EQ(submitted.order_id, ORDER_1);

  const auto order = call<GetOrder>(*get_order_, make_order_query(ORDER_1));
  EXPECT_TRUE(order.found);
  EXPECT_EQ(order.state, "QUEUED");

  GetAmr::Request amr_query;
  amr_query.amr_id = "robot1";
  const auto amr = call<GetAmr>(*get_amr_, amr_query);
  EXPECT_TRUE(amr.found);
  EXPECT_EQ(amr.state, "AVAILABLE");
  EXPECT_FALSE(amr.online);

  CancelOrder::Request cancel;
  cancel.order_id = ORDER_1;
  const auto canceled = call<CancelOrder>(*cancel_, cancel);
  EXPECT_EQ(canceled.outcome, CancelOrder::Response::OUTCOME_PROCESSED);
  EXPECT_TRUE(canceled.accepted);
  EXPECT_EQ(canceled.reason_code, "NONE");

  ResolveOrder::Request resolve = make_missing_resolve();
  resolve.order_id = ORDER_1;
  const auto resolved = call<ResolveOrder>(*resolve_, resolve);
  EXPECT_EQ(resolved.outcome, ResolveOrder::Response::OUTCOME_PROCESSED);
  EXPECT_FALSE(resolved.accepted);
  EXPECT_EQ(resolved.reason_code, "ORDER_ALREADY_ENDED");
  EXPECT_EQ(resolved.new_state, "CANCELED");

  const auto released = call<ReleaseAmr>(*release_, make_release_request());
  EXPECT_EQ(released.outcome, ReleaseAmr::Response::OUTCOME_PROCESSED);
  EXPECT_FALSE(released.accepted);
  EXPECT_EQ(released.reason_code, "AMR_NOT_QUARANTINED");

  run_for(QUIET_TIME);
  EXPECT_FALSE(take_reply<SubmitOrder>(*submit_).has_value());
  EXPECT_FALSE(take_reply<GetOrder>(*get_order_).has_value());
  EXPECT_FALSE(take_reply<GetAmr>(*get_amr_).has_value());
  EXPECT_FALSE(take_reply<CancelOrder>(*cancel_).has_value());
  EXPECT_FALSE(take_reply<ResolveOrder>(*resolve_).has_value());
  EXPECT_FALSE(take_reply<ReleaseAmr>(*release_).has_value());
}

TEST_F(WcsServerNodeTest, ReplyPreparationFails_NoReplyAndStopped)
{
  start_node();
  subscribe_system_status();
  fail_from_second_copy_before();

  send<ResolveOrder>(*resolve_, make_missing_resolve());
  ASSERT_TRUE(
    run_until(
      [this]() {return !system_statuses_.empty() && system_statuses_.back().stopped;}));
  EXPECT_EQ(
    system_statuses_.back().stop_trigger,
    "输入“对外输出”，步骤“发送服务 /wcs/resolve_order 的应答”");
  run_for(QUIET_TIME);
  EXPECT_FALSE(take_reply<ResolveOrder>(*resolve_).has_value());

  // 只有那一次没有应答，停止受理之后查询照常回答。
  stop_failing();
  const auto order = call<GetOrder>(*get_order_, make_order_query(MISSING_ORDER));
  EXPECT_FALSE(order.found);
  EXPECT_TRUE(order.unavailable_fields.empty());
}

TEST_F(WcsServerNodeTest, PollRound_DeviceStatusPublished)
{
  start_node();
  bring_up_devices(*server_node_);

  const std::map<std::string, std::string> protocols = {
    {"robot1", "nav2"}, {"station_1", "ros2_action"}, {"station_2", "ros2_action"}};
  for (const auto & entry : protocols) {
    SCOPED_TRACE(entry.first);
    const std::optional<DeviceStatus> status = last_status(entry.first);
    ASSERT_TRUE(status.has_value());
    EXPECT_EQ(status->protocol, entry.second);
    EXPECT_EQ(status->state, DeviceStatus::READY);
    EXPECT_TRUE(status->online);
    EXPECT_TRUE(status->ready);
    EXPECT_EQ(status->current_op_id, "");
    EXPECT_TRUE(status->unavailable_fields.empty());
  }
}

TEST_F(WcsServerNodeTest, LateSubscriber_GetsLastSystemStatus)
{
  start_node();
  node_->publish_initial_status();
  is_shutdown_ = true;
  EXPECT_FALSE(node_->run_between_callbacks());

  subscribe_system_status();
  ASSERT_TRUE(run_until([this]() {return !system_statuses_.empty();}));
  run_for(QUIET_TIME);
  ASSERT_EQ(system_statuses_.size(), 1u);
  EXPECT_EQ(system_statuses_[0].run_id, RUN_ID);
  EXPECT_TRUE(system_statuses_[0].shutting_down);
  EXPECT_FALSE(system_statuses_[0].stopped);
}

TEST_F(WcsServerNodeTest, SimTime_EventStampIsSystemTime)
{
  options_.parameter_overrides({rclcpp::Parameter("use_sim_time", true)});
  start_node();
  // 节点时钟确实在用仿真时间：没有 /clock，读数一直是 0。
  ASSERT_EQ(node_->now().nanoseconds(), 0);
  wait_event_flow();

  const rclcpp::Time before = rclcpp::Clock(RCL_SYSTEM_TIME).now();
  call<SubmitOrder>(*submit_, make_submit_request());
  ASSERT_TRUE(run_until([this]() {return !events_of("OrderSubmitted").empty();}));
  const rclcpp::Time after = rclcpp::Clock(RCL_SYSTEM_TIME).now();

  const rclcpp::Time stamp(events_of("OrderSubmitted")[0].stamp, RCL_SYSTEM_TIME);
  EXPECT_GE(stamp.nanoseconds(), before.nanoseconds());
  EXPECT_LE(stamp.nanoseconds(), after.nanoseconds());
}

TEST_F(WcsServerNodeTest, Order_NavGoalThenLoadReachDevices)
{
  start_node();
  bring_up_devices(*server_node_);
  EXPECT_TRUE(call<SubmitOrder>(*submit_, make_submit_request()).accepted);

  ASSERT_TRUE(run_until([this]() {return !nav_server_->handles_.empty();}));
  nav_server_->handles_.at(0)->succeed(std::make_shared<NavigateToPose::Result>());
  ASSERT_TRUE(run_until([this]() {return !source_server_->goals_.empty();}));
  run_for(QUIET_TIME);

  ASSERT_EQ(nav_server_->goals_.size(), 1u);
  EXPECT_EQ(nav_server_->goals_[0].pose.pose.position.x, 1.5);
  EXPECT_EQ(nav_server_->goals_[0].pose.pose.position.y, -2.25);
  ASSERT_EQ(source_server_->goals_.size(), 1u);
  const StationOperation::Goal & load = source_server_->goals_[0];
  EXPECT_EQ(load.op_id, LOAD_1);
  EXPECT_EQ(load.run_id, RUN_ID);
  EXPECT_EQ(load.order_id, ORDER_1);
  EXPECT_EQ(load.cargo_id, "cargo_1");
  EXPECT_EQ(load.amr_id, "robot1");
  EXPECT_EQ(load.op_type, StationOperation::Goal::LOAD);
  EXPECT_TRUE(dest_server_->goals_.empty());
}

TEST_F(WcsServerNodeTest, NavAborted_SecondGoalAfterBackoff)
{
  start_node();
  wait_event_flow();
  bring_up_devices(*server_node_);
  EXPECT_TRUE(call<SubmitOrder>(*submit_, make_submit_request()).accepted);

  ASSERT_TRUE(run_until([this]() {return !nav_server_->handles_.empty();}));
  const auto aborted_at = ros_steady_now();
  nav_server_->handles_.at(0)->abort(std::make_shared<NavigateToPose::Result>());
  ASSERT_TRUE(run_until([this]() {return nav_server_->goals_.size() >= 2u;}));
  // 只断言下限：执行器繁忙时可能晚到。
  EXPECT_GE(ros_steady_now() - aborted_at, seconds(1));
  EXPECT_TRUE(run_until([this]() {return !events_of("TimerFired").empty();}));
}

TEST_F(WcsServerNodeTest, NoGoalResponse_AlarmPublished)
{
  start_node();
  wait_event_flow();
  bring_up_devices(*silent_node_);
  EXPECT_TRUE(call<SubmitOrder>(*submit_, make_submit_request()).accepted);

  ASSERT_TRUE(run_until([this]() {return !events_of("GoalResponsePending").empty();}));
  run_for(QUIET_TIME);
  const std::vector<OrderEvent> alarms = events_of("GoalResponsePending");
  ASSERT_EQ(alarms.size(), 1u);
  EXPECT_EQ(alarms[0].kind, OrderEvent::KIND_ALARM);
  EXPECT_EQ(alarms[0].order_id, ORDER_1);
  EXPECT_EQ(alarms[0].trigger_op_id, NAV_1);
  EXPECT_TRUE(nav_server_->goals_.empty());
}

TEST_F(WcsServerNodeTest, NegativePollPeriod_ThrowsAndNoPolling)
{
  settings_.device_poll_period = seconds(-1);
  start_node();
  EXPECT_THROW(node_->start_polling(), std::invalid_argument);
  run_for(MORE_THAN_ONE_PERIOD);
  EXPECT_TRUE(device_statuses_.empty());
}

TEST_F(WcsServerNodeTest, ShutdownRequested_NoticePublished)
{
  start_node();
  wait_event_flow();
  is_shutdown_ = true;
  EXPECT_FALSE(node_->run_between_callbacks());
  ASSERT_TRUE(spin_until([this]() {return !events_.empty();}));

  EXPECT_FALSE(node_->run_between_callbacks());
  spin_quiet_period();
  ASSERT_EQ(events_.size(), 1u);
  EXPECT_EQ(events_[0].trigger, "ShuttingDown");
  EXPECT_EQ(events_[0].kind, OrderEvent::KIND_SYSTEM);
  EXPECT_EQ(events_[0].run_id, RUN_ID);
}

TEST_F(WcsServerNodeTest, ContextInvalid_StoppedOnceAndContinues)
{
  start_node();
  rclcpp::shutdown();
  // 在 shutdown 之后才换：它会把日志的处理函数重置成默认的。
  const LogCapture capture;

  EXPECT_TRUE(node_->run_between_callbacks());
  ASSERT_EQ(capture.lines().size(), 1u);
  EXPECT_EQ(capture.lines()[0].severity, RCUTILS_LOG_SEVERITY_ERROR);
  EXPECT_NE(
    capture.lines()[0].text.find("没有关闭请求，通信上下文却已经失效"), std::string::npos);

  EXPECT_TRUE(node_->run_between_callbacks());
  EXPECT_EQ(capture.lines().size(), 1u);
}

// 不先调用 wait_event_flow：它会用掉事件编号，停止受理报警的 seq 就不是 1 了。
TEST_F(WcsServerNodeTest, Logs_LevelsMapped)
{
  start_node();
  const LogCapture capture;
  fail_from_second_copy_before();

  send<ResolveOrder>(*resolve_, make_missing_resolve());
  ASSERT_TRUE(run_until([&capture]() {return capture.lines().size() >= 2u;}));
  EXPECT_EQ(capture.lines()[0].severity, RCUTILS_LOG_SEVERITY_ERROR);
  EXPECT_EQ(
    capture.lines()[0].text, "发送服务 /wcs/resolve_order 的应答时出现内部错误：注入的错误");
  EXPECT_EQ(capture.lines()[1].severity, RCUTILS_LOG_SEVERITY_ERROR);
  EXPECT_TRUE(starts_with(capture.lines()[1].text, "报警（seq 1，SystemStopped）"));

  call<GetOrder>(*get_order_, make_order_query(MISSING_ORDER));
  ASSERT_EQ(capture.lines().size(), 3u);
  EXPECT_EQ(capture.lines()[2].severity, RCUTILS_LOG_SEVERITY_WARN);
  EXPECT_TRUE(
    starts_with(capture.lines()[2].text, "系统已经停止受理，又出现一个原因，首个原因不变。"));

  stop_failing();
  nav_server_ = std::make_unique<NavServer>(*server_node_, "robot1");
  node_->start_polling();
  ASSERT_TRUE(run_until([&capture]() {return capture.lines().size() >= 4u;}));
  EXPECT_EQ(capture.lines()[3].severity, RCUTILS_LOG_SEVERITY_INFO);
  EXPECT_EQ(
    capture.lines()[3].text, "系统已停止受理，只记录：DeviceOnline device_id=\"robot1\"");
}

TEST_F(WcsServerNodeTest, ServiceCallbackThrows_LoopRecoversAndAnswers)
{
  start_node();
  ASSERT_TRUE(
    run_until(
      [this]() {return get_order_->service_is_ready() && cancel_->service_is_ready();}));

  // 服务回调清队列时要查关闭标志，让收发期间的第一次查询抛出异常：
  // 这个异常不在外壳的保护范围内，会穿过服务回调和 spin_once。
  bool is_in_spin = false;
  bool is_thrown = false;
  on_read_flag_ = [&]() {
      if (is_in_spin && !is_thrown) {
        is_thrown = true;
        throw std::runtime_error("注入的错误");
      }
    };
  Lines logs;
  Lines replies;
  bool is_second_sent = false;
  const auto deadline = steady_clock::now() + seconds(10);
  get_order_->async_send_request(
    std::make_shared<GetOrder::Request>(make_order_query(MISSING_ORDER)));

  run_server_loop(
    node_->shell(), LoopPorts{
    [&]() {
      is_in_spin = true;
      try {
        executor_.spin_once(milliseconds(10));
      } catch (...) {
        is_in_spin = false;
        throw;
      }
      is_in_spin = false;
      if (is_thrown && !is_second_sent) {
        is_second_sent = true;
        get_order_->async_send_request(
          std::make_shared<GetOrder::Request>(make_order_query(MISSING_ORDER)));
        CancelOrder::Request cancel;
        cancel.order_id = MISSING_ORDER;
        cancel_->async_send_request(std::make_shared<CancelOrder::Request>(cancel));
      }
      if (take_reply<GetOrder>(*get_order_).has_value()) {
        replies.push_back("query");
      }
      if (const auto reply = take_reply<CancelOrder>(*cancel_)) {
        replies.push_back(reply->reason_code);
      }
      // 到了上限也要结束，由下面的断言报告失败。
      is_shutdown_ = replies.size() >= 2u || steady_clock::now() >= deadline;
    },
    [this]() {return is_shutdown_;},
    []() {return ros_steady_now().count();},
    [](std::chrono::nanoseconds duration) {std::this_thread::sleep_for(duration);},
    [&logs](const WriteLog & log) {logs.push_back(log.text);}});

  EXPECT_TRUE(is_thrown);
  // 失败的第一次查询没有应答，所以查询的应答只有一个。
  std::sort(replies.begin(), replies.end());
  EXPECT_EQ(replies, (Lines{"SYSTEM_STOPPED", "query"}));
  EXPECT_TRUE(node_->shell().is_stopped());
  ASSERT_FALSE(logs.empty());
  EXPECT_EQ(logs.back(), "执行循环外层一共捕获 1 次异常");
}
