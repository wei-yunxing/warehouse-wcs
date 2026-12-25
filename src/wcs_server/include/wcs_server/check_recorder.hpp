// 处理路径写核对日志的入口：转交记录，并锁存第一次写入失败（04 第 4.6 节第 6 项）。
// 不依赖写入器的具体类型，测试可以让指定的一条记录写入失败。

#ifndef WCS_SERVER__CHECK_RECORDER_HPP_
#define WCS_SERVER__CHECK_RECORDER_HPP_

#include <functional>
#include <optional>
#include <string>

#include "wcs_server/check_log_records.hpp"

namespace wcs
{
namespace server
{

/// 第一次写入失败的现场。
struct RecordFailure
{
  std::string kind;   // 没有写进去的记录种类
  std::string op_id;  // 这条记录所属的操作号
};

class CheckRecorder
{
public:
  /// 写出一条记录，返回是否写成功。不得抛异常。
  using WriteRecord = std::function<bool (const CheckLogRecord & record)>;

  explicit CheckRecorder(const WriteRecord & write_record);

  /// 写出一条记录。
  ///
  /// 第一次失败时锁存现场。日志有了缺口就不再完整，所以之后不再写，一律返回 false。
  ///
  /// @param op_id 记录所属的操作号，写进失败的现场
  /// @return 写成功返回 true
  bool write(const CheckLogRecord & record, const std::string & op_id);

  /// 是否有锁存、还没有取走的失败。
  bool has_failure() const;

  /// 取走锁存的失败。整个运行期间至多有一次返回值，所以停止受理只会由它触发一次。
  std::optional<RecordFailure> take_failure();

private:
  WriteRecord write_record_;
  bool is_failed_ = false;  // 失败取走之后仍为 true
  std::optional<RecordFailure> failure_;
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__CHECK_RECORDER_HPP_
