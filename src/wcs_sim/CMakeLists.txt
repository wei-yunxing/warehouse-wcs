cmake_minimum_required(VERSION 3.8)
project(wcs_sim)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)

# 仿真设备中不依赖 ROS 的判断逻辑（07 第 1 节）。不安装、不导出：只给本包的节点和测试使用。
# 静态库加 POSITION_INDEPENDENT_CODE，才能链接进节点的可执行文件或共享库。
add_library(wcs_sim_logic STATIC
  src/mock_nav_logic.cpp
)
target_compile_features(wcs_sim_logic PUBLIC cxx_std_17)
set_target_properties(wcs_sim_logic PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(wcs_sim_logic PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(BUILD_TESTING)
  find_package(ament_lint_auto REQUIRED)
  # 下面三处处理与 wcs_core 相同（09 第 2.4 节）。
  set(ament_cmake_copyright_FOUND TRUE)
  # cpplint 和 cppcheck 不走 ament_lint_auto 的自动调用，改为下面单独调用。
  set(AMENT_LINT_AUTO_EXCLUDE ament_cmake_cpplint ament_cmake_cppcheck)
  ament_lint_auto_find_test_dependencies()

  # cpplint 只过滤版权这一条。选定许可证并加上版权声明后，同时打开 copyright 检查，
  # 并去掉这里的过滤项（Q22）。
  find_package(ament_cmake_cpplint REQUIRED)
  ament_cpplint(FILTERS "-legal/copyright")

  # ament_cppcheck 默认跳过 cppcheck 2.x（性能原因），用环境变量让它照常运行。
  find_package(ament_cmake_cppcheck REQUIRED)
  ament_cppcheck()
  set_tests_properties(cppcheck PROPERTIES
    ENVIRONMENT "AMENT_CPPCHECK_ALLOW_SLOW_VERSIONS=1")

  find_package(ament_cmake_gtest REQUIRED)
  ament_add_gtest(test_mock_nav_logic test/test_mock_nav_logic.cpp)
  target_link_libraries(test_mock_nav_logic wcs_sim_logic)
endif()

ament_package()
