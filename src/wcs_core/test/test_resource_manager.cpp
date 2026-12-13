// 资源与车辆管理的测试：登记、在线与就绪标志、可用与空闲判断、查询、申请与释放、隔离。

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "wcs_core/models.hpp"
#include "wcs_core/resource_manager.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

namespace
{

// 取车辆。不存在时让测试失败，并返回一个默认的车辆，后面的断言不会解引用空值。
Vehicle find_vehicle_or_fail(const ResourceManager & manager, const std::string & amr_id)
{
  const auto vehicle = manager.find_vehicle(amr_id);
  if (!vehicle.has_value()) {
    ADD_FAILURE() << "车辆不存在：" << amr_id;
    return Vehicle{};
  }
  return *vehicle;
}

// 取工作站。不存在时让测试失败，并返回一个默认的工作站。
Station find_station_or_fail(const ResourceManager & manager, const std::string & station_id)
{
  const auto station = manager.find_station(station_id);
  if (!station.has_value()) {
    ADD_FAILURE() << "工作站不存在：" << station_id;
    return Station{};
  }
  return *station;
}

}  // namespace

// ---------- 工作站结构 ----------

TEST(Station, Normal_NewStation_OfflineNotReady)
{
  const Station station;
  EXPECT_TRUE(station.station_id.empty());
  EXPECT_FALSE(station.online);
  EXPECT_FALSE(station.ready);
}

// ---------- 登记 ----------

TEST(Registry, Normal_AddVehicle_AvailableOfflineNotReady)
{
  ResourceManager manager;
  EXPECT_EQ(manager.add_vehicle("robot1"), ResourceResult::OK);

  const auto vehicle = manager.find_vehicle("robot1");
  ASSERT_TRUE(vehicle.has_value());
  EXPECT_EQ(vehicle->amr_id, "robot1");
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  EXPECT_FALSE(vehicle->online);
  EXPECT_FALSE(vehicle->ready);
  EXPECT_FALSE(vehicle->quarantine_op_id.has_value());
}

TEST(Registry, Normal_AddStation_OfflineNotReady)
{
  ResourceManager manager;
  EXPECT_EQ(manager.add_station("STATION_A"), ResourceResult::OK);

  const auto station = manager.find_station("STATION_A");
  ASSERT_TRUE(station.has_value());
  EXPECT_EQ(station->station_id, "STATION_A");
  EXPECT_FALSE(station->online);
  EXPECT_FALSE(station->ready);
}

TEST(Registry, Normal_ListedInIdOrder_NotInsertionOrder)
{
  // 遍历顺序必须固定，内核的输出才是确定的（ADR-01）
  ResourceManager manager;
  manager.add_vehicle("robot2");
  manager.add_vehicle("robot1");
  manager.add_station("STATION_B");
  manager.add_station("STATION_A");

  EXPECT_EQ(manager.vehicles().begin()->first, "robot1");
  EXPECT_EQ(manager.vehicles().size(), 2u);
  EXPECT_EQ(manager.stations().begin()->first, "STATION_A");
  EXPECT_EQ(manager.stations().size(), 2u);
}

TEST(Registry, Invalid_EmptyId_Rejected)
{
  ResourceManager manager;
  EXPECT_EQ(manager.add_vehicle(""), ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(manager.add_station(""), ResourceResult::INVALID_ARGUMENT);
  EXPECT_TRUE(manager.vehicles().empty());
  EXPECT_TRUE(manager.stations().empty());
}

TEST(Registry, Invalid_DuplicateSameKind_RejectedAndFlagsKept)
{
  ResourceManager manager;
  manager.add_vehicle("robot1");
  manager.add_station("STATION_A");
  manager.set_device_online("robot1", true);
  manager.set_device_online("STATION_A", true);

  EXPECT_EQ(manager.add_vehicle("robot1"), ResourceResult::DUPLICATE_DEVICE);
  EXPECT_EQ(manager.add_station("STATION_A"), ResourceResult::DUPLICATE_DEVICE);
  // 重复登记不能把已有的标志重置
  EXPECT_TRUE(find_vehicle_or_fail(manager, "robot1").online);
  EXPECT_TRUE(find_station_or_fail(manager, "STATION_A").online);
}

TEST(Registry, Invalid_DuplicateAcrossKinds_Rejected)
{
  // 事件只带 device_id，车和站同名时分不清是哪个设备
  ResourceManager manager;
  manager.add_vehicle("robot1");
  manager.add_station("STATION_A");

  EXPECT_EQ(manager.add_station("robot1"), ResourceResult::DUPLICATE_DEVICE);
  EXPECT_EQ(manager.add_vehicle("STATION_A"), ResourceResult::DUPLICATE_DEVICE);
  EXPECT_EQ(manager.vehicles().size(), 1u);
  EXPECT_EQ(manager.stations().size(), 1u);
}

// ---------- 可用与空闲（04 第 6 节） ----------

TEST(Schedule, AmrAvailable_RequiresOnlineAndReady)
{
  ResourceManager manager;
  manager.add_vehicle("robot1");
  EXPECT_FALSE(manager.is_amr_available("robot1"));  // 离线、未就绪

  manager.set_device_online("robot1", true);
  EXPECT_FALSE(manager.is_amr_available("robot1"));  // 在线但未就绪

  manager.set_device_ready("robot1", true);
  EXPECT_TRUE(manager.is_amr_available("robot1"));

  manager.set_device_online("robot1", false);
  // 离线会清除就绪标志（04 第 2.1 节），这里重新报告就绪，保证测的仍是“就绪但离线”
  manager.set_device_ready("robot1", true);
  EXPECT_TRUE(find_vehicle_or_fail(manager, "robot1").ready);
  EXPECT_FALSE(manager.is_amr_available("robot1"));  // 就绪但离线
}

TEST(Schedule, StationIdle_RequiresOnlineAndReady)
{
  ResourceManager manager;
  manager.add_station("STATION_A");
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));

  manager.set_device_online("STATION_A", true);
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));

  manager.set_device_ready("STATION_A", true);
  EXPECT_TRUE(manager.is_station_idle("STATION_A"));

  manager.set_device_online("STATION_A", false);
  // 同上：离线清除了就绪标志，重新报告就绪后测“就绪但离线”
  manager.set_device_ready("STATION_A", true);
  EXPECT_TRUE(find_station_or_fail(manager, "STATION_A").ready);
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));  // 就绪但离线
}

