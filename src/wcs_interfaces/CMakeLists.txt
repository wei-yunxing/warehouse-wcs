cmake_minimum_required(VERSION 3.8)
project(wcs_interfaces)

# 本包只有接口定义（05 第 1.3 节），只依赖 ROS 标准消息（03 第 3 节）。
find_package(ament_cmake REQUIRED)
find_package(rosidl_default_generators REQUIRED)
find_package(builtin_interfaces REQUIRED)
# 生成 action 接口时 rosidl 要求声明 action_msgs，缺少时构建报错。
find_package(action_msgs REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  "msg/DeviceStatus.msg"
  "msg/OrderEvent.msg"
  "msg/SystemStatus.msg"
  "srv/CancelOrder.srv"
  "srv/GetAmr.srv"
  "srv/GetCargo.srv"
  "srv/GetOrder.srv"
  "srv/QueryOperation.srv"
  "srv/ReleaseAmr.srv"
  "srv/ResolveOrder.srv"
  "srv/SubmitOrder.srv"
  "srv/TransferCargo.srv"
  "action/StationOperation.action"
  DEPENDENCIES builtin_interfaces action_msgs
)

ament_export_dependencies(rosidl_default_runtime)

if(BUILD_TESTING)
  # 本包没有手写的 C++ 和 Python 源码，只检查 package.xml 和 CMake 文件。
  # 不用 ament_lint_auto 配 ament_lint_common 的常规写法：那样会把针对源码的检查也一起注册。
  find_package(ament_cmake_xmllint REQUIRED)
  find_package(ament_cmake_lint_cmake REQUIRED)
  ament_xmllint()
  ament_lint_cmake()
endif()

ament_package()
