// 资源与车辆管理（04 第 2.1 节、第 6 节；ADR-05）。
//
// 管理两类资源：AMR（车辆）和工作站。记录它们是否在线、就绪，被哪个订单持有，
// 以及车辆的状态（AVAILABLE / ASSIGNED / QUARANTINED）。
// 只做状态记录和判断，不做调度决策（选哪台车、何时申请由 Orchestrator 决定），
// 不读时钟，不依赖 ROS（ADR-01）。业务错误用返回值表示，不抛异常；
// 返回错误时不修改任何状态。

#ifndef WCS_CORE__RESOURCE_MANAGER_HPP_
#define WCS_CORE__RESOURCE_MANAGER_HPP_

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "wcs_core/models.hpp"

namespace wcs
{
namespace core
{

/// 资源操作的结果。OK 以外的值都表示失败，且没有修改任何状态。
enum class ResourceResult
{
  OK,
  INVALID_ARGUMENT,     // 参数为空，或取货站与放货站相同
  DUPLICATE_DEVICE,     // 编号已被登记（车辆和工作站的编号不能重复）
  UNKNOWN_DEVICE,       // 设备事件里的编号没有登记过
  UNKNOWN_AMR,          // 车辆没有登记过
  UNKNOWN_STATION,      // 工作站没有登记过
  ORDER_ALREADY_HOLDS,  // 这个订单已经持有资源（重复申请）
  AMR_ASSIGNED,         // 车辆已被订单持有（I1）
  AMR_QUARANTINED,      // 车辆在隔离中，不能分配（I1）
  AMR_OFFLINE,          // 车辆离线
  AMR_NOT_READY,        // 车辆未就绪
  STATION_HELD,         // 工作站已被订单持有（I2）
  STATION_OFFLINE,      // 工作站离线
  STATION_NOT_READY,    // 工作站未就绪
  NOT_HELD,             // 要释放的资源没有被任何订单持有
  NOT_OWNER,            // 要释放的资源不是这个订单持有的
  ALREADY_QUARANTINED,  // 车辆已在隔离中，不能再隔离
  NOT_QUARANTINED,      // 车辆不在隔离中，无从解除
  QUARANTINE_OP_MISMATCH  // 导航结果的操作号不是本次隔离记录的那个操作（V04、E5）
};

/// 一个订单当前持有的资源。
struct HeldResources
{
  std::optional<std::string> amr_id;     // 持有的 AMR，没有则为空
  std::vector<std::string> station_ids;  // 持有的工作站，按编号排序
};

class ResourceManager
{
public:
  /// 登记一台车辆：状态 AVAILABLE，离线，未就绪（和 Vehicle 的默认值一致）。
  /// @return OK；编号为空返回 INVALID_ARGUMENT；编号已被车辆或工作站使用返回 DUPLICATE_DEVICE
  ///         （事件只带 device_id，同名时分不清是哪个设备，所以全局唯一）
  ResourceResult add_vehicle(const std::string & amr_id);

  /// 登记一个工作站：离线，未就绪。返回值同 add_vehicle。
  ResourceResult add_station(const std::string & station_id);

  /// 更新在线标志（V05、E6）。只改标志：车辆状态、资源持有者都不变。
  /// online 为 false 时就绪标志同时清零（每次都清，已离线时也一样）；
  /// online 为 true 时不改就绪标志（04 第 2.1 节）。
  /// @param device_id 车辆或工作站的编号
  /// @return OK（新值与旧值相同也返回 OK）；编号为空返回 INVALID_ARGUMENT；
  ///         编号没登记过返回 UNKNOWN_DEVICE，由调用方记录，不能静默忽略
  ResourceResult set_device_online(const std::string & device_id, bool online);

  /// 更新就绪标志（V05、E6）。只改就绪标志，设备离线时也照常记录；
  /// 返回值同 set_device_online。
  ResourceResult set_device_ready(const std::string & device_id, bool ready);

  /// AMR 可用（04 第 6 节）：状态为 AVAILABLE，且在线、就绪。编号没登记过返回 false。
  bool is_amr_available(const std::string & amr_id) const;

  /// 工作站空闲（04 第 6 节）：没有被活动订单持有，且在线、就绪。编号没登记过返回 false。
  bool is_station_idle(const std::string & station_id) const;

