# 08 构建与运行

> 本文的命令按阶段逐步生效。标注“M2 起”等的命令，在该阶段完成前还不能用。

## 1. 环境基线

| 项目 | 版本 |
| --- | --- |
| 操作系统 | Ubuntu 22.04 |
| ROS2 | Humble（`/opt/ros/humble`） |
| 仿真 | Gazebo Classic 11 + TurtleBot3 Waffle |
| 编译器 | Ubuntu 22.04 自带的 GCC，C++17 |
| Python | Ubuntu 22.04 自带的 Python 3 |

不迁移到其他 Ubuntu / ROS2 版本，除非遇到无法绕过的问题（[ADR-09](adr.md#adr-09)）。

## 2. 已批准的依赖

新增依赖必须先更新本表。

| 依赖 | 用途 | 安装方式 | 阶段 |
| --- | --- | --- | --- |
| GoogleTest（ament_cmake_gtest） | C++ 测试 | 随 ROS2 安装 | M1 |
| yaml-cpp | 场景回放、参数 | apt `libyaml-cpp-dev` | M1 |
| lcov | 覆盖率 | apt `lcov` | M1 |
| Nav2、nav2-bringup | 导航 | apt `ros-humble-navigation2`、`ros-humble-nav2-bringup` | M3 |
| TurtleBot3 仿真相关包 | 机器人模型与仿真 | apt（具体包名以安装时为准） | M3 |
| gazebo_ros_pkgs | Gazebo 与 ROS2 桥接 | apt `ros-humble-gazebo-ros-pkgs` | M3 |
| slam_toolbox | 建图（只用一次） | apt `ros-humble-slam-toolbox` | M3 |
| AWS RoboMaker Small Warehouse World | 仓库场景 | 克隆其 ROS2 分支到工作空间 | M3 |
| SQLite3 | 持久化 | apt `libsqlite3-dev` | M4 |
| Mosquitto | MQTT broker | apt `mosquitto`、`mosquitto-clients` | M5 |
| Eclipse Paho MQTT C++ | C++ MQTT 客户端 | 先查 apt，没有则源码编译 | M5 |
| nlohmann/json | JSON | apt `nlohmann-json3-dev` | M5 |
| libmodbus | C++ Modbus 客户端 | apt `libmodbus-dev` | M5 |
| paho-mqtt、pymodbus、jsonschema、pytest | Python 侧工具与测试 | pip | M5 |
| matplotlib | 实验图表 | pip | M7 |

## 3. 构建

```bash
source /opt/ros/humble/setup.bash
cd ~/robot-workspace
colcon build --symlink-install
source install/setup.bash
```

- `source /opt/ros/humble/setup.bash`：加载 ROS2 环境
- `colcon build`：编译 `src/` 下的全部包
- `--symlink-install`：Python 文件和配置文件用符号链接安装，改了不用重新编译
- `source install/setup.bash`：加载刚编译好的包

只编译一个包：`colcon build --packages-select wcs_core`

## 4. 测试

```bash
colcon test
colcon test-result --verbose
```

- `colcon test`：运行全部测试
- `colcon test-result --verbose`：显示每个测试的结果和失败详情

只测内核：`colcon test --packages-select wcs_core`

## 5. 运行（计划）

| 命令 | 作用 | 阶段 |
| --- | --- | --- |
| `ros2 launch wcs_bringup mock.launch.py` | mock 模式：不开 Gazebo，几秒内启动，开发和集成测试用 | M2 起 |
| `ros2 launch wcs_bringup sim.launch.py` | Gazebo + Nav2 + 全部设备仿真 | M3 起 |
| `ros2 launch wcs_bringup sim.launch.py driver_mode:=vda5050` | AMR 走 VDA 5050 | M5 起 |
| `ros2 launch wcs_bringup multi.launch.py` | 两车 Gazebo | M6 起 |
| `ros2 launch wcs_bringup lightweight.launch.py num_robots:=8` | 轻量后端多车 | M6 起 |

## 6. 命令行工具 wcsctl（计划，M2 起）

```bash
python3 tools/wcsctl.py submit STATION_A STATION_B CARGO-01
python3 tools/wcsctl.py get ORD-000001
python3 tools/wcsctl.py cancel ORD-000001
python3 tools/wcsctl.py resolve ORD-000001 --cargo-at amr --device-stopped
python3 tools/wcsctl.py release-amr robot1
python3 tools/wcsctl.py watch
```

| 子命令 | 作用 |
| --- | --- |
| `submit` | 提交订单（自动生成 client_request_id） |
| `get` | 查询订单 |
| `cancel` | 取消订单 |
| `resolve` | 人工核验：`--cargo-at source/amr/dest`，必须加 `--device-stopped` 确认相关设备已停止（否则被拒绝，T26）；仅 `--cargo-at source` 时可加 `--abort`（其他位置带 `--abort` 被拒绝，T26） |
| `release-amr` | 解除车辆隔离：操作员确认该车已停止后，车辆恢复可用（V04） |
| `watch` | 实时打印订单事件流 |

## 7. 验证工具（计划）

| 命令 | 作用 | 阶段 |
| --- | --- | --- |
| `python3 tools/check_invariants.py` | 外部校验 I6、I7；M4 起增加 I1–I5、I9（I8 由内核检查器负责）。I1–I4、I9 从 M1 起由内核测试检查 | M2 起 |
| `python3 tools/check_transition_coverage.py` | 比对 [04 规格](04_spec.md)第 9 节 M1 列的 T、V、E、A、I 编号与测试名 | M1 起 |
| `bash tools/crash_matrix.sh` | 崩溃注入矩阵 | M4 起 |
| `python3 tools/run_metrics.py` | 从 events 表计算指标 | M6 起 |
