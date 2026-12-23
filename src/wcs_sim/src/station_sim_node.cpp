// 仿真工作站节点的实现：把动作、服务、定时器转成对 StationSimCore 的调用。

#include "wcs_sim/station_sim_node.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "rcl_interfaces/msg/integer_range.hpp"
#include "rcl_interfaces/msg/parameter_descriptor.hpp"

namespace wcs
{
namespace sim
{

namespace
{

using OperationGoal = wcs_interfaces::action::StationOperation::Goal;
using QueryRequest = wcs_interfaces::srv::QueryOperation::Request;  // 状态常量定义在请求部分

// 判断逻辑不包含 ROS 头文件，常量各写了一份；在这里核对，接口改了数值就编译不过。
static_assert(OP_TYPE_LOAD == OperationGoal::LOAD);
static_assert(OP_TYPE_UNLOAD == OperationGoal::UNLOAD);
static_assert(
  static_cast<std::uint8_t>(StationQueryStatus::NOT_FOUND) == QueryRequest::NOT_FOUND);
static_assert(static_cast<std::uint8_t>(StationQueryStatus::RUNNING) == QueryRequest::RUNNING);
static_assert(
  static_cast<std::uint8_t>(StationQueryStatus::SUCCEEDED) == QueryRequest::SUCCEEDED);
static_assert(static_cast<std::uint8_t>(StationQueryStatus::FAILED) == QueryRequest::FAILED);
static_assert(static_cast<std::uint8_t>(StationQueryStatus::FAULT) == QueryRequest::FAULT);

// 三个参数的范围和默认值见 06 第 8.2 节。
constexpr std::int64_t MIN_TIME_MS = 1;
constexpr std::int64_t MAX_TIME_MS = 3600000;

// 检查周期决定移货的调用、重发和到时限最多晚多久。
constexpr std::chrono::milliseconds CHECK_PERIOD(50);

/// 声明一个时间参数并返回生效的值。范围和类型由 rclcpp 检查，不合法时抛出异常。
std::chrono::milliseconds declare_time(
  rclcpp::Node & node, const std::string & name, std::int64_t default_ms,
  const std::string & description)
{
  rcl_interfaces::msg::IntegerRange range;
  range.from_value = MIN_TIME_MS;
  range.to_value = MAX_TIME_MS;

  rcl_interfaces::msg::ParameterDescriptor descriptor;
  descriptor.description = description;
  // 只读：操作进行中改时间，正在计时的操作何时重发、何时到时限就说不清了。
  descriptor.read_only = true;
  descriptor.integer_range.push_back(range);

  return std::chrono::milliseconds(
    node.declare_parameter<std::int64_t>(name, default_ms, descriptor));
}

StationTiming declare_timing(rclcpp::Node & node)
{
  StationTiming timing;
  timing.operation_time = declare_time(
    node, "operation_time_ms", 1000, "动作时长（毫秒），从开始执行到第一次调用 TransferCargo");
  timing.transfer.retry_interval = declare_time(
    node, "transfer_retry_interval_ms", 1000, "重发间隔（毫秒），距上一次调用多久之后可以重发");
  timing.transfer.time_limit = declare_time(
    node, "transfer_time_limit_ms", 5000, "查明时限（毫秒），从第一次调用起最多查多久");
  return timing;
}

// 命名空间带上编号，多个工作站的完整节点名才不重复。
std::string make_namespace(const std::string & station_id)
{
  return "/stations/" + station_id;
}

}  // namespace

StationSimNode::StationSimNode(
  StationSimCore & core, const std::string & station_id, const rclcpp::NodeOptions & options)
: rclcpp::Node("station_sim", make_namespace(station_id), options),
  core_(core),
  // 参数不合法时在这里抛出，动作服务器还没有创建，外界不会短暂地看到这个工作站在线。
  timing_(declare_timing(*this)),
  port_(*this, core)
{
  // 先于创建端点：端点一旦可见就可能收到目标，那时 core 必须已经能处理。
  core_.begin(port_, timing_);

  // 一律受理：业务上的拒绝用结果码 REJECTED 答复，才能带上说明并写进核对日志。
  const auto handle_goal =
    [](const rclcpp_action::GoalUUID &, std::shared_ptr<const StationOperation::Goal>) {
      return rclcpp_action::GoalResponse::ACCEPT_AND_EXECUTE;
    };
  // 一律不同意取消：中途停下，会把一次能确定的动作变成“不知道货动没动”。
  const auto handle_cancel =
    [](const std::shared_ptr<RosStationPort::GoalHandle>) {
      return rclcpp_action::CancelResponse::REJECT;
    };
  // 用绝对名：启动时重映射命名空间，也不会改变 05 第 1.1 节规定的名称。
  const std::string action_name = make_namespace(station_id) + "/operate";
  action_server_ = rclcpp_action::create_server<StationOperation>(
    this, action_name, handle_goal, handle_cancel,
    [this](const std::shared_ptr<RosStationPort::GoalHandle> goal) {start_goal(goal);});

  const std::string service_name = make_namespace(station_id) + "/query_operation";
  query_service_ = create_service<QueryOperation>(
    service_name,
    [this](
      const std::shared_ptr<QueryOperation::Request> request,
      std::shared_ptr<QueryOperation::Response> response) {answer_query(*request, *response);});

  check_timer_ = create_wall_timer(
    CHECK_PERIOD, [this]() {core_.check(std::chrono::steady_clock::now());});

  RCLCPP_INFO(
    get_logger(),
    "仿真工作站已启动：动作 %s，服务 %s，operation_time_ms=%s，"
    "transfer_retry_interval_ms=%s，transfer_time_limit_ms=%s",
    action_name.c_str(), service_name.c_str(),
    std::to_string(timing_.operation_time.count()).c_str(),
    std::to_string(timing_.transfer.retry_interval.count()).c_str(),
    std::to_string(timing_.transfer.time_limit.count()).c_str());
}

void StationSimNode::start_goal(const std::shared_ptr<RosStationPort::GoalHandle> & goal)
{
  // 先保存句柄：core 可能在 handle_goal 中当场答复，那时要按编号找到它。
  const GoalId goal_id = port_.add_goal(goal);
  const auto message = goal->get_goal();
  // 原样复制，不检查也不修改：核对日志要记下收到的原值，是否合法由 core 判断。
  StationGoal station_goal;
  station_goal.op_id = message->op_id;
  station_goal.run_id = message->run_id;
  station_goal.order_id = message->order_id;
  station_goal.op_type = message->op_type;
  station_goal.cargo_id = message->cargo_id;
  station_goal.amr_id = message->amr_id;
  core_.handle_goal(goal_id, station_goal, std::chrono::steady_clock::now());
}

void StationSimNode::answer_query(
  const QueryOperation::Request & request, QueryOperation::Response & response) const
{
  const StationQueryReply reply = core_.query(request.op_id);
  response.status = static_cast<std::uint8_t>(reply.status);
  response.detail = reply.detail;
}

}  // namespace sim
}  // namespace wcs