TEST(Schedule, Invalid_UnknownOrEmptyId_NotAvailableNorIdle)
{
  ResourceManager manager;
  manager.add_vehicle("robot1");
  manager.add_station("STATION_A");

  EXPECT_FALSE(manager.is_amr_available("robot9"));
  EXPECT_FALSE(manager.is_amr_available(""));
  EXPECT_FALSE(manager.is_station_idle("STATION_Z"));
  EXPECT_FALSE(manager.is_station_idle(""));
  // 编号属于另一类设备也不算：车辆编号不能当工作站用
  EXPECT_FALSE(manager.is_station_idle("robot1"));
  EXPECT_FALSE(manager.is_amr_available("STATION_A"));
}

// ---------- 在线与就绪标志（V05、E6） ----------

TEST(Vehicle, V05_OnlineAndReadyChange_StateStaysAvailable)
{
  ResourceManager manager;
  manager.add_vehicle("robot1");

  EXPECT_EQ(manager.set_device_online("robot1", true), ResourceResult::OK);
  EXPECT_EQ(manager.set_device_ready("robot1", true), ResourceResult::OK);

  const Vehicle vehicle = find_vehicle_or_fail(manager, "robot1");
  EXPECT_TRUE(vehicle.online);
  EXPECT_TRUE(vehicle.ready);
  EXPECT_EQ(vehicle.state, VehicleState::AVAILABLE);
  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
}

TEST(Vehicle, V05_Offline_ReadyFlagCleared)
{
  ResourceManager manager;
  manager.add_vehicle("robot1");
  manager.set_device_online("robot1", true);
  manager.set_device_ready("robot1", true);

  manager.set_device_online("robot1", false);

  const Vehicle vehicle = find_vehicle_or_fail(manager, "robot1");
  EXPECT_FALSE(vehicle.online);
  EXPECT_FALSE(vehicle.ready);
  EXPECT_EQ(vehicle.state, VehicleState::AVAILABLE);
}

TEST(Station, E6_FlagsChange_ReflectedInQuery)
{
  ResourceManager manager;
  manager.add_station("STATION_A");

  EXPECT_EQ(manager.set_device_online("STATION_A", true), ResourceResult::OK);
  EXPECT_EQ(manager.set_device_ready("STATION_A", true), ResourceResult::OK);

  const Station station = find_station_or_fail(manager, "STATION_A");
  EXPECT_TRUE(station.online);
  EXPECT_TRUE(station.ready);
}

TEST(Station, E6_Offline_ReadyFlagCleared)
{
  ResourceManager manager;
  manager.add_station("STATION_A");
  manager.set_device_online("STATION_A", true);
  manager.set_device_ready("STATION_A", true);

  manager.set_device_online("STATION_A", false);

  const Station station = find_station_or_fail(manager, "STATION_A");
  EXPECT_FALSE(station.online);
  EXPECT_FALSE(station.ready);
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));
}

TEST(Device, E6_UnknownDevice_RejectedNothingCreated)
{
  ResourceManager manager;
  manager.add_vehicle("robot1");

  EXPECT_EQ(manager.set_device_online("robot9", true), ResourceResult::UNKNOWN_DEVICE);
  EXPECT_EQ(manager.set_device_ready("robot9", true), ResourceResult::UNKNOWN_DEVICE);
  // 没登记的设备不会因为收到状态事件而被悄悄创建
  EXPECT_FALSE(manager.find_vehicle("robot9").has_value());
  EXPECT_EQ(manager.vehicles().size(), 1u);
  EXPECT_TRUE(manager.stations().empty());
}

