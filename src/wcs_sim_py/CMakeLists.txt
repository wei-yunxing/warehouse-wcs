cmake_minimum_required(VERSION 3.8)
project(wcs_sim_py)

# 本包只有 Python 代码：用 ament_cmake 构建，用 ament_cmake_python 安装（09 第 2.4 节）。
find_package(ament_cmake REQUIRED)
find_package(ament_cmake_python REQUIRED)

ament_python_install_package(${PROJECT_NAME})
# ros2 run 和启动文件都在 lib/<包名> 下找可执行文件。
install(PROGRAMS scripts/sim_world DESTINATION lib/${PROJECT_NAME})

if(BUILD_TESTING)
  # 显式调用检查，不用 ament_lint_auto：本包没有 C++ 源码。
  find_package(ament_cmake_flake8 REQUIRED)
  find_package(ament_cmake_pep257 REQUIRED)
  find_package(ament_cmake_xmllint REQUIRED)
  find_package(ament_cmake_lint_cmake REQUIRED)
  ament_flake8()
  ament_pep257()
  ament_xmllint()
  ament_lint_cmake()

  # 从源码目录用 -m 运行：当前目录排在模块搜索路径最前，测到的是源码而不是旧的安装结果。
  # unittest 不生成结果文件，不加 GENERATE_RESULT_FOR_RETURN_CODE_ZERO 时通过也会记为失败。
  ament_add_test(test_device_config
    COMMAND python3 -B -m unittest discover -s test -p test_device_config.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
  ament_add_test(test_sim_world_args
    COMMAND python3 -B -m unittest discover -s test -p test_sim_world_args.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
  ament_add_test(test_check_log_encoding
    COMMAND python3 -B -m unittest discover -s test -p test_check_log_encoding.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
  ament_add_test(test_sim_world_records
    COMMAND python3 -B -m unittest discover -s test -p test_sim_world_records.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
  ament_add_test(test_check_log
    COMMAND python3 -B -m unittest discover -s test -p test_check_log.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
  ament_add_test(test_transfer_judge
    COMMAND python3 -B -m unittest discover -s test -p test_transfer_judge.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
  ament_add_test(test_sim_world_core
    COMMAND python3 -B -m unittest discover -s test -p test_sim_world_core.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
  ament_add_test(test_sim_world_startup
    COMMAND python3 -B -m unittest discover -s test -p test_sim_world_startup.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
  # 下面两个测试要收发 ROS 消息，只在本机、单独的域中运行。
  # 域编号不能与 wcs_sim 的测试相同（那边是 77）：两个包的测试会并行运行，
  # 那边的假 sim_world 与这里真的同名，在同一个域中会互相收到对方的请求。
  set(WCS_ROS_TEST_ENV ROS_LOCALHOST_ONLY=1 ROS_DOMAIN_ID=78)
  ament_add_test(test_sim_world_node
    COMMAND python3 -B -m unittest discover -s test -p test_sim_world_node.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    ENV ${WCS_ROS_TEST_ENV}
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
  ament_add_test(test_sim_world_process
    COMMAND python3 -B -m unittest discover -s test -p test_sim_world_process.py -v
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    TIMEOUT 60
    ENV ${WCS_ROS_TEST_ENV}
    GENERATE_RESULT_FOR_RETURN_CODE_ZERO
  )
endif()

ament_package()
