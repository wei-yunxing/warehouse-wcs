cmake_minimum_required(VERSION 3.8)
project(wcs_server)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)
find_package(nav2_msgs REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rclcpp_action REQUIRED)
find_package(wcs_core REQUIRED)
find_package(wcs_interfaces REQUIRED)
# yaml-cpp 0.7 导出的目标名是 yaml-cpp。
find_package(yaml-cpp REQUIRED)

# 外壳中不依赖 ROS 的逻辑（07 第 1 节）。不安装、不导出：只给本包的节点和测试使用。
# 静态库加 POSITION_INDEPENDENT_CODE，才能链接进节点的可执行文件或共享库。
add_library(wcs_server_logic STATIC
  src/business_timers.cpp
  src/check_log.cpp
  src/check_log_encoding.cpp
  src/check_log_facts.cpp
  src/check_log_records.cpp
  src/check_log_snapshot.cpp
  src/check_log_verify.cpp
  src/check_recorder.cpp
  src/comm_call.cpp
  src/command_executor.cpp
  src/command_line.cpp
  src/device_config.cpp
  src/device_fact_sink.cpp
  src/device_observations.cpp
  src/device_outcome.cpp
  src/device_poll.cpp
  src/device_status_view.cpp
  src/event_processor.cpp
  src/fact_loop.cpp
  src/fact_queue.cpp
  src/kernel_gateway.cpp
  src/operation_records.cpp
  src/orchestrator_lock.cpp
  src/order_event_stream.cpp
  src/output_publisher.cpp
  src/params_file.cpp
  src/preflight.cpp
  src/public_codes.cpp
  src/run_id.cpp
  src/server_loop.cpp
  src/server_shell.cpp
  src/server_startup.cpp
  src/service_reply.cpp
  src/startup_params.cpp
  src/status_view.cpp
  src/stop_state.cpp
  src/system_calls.cpp
  src/system_status.cpp
  src/text_file.cpp
)
target_compile_features(wcs_server_logic PUBLIC cxx_std_17)
set_target_properties(wcs_server_logic PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(wcs_server_logic PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
# wcs_core 出现在公开头文件中，yaml-cpp 只在实现里使用。
target_link_libraries(wcs_server_logic
  PUBLIC wcs_core::wcs_core
  PRIVATE yaml-cpp
)

# 依赖 ROS 的部分。单独成库，可执行文件和同一进程内的测试共用同一份实现。
add_library(wcs_server_nodes STATIC
  src/nav2_driver.cpp
  src/ros_messages.cpp
  src/ros_response_timer_port.cpp
  src/ros_station_driver.cpp
  src/ros_timer_port.cpp
  src/ros_topic_port.cpp
  src/wcs_server_node.cpp
  src/wcs_server_run.cpp
)
target_link_libraries(wcs_server_nodes PUBLIC wcs_server_logic)
ament_target_dependencies(wcs_server_nodes PUBLIC
  nav2_msgs
  rclcpp
  rclcpp_action
  wcs_interfaces
)

add_executable(wcs_server src/wcs_server_main.cpp)
target_link_libraries(wcs_server PRIVATE wcs_server_nodes)
# ros2 run 和启动文件都在 lib/<包名> 下找可执行文件。
install(TARGETS wcs_server DESTINATION lib/${PROJECT_NAME})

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
  # 超时设为 10 秒：YAML 文档扫描一旦失去上限就不返回，靠超时让测试失败。
  ament_add_gtest(test_startup_params test/test_startup_params.cpp TIMEOUT 10)
  target_link_libraries(test_startup_params wcs_server_logic)
  ament_add_gtest(test_command_line test/test_command_line.cpp)
  target_link_libraries(test_command_line wcs_server_logic)
  target_compile_definitions(test_command_line PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
  ament_add_gtest(test_run_id test/test_run_id.cpp)
  target_link_libraries(test_run_id wcs_server_logic)
  ament_add_gtest(test_orchestrator_lock test/test_orchestrator_lock.cpp)
  target_link_libraries(test_orchestrator_lock wcs_server_logic)
  target_compile_definitions(test_orchestrator_lock PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
  ament_add_gtest(test_fact_queue test/test_fact_queue.cpp)
  target_link_libraries(test_fact_queue wcs_server_logic)
  # 超时设为 10 秒：清队列一直做到队列为空，写错时可能停不下来。
  ament_add_gtest(test_fact_loop test/test_fact_loop.cpp TIMEOUT 10)
  target_link_libraries(test_fact_loop wcs_server_logic)
  ament_add_gtest(test_business_timers test/test_business_timers.cpp TIMEOUT 10)
  target_link_libraries(test_business_timers wcs_server_logic)
  ament_add_gtest(test_device_outcome test/test_device_outcome.cpp)
  target_link_libraries(test_device_outcome wcs_server_logic)
  ament_add_gtest(test_operation_records test/test_operation_records.cpp)
  target_link_libraries(test_operation_records wcs_server_logic)
  ament_add_gtest(test_kernel_gateway test/test_kernel_gateway.cpp)
  target_link_libraries(test_kernel_gateway wcs_server_logic)
  ament_add_gtest(test_stop_state test/test_stop_state.cpp)
  target_link_libraries(test_stop_state wcs_server_logic)
  ament_add_gtest(test_device_observations test/test_device_observations.cpp)
  target_link_libraries(test_device_observations wcs_server_logic)
  ament_add_gtest(test_device_poll
    test/test_device_poll.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_device_poll wcs_server_logic)
  # 假驱动和假计时器由两个测试共用。
  ament_add_gtest(test_preflight test/test_preflight.cpp test/fake_ports.cpp)
  target_link_libraries(test_preflight wcs_server_logic)
  ament_add_gtest(test_command_executor test/test_command_executor.cpp test/fake_ports.cpp)
  target_link_libraries(test_command_executor wcs_server_logic)
  ament_add_gtest(test_comm_call test/test_comm_call.cpp)
  target_link_libraries(test_comm_call wcs_server_logic)
  # 处理路径的装配由下面十六个测试和 test_device_poll 共用；清队列写错时可能停不下来，所以设超时。
  ament_add_gtest(test_event_processor
    test/test_event_processor.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_event_processor wcs_server_logic)
  ament_add_gtest(test_after_stop
    test/test_after_stop.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_after_stop wcs_server_logic)
  ament_add_gtest(test_service_reply
    test/test_service_reply.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_service_reply wcs_server_logic)
  ament_add_gtest(test_public_codes test/test_public_codes.cpp)
  target_link_libraries(test_public_codes wcs_server_logic)
  ament_add_gtest(test_order_event_stream
    test/test_order_event_stream.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_order_event_stream wcs_server_logic)
  ament_add_gtest(test_system_status
    test/test_system_status.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_system_status wcs_server_logic)
  ament_add_gtest(test_output_publisher
    test/test_output_publisher.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_output_publisher wcs_server_logic)
  ament_add_gtest(test_server_shell
    test/test_server_shell.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_server_shell wcs_server_logic)
  ament_add_gtest(test_server_loop
    test/test_server_loop.cpp test/event_processor_bench.cpp test/fake_ports.cpp
    test/faulty_system_calls.cpp TIMEOUT 10)
  target_link_libraries(test_server_loop wcs_server_logic)
  target_compile_definitions(test_server_loop PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
  ament_add_gtest(test_status_view
    test/test_status_view.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_status_view wcs_server_logic)
  ament_add_gtest(test_device_status_view
    test/test_device_status_view.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_device_status_view wcs_server_logic)

  ament_add_gtest(test_check_log_encoding test/test_check_log_encoding.cpp)
  target_link_libraries(test_check_log_encoding wcs_server_logic)
  ament_add_gtest(test_check_log_records test/test_check_log_records.cpp)
  target_link_libraries(test_check_log_records wcs_server_logic)
  ament_add_gtest(test_check_log_facts test/test_check_log_facts.cpp)
  target_link_libraries(test_check_log_facts wcs_server_logic)
  ament_add_gtest(test_check_log_verify test/test_check_log_verify.cpp)
  target_link_libraries(test_check_log_verify wcs_server_logic)
  ament_add_gtest(test_check_log_snapshot
    test/test_check_log_snapshot.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_check_log_snapshot wcs_server_logic)
  ament_add_gtest(test_check_recorder test/test_check_recorder.cpp)
  target_link_libraries(test_check_recorder wcs_server_logic)
  ament_add_gtest(test_record_failure
    test/test_record_failure.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_record_failure wcs_server_logic)
  ament_add_gtest(test_blocked_records
    test/test_blocked_records.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_blocked_records wcs_server_logic)
  ament_add_gtest(test_device_fact_sink
    test/test_device_fact_sink.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_device_fact_sink wcs_server_logic)
  ament_add_gtest(test_callback_failure
    test/test_callback_failure.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_callback_failure wcs_server_logic)
  ament_add_gtest(test_snapshot_sampling
    test/test_snapshot_sampling.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_snapshot_sampling wcs_server_logic)
  ament_add_gtest(test_unfinished_work
    test/test_unfinished_work.cpp test/event_processor_bench.cpp test/fake_ports.cpp TIMEOUT 10)
  target_link_libraries(test_unfinished_work wcs_server_logic)
  # 超时设为 10 秒：写出一行的循环一直做到整行写完，写错时可能停不下来。
  ament_add_gtest(test_check_log
    test/test_check_log.cpp test/faulty_system_calls.cpp TIMEOUT 10)
  target_link_libraries(test_check_log wcs_server_logic)
  target_compile_definitions(test_check_log PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  # 超时设为 10 秒，理由同 test_startup_params。
  ament_add_gtest(test_device_config test/test_device_config.cpp TIMEOUT 10)
  target_link_libraries(test_device_config wcs_server_logic)
  target_compile_definitions(test_device_config PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  ament_add_gtest(test_params_file test/test_params_file.cpp)
  target_link_libraries(test_params_file wcs_server_logic)
  # 仓库根目录的 config/ 和测试写临时文件的目录都由 CMake 算出后传给测试，
  # 不依赖运行测试时的当前目录（09 第 2.5 节）。
  get_filename_component(
    WCS_CONFIG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../config" ABSOLUTE)
  target_compile_definitions(test_params_file PRIVATE
    "WCS_CONFIG_DIR=\"${WCS_CONFIG_DIR}\""
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  # 超时设为 10 秒，理由同 test_startup_params。
  ament_add_gtest(test_server_startup
    test/test_server_startup.cpp test/faulty_system_calls.cpp TIMEOUT 10)
  target_link_libraries(test_server_startup wcs_server_logic)
  target_compile_definitions(test_server_startup PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  # 只在本机通信，并用单独的域编号，避免与本机正在运行的其他节点互相发现。
  set(WCS_ROS_TEST_ENV ROS_LOCALHOST_ONLY=1 ROS_DOMAIN_ID=79)
  # 两个驱动的测试共用一套夹具。
  ament_add_gtest(test_nav2_driver
    test/test_nav2_driver.cpp test/driver_test_bench.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  target_link_libraries(test_nav2_driver wcs_server_nodes)
  ament_add_gtest(test_ros_station_driver
    test/test_ros_station_driver.cpp test/driver_test_bench.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  target_link_libraries(test_ros_station_driver wcs_server_nodes)

  # 只转换消息、不收发，不需要上面的环境变量。
  ament_add_gtest(test_ros_messages test/test_ros_messages.cpp)
  target_link_libraries(test_ros_messages wcs_server_nodes)

  # 复用驱动测试的夹具。按真实时间等待定时器到期。
  ament_add_gtest(test_ros_timer_ports
    test/test_ros_timer_ports.cpp test/driver_test_bench.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  target_link_libraries(test_ros_timer_ports wcs_server_nodes)

  # 节点的测试：内核用处理路径测试的假入口，才能在指定的一步注入错误。
  ament_add_gtest(test_wcs_server_node
    test/test_wcs_server_node.cpp test/driver_test_bench.cpp test/event_processor_bench.cpp
    test/fake_ports.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  target_link_libraries(test_wcs_server_node wcs_server_nodes)

  # 主程序所用的函数：在测试进程内调用，逐条注入故障，核对返回值。
  ament_add_gtest(test_wcs_server_run
    test/test_wcs_server_run.cpp test/faulty_system_calls.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  target_link_libraries(test_wcs_server_run wcs_server_nodes)
  target_compile_definitions(test_wcs_server_run PRIVATE
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")

  # 启动真实进程。可执行文件的位置由 CMake 算出后传给测试（09 第 2.5 节）；
  # 只传路径不会产生构建依赖，另外声明。
  ament_add_gtest(test_wcs_server_process test/test_wcs_server_process.cpp
    TIMEOUT 60 ENV ${WCS_ROS_TEST_ENV})
  target_compile_definitions(test_wcs_server_process PRIVATE
    "WCS_SERVER_PATH=\"$<TARGET_FILE:wcs_server>\""
    "WCS_TEST_TMP_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
  add_dependencies(test_wcs_server_process wcs_server)
endif()

ament_package()
