// wcs_server 核对日志中命令和设备回报各记录的种类名和字段（06 第 7.4 节的共用表和 wcs_server 表）。
// 只决定写什么：公共字段由 encode_record 写在前面，何时写出由调用方决定。

#ifndef WCS_SERVER__CHECK_LOG_RECORDS_HPP_
#define WCS_SERVER__CHECK_LOG_RECORDS_HPP_

#include <optional>
#include <string>
#include <vector>

#include "wcs_core/commands.hpp"
#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/device_config.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/preflight.hpp"
#include "wcs_server/shell_facts.hpp"

namespace wcs
{
namespace server
{

/// 一条记录中公共字段以外的内容，直接交给 CheckLog::write。
struct CheckLogRecord
{
  std::string kind;
  std::vector<RecordField> fields;
};

/// SEND_BEGIN、SEND_STAGE 中的命令种类。
enum class LoggedCommand
{
  SEND_NAV,
  SEND_STATION_OP,
  CANCEL_NAV
};

/// 一次定向取消由谁发起。
enum class CancelSource
{
  COMMAND,  // 内核的 CancelNav 命令
  DEFERRED  // 迟到受理后的定向取消（04 第 4.5 节）
};

/// SEND_STAGE 中一次发送的经过。它说的是这一次发送发生了什么，写出后不再变；
/// 已有的 SendStage 是操作记录的当前状态，会随受理和结果继续前进，两者不能互相代替。
enum class LoggedStage
{
  NOT_SENT_UNAVAILABLE,  // 检查到动作服务器不可用或检查报错，确认没有调用
  CALLED,                // 调用正常返回
  // 调用报错。对目标，不能证明没有发出；对取消，已经尝试过，包括客户端已不认得这个目标、
  // 在发出之前就拒绝的情形，不代替取消回包
  CALL_FAILED,
  CALL_EXCEPTION,        // 调用中抛出内部异常
  // 调用报错，这时通信上下文已经失效（04 第 4.7 节）。调用之前就发现失效的写 NOT_SENT_STOPPED
  CONTEXT_CLOSED,
  NOT_SENT_STOPPED,      // 停止受理拦截
  NOT_SENT_SHUTDOWN,     // 关闭拦截
  INTENT_ONLY,           // 只用于取消：原目标还在等待受理，只登记取消意图
  NO_TARGET              // 只用于取消：原目标已有结果、被拒绝受理、从未发出，或此前已经尝试过取消
};

/// 主文件的第一条记录 START。
CheckLogRecord make_start_record();

/// DEVICES 记录。两个编号数组都按编号排序，不沿用配置文件的次序。
/// @param config 已校验通过的设备配置
CheckLogRecord make_devices_record(const DeviceConfig & config);

/// 通过整批预检的导航命令的 SEND_BEGIN。
/// @param command 预检解析出的目标和操作
CheckLogRecord make_send_begin_record(const ResolvedNav & command);

/// 通过整批预检的装卸命令的 SEND_BEGIN。
/// @param command 预检解析出的目标
CheckLogRecord make_send_begin_record(const ResolvedStationOp & command);

/// 被停止受理或关闭拦截、没有执行的导航命令的 SEND_BEGIN。
/// 整批一条也没有执行，或执行到一半停下后剩下的命令，都用它。
///
/// @param command 内核给出的原命令
/// @param record  外壳为这个操作保存的记录；取不到时为空，依赖它的字段写 null
CheckLogRecord make_blocked_begin_record(
  const core::SendNav & command, const std::optional<OperationRecord> & record);

/// 被停止受理或关闭拦截、没有执行的装卸命令的 SEND_BEGIN。适用范围和参数同上一个函数。
/// 命令的操作类型不是装货或卸货时，两个位置写 null；操作类型是非法枚举值时，
/// op_type 也写 null。都不抛异常：进入停止受理的途中要把记录写完。
CheckLogRecord make_blocked_begin_record(
  const core::SendStationOp & command, const std::optional<OperationRecord> & record);

/// 定向取消的 SEND_BEGIN。
///
/// @param op_id  被取消的导航操作号
/// @param source 取消由谁发起
/// @param record 外壳为这个操作保存的记录；取不到时为空，依赖它的字段写 null
/// @throws std::logic_error source 不是合法取值
CheckLogRecord make_cancel_begin_record(
  const std::string & op_id, CancelSource source, const std::optional<OperationRecord> & record);

/// SEND_STAGE 记录。
///
/// 它必须紧接同一 op_id、同一 command 的 SEND_BEGIN（06 第 7.4 节）；
/// INTENT_ONLY、NO_TARGET 只用于取消。这两点都由调用方保证，这里不检查。
///
/// @throws std::logic_error command 或 stage 不是合法取值
CheckLogRecord make_send_stage_record(
  const std::string & op_id, LoggedCommand command, LoggedStage stage);

/// GOAL_RESPONSE 记录。
/// @param is_accepted 动作服务器是否受理了目标
CheckLogRecord make_goal_response_record(const std::string & op_id, bool is_accepted);

/// CANCEL_REPLY 记录。返回码写原值；返回的目标列表不含该目标时在 detail 中写明。
CheckLogRecord make_cancel_reply_record(const CancelReplied & reply);

/// 导航结果的 RAW_RESULT。外层状态写原值，不翻译。
CheckLogRecord make_raw_result_record(const NavResultReceived & received);

/// 装卸结果的 RAW_RESULT。外层状态和结果码都写原值；没有结果体时 code、detail 写 null。
CheckLogRecord make_raw_result_record(const StationResultReceived & received);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__CHECK_LOG_RECORDS_HPP_
