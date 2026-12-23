cmake_minimum_required(VERSION 3.8)
project(wcs_sim)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)
find_package(nav2_msgs REQUIRED)
find_package(rcl_interfaces REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rclcpp_action REQUIRED)
find_package(wcs_interfaces REQUIRED)

# 仿真设备中不依赖 ROS 的判断逻辑（07 第 1 节）。不安装、不导出：只给本包的节点和测试使用。
# 静态库加 POSITION_INDEPENDENT_CODE，才能链接进节点的可执行文件或共享库。
add_library(wcs_sim_logic STATIC
  src/check_log.cpp
  src/check_log_encoding.cpp
  src/mock_nav_logic.cpp
  src/station_operation_table.cpp
  src/station_sim_args.cpp
  src/station_sim_core.cpp
  src/station_sim_records.cpp
  src/system_calls.cpp
  src/transfer_inquiry.cpp
)
target_compile_features(wcs_sim_logic PUBLIC cxx_std_17)
set_target_properties(wcs_sim_logic PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(wcs_sim_logic PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

# ROS 节点。单独成库，可执行文件和同一进程内的节点测试共用同一份实现。
add_library(wcs_sim_nodes STATIC
  src/mock_nav_server.cpp
  src/ros_station_port.cpp
  src/station_sim_node.cpp
  src/station_sim_run.cpp
)
target_link_libraries(wcs_sim_nodes PUBLIC wcs_sim_logic)
ament_target_dependencies(wcs_sim_nodes PUBLIC
  nav2_msgs
  rcl_interfaces
  rclcpp
  rclcpp_action
  wcs_interfaces
)

add_executable(mock_nav_server src/mock_nav_server_main.cpp)
target_link_libraries(mock_nav_server PRIVATE wcs_sim_nodes)
add_executable(station_sim src/station_sim_main.cpp)
target_link_libraries(station_sim PRIVATE wcs_sim_nodes)
# ros2 run 和启动文件都在 lib/<包名> 下找可执行文件。
install(TARGETS mock_nav_server station_sim DESTINATION lib/${PROJECT_NAME})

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

  ament_add_gtest(test_check_log_encoding test/test_check_log_encoding.cpp)
  target_link_libraries(test_check_log_encoding wcs_sim_logic)

  # 时限设短：补写的循环出错时会一直重试，不能等默认的 60 秒。
  ament_add_gtest(test_check_log
    test/test_check_log.cpp test/faulty_system_calls.cpp TIMEOUT 10)
  target_link_libraries(test_check_log wcs_sim_logic)
  target_compile_definitions(test_check_log PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  ament_add_gtest(test_station_operation_table test/test_station_operation_table.cpp)
  target_link_libraries(test_station_operation_table wcs_sim_logic)

  ament_add_gtest(test_station_sim_args test/test_station_sim_args.cpp)
  target_link_libraries(test_station_sim_args wcs_sim_logic)
  # 测试用的目录和普通文件放在构建目录中，位置由 CMake 算出（09 第 2.5 节）。
  target_compile_definitions(test_station_sim_args PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  ament_add_gtest(test_station_sim_core
    test/test_station_sim_core.cpp test/faulty_system_calls.cpp TIMEOUT 10)
  target_link_libraries(test_station_sim_core wcs_sim_logic)
  target_compile_definitions(test_station_sim_core PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  ament_add_gtest(test_station_sim_records test/test_station_sim_records.cpp)
  target_link_libraries(test_station_sim_records wcs_sim_logic)

  ament_add_gtest(test_transfer_inquiry test/test_transfer_inquiry.cpp)
  target_link_libraries(test_transfer_inquiry wcs_sim_logic)

  # 只在本机通信，并用单独的域编号，避免与本机正在运行的其他节点互相发现。
  set(WCS_ROS_TEST_ENV ROS_LOCALHOST_ONLY=1 ROS_DOMAIN_ID=77)
  ament_add_gtest(test_mock_nav_server test/test_mock_nav_server.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  target_link_libraries(test_mock_nav_server wcs_sim_nodes)

  ament_add_gtest(test_mock_nav_server_process test/test_mock_nav_server_process.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  # 可执行文件的位置由 CMake 算出后传给测试（09 第 2.5 节）。只传路径不会产生构建依赖，另外声明。
  target_compile_definitions(test_mock_nav_server_process PRIVATE
    "MOCK_NAV_SERVER_PATH=\"$<TARGET_FILE:mock_nav_server>\"")
  add_dependencies(test_mock_nav_server_process mock_nav_server)

  ament_add_gtest(test_station_sim_node test/test_station_sim_node.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  target_link_libraries(test_station_sim_node wcs_sim_nodes)
  target_compile_definitions(test_station_sim_node PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  ament_add_gtest(test_station_sim_run
    test/test_station_sim_run.cpp test/faulty_system_calls.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  target_link_libraries(test_station_sim_run wcs_sim_nodes)
  target_compile_definitions(test_station_sim_run PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  ament_add_gtest(test_station_sim_process test/test_station_sim_process.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  ament_target_dependencies(test_station_sim_process rclcpp rclcpp_action wcs_interfaces)
  target_compile_definitions(test_station_sim_process PRIVATE
    "STATION_SIM_PATH=\"$<TARGET_FILE:station_sim>\""
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
  add_dependencies(test_station_sim_process station_sim)
endif()

ament_package()
