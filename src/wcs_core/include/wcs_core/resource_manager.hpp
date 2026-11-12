// 资源与车辆管理（04 第 2.1 节、第 6 节；ADR-05）。
//
// 管理两类资源：AMR（车辆）和工作站。记录它们是否在线、就绪，被哪个订单持有，
// 以及车辆的状态（AVAILABLE / ASSIGNED / QUARANTINED）。
// 只做状态记录和判断，不做调度决策（选哪台车、何时申请由任务 1.5 决定），
// 不读时钟，不依赖 ROS（ADR-01）。业务错误用返回值表示，不抛异常；
// 返回错误时不修改任何状态。

#ifndef WCS_CORE__RESOURCE_MANAGER_HPP_
#define WCS_CORE__RESOURCE_MANAGER_HPP_

#include <map>
#include <optional>
#include <string>

#include "wcs_core/models.hpp"

namespace wcs
{
namespace core
{

/// 资源操作的结果。OK 以外的值都表示失败，且没有修改任何状态。
/// 后续批次会在这里增加申请、释放、隔离用到的失败原因。
enum class ResourceResult
{
  OK,
  INVALID_ARGUMENT,  // 参数为空
  DUPLICATE_DEVICE,  // 编号已被登记（车辆和工作站的编号不能重复）
  UNKNOWN_DEVICE     // 编号没有登记过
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
  /// 不改 ready：规格没有规定离线时 ready 是否清零，这里按字面实现。
  /// @param device_id 车辆或工作站的编号
  /// @return OK（新值与旧值相同也返回 OK）；编号为空返回 INVALID_ARGUMENT；
  ///         编号没登记过返回 UNKNOWN_DEVICE，由调用方记录，不能静默忽略
  ResourceResult set_device_online(const std::string & device_id, bool online);

  /// 更新就绪标志（V05、E6）。规则同 set_device_online。
  ResourceResult set_device_ready(const std::string & device_id, bool ready);

  /// AMR 可用（04 第 6 节）：状态为 AVAILABLE，且在线、就绪。编号没登记过返回 false。
  bool is_amr_available(const std::string & amr_id) const;

  /// 工作站空闲（04 第 6 节）：没有被活动订单持有，且在线、就绪。编号没登记过返回 false。
  bool is_station_idle(const std::string & station_id) const;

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

private:
  /// 编号是否已被车辆或工作站使用。
  bool has_device(const std::string & device_id) const;

  std::map<std::string, Vehicle> vehicles_;
  std::map<std::string, Station> stations_;

  // 持有者表：资源编号 -> 持有它的订单号。没有持有者的资源不在表里。
  // I1、I2 靠它保证：一个资源在表里最多一项，所以最多一个持有者。
  //
  // 一致性规则：amr_owners_ 与 Vehicle::state 描述同一件事，
  // 必须同时修改，而且只能由本类的函数修改，其他代码拿不到可写的引用
  // （vehicles() 返回的是 const 引用）。对应关系：
  //   ASSIGNED    <=> amr_owners_ 里有这台车
  //   AVAILABLE、QUARANTINED <=> amr_owners_ 里没有这台车（I1：隔离的车不属于任何订单）
  // 这个关系由任务 1.7 的不变量检查器在每次处理事件后验证（I1）。
  std::map<std::string, std::string> amr_owners_;
  std::map<std::string, std::string> station_owners_;
};

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__RESOURCE_MANAGER_HPP_
