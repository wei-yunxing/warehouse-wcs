// 一个仿真工作站（04 第 4.7 节）：收到目标后核对运行编号、查操作表、调用移货、答复，
// 每个动作之前先写核对日志。判断都在各部分中，这里只决定先后顺序和停写之后怎样继续。
// 不依赖 ROS：对外的动作经 StationPort，时间由调用方传入。

#ifndef WCS_SIM__STATION_SIM_CORE_HPP_
#define WCS_SIM__STATION_SIM_CORE_HPP_

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "wcs_sim/check_log.hpp"
#include "wcs_sim/station_operation_table.hpp"
#include "wcs_sim/station_sim_records.hpp"
#include "wcs_sim/station_types.hpp"
#include "wcs_sim/system_calls.hpp"
#include "wcs_sim/transfer_inquiry.hpp"

namespace wcs
{
namespace sim
{

/// 调用方给每个收到的目标的编号，答复时原样带回。
/// 不能用操作号代替：同一个操作号的目标可以收到多次，每次都要各自答复。
using GoalId = std::uint64_t;

/// 运行日志（不是核对日志）的两个出口，都不能为空，不得抛异常。
struct DiagnosticLog
{
  std::function<void(const std::string & message)> error;
  std::function<void(const std::string & message)> info;
};

/// 一次操作查询的答复。
struct StationQueryReply
{
  StationQueryStatus status;
  std::string detail;
};

/// 工作站对外的动作。实现不得在这些函数里反过来调用 StationSimCore。
class StationPort
{
public:
  virtual ~StationPort() = default;

  /// TransferCargo 服务当前是否可用。
  virtual bool is_transfer_ready() = 0;

  /// 发出一次 TransferCargo，不等应答。
  /// @param call 这次调用的内容
  /// @param run_id 目标原来带的运行编号
  /// @return 返回空表示调用正常返回；报错时返回说明，不抛异常
  virtual std::optional<std::string> call_transfer(
    const TransferCall & call, const std::string & run_id) = 0;

  /// 答复一个目标。
  virtual void reply_goal(GoalId goal_id, const StationResult & result) = 0;
};

/// 工作站的时间参数。取值范围由调用方保证。
struct StationTiming
{
  std::chrono::milliseconds operation_time;  // 从开始执行到第一次调用移货
  TransferTiming transfer;
};

/// 一个仿真工作站。
///
/// 分成 start 和 begin 两步：开头的记录要在创建任何 ROS 端点之前写完（04 第 8 节），
/// 而 StationPort 和时间参数要等节点建立之后才有。
/// 写核对日志失败不改变已经判定的结果和答复（04 第 4.7 节）。
/// 调用顺序不对是程序自身的错误，抛 std::logic_error。
/// 不加锁：全部成员函数须在同一个线程中调用。
class StationSimCore
{
public:
  /// 只保存参数，不碰文件。
  /// @param station_id 本工作站的编号，已检查过
  /// @param log_dir 运行目录，由调用方确认存在
  /// @param system 必须比本对象活得久
  /// @param diagnostic 运行日志的出口
  StationSimCore(
    const std::string & station_id, const std::string & log_dir, SystemCalls & system,
    DiagnosticLog diagnostic);

  // 核对日志的回调捕获了 this，复制之后会指向原来的对象。
  StationSimCore(const StationSimCore &) = delete;
  StationSimCore & operator=(const StationSimCore &) = delete;

  /// 打开核对日志，写出并刷新开头的记录。
  /// @return 成功返回空；失败返回中文原因，这时不能再调用 begin，进程应当启动失败
  /// @throws std::logic_error 已经启动过
  std::optional<std::string> start();

  /// 开始接受目标。
  /// @param port 最后一次调用 handle_goal、check 或 handle_transfer_reply 时必须仍然有效；
  ///   finish 和析构不使用它，所以它可以先于本对象销毁
  /// @param timing 时间参数
  /// @throws std::logic_error 还没有成功启动，或已经开始
  void begin(StationPort & port, const StationTiming & timing);

  /// 处理收到的一个目标。每个目标最终恰好答复一次：在这次调用中，或在它等待的操作结束时。
  /// @param goal_id 由调用方保证不重复
  /// @param goal 收到的原值，不保证合法
  /// @param now 单调时钟的当前时间，不能倒退
  /// @throws std::logic_error 还没有开始
  void handle_goal(
    GoalId goal_id, const StationGoal & goal, std::chrono::steady_clock::time_point now);

  /// 推进正在执行的操作：到时间就调用或重发移货，到时限就给出结果。定时调用。
  /// @throws std::logic_error 还没有开始
  void check(std::chrono::steady_clock::time_point now);

  /// 处理一次移货应答，包括给出结果之后迟到的。
  /// @throws std::logic_error 还没有开始，或正在执行的操作没有发出过这一次调用
  void handle_transfer_reply(
    const std::string & op_id, std::int64_t call_no, std::uint8_t result,
    const std::string & detail);

  /// 按操作表回答一次操作查询（05 第 1.3 节）。不写任何日志，不改变状态，拒绝状态下照常回答。
  /// @param op_id 收到的原值，不保证合法
  /// @throws std::logic_error 还没有开始，或已经结束
  StationQueryReply query(const std::string & op_id) const;

  /// 正常结束：提交核对日志（04 第 8 节“结束与完整”）。在执行循环返回之后调用，
  /// 之后不能再调用任何成员函数。
  /// 正在执行的操作不补写结果、不答复：这时还不知道它的结论，不能编造。
  /// @return 返回 true 表示已提交；失败或此前已停写时返回 false
  /// @throws std::logic_error 还没有开始，或已经结束
  bool finish();

private:
  enum class Stage
  {
    CONSTRUCTED,
    STARTED,
    RUNNING,
    FINISHED,
  };

  // 正在执行的操作。
  struct Execution
  {
    StationGoal goal;
    std::vector<GoalId> waiting_goal_ids;  // 按到达顺序，第一个是引起执行的目标
    std::chrono::steady_clock::time_point first_call_time;
    TransferInquiry inquiry;
    bool has_requested;  // 是否已发出过移货请求，决定停写之后能否断定没有效果
  };

  void require_stage(Stage stage) const;
  bool write_record(const StationRecord & record);
  void report_log_error(const std::string & message);
  void report_not_executed(const std::string & op_id, const std::string & detail);
  bool accept_run_id(GoalId goal_id, const StationGoal & goal);
  std::optional<std::string> find_refusal() const;
  void start_execution(
    GoalId goal_id, const StationGoal & goal, std::chrono::steady_clock::time_point now);
  void apply(const InquiryDecision & decision);
  void request_transfer(const TransferCall & call);
  void finish_execution(const StationResult & result);

  std::string station_id_;
  DiagnosticLog diagnostic_;
  CheckLog check_log_;
  StationPort * port_ = nullptr;  // begin 之后有值；不拥有它
  StationTiming timing_ = {};

  Stage stage_ = Stage::CONSTRUCTED;
  std::optional<std::string> bound_run_id_;
  bool has_run_id_mismatch_ = false;  // 收到过与绑定值不同的有效编号，不能解除
  OperationTable operations_;
  std::optional<Execution> execution_;  // 没有操作在执行时不带值
};

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__STATION_SIM_CORE_HPP_