TEST(Device, E6_EmptyId_Rejected)
{
  ResourceManager manager;
  EXPECT_EQ(manager.set_device_online("", true), ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(manager.set_device_ready("", true), ResourceResult::INVALID_ARGUMENT);
}

TEST(Device, E6_SameValueTwice_OkAndUnchanged)
{
  ResourceManager manager;
  manager.add_vehicle("robot1");

  EXPECT_EQ(manager.set_device_online("robot1", true), ResourceResult::OK);
  EXPECT_EQ(manager.set_device_online("robot1", true), ResourceResult::OK);
  EXPECT_TRUE(find_vehicle_or_fail(manager, "robot1").online);

  EXPECT_EQ(manager.set_device_ready("robot1", false), ResourceResult::OK);
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").ready);
}

// ---------- 查询 ----------

TEST(Query, Normal_UnknownOrNoOwner_ReturnsEmpty)
{
  ResourceManager manager;
  manager.add_vehicle("robot1");
  manager.add_station("STATION_A");

  EXPECT_FALSE(manager.find_vehicle("robot9").has_value());
  EXPECT_FALSE(manager.find_station("STATION_Z").has_value());
  EXPECT_FALSE(manager.find_vehicle("STATION_A").has_value());
  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(manager.owner_of_amr("robot9").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(manager.owner_of_station("").has_value());
}

// ---------- 申请与释放 ----------

namespace
{

/// 登记一台车辆或工作站，并让它上线、就绪。
void add_ready_amr(ResourceManager & manager, const std::string & amr_id)
{
  manager.add_vehicle(amr_id);
  manager.set_device_online(amr_id, true);
  manager.set_device_ready(amr_id, true);
}

void add_ready_station(ResourceManager & manager, const std::string & station_id)
{
  manager.add_station(station_id);
  manager.set_device_online(station_id, true);
  manager.set_device_ready(station_id, true);
}

}  // namespace

// ----- 申请：成功 -----

TEST(Vehicle, V01_AcquireAll_AmrAssigned)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");

  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::OK);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::ASSIGNED);
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");
  EXPECT_FALSE(manager.is_amr_available("robot1"));
}

TEST(Resource, ADR05_AllFree_AllThreeHeldByOrder)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");

  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  EXPECT_EQ(manager.owner_of_station("STATION_A"), "ORD-000001");
  EXPECT_EQ(manager.owner_of_station("STATION_B"), "ORD-000001");
  const HeldResources held = manager.held_by("ORD-000001");
  ASSERT_TRUE(held.amr_id.has_value());
  EXPECT_EQ(held.amr_id.value(), "robot1");
  EXPECT_EQ(held.station_ids, (std::vector<std::string>{"STATION_A", "STATION_B"}));
}

// ----- 申请：全有或全无（ADR-05） -----

TEST(Resource, ADR05_DestHeld_NothingAcquired)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_amr(manager, "robot2");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  add_ready_station(manager, "STATION_C");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  // 第二个订单的车和取货站都空闲，只有放货站被占用：三项都不能拿
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000002", "robot2", "STATION_C", "STATION_B"),
    ResourceResult::STATION_HELD);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot2").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(manager.owner_of_amr("robot2").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_C").has_value());
  EXPECT_EQ(manager.owner_of_station("STATION_B"), "ORD-000001");
  EXPECT_TRUE(manager.is_amr_available("robot2"));
  EXPECT_TRUE(manager.is_station_idle("STATION_C"));
}

TEST(Resource, I2_StationHeldAsOtherOrdersDest_UsedAsSource_Rejected)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_amr(manager, "robot2");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  add_ready_station(manager, "STATION_C");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  // STATION_B 是订单 1 的放货站，订单 2 想把它当取货站
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000002", "robot2", "STATION_B", "STATION_C"),
    ResourceResult::STATION_HELD);

  EXPECT_FALSE(manager.owner_of_amr("robot2").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_C").has_value());
  EXPECT_EQ(manager.owner_of_station("STATION_B"), "ORD-000001");
}

TEST(Resource, I1_AmrHeldByOtherOrder_RejectedNothingAcquired)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  add_ready_station(manager, "STATION_C");
  add_ready_station(manager, "STATION_D");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  EXPECT_EQ(
    manager.try_acquire_all("ORD-000002", "robot1", "STATION_C", "STATION_D"),
    ResourceResult::AMR_ASSIGNED);

  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");  // 持有者没有被抢走
  EXPECT_FALSE(manager.owner_of_station("STATION_C").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_D").has_value());
}

TEST(Resource, ADR05_AmrOffline_NothingAcquired)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.set_device_online("robot1", false);

  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::AMR_OFFLINE);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(manager.owner_of_station("STATION_A").has_value());
}

TEST(Resource, ADR05_AmrNotReady_NothingAcquired)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.set_device_ready("robot1", false);

  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::AMR_NOT_READY);

  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_B").has_value());
}

TEST(Resource, ADR05_SourceOffline_NothingAcquired)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.set_device_online("STATION_A", false);

  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::STATION_OFFLINE);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_B").has_value());
}

TEST(Resource, ADR05_DestNotReady_NothingAcquired)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.set_device_ready("STATION_B", false);

  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::STATION_NOT_READY);

  // 取货站本身是空闲的，但因为放货站不行，也不能拿
  EXPECT_FALSE(manager.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
}

TEST(Resource, ADR05_SameOrderAcquiresTwice_RejectedFirstHoldingKept)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_amr(manager, "robot2");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  add_ready_station(manager, "STATION_C");
  add_ready_station(manager, "STATION_D");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  // 同一个订单换一批设备再申请一次，也要拒绝
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot2", "STATION_C", "STATION_D"),
    ResourceResult::ORDER_ALREADY_HOLDS);

  EXPECT_FALSE(manager.owner_of_amr("robot2").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_C").has_value());
  EXPECT_EQ(manager.held_by("ORD-000001").amr_id.value(), "robot1");
}

TEST(Resource, ADR05_UnknownDevices_RejectedNothingAcquired)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");

  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot9", "STATION_A", "STATION_B"),
    ResourceResult::UNKNOWN_AMR);
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_Z", "STATION_B"),
    ResourceResult::UNKNOWN_STATION);
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_Z"),
    ResourceResult::UNKNOWN_STATION);
  // 编号属于另一类设备：车辆编号不能当工作站，工作站编号不能当车辆
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "robot1", "STATION_B"),
    ResourceResult::UNKNOWN_STATION);
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "STATION_A", "STATION_A", "STATION_B"),
    ResourceResult::UNKNOWN_AMR);

  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_A").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_B").has_value());
  EXPECT_TRUE(manager.held_by("ORD-000001").station_ids.empty());
}

