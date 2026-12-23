// station_sim 的移货查明（04 第 4.7 节的结果码表）：对一个已经开始执行的装卸操作，
// 判断什么时候调用或重发 TransferCargo，什么时候给出结果。
// 只做判断，不发请求、不写日志、不读时钟，可以直接用构造的时间和应答测试。

#ifndef WCS_SIM__TRANSFER_INQUIRY_HPP_
#define WCS_SIM__TRANSFER_INQUIRY_HPP_

#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <string>

#include "wcs_sim/station_operation_table.hpp"
#include "wcs_sim/station_types.hpp"

namespace wcs
{
namespace sim
{

/// TransferCargo 应答的取值，与 05 第 1.3 节的常量相同。不定义成枚举：应答中可能是任何值。
constexpr std::uint8_t TRANSFER_MOVED = 1;
constexpr std::uint8_t TRANSFER_NOT_MOVED = 2;
constexpr std::uint8_t TRANSFER_REJECTED_RUN_ID = 3;
constexpr std::uint8_t TRANSFER_REJECTED_CONFLICT = 4;

/// 查明用的时间。取值范围由调用方保证。
struct TransferTiming
{
  std::chrono::milliseconds retry_interval;  // 距上一次调用多久之后可以重发
  std::chrono::milliseconds time_limit;      // 从第一次调用起，最多查多久
};

/// 调用方接下来应当怎样做。
enum class InquiryAction
{
  NONE,    // 什么也不用做，继续等
  CALL,    // 调用 TransferCargo
  FINISH,  // 给出结果
};

/// 一次判断的结论。
struct InquiryDecision
{
  InquiryAction action;
  std::optional<TransferCall> call;          // 只在 CALL 时有值
  std::optional<StationResult> result;       // 只在 FINISH 时有值
  std::optional<std::string> error_message;  // FINISH 时须另写的一条错误级日志，不需要时没有值
};

/// 查明一个装卸操作有没有移动货物。一个操作用一个对象，结果只给出一次。
///
/// 返回 CALL 即算这次请求已经发出，调用方必须照办；请求中的运行编号取自目标。
/// 调用报错不用通知本类：报错不能证明请求没有送达，对结论的影响与没有应答相同，
/// 都是等到重发间隔再查。
/// 不加锁：全部成员函数须在同一个线程中调用。
class TransferInquiry
{
public:
  /// @param goal 要执行的目标，已由操作表接受
  /// @param station_id 本工作站的编号
  /// @param timing 重发间隔和时限
  /// @throws std::logic_error 装卸类型不合法。操作表已经拒绝过，走到这里是程序错误
  TransferInquiry(
    const StationGoal & goal, const std::string & station_id, const TransferTiming & timing);

  /// 判断是否该调用、重发或因到时限给出结果。开始时调用一次，之后定时调用。
  /// @param now 单调时钟的当前时间，不能倒退
  /// @param is_service_ready TransferCargo 服务当前是否可用
  InquiryDecision check(std::chrono::steady_clock::time_point now, bool is_service_ready);

  /// 收到应答时调用。给出结果之后迟到的应答不改变结果，返回 NONE。
  /// @param call_no 应答对应本操作的第几次调用
  /// @param result 应答中的原始整数，可以是任何值
  /// @param detail 应答中的说明，不解析，原样带进结果
  /// @throws std::logic_error 没有发出过这一次调用；状态不变
  InquiryDecision handle_reply(
    std::int64_t call_no, std::uint8_t result, const std::string & detail);

private:
  InquiryDecision make_call(std::chrono::steady_clock::time_point now);
  InquiryDecision finish(
    StationResultCode code, const std::string & detail,
    const std::optional<std::string> & error_message);
  bool is_every_call_rejected() const;

  TransferTiming timing_;
  TransferCall call_;  // 最近一次调用；call_no 等于已发出的次数，0 表示从未调用过
  std::chrono::steady_clock::time_point first_call_time_;  // 从未调用过时没有意义
  std::chrono::steady_clock::time_point last_call_time_;   // 同上
  std::set<std::int64_t> rejected_call_nos_;  // 得到 REJECTED_RUN_ID 的各次调用
  bool has_unclear_reply_ = false;            // 有调用得到过不对应任何结论的应答
  bool is_finished_ = false;
};

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__TRANSFER_INQUIRY_HPP_
