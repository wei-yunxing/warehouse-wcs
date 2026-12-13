// 内核处理一个事件后的全部输出（03 第 4.1 节）：变更集、命令、应答。
//
// 这些类型只是数据，不含逻辑。外壳从 M2 起拿到 HandleResult，执行 commands 并返回 reply；
// 从 M4 起，先把 changes 写入数据库，提交成功后再执行 commands（ADR-03）。

#ifndef WCS_CORE__HANDLE_RESULT_HPP_
#define WCS_CORE__HANDLE_RESULT_HPP_

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/resource_manager.hpp"

namespace wcs
{
namespace core
{

/// 事件记录：06 events 表的一行。seq 和时间由外壳在写库时填，内核不读时钟（ADR-01）。
struct EventRecord
{
  std::optional<std::string> order_id;   // 与订单无关的事件（如设备上线）为空
  std::optional<OrderState> from_state;  // 订单刚创建（T01）时没有原状态，为空
  std::optional<OrderState> to_state;    // 与订单状态无关的记录为空
  // 触发源：事件的类型名（如 "OrderSubmitted"）；内核自己发起的调度轮询写 "SchedulePoll"，
  // 对应 04 I4 列出的触发源“调度”
  std::string trigger;
  // I4：成功推进类转移（T05、T10、T14、T17）必须填上触发它的操作号，其他情况为空
  std::optional<std::string> trigger_op_id;
  std::string reason;                    // 原因，例如转移编号与说明、拒绝原因、过期或重复的说明
};

/// 一次 handle 需要持久化的全部变更（06 第 3 节：一次 handle 一个事务）。
///
/// orders、operations、holdings、vehicles 都按编号保存“处理结束时的最终内容”：
/// 同一次 handle 里同一个订单被改两次（例如 T01 受理后立刻 T03 调度），
/// 后一次覆盖前一次，外壳只需要写最终结果。用 map 是为了遍历顺序固定，输出是确定的。
/// events 则按发生顺序保留每一条。
struct ChangeSet
{
  std::map<std::string, Order> orders;            // 订单号 -> 订单
  std::map<std::string, Operation> operations;    // 操作号 -> 操作
  // 订单号 -> 处理结束时它持有的全部资源。外壳写库时先删除该订单的全部占用行再插入这些，
  // 这样重复执行结果也相同。订单释放了全部资源时，值是空结构
  std::map<std::string, HeldResources> holdings;
  std::map<std::string, Vehicle> vehicles;        // 车辆编号 -> 车辆
  std::vector<EventRecord> events;
  // 受理了新订单时有值：下一个订单序号，对应 06 meta 表的 next_order_seq，
  // 重启后订单号才不会重复
  std::optional<int> next_order_seq;
};

/// 服务请求应答中的原因：拒绝原因，或被接受时的说明（如 T29 的“正在取消”，Q29）。
/// 测试比较枚举值，面向用户的文字由 reply_reason_text 给出。
enum class ReplyReason
{
  NONE,                       // 没有原因（请求被接受，且不需要说明）
  A3_EMPTY_FIELD,             // A3：请求号或货物号为空
  A5_REQUEST_ID_CONFLICT,     // A5：请求号已用于不同内容的订单
  A1_SOURCE_NOT_CONFIGURED,   // A1：取货站不是已配置的站点
  A1_SOURCE_CANNOT_LOAD,      // A1：取货站不能装货
  A1_DEST_NOT_CONFIGURED,     // A1：放货站不是已配置的站点
  A1_DEST_CANNOT_UNLOAD,      // A1：放货站不能卸货
  A2_SAME_STATION,            // A2：取货站和放货站相同
  A4_CARGO_HAS_ACTIVE_ORDER,  // A4：货物已有活动订单
  ORDER_SEQ_EXHAUSTED,        // 订单序号已超过订单号能表示的范围（MAX_ORDER_SEQ）
  ORDER_NOT_FOUND,            // 订单号为空或不存在（09 第 2.5 节）
  ORDER_ALREADY_ENDED,        // 订单已是终态（04 第 3.3 节表后一句）
  T29_CANCEL_IN_PROGRESS,     // T29：被接受时的说明，不是拒绝原因（Q29）
  T23_CANCEL_NOT_ALLOWED_IN_STATE,  // T23：当前订单状态不允许取消
  AMR_NOT_FOUND,              // 解除隔离：车辆编号为空或未登记（05 ReleaseAmr，09 第 2.5 节）
  AMR_NOT_QUARANTINED,        // 解除隔离：车辆不在隔离中（05 ReleaseAmr，V04）
  QUARANTINE_OP_MISMATCH,     // 解除隔离：请求的隔离操作号不是车辆本次隔离的操作号（04 第 3.4 节）
  INVALID_CARGO_LOCATION,     // 核验：货物位置不是合法枚举值（09 第 2.5 节），同时会报警
  NOT_AWAITING_RECONCILIATION,  // 核验：订单不在人工核验状态（04 第 3.5 节）
  T26_DEVICE_NOT_STOPPED,          // T26：未确认设备已停止
  T26_CARGO_LOCATION_UNSPECIFIED,  // T26：未说明货物位置（Q23）
  T26_ABORT_NOT_AT_SOURCE,         // T26：货不在取货站却带 abort（Q23）
  T26_CARGO_CONFLICTS_WITH_RECORD,  // T26：陈述与记录矛盾
  T26_ACTIVE_OP_MISMATCH,          // T26：请求的操作号不是订单当前操作号
  INTERNAL_ERROR             // 程序自身的错误（例如转移判断与受理检查不一致），同时会报警
};

/// 返回应答原因（拒绝原因或被接受时的说明）的中文文字，写进应答和事件记录。
/// @return 文字；NONE 返回空字符串；枚举值不是合法取值时返回“未知原因”
std::string_view reply_reason_text(ReplyReason reason);

/// 对服务请求（提交、取消、核验、解除车辆隔离）的应答。
struct Reply
{
  bool accepted = false;
  std::optional<std::string> order_id;  // 提交被受理或按 T02 返回原订单号时有值，其他应答为空
  ReplyReason reason = ReplyReason::NONE;
};

/// 内核处理一个事件后的全部输出。
struct HandleResult
{
  ChangeSet changes;
  std::vector<Command> commands;  // 必须在 changes 落库之后才能执行（ADR-03）
  std::optional<Reply> reply;     // 只有服务请求才有应答；设备事件、定时器没有
  // 本次处理发现了程序自身错误（Q26）。为 true 时 handle 不做收尾的调度轮询。
  // 业务拒绝、过期或重复事件、外部输入异常、业务报警都不算，保持 false。
  // 外壳拿到后如何处理由 Q15 决定
  bool program_error = false;
};

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__HANDLE_RESULT_HPP_