TEST(Resource, ADR05_EmptyArgOrSameStations_Rejected)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");

  EXPECT_EQ(
    manager.try_acquire_all("", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "", "STATION_A", "STATION_B"),
    ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "", "STATION_B"),
    ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", ""),
    ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_A"),
    ResourceResult::INVALID_ARGUMENT);

  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_A").has_value());
}

// ----- 可用与空闲：申请之后（需要先申请资源才能测的部分） -----

TEST(Schedule, AmrNotAvailable_WhenAssigned)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  ASSERT_TRUE(manager.is_amr_available("robot1"));

  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  // 在线、就绪，但状态是 ASSIGNED，所以不可用（04 第 6 节）
  EXPECT_TRUE(find_vehicle_or_fail(manager, "robot1").online);
  EXPECT_TRUE(find_vehicle_or_fail(manager, "robot1").ready);
  EXPECT_FALSE(manager.is_amr_available("robot1"));
}

TEST(Schedule, StationNotIdle_WhenHeld)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  ASSERT_TRUE(manager.is_station_idle("STATION_A"));

  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  // 在线、就绪，但被订单持有，所以不空闲；取货站和放货站都一样
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));
  EXPECT_FALSE(manager.is_station_idle("STATION_B"));
}

// ----- 离线后重新上线（V05；用到上面的辅助函数，所以放在这里） -----

TEST(Vehicle, V05_ReconnectWithoutReady_NotAvailable)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  manager.set_device_online("robot1", false);

  manager.set_device_online("robot1", true);

  // 上线不恢复就绪标志：还没重新报告就绪，就不能分配
  const Vehicle vehicle = find_vehicle_or_fail(manager, "robot1");
  EXPECT_TRUE(vehicle.online);
  EXPECT_FALSE(vehicle.ready);
  EXPECT_FALSE(manager.is_amr_available("robot1"));

  manager.set_device_ready("robot1", true);
  EXPECT_TRUE(manager.is_amr_available("robot1"));
}

TEST(Vehicle, V05_ReadyWhileOffline_KeptOnReconnect)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  manager.set_device_online("robot1", false);

  // 离线期间的就绪报告照常记录，不按在线状态拦截
  EXPECT_EQ(manager.set_device_ready("robot1", true), ResourceResult::OK);
  const Vehicle offline = find_vehicle_or_fail(manager, "robot1");
  EXPECT_FALSE(offline.online);
  EXPECT_TRUE(offline.ready);
  EXPECT_FALSE(manager.is_amr_available("robot1"));

  // 上线不改就绪标志，所以先报就绪、后上线的顺序也能分配
  manager.set_device_online("robot1", true);
  EXPECT_TRUE(manager.is_amr_available("robot1"));
}

TEST(Vehicle, V05_OfflineAgain_ClearsReadyReportedWhileOffline)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  manager.set_device_online("robot1", false);
  manager.set_device_ready("robot1", true);

  // 已经离线时再收到离线事件也清除就绪标志，不看原来是否在线
  manager.set_device_online("robot1", false);

  const Vehicle vehicle = find_vehicle_or_fail(manager, "robot1");
  EXPECT_FALSE(vehicle.online);
  EXPECT_FALSE(vehicle.ready);
}

TEST(Vehicle, V05_ReadyWithdrawnWhileOffline_NotAvailableOnReconnect)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  manager.set_device_online("robot1", false);

  // 离线期间先报告就绪、后撤回，两次都照常记录，以最后一次为准
  EXPECT_EQ(manager.set_device_ready("robot1", true), ResourceResult::OK);
  EXPECT_TRUE(find_vehicle_or_fail(manager, "robot1").ready);
  EXPECT_EQ(manager.set_device_ready("robot1", false), ResourceResult::OK);
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").ready);

  manager.set_device_online("robot1", true);

  const Vehicle vehicle = find_vehicle_or_fail(manager, "robot1");
  EXPECT_TRUE(vehicle.online);
  EXPECT_FALSE(vehicle.ready);
  EXPECT_FALSE(manager.is_amr_available("robot1"));
}

TEST(Station, E6_OfflineAgain_ClearsReadyReportedWhileOffline)
{
  ResourceManager manager;
  add_ready_station(manager, "STATION_A");
  manager.set_device_online("STATION_A", false);
  manager.set_device_ready("STATION_A", true);

  // 工作站规则相同：已经离线时再收到离线事件也清除就绪标志
  manager.set_device_online("STATION_A", false);

  const Station station = find_station_or_fail(manager, "STATION_A");
  EXPECT_FALSE(station.online);
  EXPECT_FALSE(station.ready);
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));
}

TEST(Station, E6_ReadyWithdrawnWhileOffline_NotIdleOnReconnect)
{
  ResourceManager manager;
  add_ready_station(manager, "STATION_A");
  manager.set_device_online("STATION_A", false);

  // 工作站规则相同：离线期间撤回就绪，上线后仍不空闲
  EXPECT_EQ(manager.set_device_ready("STATION_A", true), ResourceResult::OK);
  EXPECT_TRUE(find_station_or_fail(manager, "STATION_A").ready);
  EXPECT_EQ(manager.set_device_ready("STATION_A", false), ResourceResult::OK);
  EXPECT_FALSE(find_station_or_fail(manager, "STATION_A").ready);

  manager.set_device_online("STATION_A", true);

  const Station station = find_station_or_fail(manager, "STATION_A");
  EXPECT_TRUE(station.online);
  EXPECT_FALSE(station.ready);
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));
}

