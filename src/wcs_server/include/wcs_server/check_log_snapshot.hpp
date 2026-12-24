// wcs_server 核对日志的订单快照记录 SNAPSHOT（06 第 7.4 节，04 第 8 节“I7 的比对方式”）。
// 只决定写什么：公共字段由 encode_record 写在前面，何时取样和写出由调用方决定。

#ifndef WCS_SERVER__CHECK_LOG_SNAPSHOT_HPP_
#define WCS_SERVER__CHECK_LOG_SNAPSHOT_HPP_

#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_server/check_log_records.hpp"

namespace wcs
{
namespace server
{

/// 正常处理完一个事件之后的订单快照。取样时点由调用方决定。
///
/// 收录全部活动订单、本次处理中刚经 T17 完成的订单，以及隔离中的车辆。
///
/// @param event   本次处理的内核事件
/// @param changes 本次处理的变更集，只用来找出刚经 T17 完成的订单
/// @param after   处理之后的内核状态
/// @throws std::logic_error 状态中有损坏的取值或关联。由处理路径转为停止受理，
///   不写成看似正常的快照
CheckLogRecord make_snapshot_record(
  const core::Event & event, const core::ChangeSet & changes, const core::CoreStateCopy & after);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__CHECK_LOG_SNAPSHOT_HPP_
