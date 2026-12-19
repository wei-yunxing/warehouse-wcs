// 按操作号保存的外壳记录，以及由设备事实推出的动作（03 第 7 节“按操作记录”，04 第 4.5 节）。
//
// 这里只登记和判断，不调用驱动和内核：要做的事写成 ShellAction 返回，由调用方执行。

#ifndef WCS_SERVER__OPERATION_RECORDS_HPP_
#define WCS_SERVER__OPERATION_RECORDS_HPP_

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

/// 一个目标的发送阶段，只前进不后退。数值与 05 GetAmr 的 SEND_STATE_* 相同。
enum class SendStage : std::uint8_t
{
  NOT_SENT = 1,        // 确认没有发出
  WAITING_ACCEPT = 2,  // 已调用发送，等待受理应答（含调用报错、又不能证明没有发出）
  ACCEPTED = 3,        // 已受理
  REJECTED = 4,        // 已拒绝受理
  ENDED = 5            // 已收到动作的终结回调（含结果码非法的）
};

/// 取消请求的返回码，数值与 action_msgs/CancelGoal 的 ERROR_* 相同。
enum class CancelReturnCode : std::int8_t
{
  NONE = 0,
  REJECTED = 1,
  UNKNOWN_GOAL_ID = 2,
  GOAL_TERMINATED = 3
};

/// 外壳报警的原因。同一操作的同一原因只报警一次（04 第 4.5 节）。
enum class ShellAlarmKind
{
  GOAL_RESPONSE_PENDING,   // 等不到受理应答，或发送调用报错
  STATION_RESULT_CONTRACT  // 工作站结果不符合契约
};

/// 外壳为一个目标保存的记录。一次运行内不删除。
struct OperationRecord
{
  std::string op_id;
  std::string order_id;
  std::string device_id;
  core::OpType op_type = core::OpType::NAV_SOURCE;
  SendStage stage = SendStage::NOT_SENT;

  bool has_cancel_intent = false;       // 内核要求过取消
  bool is_cancel_attempted = false;     // 已经定向取消过，最多一次
  bool is_cancel_call_failed = false;   // 取消的调用本身报错
  // 取消回包的原值。已尝试、调用没报错而这里为空，表示已发出、尚未收到回包
  std::optional<std::int8_t> cancel_return_code;

  std::set<ShellAlarmKind> raised_alarms;
  // 设备回调收到的全部原始结果，按收到的顺序。迟到或矛盾的结果也保留，供人工核实
  std::vector<std::variant<NavResultReceived, StationResultReceived>> raw_results;
};

/// 用该目标的句柄定向取消一次。
struct CancelGoal
{
  std::string op_id;
};

/// 把一个事件交给内核（设备结果，或代投的失败）。
struct DeliverEvent
{
  core::Event event;
};

/// 发出一条外壳报警。
struct RaiseShellAlarm
{
  ShellAlarmKind kind = ShellAlarmKind::GOAL_RESPONSE_PENDING;
  std::string order_id;
  std::string op_id;
  std::string reason;
};

/// 日志级别。
enum class LogLevel
{
  INFO,
  WARNING
};

/// 写一条日志。
struct WriteLog
{
  LogLevel level = LogLevel::INFO;
  std::string text;
};

/// 调用方要做的一件事。
using ShellAction = std::variant<CancelGoal, DeliverEvent, RaiseShellAlarm, WriteLog>;

/// 本次运行中全部目标的记录。
///
/// 除 register_operation 和 find 外，操作号没有登记过，或者事实与外壳自己的记录矛盾时
/// （例如没有发出的目标收到了应答），都抛出 std::logic_error：这是外壳自身的错误，
/// 由调用方按 04 第 4.6 节处理。设备一侧的重复或乱序不算，只写警告。
class OperationRecords
{
public:
  /// 登记一个目标，阶段为 NOT_SENT。
  ///
  /// @return 操作号已登记过时返回 false，原来的记录不变（04 第 4.5 节“重复命令”）
  bool register_operation(const core::Operation & operation);

  /// @return 记录的副本；没有登记过时返回 std::nullopt
  std::optional<OperationRecord> find(const std::string & op_id) const;

  /// 即将调用发送。必须在调用之前登记：调用中途抛出异常时，不能再说“确认没有发出”。
  void mark_send_called(const std::string & op_id);

  /// 发送调用报错，又不能证明没有发出：立即报警，不等超时。
  std::vector<ShellAction> report_send_call_failed(const std::string & op_id);

  /// 等待受理的计时到期：复查记录，仍在等待才报警。
  std::vector<ShellAction> check_response_pending(const std::string & op_id);

  /// 执行 CancelNav（04 第 4.5 节取消请求表）。op_id 必须是导航操作，由整批预检保证。
  std::vector<ShellAction> request_cancel(const std::string & op_id);

  /// 取消的调用报错。不重试，原导航的结果照常等待。
  std::vector<ShellAction> report_cancel_call_failed(const std::string & op_id);

  // 以下各处理一种从队列取出的事实。

  std::vector<ShellAction> handle_accepted(const GoalAccepted & fact);
  std::vector<ShellAction> handle_rejected(const GoalRejected & fact);
  std::vector<ShellAction> handle_cancel_replied(const CancelReplied & fact);
  std::vector<ShellAction> handle_nav_result(const NavResultReceived & fact);
  std::vector<ShellAction> handle_station_result(const StationResultReceived & fact);
  std::vector<ShellAction> handle_substitute_failure(const SubstituteFailure & fact);

private:
  /// 取得已登记的记录；没有登记过时抛出 std::logic_error。
  OperationRecord & get_existing(const std::string & op_id);

  std::map<std::string, OperationRecord> records_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__OPERATION_RECORDS_HPP_