// ----- 标志变化不影响持有关系（V05、E6，需要先申请资源才能测的测试） -----

TEST(Vehicle, V05_AssignedAmrOffline_StateUnchanged)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  manager.set_device_online("robot1", false);

  // 掉线只改标志，车辆仍被订单持有，不会被偷偷释放
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").online);
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").ready);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::ASSIGNED);
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");
}

TEST(Station, E6_HeldStationOffline_OwnerKept)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  manager.set_device_online("STATION_A", false);

  EXPECT_EQ(manager.owner_of_station("STATION_A"), "ORD-000001");
  EXPECT_FALSE(find_station_or_fail(manager, "STATION_A").ready);
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));
}

TEST(Station, E6_HeldStationBackOnline_StillNotIdleUntilReleased)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");
  manager.set_device_online("STATION_A", false);
  manager.set_device_online("STATION_A", true);

  EXPECT_FALSE(manager.is_station_idle("STATION_A"));
  // 重新报告就绪后仍不空闲：重新上线、就绪都不等于被释放
  manager.set_device_ready("STATION_A", true);
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));
  manager.release_station("ORD-000001", "STATION_A");
  EXPECT_TRUE(manager.is_station_idle("STATION_A"));
}

TEST(Station, E6_HeldStationBackOnlineWithoutReady_NotIdleAfterRelease)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");
  manager.set_device_online("STATION_A", false);
  manager.set_device_online("STATION_A", true);

  ASSERT_EQ(manager.release_station("ORD-000001", "STATION_A"), ResourceResult::OK);

  // 释放了持有，但重新上线后还没报告就绪，所以仍不空闲
  EXPECT_FALSE(find_station_or_fail(manager, "STATION_A").ready);
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));
}

// ----- 释放 -----

TEST(Vehicle, V02_ReleaseAmrByOwner_Available)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  EXPECT_EQ(manager.release_amr("ORD-000001", "robot1"), ResourceResult::OK);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
  EXPECT_TRUE(manager.is_amr_available("robot1"));
}

TEST(Resource, ReleaseStation_ByOwner_FreedOthersKept)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  // T10：装货成功后只释放取货站
  EXPECT_EQ(manager.release_station("ORD-000001", "STATION_A"), ResourceResult::OK);

  EXPECT_TRUE(manager.is_station_idle("STATION_A"));
  EXPECT_EQ(manager.owner_of_station("STATION_B"), "ORD-000001");
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");
  EXPECT_EQ(manager.held_by("ORD-000001").station_ids, std::vector<std::string>{"STATION_B"});
}

TEST(Resource, Release_ByNonOwner_RejectedUnchanged)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  EXPECT_EQ(manager.release_station("ORD-000002", "STATION_A"), ResourceResult::NOT_OWNER);
  EXPECT_EQ(manager.release_amr("ORD-000002", "robot1"), ResourceResult::NOT_OWNER);

  EXPECT_EQ(manager.owner_of_station("STATION_A"), "ORD-000001");
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::ASSIGNED);
}

TEST(Resource, Release_NotHeld_Rejected)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");

  EXPECT_EQ(manager.release_station("ORD-000001", "STATION_A"), ResourceResult::NOT_HELD);
  EXPECT_EQ(manager.release_amr("ORD-000001", "robot1"), ResourceResult::NOT_HELD);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
}

TEST(Resource, Release_SecondTime_RejectedAsNotHeld)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");
  ASSERT_EQ(manager.release_station("ORD-000001", "STATION_A"), ResourceResult::OK);

  EXPECT_EQ(manager.release_station("ORD-000001", "STATION_A"), ResourceResult::NOT_HELD);
}

TEST(Resource, Release_UnknownId_Rejected)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");

  EXPECT_EQ(manager.release_station("ORD-000001", "STATION_Z"), ResourceResult::UNKNOWN_STATION);
  EXPECT_EQ(manager.release_amr("ORD-000001", "robot9"), ResourceResult::UNKNOWN_AMR);
  // 编号属于另一类设备
  EXPECT_EQ(manager.release_station("ORD-000001", "robot1"), ResourceResult::UNKNOWN_STATION);
  EXPECT_EQ(manager.release_amr("ORD-000001", "STATION_A"), ResourceResult::UNKNOWN_AMR);
}

TEST(Resource, Release_EmptyArg_Rejected)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");

  EXPECT_EQ(manager.release_station("", "STATION_A"), ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(manager.release_station("ORD-000001", ""), ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(manager.release_amr("", "robot1"), ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(manager.release_amr("ORD-000001", ""), ResourceResult::INVALID_ARGUMENT);
}

TEST(Vehicle, V02_ReleaseAll_ThreeFreedAmrAvailable)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  const HeldResources released = manager.release_all("ORD-000001");

  ASSERT_TRUE(released.amr_id.has_value());
  EXPECT_EQ(released.amr_id.value(), "robot1");
  EXPECT_EQ(released.station_ids, (std::vector<std::string>{"STATION_A", "STATION_B"}));
  EXPECT_TRUE(manager.is_amr_available("robot1"));
  EXPECT_TRUE(manager.is_station_idle("STATION_A"));
  EXPECT_TRUE(manager.is_station_idle("STATION_B"));
  EXPECT_FALSE(manager.held_by("ORD-000001").amr_id.has_value());
}

TEST(Resource, ReleaseAll_PartialHoldings_OnlyHeldFreed)
{
  // T10 已经释放了取货站，之后失败（例如 T16 转人工后 T20 带 abort）只剩放货站和车
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");
  manager.release_station("ORD-000001", "STATION_A");

  const HeldResources released = manager.release_all("ORD-000001");

  EXPECT_EQ(released.amr_id, "robot1");
  EXPECT_EQ(released.station_ids, std::vector<std::string>{"STATION_B"});
  EXPECT_TRUE(manager.is_amr_available("robot1"));
}

TEST(Resource, ReleaseAll_HoldsNothing_EmptyAndOthersUntouched)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  const HeldResources released = manager.release_all("ORD-000002");

  EXPECT_FALSE(released.amr_id.has_value());
  EXPECT_TRUE(released.station_ids.empty());
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");
  EXPECT_EQ(manager.owner_of_station("STATION_A"), "ORD-000001");
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::ASSIGNED);
}

