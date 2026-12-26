// 处理路径测试共用的装配：真实的内核、操作记录和命令执行，加上假驱动、假计时器，
// 以及能计数和注入错误的内核入口。

#ifndef EVENT_PROCESSOR_BENCH_HPP_
#define EVENT_PROCESSOR_BENCH_HPP_

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "fake_ports.hpp"
#include "wcs_core/commands.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_server/business_timers.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/command_executor.hpp"
#include "wcs_server/device_fact_sink.hpp"
#include "wcs_server/device_observations.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/fact_loop.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/kernel_gateway.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/stop_state.hpp"

using Lines = std::vector<std::string>;

// 订单 1 从 station_1 到 station_2，订单 2 从 station_3 到 station_4。
extern const char ORDER_1[];
extern const char ORDER_2[];
extern const char NAV_1[];
extern const char NAV_2[];
extern const char LOAD_1[];
extern const char EXTRA_LOAD[];  // 只用于 replace_batch，内核不会产生

/// 转给真实内核，并把每次调用记进 PortScript，从而核对它与设备调用的先后。
/// 记下的行：“copy before”“handle <事件名>”“copy after”“check”。
class FakeKernel : public wcs::server::KernelGateway
{
public:
  FakeKernel(wcs::core::Orchestrator & orchestrator, PortScript & script);

  wcs::core::CoreStateCopy copy_state() override;
  wcs::core::HandleResult handle(const wcs::core::Event & event) override;
  std::vector<wcs::core::InvariantViolation> check(
    const wcs::core::CoreStateCopy & before, const wcs::core::Event & event,
    const wcs::core::HandleResult & result, const wcs::core::CoreStateCopy & after) override;

  // 注入：修改内核结果、修改处理后的状态、用固定结论代替检查器。
  std::function<void(wcs::core::HandleResult &)> change_result;
  std::function<void(wcs::core::CoreStateCopy &)> change_after;
  std::optional<std::vector<wcs::core::InvariantViolation>> check_result;

private:
  wcs::server::OrchestratorGateway real_;
  PortScript & script_;
  bool is_handled_ = false;  // 用来区分处理前和处理后的复制
};

/// 处理路径和它的全部依赖。设备已登记，还没有上线。
struct Bench
{
  Bench();

  wcs::core::Orchestrator orchestrator;
  PortScript script;
  FakeKernel kernel{orchestrator, script};
  wcs::server::FactQueue queue;
  wcs::server::OperationRecords records;
  FakeTimers timer_port{script};
  wcs::server::BusinessTimers timers{queue, timer_port};
  FakeResponseTimers response_timers{script};
  FakeAmrDriver amr_driver{script};
  FakeStationDriver station_driver{script};
  bool is_shutdown = false;
  std::function<bool()> is_shutdown_requested = [this]() {return is_shutdown;};
  bool has_context = true;  // 通信上下文有效
  std::function<bool()> is_context_valid = [this]() {return has_context;};
  wcs::server::CheckRecorder recorder{
    [this](const wcs::server::CheckLogRecord & record) {return script.write_record(record);}};
  std::vector<wcs::server::WriteLog> callback_logs;  // 驱动回调抛出异常时写的日志
  wcs::server::DeviceFactSink sink{
    recorder, queue, [this](const wcs::server::WriteLog & log) {callback_logs.push_back(log);}};
  wcs::server::CommandExecutor executor{
    queue, records, timers, response_timers, amr_driver, station_driver, recorder,
    "3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b", is_shutdown_requested, is_context_valid};
  wcs::server::StopState stop_state;
  wcs::server::DeviceObservations observations;
  wcs::server::EventProcessor processor{
    kernel, records, timers, executor, recorder, stop_state, observations,
    is_shutdown_requested};
  std::vector<wcs::server::ProcessingReport> reports;  // 清队列时每个事实一份
  wcs::server::FactLoop loop{
    queue, [this](const wcs::server::ShellFact & fact) {
      reports.push_back(processor.handle_fact(fact));
    }, is_shutdown_requested};
};

/// 全部设备上线并就绪，然后清掉调用记录。
void bring_up(Bench & bench);

/// 提交订单 1 或 2。
wcs::server::ProcessingReport submit(Bench & bench, int number);

/// 订单 1 的导航已经发出，状态 TO_SOURCE。调用记录已清掉。
void start_order(Bench & bench);

/// 订单 1 的导航已经受理。调用记录已清掉。
void accept_order(Bench & bench);

/// 提交订单 2 时，把内核给出的一批命令换成 commands。
/// EXTRA_LOAD 这个操作会放进变更集和处理后的状态；检查器的结论固定为没有违反。
void replace_batch(Bench & bench, const std::vector<wcs::core::Command> & commands);

/// 让调用记录中的这一行在发生时执行 action。
void on_line(Bench & bench, const std::string & line, const std::function<void()> & action);

/// 用内核报告的程序错误让系统停止受理，然后取消注入、清掉调用记录。
void stop_system(Bench & bench);

/// handle 被调用的次数。
std::size_t handle_count(const Bench & bench);

/// 设备、定时器和受理计时的调用，不含内核的调用。
Lines port_calls(const Bench & bench);

/// 外壳报警写成“种类 操作号”，按顺序。
Lines alarm_lines(const wcs::server::ProcessingReport & report);

wcs::server::OperationRecord record_of(const Bench & bench, const std::string & op_id);

wcs::core::OrderState order_state(const Bench & bench, const std::string & order_id);

#endif  // EVENT_PROCESSOR_BENCH_HPP_