  /// 一次性申请订单所需的全部资源：AMR、取货站、放货站（ADR-05、T03）。
  /// 要么三项全部拿到，要么一项都不拿，以此破坏死锁的“占有并等待”条件。
  /// 成功时三项资源同时记在订单名下，车辆状态 AVAILABLE -> ASSIGNED（V01）。
  /// 先做完全部检查再一次性写入，所以失败时不会留下“拿了一半”的状态。
  /// 检查顺序：参数、重复申请、AMR、取货站、放货站；返回第一个不满足的原因。
  /// @return OK；
  ///         参数为空或取货站等于放货站返回 INVALID_ARGUMENT；
  ///         订单已持有资源返回 ORDER_ALREADY_HOLDS；
  ///         车辆未登记 UNKNOWN_AMR，已被持有 AMR_ASSIGNED（I1），隔离中 AMR_QUARANTINED（I1），
  ///         离线 AMR_OFFLINE，未就绪 AMR_NOT_READY；
  ///         工作站未登记 UNKNOWN_STATION，已被持有 STATION_HELD（I2），
  ///         离线 STATION_OFFLINE，未就绪 STATION_NOT_READY
  ResourceResult try_acquire_all(
    const std::string & order_id, const std::string & amr_id,
    const std::string & source_station, const std::string & dest_station);

  /// 释放一个工作站。只有持有者能释放，例如 T10 释放取货站。
  /// 释放没被占用的资源不当作成功：调用方的逻辑出错了，要把错误暴露出来。
  /// @return OK；参数为空 INVALID_ARGUMENT；工作站未登记 UNKNOWN_STATION；
  ///         没被占用 NOT_HELD；持有者是别的订单 NOT_OWNER
  ResourceResult release_station(const std::string & order_id, const std::string & station_id);

  /// 释放一台 AMR，车辆状态 ASSIGNED -> AVAILABLE（V02）。只有持有者能释放。
  /// 隔离中的车辆没有持有者，返回 NOT_HELD，不会因此意外解除隔离。
  /// @return OK；参数为空 INVALID_ARGUMENT；车辆未登记 UNKNOWN_AMR；
  ///         没被占用 NOT_HELD；持有者是别的订单 NOT_OWNER
  ResourceResult release_amr(const std::string & order_id, const std::string & amr_id);

  /// 释放订单持有的全部资源（T07、T09、T12、T17、T20 带 abort、T22、T25）。
  /// 只释放实际持有的部分（例如 T10 之后取货站已经释放了）；车辆回到 AVAILABLE（V02）。
  /// 不会碰其他订单的资源。
  /// @return 实际释放了哪些；订单号为空或什么都不持有时返回空结构，调用方可据此发现异常
  HeldResources release_all(const std::string & order_id);

  /// 把持有中的 AMR 转为隔离（V03，T24 取消超时；T27 属于 M4）。
  /// 成功时三件事一起完成：车辆状态 ASSIGNED -> QUARANTINED，从持有者表删除这台车
  /// （I1：隔离的车不属于任何订单），记下 nav_op_id 作为 V04 的恢复条件。
  /// 只处理 AMR：这个订单的工作站由调用方另行释放
  /// （先隔离、再释放，见 Orchestrator::apply_cancel_timeout）。
  /// @param nav_op_id 取消超时的那个导航操作的操作号
  /// @return OK；参数为空 INVALID_ARGUMENT；车辆未登记 UNKNOWN_AMR；
  ///         已在隔离中 ALREADY_QUARANTINED（原来记的操作号不被覆盖）；
  ///         没有持有者 NOT_HELD；持有者是别的订单 NOT_OWNER
  ResourceResult quarantine_amr(
    const std::string & order_id, const std::string & amr_id, const std::string & nav_op_id);

  /// 隔离前那个导航操作的终结结果到达，解除隔离（V04 第一种情况，由 E5 调用）。
  /// 只比对操作号：这是不是导航终结结果由调用方先判断。
  /// 操作号必须与本次隔离记录的一致，否则车辆后来因别的操作再次隔离时，
  /// 旧操作的迟到结果会误把它放出来（04 第 3.1 节 E5）。
  /// @return OK（车辆回到 AVAILABLE，清空操作号）；参数为空 INVALID_ARGUMENT；
  ///         车辆未登记 UNKNOWN_AMR；不在隔离中（包括已经解除过）NOT_QUARANTINED；
  ///         操作号不一致 QUARANTINE_OP_MISMATCH，保持隔离
  ResourceResult release_quarantine_by_nav_result(
    const std::string & amr_id, const std::string & op_id);

