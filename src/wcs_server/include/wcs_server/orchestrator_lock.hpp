// 编排器锁：同一个 ROS 域内只允许一个编排节点（04 第 4.7 节“单实例锁”，ADR-10）。

#ifndef WCS_SERVER__ORCHESTRATOR_LOCK_HPP_
#define WCS_SERVER__ORCHESTRATOR_LOCK_HPP_

#include <optional>
#include <string>
#include <variant>

namespace wcs
{
namespace server
{

/// 解析锁位置或加锁失败的原因。
struct LockError
{
  std::string reason;  // 给人看的中文原因
};

/// 决定锁文件位置的两项。
struct LockLocation
{
  std::string home;       // 主目录，绝对路径
  std::string domain_id;  // 写进文件名的 ROS 域编号
};

/// 检查环境变量 HOME、ROS_DOMAIN_ID 的值；空指针表示没有设置。
///
/// 两个值由调用方读出后传入，本函数不读环境变量、不碰文件，才能用构造的输入测试。
///
/// @return 锁的位置；不合规时返回原因，两项都不合规时报 HOME
std::variant<LockLocation, LockError> resolve_lock_location(
  const char * home, const char * domain_id);

/// 持有编排器锁的对象：析构时关闭句柄，锁随之放开。
///
/// 对象由 main 持有到最后，不作为节点的成员：节点对象析构时进程可能还没有退出。
/// 持有期间本进程不得派生不执行新程序、继续运行的子进程（03 第 7 节）。
class OrchestratorLock
{
public:
  OrchestratorLock() = default;
  OrchestratorLock(const OrchestratorLock &) = delete;
  OrchestratorLock & operator=(const OrchestratorLock &) = delete;
  ~OrchestratorLock();

  /// 建立锁目录、打开锁文件并加锁。不删除锁文件，不写内容。
  ///
  /// @return 成功返回空；失败返回原因，本对象不持有任何句柄
  /// @throws std::logic_error 本对象已经持有锁
  std::optional<LockError> acquire(const LockLocation & location);

private:
  int fd_ = -1;  // 持有锁的句柄，-1 表示没有持有
};

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__ORCHESTRATOR_LOCK_HPP_