TEST(Resource, ReleaseAll_TwoOrders_OnlyThatOrderFreed)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_amr(manager, "robot2");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  add_ready_station(manager, "STATION_C");
  add_ready_station(manager, "STATION_D");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");
  manager.try_acquire_all("ORD-000002", "robot2", "STATION_C", "STATION_D");

  manager.release_all("ORD-000001");

  EXPECT_EQ(manager.owner_of_amr("robot2"), "ORD-000002");
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot2").state, VehicleState::ASSIGNED);
  EXPECT_EQ(
    manager.held_by("ORD-000002").station_ids,
    (std::vector<std::string>{"STATION_C", "STATION_D"}));
}

TEST(Resource, ReleaseAll_EmptyOrderId_ReturnsEmpty)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  EXPECT_FALSE(manager.release_all("").amr_id.has_value());
  EXPECT_TRUE(manager.release_all("").station_ids.empty());
}

TEST(Resource, ReleaseAll_OrderIdRefersToOwnerEntry_AllFreed)
{
  // 参数是持有者表里那一项订单号的引用：释放车辆时这一项被删除，引用随之失效。
  // release_all 必须先复制订单号，否则释放工作站时拿失效的引用比较（未定义行为，
  // Sanitizer 构建下报 heap-use-after-free）。
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  ASSERT_EQ(
    manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::OK);
  const std::string & owner_entry = manager.amr_owners().at("robot1");
  ASSERT_EQ(owner_entry, "ORD-000001");

  const HeldResources released = manager.release_all(owner_entry);

  ASSERT_TRUE(released.amr_id.has_value());
  EXPECT_EQ(released.amr_id.value(), "robot1");
  std::vector<std::string> stations = released.station_ids;
  std::sort(stations.begin(), stations.end());
  EXPECT_EQ(stations, (std::vector<std::string>{"STATION_A", "STATION_B"}));
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
  EXPECT_TRUE(manager.is_amr_available("robot1"));
  EXPECT_TRUE(manager.is_station_idle("STATION_A"));
  EXPECT_TRUE(manager.is_station_idle("STATION_B"));
  EXPECT_TRUE(manager.amr_owners().empty());
  EXPECT_TRUE(manager.station_owners().empty());
}

TEST(Resource, Normal_AfterReleaseAll_NextOrderCanAcquire)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");
  manager.release_all("ORD-000001");

  EXPECT_EQ(
    manager.try_acquire_all("ORD-000002", "robot1", "STATION_B", "STATION_A"),
    ResourceResult::OK);
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000002");
}

// ----- 查询 -----

TEST(HeldResources, Normal_DefaultIsEmpty)
{
  const HeldResources held;
  EXPECT_FALSE(held.amr_id.has_value());
  EXPECT_TRUE(held.station_ids.empty());
}

TEST(Query, Boundary_HeldByUnknownOrEmptyOrder_ReturnsEmpty)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  EXPECT_FALSE(manager.held_by("ORD-000009").amr_id.has_value());
  EXPECT_TRUE(manager.held_by("ORD-000009").station_ids.empty());
  EXPECT_FALSE(manager.held_by("").amr_id.has_value());
  EXPECT_TRUE(manager.held_by("").station_ids.empty());
}

// ---------- 隔离 ----------

namespace
{

/// 登记 robot1、STATION_A、STATION_B 并上线、就绪，ORD-000001 申请全部三项。
void acquire_for_first_order(ResourceManager & manager)
{
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");
}

}  // namespace

// ----- 进入隔离（V03、I1） -----

TEST(Vehicle, V03_QuarantineByOwner_QuarantinedOwnerClearedOpRecorded)
{
  ResourceManager manager;
  acquire_for_first_order(manager);

  EXPECT_EQ(
    manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::OK);

  const Vehicle vehicle = find_vehicle_or_fail(manager, "robot1");
  EXPECT_EQ(vehicle.state, VehicleState::QUARANTINED);
  ASSERT_TRUE(vehicle.quarantine_op_id.has_value());
  EXPECT_EQ(vehicle.quarantine_op_id.value(), "ORD-000001-01-NAV_SOURCE");
  // I1：隔离的车不属于任何订单
  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(manager.held_by("ORD-000001").amr_id.has_value());
  // 只处理车：订单的工作站没有被动
  EXPECT_EQ(manager.owner_of_station("STATION_A"), "ORD-000001");
  EXPECT_EQ(manager.owner_of_station("STATION_B"), "ORD-000001");
}

