// wcs_server 核对日志的写入器（04 第 8 节“记录与刷新”，06 第 7 节）：
// 新建主文件，写出和刷新记录，正常结束时提交；第一次失败后停写，并留下一条错误记录。
// 不依赖 ROS。

#ifndef WCS_SERVER__CHECK_LOG_HPP_
#define WCS_SERVER__CHECK_LOG_HPP_

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/system_calls.hpp"

namespace wcs
{
namespace server
{

/// wcs_server 的核对日志。
///
/// 写出、刷新和结束失败时只返回 false，不抛异常；第一次失败后进入停写状态，不再恢复。
/// 只有 finish 返回 true 才算已提交，之后只能调用 is_stopped。
/// 用错调用次序是程序自身的错误，抛 std::logic_error。
/// 不加锁：全部成员函数须在同一个线程中调用。
class CheckLog
{
public:
  /// 接收一条错误级日志；不得抛异常。
  using ErrorReporter = std::function<void (const std::string & message)>;

  /// 只保存参数，不碰文件。
  ///
  /// @param directory    运行目录，由调用方确认存在
  /// @param run_id       本次运行的编号。wcs_server 先生成编号再打开日志，所以构造时就有
  /// @param system       必须比本对象活得久
  /// @param report_error 停写时调用一次；已提交之后关闭提交标记出错时也调用一次。不能为空
  CheckLog(
    const std::string & directory, const std::string & run_id, SystemCalls & system,
    ErrorReporter report_error);

  /// 主文件还开着（没有结束，也没有停写）时关闭它，忽略出错。
  /// 不写结束记录，不建立提交标记，所以留下的日志按不完整处理。
  ~CheckLog();

  CheckLog(const CheckLog &) = delete;
  CheckLog & operator=(const CheckLog &) = delete;

  /// 新建主文件，并确认同名的提交标记和错误文件都不存在。
  ///
  /// @return 成功返回空；失败返回中文原因，由调用方报告，仍算没有打开。
  ///   失败时不写错误文件：同名文件可能是别的进程或旧运行的证据（04 第 8 节“运行目录”）
  /// @throws std::logic_error 已经打开成功过
  std::optional<std::string> open();

  /// 写出一条记录。返回 true 时整行都已交给操作系统，但还没有刷新到磁盘。
  ///
  /// @param kind   记录种类
  /// @param fields 公共字段之后的字段
  /// @return 写入失败或已经停写时返回 false
  /// @throws std::logic_error 还没有打开，或已经提交
  bool write(const std::string & kind, const std::vector<RecordField> & fields);

  /// 把已写出的记录同步到磁盘。
  ///
  /// @return 刷新失败或已经停写时返回 false
  /// @throws std::logic_error 还没有打开，或已经提交
  bool flush();

  /// 正常结束：刷新，写结束记录，刷新，关闭主文件，建立提交标记（04 第 8 节“结束与完整”）。
  /// 建立提交标记之后关闭它出错，不影响已提交，只向标准错误和 report_error 报告。
  /// 有没有写过核实清单由调用方负责，这里不检查。
  ///
  /// @return 返回 true 表示已提交；失败或此前已经停写时返回 false
  /// @throws std::logic_error 还没有打开，或已经提交
  bool finish();

  /// 是否已经停写。已提交时为 false。
  bool is_stopped() const;

private:
  enum class State
  {
    NOT_OPENED,
    OPENED,
    STOPPED,
    COMMITTED,
  };

  void require_opened() const;
  std::optional<int> close_main_file();
  void stop_writing(LogFailure failure);

  std::string main_path_;
  std::string committed_path_;
  std::string errors_path_;
  std::string run_id_;
  SystemCalls & system_;
  ErrorReporter report_error_;

  State state_ = State::NOT_OPENED;
  std::optional<int> main_fd_;           // 只在主文件开着时有值
  std::int64_t last_seq_ = 0;            // 最后一条整行写完的记录的序号
  bool is_verify_list_written_ = false;  // VERIFY_END 是否已经整行写完
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__CHECK_LOG_HPP_
