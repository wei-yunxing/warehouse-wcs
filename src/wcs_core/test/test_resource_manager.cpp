// 资源与车辆管理的测试：登记、在线与就绪标志、可用与空闲判断、查询、申请与释放（批次一、二）。

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "wcs_core/models.hpp"
#include "wcs_core/resource_manager.hpp"

using namespace wcs::core;  // NOLINT(build/namespaces) 仅测试文件使用，省去重复前缀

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
  EXPECT_TRUE(manager.find_vehicle("robot1")->online);
  EXPECT_TRUE(manager.find_station("STATION_A")->online);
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
  EXPECT_FALSE(manager.is_station_idle("STATION_A"));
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

  const auto vehicle = manager.find_vehicle("robot1");
  EXPECT_TRUE(vehicle->online);
  EXPECT_TRUE(vehicle->ready);
  EXPECT_EQ(vehicle->state, VehicleState::AVAILABLE);
  EXPECT_FALSE(manager.owner_of_amr("robot1").has_value());
}

TEST(Vehicle, V05_Offline_ReadyFlagUntouched)
{
  // 规格没有规定离线时 ready 是否清零（待决事项），这里按 V05 字面实现：只改被通知的那个标志
  ResourceManager manager;
  manager.add_vehicle("robot1");
  manager.set_device_online("robot1", true);
  manager.set_device_ready("robot1", true);

  manager.set_device_online("robot1", false);

  EXPECT_FALSE(manager.find_vehicle("robot1")->online);
  EXPECT_TRUE(manager.find_vehicle("robot1")->ready);
}

TEST(Station, E6_FlagsChange_ReflectedInQuery)
{
  ResourceManager manager;
  manager.add_station("STATION_A");

  EXPECT_EQ(manager.set_device_online("STATION_A", true), ResourceResult::OK);
  EXPECT_EQ(manager.set_device_ready("STATION_A", true), ResourceResult::OK);

  const auto station = manager.find_station("STATION_A");
  EXPECT_TRUE(station->online);
  EXPECT_TRUE(station->ready);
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
  EXPECT_TRUE(manager.find_vehicle("robot1")->online);

  EXPECT_EQ(manager.set_device_ready("robot1", false), ResourceResult::OK);
  EXPECT_FALSE(manager.find_vehicle("robot1")->ready);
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

// ---------- 申请与释放（批次二） ----------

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

  EXPECT_EQ(manager.find_vehicle("robot1")->state, VehicleState::ASSIGNED);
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

  EXPECT_EQ(manager.find_vehicle("robot2")->state, VehicleState::AVAILABLE);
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

  EXPECT_EQ(manager.find_vehicle("robot1")->state, VehicleState::AVAILABLE);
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

  EXPECT_EQ(manager.find_vehicle("robot1")->state, VehicleState::AVAILABLE);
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

// ----- 可用与空闲：申请之后（补批次一无法测的部分） -----

TEST(Schedule, AmrNotAvailable_WhenAssigned)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  ASSERT_TRUE(manager.is_amr_available("robot1"));

  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  // 在线、就绪，但状态是 ASSIGNED，所以不可用（04 第 6 节）
  EXPECT_TRUE(manager.find_vehicle("robot1")->online);
  EXPECT_TRUE(manager.find_vehicle("robot1")->ready);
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

// ----- 标志变化不影响持有关系（V05、E6，补批次一移过来的两个测试） -----

TEST(Vehicle, V05_AssignedAmrOffline_StateUnchanged)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");
  add_ready_station(manager, "STATION_B");
  manager.try_acquire_all("ORD-000001", "robot1", "STATION_A", "STATION_B");

  manager.set_device_online("robot1", false);

  // 掉线只改标志，车辆仍被订单持有，不会被偷偷释放
  EXPECT_FALSE(manager.find_vehicle("robot1")->online);
  EXPECT_EQ(manager.find_vehicle("robot1")->state, VehicleState::ASSIGNED);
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

  EXPECT_FALSE(manager.is_station_idle("STATION_A"));  // 重新上线不等于被释放
  manager.release_station("ORD-000001", "STATION_A");
  EXPECT_TRUE(manager.is_station_idle("STATION_A"));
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

  EXPECT_EQ(manager.find_vehicle("robot1")->state, VehicleState::AVAILABLE);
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
  EXPECT_EQ(manager.find_vehicle("robot1")->state, VehicleState::ASSIGNED);
}

TEST(Resource, Release_NotHeld_Rejected)
{
  ResourceManager manager;
  add_ready_amr(manager, "robot1");
  add_ready_station(manager, "STATION_A");

  EXPECT_EQ(manager.release_station("ORD-000001", "STATION_A"), ResourceResult::NOT_HELD);
  EXPECT_EQ(manager.release_amr("ORD-000001", "robot1"), ResourceResult::NOT_HELD);
  EXPECT_EQ(manager.find_vehicle("robot1")->state, VehicleState::AVAILABLE);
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
  EXPECT_EQ(manager.find_vehicle("robot1")->state, VehicleState::ASSIGNED);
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
  EXPECT_EQ(manager.find_vehicle("robot2")->state, VehicleState::ASSIGNED);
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