TEST(Vehicle, V03_AlreadyQuarantined_RejectedOpIdKept)
{
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");

  EXPECT_EQ(
    manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-05-NAV_DEST"),
    ResourceResult::ALREADY_QUARANTINED);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").quarantine_op_id, "ORD-000001-01-NAV_SOURCE");
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);
}

TEST(Vehicle, V03_AmrNotAssigned_RejectedNothingChanged)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");

  EXPECT_EQ(
    manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::NOT_HELD);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").quarantine_op_id.has_value());
}

TEST(Vehicle, V03_NonOwner_RejectedNothingChanged)
{
  ResourceManager manager;
  acquire_for_first_order(manager);

  EXPECT_EQ(
    manager.quarantine_amr("ORD-000002", "robot1", "ORD-000002-01-NAV_SOURCE"),
    ResourceResult::NOT_OWNER);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::ASSIGNED);
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").quarantine_op_id.has_value());
}

TEST(Vehicle, V03_EmptyArgOrUnknownAmr_Rejected)
{
  ResourceManager manager;
  acquire_for_first_order(manager);

  EXPECT_EQ(
    manager.quarantine_amr("", "robot1", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(
    manager.quarantine_amr("ORD-000001", "", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(
    manager.quarantine_amr("ORD-000001", "robot1", ""),
    ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(
    manager.quarantine_amr("ORD-000001", "robot9", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::UNKNOWN_AMR);

  // 失败时什么都不改
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::ASSIGNED);
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").quarantine_op_id.has_value());
}

// ----- 隔离中的车辆不能被分配、不能被释放（I1） -----

TEST(Resource, I1_QuarantinedAmr_NotAssigned)
{
  ResourceManager manager;
  acquire_for_first_order(manager);
  add_ready_station(manager, "STATION_C");
  add_ready_station(manager, "STATION_D");
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");
  manager.release_all("ORD-000001");  // 订单结束，工作站释放，车仍然隔离

  EXPECT_EQ(
    manager.try_acquire_all("ORD-000002", "robot1", "STATION_C", "STATION_D"),
    ResourceResult::AMR_QUARANTINED);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);
  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_C").has_value());
  EXPECT_FALSE(manager.owner_of_station("STATION_D").has_value());
  // 车辆在线、就绪也不可用
  EXPECT_TRUE(find_vehicle_or_fail(manager, "robot1").online);
  EXPECT_TRUE(find_vehicle_or_fail(manager, "robot1").ready);
  EXPECT_FALSE(manager.is_amr_available("robot1"));
}

TEST(Vehicle, V03_QuarantinedAmr_ReleaseAllDoesNotReturnIt)
{
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");

  const HeldResources released = manager.release_all("ORD-000001");

  EXPECT_FALSE(released.amr_id.has_value());
  EXPECT_EQ(released.station_ids, (std::vector<std::string>{"STATION_A", "STATION_B"}));
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").quarantine_op_id, "ORD-000001-01-NAV_SOURCE");
}

TEST(Vehicle, V03_QuarantinedAmr_ReleaseAmrNotHeldStillQuarantined)
{
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");

  EXPECT_EQ(manager.release_amr("ORD-000001", "robot1"), ResourceResult::NOT_HELD);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").quarantine_op_id, "ORD-000001-01-NAV_SOURCE");
}

TEST(Vehicle, V05_QuarantinedAmrReadyChanged_StaysQuarantined)
{
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");

  manager.set_device_online("robot1", false);
  manager.set_device_ready("robot1", false);
  manager.set_device_online("robot1", true);
  manager.set_device_ready("robot1", true);

  // 标志怎么变都只是标志，隔离状态和操作号不受影响
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").quarantine_op_id, "ORD-000001-01-NAV_SOURCE");
  EXPECT_FALSE(manager.is_amr_available("robot1"));
}

// ----- 解除隔离（V04） -----

TEST(Vehicle, V04_MatchingNavResult_Available)
{
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");

  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::OK);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").quarantine_op_id.has_value());
  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
  EXPECT_TRUE(manager.is_amr_available("robot1"));
}

TEST(Vehicle, V04_MismatchedOpId_StaysQuarantined)
{
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");

  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000009-01-NAV_SOURCE"),
    ResourceResult::QUARANTINE_OP_MISMATCH);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").quarantine_op_id, "ORD-000001-01-NAV_SOURCE");

  // 与隔离操作号相近的字符串也不一致：必须整串相等
  // （同订单的其他操作号、少一个字符、末尾多一个空格、多出的后缀）
  for (const std::string requested : {
    "ORD-000001-02-LOAD", "ORD-000001-01-NAV_SOURC", "ORD-000001-01-NAV_SOURCE ",
    "ORD-000001-01-NAV_SOURCE-X"})
  {
    SCOPED_TRACE(requested);
    EXPECT_EQ(
      manager.release_quarantine("robot1", requested), ResourceResult::QUARANTINE_OP_MISMATCH);
    EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);
    EXPECT_EQ(
      find_vehicle_or_fail(manager, "robot1").quarantine_op_id, "ORD-000001-01-NAV_SOURCE");
  }
}

TEST(Vehicle, V04_SecondResultAfterRelease_RejectedAsNotQuarantined)
{
  // E5：解除隔离后，同一个操作的第二个结果不能再改动车辆状态
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");
  ASSERT_EQ(
    manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::OK);

  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::NOT_QUARANTINED);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
}

