// 仿真工作站对外动作的 ROS 实现：只转换消息，货物是否移动、怎样答复都由 StationSimCore 判断。

#include "wcs_sim/ros_station_port.hpp"

#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace wcs
{
namespace sim
{

namespace
{

using OperationResult = wcs_interfaces::action::StationOperation::Result;
using TransferResponse = wcs_interfaces::srv::TransferCargo::Response;

// 判断逻辑不包含 ROS 头文件，常量各写了一份；在这里核对，接口改了数值就编译不过。
static_assert(
  static_cast<std::uint8_t>(StationResultCode::SUCCEEDED) == OperationResult::SUCCEEDED);
static_assert(
  static_cast<std::uint8_t>(StationResultCode::REJECTED) == OperationResult::REJECTED);
static_assert(static_cast<std::uint8_t>(StationResultCode::FAILED) == OperationResult::FAILED);
static_assert(static_cast<std::uint8_t>(StationResultCode::FAULT) == OperationResult::FAULT);
static_assert(TRANSFER_MOVED == TransferResponse::MOVED);
static_assert(TRANSFER_NOT_MOVED == TransferResponse::NOT_MOVED);
static_assert(TRANSFER_REJECTED_RUN_ID == TransferResponse::REJECTED_RUN_ID);
static_assert(TRANSFER_REJECTED_CONFLICT == TransferResponse::REJECTED_CONFLICT);

// 绝对名（05 第 1.1 节）：sim_world 只有一个，与工作站的命名空间无关。
constexpr char TRANSFER_SERVICE[] = "/sim_world/transfer_cargo";

}  // namespace

RosStationPort::RosStationPort(rclcpp::Node & node, StationSimCore & core)
: logger_(node.get_logger()),
  core_(core),
  transfer_client_(node.create_client<TransferCargo>(TRANSFER_SERVICE))
{
}

GoalId RosStationPort::add_goal(const std::shared_ptr<GoalHandle> & goal)
{
  last_goal_id_ += 1;
  goals_.emplace(last_goal_id_, goal);
  return last_goal_id_;
}

bool RosStationPort::is_transfer_ready()
{
  try {
    return transfer_client_->service_is_ready();
  } catch (const std::exception & error) {
    // 答“不可用”是偏安全的结论：没有发出请求，货物一定没有因此移动。
    RCLCPP_WARN(logger_, "查询 %s 是否可用时出错：%s", TRANSFER_SERVICE, error.what());
    return false;
  }
}

std::optional<std::string> RosStationPort::call_transfer(
  const TransferCall & call, const std::string & run_id)
{
  // 应答里没有调用序号，由回调记住：重发的内容完全相同，只能靠它分清应答对应哪一次。
  const auto handle_reply =
    [this, op_id = call.op_id, call_no = call.call_no](
    rclcpp::Client<TransferCargo>::SharedFuture reply) {
      const auto response = reply.get();
      core_.handle_transfer_reply(op_id, call_no, response->result, response->detail);
    };
  try {
    const auto request = std::make_shared<TransferCargo::Request>();
    request->op_id = call.op_id;
    request->run_id = run_id;
    request->cargo_id = call.cargo_id;
    request->from_location = call.from_location;
    request->to_location = call.to_location;
    // 没有应答的请求留在客户端里，不主动删除：删掉之后，迟到的应答就进不了核对日志。
    transfer_client_->async_send_request(request, handle_reply);
    return std::nullopt;
  } catch (const std::exception & error) {
    return error.what();
  }
}

void RosStationPort::reply_goal(GoalId goal_id, const StationResult & result)
{
  const auto found = goals_.find(goal_id);
  if (found == goals_.end()) {
    throw std::logic_error("没有这个等待答复的目标: " + std::to_string(goal_id));
  }
  const auto message = std::make_shared<OperationResult>();
  message->code = static_cast<std::uint8_t>(result.code);
  message->detail = result.detail;
  // 外层一律成功：装卸的结论只看结果码，外层状态只表示设备给出了答复。
  found->second->succeed(message);
  // 答复成功之后才移除。先移除的话，succeed 抛异常时句柄会在动作服务器仍在时析构，
  // rclcpp 会给客户端补发“已取消”，被当成设备给出的真实结果。
  goals_.erase(goal_id);
}

}  // namespace sim
}  // namespace wcs
