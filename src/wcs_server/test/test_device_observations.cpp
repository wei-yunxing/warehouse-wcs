// 停止受理之后设备状态记录的测试。

#include <gtest/gtest.h>

#include "wcs_core/events.hpp"
#include "wcs_server/device_observations.hpp"

using wcs::core::DeviceOffline;
using wcs::core::DeviceOnline;
using wcs::core::DeviceReadyChanged;
using wcs::server::DeviceObservation;
using wcs::server::DeviceObservations;

TEST(DeviceObservations, NotSeen_Empty)
{
  DeviceObservations observations;
  EXPECT_FALSE(observations.find("robot1").has_value());

  observations.record(DeviceOnline{"robot1"});

  // 只看到过上线，就绪状态未知，不能当作未就绪。
  const DeviceObservation robot = observations.find("robot1").value();
  EXPECT_EQ(robot.is_online, true);
  EXPECT_FALSE(robot.is_ready.has_value());
  EXPECT_FALSE(observations.find("robot2").has_value());
}

TEST(DeviceObservations, LastSeenStateKept)
{
  DeviceObservations observations;
  observations.record(DeviceOnline{"robot1"});
  observations.record(DeviceReadyChanged{"robot1", true});
  EXPECT_EQ(observations.find("robot1").value().is_ready, true);

  observations.record(DeviceOffline{"robot1"});

  // V05：离线时就绪同时清除。
  EXPECT_EQ(observations.find("robot1").value().is_online, false);
  EXPECT_EQ(observations.find("robot1").value().is_ready, false);
}
