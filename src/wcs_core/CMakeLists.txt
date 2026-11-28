cmake_minimum_required(VERSION 3.8)
project(wcs_core)

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(ament_cmake REQUIRED)

# 内核库：不链接任何库，不使用 ament_target_dependencies（NFR-03）。
# 静态库加 POSITION_INDEPENDENT_CODE，M2 才能把它链接进共享库或组件。
add_library(wcs_core STATIC
  src/enums.cpp
  src/handle_result.cpp
  src/ids.cpp
  src/invariant_checker.cpp
  src/orchestrator.cpp
  src/orchestrator_cancel.cpp
  src/orchestrator_device_result.cpp
  src/orchestrator_resolve.cpp
  src/orchestrator_timer.cpp
  src/order_transition.cpp
  src/resource_manager.cpp
)
target_compile_features(wcs_core PUBLIC cxx_std_17)
set_target_properties(wcs_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(wcs_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

install(DIRECTORY include/ DESTINATION include)
install(TARGETS wcs_core
  EXPORT export_wcs_core
  ARCHIVE DESTINATION lib
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION bin
)
ament_export_targets(export_wcs_core HAS_LIBRARY_TARGET)

if(BUILD_TESTING)
  find_package(ament_lint_auto REQUIRED)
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
  ament_add_gtest(test_ids test/test_ids.cpp)
  target_link_libraries(test_ids wcs_core)
  ament_add_gtest(test_types test/test_types.cpp)
  target_link_libraries(test_types wcs_core)
  ament_add_gtest(test_order_transition test/test_order_transition.cpp)
  target_link_libraries(test_order_transition wcs_core)
  ament_add_gtest(test_resource_manager test/test_resource_manager.cpp)
  target_link_libraries(test_resource_manager wcs_core)
  ament_add_gtest(test_orchestrator
    test/test_orchestrator.cpp
    test/orchestrator_test_support.cpp)
  target_link_libraries(test_orchestrator wcs_core)
  ament_add_gtest(test_cancel
    test/test_cancel.cpp
    test/orchestrator_test_support.cpp)
  target_link_libraries(test_cancel wcs_core)
  ament_add_gtest(test_device_result
    test/test_device_result.cpp
    test/orchestrator_test_support.cpp)
  target_link_libraries(test_device_result wcs_core)
  ament_add_gtest(test_timer
    test/test_timer.cpp
    test/orchestrator_test_support.cpp)
  target_link_libraries(test_timer wcs_core)
  ament_add_gtest(test_resolve
    test/test_resolve.cpp
    test/orchestrator_test_support.cpp)
  target_link_libraries(test_resolve wcs_core)
  ament_add_gtest(test_invariant_checker
    test/test_invariant_checker.cpp
    test/orchestrator_test_support.cpp)
  target_link_libraries(test_invariant_checker wcs_core)

  # 场景回放器属于测试目标（NFR-03）：yaml-cpp 只链接到这里，内核库不增加任何依赖。
  # yaml-cpp 0.7 导出的目标名是 yaml-cpp。
  find_package(yaml-cpp REQUIRED)
  ament_add_gtest(test_scenario_replay
    test/test_scenario_parser.cpp
    test/test_scenario_compare.cpp
    test/test_scenarios.cpp
    test/scenario_model.cpp
    test/scenario_parser.cpp
    test/scenario_compare.cpp
    test/scenario_runner.cpp
    test/orchestrator_test_support.cpp)
  target_link_libraries(test_scenario_replay wcs_core yaml-cpp)
  # 场景文件在仓库根目录的 scenarios/（03 第 9 节）。位置由 CMake 根据源码目录算出后传给测试，
  # 不依赖运行测试时的当前目录（09 第 2.5 节）。
  get_filename_component(
    WCS_SCENARIO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../scenarios" ABSOLUTE)
  target_compile_definitions(test_scenario_replay PRIVATE
    "WCS_SCENARIO_DIR=\"${WCS_SCENARIO_DIR}\"")
endif()

ament_package()
