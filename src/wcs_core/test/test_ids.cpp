// 订单号、操作号生成的测试（04 第 1.1 节）。分三类：正常、边界、非法输入。

#include <gtest/gtest.h>

#include <limits>
#include <optional>
#include <string>

#include "wcs_core/enums.hpp"
#include "wcs_core/ids.hpp"

using wcs::core::make_op_id;
using wcs::core::make_order_id;
using wcs::core::MAX_ORDER_SEQ;
using wcs::core::OpType;

// ---------- 正常输入 ----------

TEST(OrderId, Normal_SmallSequences_PaddedToSixDigits)
{
  EXPECT_EQ(make_order_id(1), "ORD-000001");
  EXPECT_EQ(make_order_id(42), "ORD-000042");
  EXPECT_EQ(make_order_id(123456), "ORD-123456");
}

TEST(OperationId, Normal_SpecExample_MatchesSpec)
{
  // 04 第 1.1 节的例子
  EXPECT_EQ(make_op_id("ORD-000001", 3, OpType::LOAD), "ORD-000001-03-LOAD");
}

TEST(OperationId, Normal_AllFourTypes_UseTypeName)
{
  EXPECT_EQ(make_op_id("ORD-000007", 1, OpType::NAV_SOURCE), "ORD-000007-01-NAV_SOURCE");
  EXPECT_EQ(make_op_id("ORD-000007", 2, OpType::LOAD), "ORD-000007-02-LOAD");
  EXPECT_EQ(make_op_id("ORD-000007", 3, OpType::NAV_DEST), "ORD-000007-03-NAV_DEST");
  EXPECT_EQ(make_op_id("ORD-000007", 4, OpType::UNLOAD), "ORD-000007-04-UNLOAD");
}

TEST(OperationId, Normal_DifferentSequences_GiveDifferentIds)
{
  // 每一次新的尝试都要用新的操作号（04 第 1.2 节）
  EXPECT_NE(make_op_id("ORD-000001", 2, OpType::LOAD), make_op_id("ORD-000001", 5, OpType::LOAD));
}

// ---------- 边界：序号位数 ----------

TEST(OrderId, Boundary_MinAndMaxSequence_Accepted)
{
  EXPECT_EQ(make_order_id(1), "ORD-000001");
  EXPECT_EQ(make_order_id(MAX_ORDER_SEQ), "ORD-999999");
}

TEST(OrderId, Boundary_SequenceNeedsSevenDigits_Rejected)
{
  EXPECT_FALSE(make_order_id(MAX_ORDER_SEQ + 1).has_value());
  EXPECT_FALSE(make_order_id(std::numeric_limits<int>::max()).has_value());
}

TEST(OperationId, Boundary_SequenceBelowTen_PaddedToTwoDigits)
{
  EXPECT_EQ(make_op_id("ORD-000001", 1, OpType::LOAD), "ORD-000001-01-LOAD");
  EXPECT_EQ(make_op_id("ORD-000001", 9, OpType::LOAD), "ORD-000001-09-LOAD");
}

TEST(OperationId, Boundary_TwoDigitSequence_NotPadded)
{
  EXPECT_EQ(make_op_id("ORD-000001", 10, OpType::LOAD), "ORD-000001-10-LOAD");
  EXPECT_EQ(make_op_id("ORD-000001", 99, OpType::LOAD), "ORD-000001-99-LOAD");
}

TEST(OperationId, Boundary_ThreeDigitSequence_WidensWithoutTruncating)
{
  EXPECT_EQ(make_op_id("ORD-000001", 100, OpType::LOAD), "ORD-000001-100-LOAD");
  EXPECT_EQ(make_op_id("ORD-000001", 12345, OpType::UNLOAD), "ORD-000001-12345-UNLOAD");
}

TEST(OperationId, Boundary_MaxIntSequence_StillFormatted)
{
  EXPECT_EQ(
    make_op_id("ORD-000001", std::numeric_limits<int>::max(), OpType::LOAD),
    "ORD-000001-2147483647-LOAD");
}

// ---------- 非法输入 ----------

TEST(OrderId, Invalid_ZeroOrNegativeSequence_Rejected)
{
  EXPECT_FALSE(make_order_id(0).has_value());
  EXPECT_FALSE(make_order_id(-1).has_value());
  EXPECT_FALSE(make_order_id(std::numeric_limits<int>::min()).has_value());
}

TEST(OperationId, Invalid_MalformedOrderId_Rejected)
{
  EXPECT_FALSE(make_op_id("", 1, OpType::LOAD).has_value());
  EXPECT_FALSE(make_op_id("ORD-1", 1, OpType::LOAD).has_value());           // 位数不足
  EXPECT_FALSE(make_op_id("ORD-0000001", 1, OpType::LOAD).has_value());     // 7 位
  EXPECT_FALSE(make_op_id("ord-000001", 1, OpType::LOAD).has_value());      // 前缀大小写
  EXPECT_FALSE(make_op_id("XYZ-000001", 1, OpType::LOAD).has_value());      // 前缀错误
  EXPECT_FALSE(make_op_id("ORD-00000A", 1, OpType::LOAD).has_value());      // 含非数字
  EXPECT_FALSE(make_op_id("ORD-000001-01", 1, OpType::LOAD).has_value());   // 带后缀
  EXPECT_FALSE(make_op_id(" ORD-00001", 1, OpType::LOAD).has_value());      // 前导空格
}

TEST(OperationId, Invalid_ZeroOrNegativeSequence_Rejected)
{
  EXPECT_FALSE(make_op_id("ORD-000001", 0, OpType::LOAD).has_value());
  EXPECT_FALSE(make_op_id("ORD-000001", -1, OpType::LOAD).has_value());
}

TEST(OperationId, Invalid_OutOfRangeOpType_Rejected)
{
  EXPECT_FALSE(make_op_id("ORD-000001", 1, static_cast<OpType>(99)).has_value());
}
