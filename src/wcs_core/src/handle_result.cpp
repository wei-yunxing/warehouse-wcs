// 内核输出类型相关函数的实现，见 handle_result.hpp。

#include "wcs_core/handle_result.hpp"

namespace wcs
{
namespace core
{

std::string_view reply_reason_text(ReplyReason reason)
{
  // 不写 default：新增原因后，编译器会提示这里漏了文字（09 第 2.5 节）。
  switch (reason) {
    case ReplyReason::NONE:
      return "";
    case ReplyReason::A3_EMPTY_FIELD:
      return "请求号或货物号为空";
    case ReplyReason::A5_REQUEST_ID_CONFLICT:
      return "请求号已用于不同内容的订单";  // 04 第 3.2 节 A5 规定的原文
    case ReplyReason::A1_SOURCE_NOT_CONFIGURED:
      return "取货站未配置";
    case ReplyReason::A1_SOURCE_CANNOT_LOAD:
      return "取货站不能装货";
    case ReplyReason::A1_DEST_NOT_CONFIGURED:
      return "放货站未配置";
    case ReplyReason::A1_DEST_CANNOT_UNLOAD:
      return "放货站不能卸货";
    case ReplyReason::A2_SAME_STATION:
      return "取货站与放货站相同";
    case ReplyReason::A4_CARGO_HAS_ACTIVE_ORDER:
      return "货物已有活动订单";
    case ReplyReason::ORDER_SEQ_EXHAUSTED:
      return "订单序号已用完";
    case ReplyReason::ORDER_NOT_FOUND:
      return "订单不存在";
    case ReplyReason::ORDER_ALREADY_ENDED:
      return "订单已结束";  // 04 第 3.3 节表后一句的原文
    case ReplyReason::T29_CANCEL_IN_PROGRESS:
      return "正在取消";  // 04 T29 的原文
    case ReplyReason::T23_CANCEL_NOT_ALLOWED_IN_STATE:
      return "当前订单状态不允许取消";  // 04 T23 的原文
    case ReplyReason::AMR_NOT_FOUND:
      return "车辆不存在";  // 05 ReleaseAmr.srv 中的示例原文
    case ReplyReason::AMR_NOT_QUARANTINED:
      return "车辆不在隔离中";  // 同上
    case ReplyReason::QUARANTINE_OP_MISMATCH:
      return "请求的隔离操作号不是车辆本次隔离的操作号";
    case ReplyReason::INVALID_CARGO_LOCATION:
      return "货物位置取值非法";
    case ReplyReason::NOT_AWAITING_RECONCILIATION:
      return "订单不在人工核验状态";
    case ReplyReason::T26_DEVICE_NOT_STOPPED:
      return "未确认设备已停止";  // 05 ResolveOrder.srv 中的示例原文
    case ReplyReason::T26_CARGO_LOCATION_UNSPECIFIED:
      return "未说明货物位置";  // Q23 定下的文字
    case ReplyReason::T26_ABORT_NOT_AT_SOURCE:
      return "货不在取货站，不能放弃订单";  // Q23 定下的文字
    case ReplyReason::T26_CARGO_CONFLICTS_WITH_RECORD:
      return "陈述与记录矛盾";  // 05 ResolveOrder.srv 中的示例原文
    case ReplyReason::T26_ACTIVE_OP_MISMATCH:
      return "请求的操作号不是订单当前操作号";
    case ReplyReason::INTERNAL_ERROR:
      return "内部错误";
  }
  // 走到这里说明 reason 是强转出来的非法值。
  return "未知原因";
}

}  // namespace core
}  // namespace wcs
