// 核实清单：开头、各条和结尾的生成与写出（04 第 4.7 节“核实清单”，06 第 7.4 节）。

#ifndef WCS_SERVER__CHECK_LOG_VERIFY_HPP_
#define WCS_SERVER__CHECK_LOG_VERIFY_HPP_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/invariant_checker.hpp"
#include "wcs_core/models.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"
#include "wcs_server/device_observations.hpp"
#include "wcs_server/event_processor.hpp"
#include "wcs_server/fact_queue.hpp"
#include "wcs_server/operation_records.hpp"
#include "wcs_server/stop_state.hpp"

namespace wcs
{
namespace server
{

/// 清单的来源，都在执行循环返回之后取得。引用的对象由调用方持有。
struct VerifySources
{
  const core::CoreStateCopy & state;
  const std::map<std::string, core::Station> & stations;  // 状态副本中没有工作站
  const OperationRecords & records;
  const FactQueue & queue;
  const DeviceObservations & observations;
  const UnfinishedWork & unfinished;
  const StopState & stop_state;
  // 执行器第一次看到关闭请求的单调时钟时间，没有看到时为空
  std::optional<std::int64_t> shutdown_mono_ns;
};

/// 生成整份清单：VERIFY_BEGIN、各条 VERIFY_ITEM、VERIFY_END。没有条目时也有开头和结尾。
///
/// 来源中某一处内容损坏时，相应字段写 null 并列入 unavailable，不抛异常：
/// 一处损坏不能让整份清单写不出来。
std::vector<CheckLogRecord> make_verify_records(const VerifySources & sources);

/// 依次写出清单。执行循环已经返回，写入失败只按日志处理：
/// 不取走 recorder 锁存的失败，也不进入停止受理。
///
/// @return 全部写成功返回 true；任一条写不进时立即返回 false，不再写后面的
bool write_verify_list(const std::vector<CheckLogRecord> & list, CheckRecorder & recorder);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__CHECK_LOG_VERIFY_HPP_