  /// 操作员确认车辆已停止，解除隔离（V04 第二种情况，ReleaseAmr 请求）。
  /// 操作员备注由调用方写进事件记录，这里不处理。
  /// @return OK（车辆回到 AVAILABLE，清空操作号）；参数为空 INVALID_ARGUMENT；
  ///         车辆未登记 UNKNOWN_AMR；不在隔离中 NOT_QUARANTINED
  ResourceResult release_quarantine_by_operator(const std::string & amr_id);

  /// 查询订单当前持有的资源。订单号为空或什么都不持有时返回空结构。
  HeldResources held_by(const std::string & order_id) const;

  /// 查询车辆。没登记过返回空。
  std::optional<Vehicle> find_vehicle(const std::string & amr_id) const;

  /// 查询工作站。没登记过返回空。
  std::optional<Station> find_station(const std::string & station_id) const;

  /// 查询持有这台 AMR 的订单号。没登记过、没有持有者（包括被隔离）都返回空。
  std::optional<std::string> owner_of_amr(const std::string & amr_id) const;

  /// 查询持有这个工作站的订单号。没登记过、没有持有者都返回空。
  std::optional<std::string> owner_of_station(const std::string & station_id) const;

  /// 全部车辆，按编号排序（用 map，遍历顺序固定，内核的输出才是确定的）。给不变量检查器用。
  const std::map<std::string, Vehicle> & vehicles() const {return vehicles_;}

  /// 全部工作站，按编号排序。给不变量检查器用。
  const std::map<std::string, Station> & stations() const {return stations_;}

  /// 车辆的持有者表（车辆编号 -> 订单号），只读。给不变量检查器用：检查器要复制真实的表，
  /// 不能按登记表逐个查询，否则表里有、登记表里没有的条目会在复制时丢掉。
  const std::map<std::string, std::string> & amr_owners() const {return amr_owners_;}

  /// 工作站的持有者表（工作站编号 -> 订单号），只读。用途同 amr_owners()。
  const std::map<std::string, std::string> & station_owners() const {return station_owners_;}

private:
  // 测试专用友元：测试借它构造公开接口做不出来的内部不一致（例如只存在于持有者表中的条目），
  // 用来验证不变量检查器。这个类只在测试中定义，运行时代码不使用。
  friend class OrchestratorTestAccess;

  /// 编号是否已被车辆或工作站使用。
  bool has_device(const std::string & device_id) const;

  /// 工作站能否被申请：已登记、没有持有者、在线、就绪（04 第 6 节“工作站空闲”）。
  /// @return OK，或第一个不满足的原因（UNKNOWN_STATION / STATION_HELD /
  ///         STATION_OFFLINE / STATION_NOT_READY）
  ResourceResult check_station_free(const std::string & station_id) const;

  std::map<std::string, Vehicle> vehicles_;
  std::map<std::string, Station> stations_;

  // 持有者表：资源编号 -> 持有它的订单号。没有持有者的资源不在表里。
  // I1、I2 靠它保证：一个资源在表里最多一项，所以最多一个持有者。
  //
  // 一致性规则：amr_owners_ 与 Vehicle::state 描述同一件事，
  // 必须同时修改，而且只能由本类的函数修改，其他代码拿不到可写的引用
  // （vehicles()、amr_owners()、station_owners() 返回的是 const 引用；
  // 测试专用友元除外，它只用于构造检查器的反例）。对应关系：
  //   ASSIGNED    <=> amr_owners_ 里有这台车
  //   AVAILABLE、QUARANTINED <=> amr_owners_ 里没有这台车（I1：隔离的车不属于任何订单）
  // 另外，Vehicle::quarantine_op_id 有值 <=> 状态是 QUARANTINED，
  // 进入和解除隔离时同时修改。
  // 这个关系由不变量检查器（invariant_checker.hpp 的 check_i1）在每次处理事件后验证（I1）。
  std::map<std::string, std::string> amr_owners_;
  std::map<std::string, std::string> station_owners_;
};

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__RESOURCE_MANAGER_HPP_
