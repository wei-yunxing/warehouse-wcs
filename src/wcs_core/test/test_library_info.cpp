// 占位测试：证明 gtest 能链接 wcs_core 并运行。

#include <gtest/gtest.h>

#include "wcs_core/library_info.hpp"

TEST(LibraryInfo, Name_IsWcsCore)
{
  EXPECT_STREQ(wcs::core::library_name(), "wcs_core");
}