TEST(Vehicle, V04_OldResultAfterReQuarantine_DoesNotReleaseNewQuarantine)
{
  // 车辆因另一个操作再次被隔离后，旧操作的迟到结果不能把它放出来（Q18）
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");
  manager.release_all("ORD-000001");
  ASSERT_EQ(manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"), ResourceResult::OK);
  ASSERT_EQ(
    manager.try_acquire_all("ORD-000002", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::OK);
  ASSERT_EQ(
    manager.quarantine_amr("ORD-000002", "robot1", "ORD-000002-01-NAV_SOURCE"),
    ResourceResult::OK);

  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::QUARANTINE_OP_MISMATCH);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);

  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000002-01-NAV_SOURCE"),
    ResourceResult::OK);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
}

TEST(Vehicle, V04_NavResultForNotQuarantinedAmr_Rejected)
{
  ResourceManager manager;
  acquire_for_first_order(manager);  // robot1 是 ASSIGNED
  add_ready_amr(manager, "robot2");  // robot2 是 AVAILABLE

  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::NOT_QUARANTINED);
  EXPECT_EQ(
    manager.release_quarantine("robot2", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::NOT_QUARANTINED);

  // 被订单持有的车不会因为收到导航结果而被放走
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::ASSIGNED);
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");
}

TEST(Vehicle, V04_NavResultUnknownOrEmpty_Rejected)
{
  ResourceManager manager;
  acquire_for_first_order(manager);

  EXPECT_EQ(
    manager.release_quarantine("robot9", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::UNKNOWN_AMR);
  EXPECT_EQ(
    manager.release_quarantine("", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(
    manager.release_quarantine("robot1", ""),
    ResourceResult::INVALID_ARGUMENT);
}

TEST(Vehicle, V04_ReleaseWithMatchingOpIdFromOperator_Available)
{
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");

  EXPECT_EQ(manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"), ResourceResult::OK);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").quarantine_op_id.has_value());
  EXPECT_TRUE(manager.is_amr_available("robot1"));
}

TEST(Vehicle, V04_ReleaseNotQuarantinedFromOperator_Rejected)
{
  ResourceManager manager;
  acquire_for_first_order(manager);  // robot1 是 ASSIGNED
  add_ready_amr(manager, "robot2");  // robot2 是 AVAILABLE

  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::NOT_QUARANTINED);
  EXPECT_EQ(
    manager.release_quarantine("robot2", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::NOT_QUARANTINED);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::ASSIGNED);
  EXPECT_EQ(manager.owner_of_amr("robot1"), "ORD-000001");
}

TEST(Vehicle, V04_ReleaseUnknownOrEmptyAmrFromOperator_Rejected)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");

  EXPECT_EQ(
    manager.release_quarantine("robot9", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::UNKNOWN_AMR);
  EXPECT_EQ(
    manager.release_quarantine("", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::INVALID_ARGUMENT);
  // 工作站编号不是车辆
  add_ready_station(manager, "STATION_A");
  EXPECT_EQ(
    manager.release_quarantine("STATION_A", "ORD-000001-01-NAV_SOURCE"),
    ResourceResult::UNKNOWN_AMR);
}

TEST(Vehicle, V04_ReleaseBothSourcesSameFunction_NeedQuarantineOpId)
{
  // 导航结果（E5）和操作员请求（04 第 3.4 节）共用同一个函数：两种来源都必须给出本次隔离的
  // 操作号。每种来源各一例正常调用，另有旧操作号、空的期望操作号两例失败，失败时都不改状态。
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");
  manager.release_all("ORD-000001");  // 释放订单 1 的两个站点，之后订单 2 才能再次持有

  // 空的期望操作号：参数错误，不改状态
  EXPECT_EQ(manager.release_quarantine("robot1", ""), ResourceResult::INVALID_ARGUMENT);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").quarantine_op_id, "ORD-000001-01-NAV_SOURCE");

  // 操作员来源带了别的隔离的操作号：不一致，保持隔离
  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000009-01-NAV_SOURCE"),
    ResourceResult::QUARANTINE_OP_MISMATCH);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::QUARANTINED);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").quarantine_op_id, "ORD-000001-01-NAV_SOURCE");

  // 导航结果来源：传入结果的操作号，一致则解除
  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"), ResourceResult::OK);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);

  // 再隔离一次，操作员来源：传入隔离操作号，一致则解除
  ASSERT_EQ(
    manager.try_acquire_all("ORD-000002", "robot1", "STATION_A", "STATION_B"),
    ResourceResult::OK);
  ASSERT_EQ(
    manager.quarantine_amr("ORD-000002", "robot1", "ORD-000002-01-NAV_SOURCE"),
    ResourceResult::OK);
  EXPECT_EQ(
    manager.release_quarantine("robot1", "ORD-000002-01-NAV_SOURCE"), ResourceResult::OK);
  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(find_vehicle_or_fail(manager, "robot1").quarantine_op_id.has_value());
}

TEST(Vehicle, V04_ReleasedButOffline_NotAvailable)
{
  // 解除隔离只改状态；车辆是否可用还要看在线、就绪（04 第 6 节）
  ResourceManager manager;
  acquire_for_first_order(manager);
  manager.quarantine_amr("ORD-000001", "robot1", "ORD-000001-01-NAV_SOURCE");
  manager.set_device_online("robot1", false);

  ASSERT_EQ(manager.release_quarantine("robot1", "ORD-000001-01-NAV_SOURCE"), ResourceResult::OK);

  EXPECT_EQ(find_vehicle_or_fail(manager, "robot1").state, VehicleState::AVAILABLE);
  EXPECT_FALSE(manager.is_amr_available("robot1"));
}
