// 四个修改类服务的应答：由处理报告推出类别、代码和特有字段
// （05 第 1.3 节，04 第 4.6、4.7 节的两张应答表）。只生成应答，不改变任何状态。

#ifndef WCS_SERVER__SERVICE_REPLY_HPP_
#define WCS_SERVER__SERVICE_REPLY_HPP_

#include <cstdint>
#include <optional>
#include <string>

#include "wcs_core/models.hpp"
#include "wcs_server/event_processor.hpp"

namespace wcs
{
namespace server
{

/// 应答类别，数值与 05 各服务的 OUTCOME_* 相同。
enum class ReplyOutcome : std::uint8_t
{
  PROCESSED = 1,      // 本次处理正常完成
  NOT_PROCESSED = 2,  // 本次请求未处理
  UNCERTAIN = 3       // 处理期间停止受理或关闭，结果不确定
};

/// 四个服务共同的应答字段。取消和解除隔离只有这些。
struct ServiceReply
{
  // 没有填写过的应答不能被当成已处理，所以默认为结果不确定。
  ReplyOutcome outcome = ReplyOutcome::UNCERTAIN;
  bool accepted = false;
  std::string reason_code;
  std::string reason;
};

/// SubmitOrder 的应答。
struct SubmitReply
{
  ServiceReply common;
  std::string order_id;  // 类别 2、3 时为空；内核原来给出的订单号只在日志和报警中
};

/// ResolveOrder 的应答。
struct ResolveReply
{
  ServiceReply common;
  std::string new_state;  // 类别 2、3 时，以及订单不存在时为空
};

// 下面三个函数处理 EventProcessor::handle_request 给出的报告。
// 处理路径保证不会出现的组合（例如正常处理完却没有调用过内核）抛出 std::logic_error：
// 这时没有任何一类应答符合事实。调用方捕获后按外壳的内部错误停止受理（04 第 4.6 节），
// 不给出应答；客户端没有收到应答，按结果不确定处理（05 第 1.3 节）。

/// 取消和解除隔离的应答，也是另外两个服务的共同部分。
/// @throws std::logic_error 报告是不会出现的组合
ServiceReply make_service_reply(const ProcessingReport & report);

/// 提交订单的应答。
/// @throws std::logic_error 同 make_service_reply
SubmitReply make_submit_reply(const ProcessingReport & report);

/// 人工核验的应答。
///
/// @param report 本次处理的报告
/// @param order 处理完成之后、处理下一个事件之前，按请求中的订单号从内核查到的订单；
///   没有查到时为空
/// @throws std::logic_error 同 make_service_reply；另外，核验被接受却没有查到订单，
///   或订单状态不是合法取值
ResolveReply make_resolve_reply(
  const ProcessingReport & report, const std::optional<core::Order> & order);

/// 清队列时看到关闭请求，没有轮到这个请求（FactLoop::drain_then_run 返回 false）：
/// 它没有处理报告，按“本次未处理”应答。
///
/// @param is_stopped 系统这时是否已经停止受理。清队列时可能先触发停止、再看到关闭，
///   两者重叠时用停止受理的代码（04 第 4.7 节“与停止受理的关系”）
ServiceReply make_not_reached_reply(bool is_stopped);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__SERVICE_REPLY_HPP_
