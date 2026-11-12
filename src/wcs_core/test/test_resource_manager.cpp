// 资源与车辆管理的测试：登记、在线与就绪标志、可用与空闲判断、查询（批次一）。

#include <gtest/gtest.h>

#include <string>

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
