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

新增依赖必须先更新本表。已由 rosdep 按 `package.xml` 安装的依赖，不用再按表重复安装。

| 依赖 | 用途 | 安装方式 | 阶段 |
| --- | --- | --- | --- |
| GoogleTest（ament_cmake_gtest） | C++ 测试 | 随 ROS2 安装 | M1 |
| yaml-cpp | 场景回放、参数 | apt `libyaml-cpp-dev` | M1 |
| lcov | 覆盖率 | apt `lcov` | M1 |
| rosidl_default_generators、rosidl_default_runtime、builtin_interfaces、action_msgs | 生成接口代码（wcs_interfaces） | 随 ROS2 安装，在 package.xml 中声明 | M2 |
| rclcpp、rclcpp_action、rclpy、rcl_interfaces | ROS2 节点、动作端和参数声明（`wcs_server`、`wcs_sim`、`wcs_sim_py`） | 随 ROS2 安装，在 package.xml 中声明 | M2 |
| nav2_msgs | NavigateToPose 动作接口（`mock_nav_server`、`Nav2Driver`） | 在 `package.xml` 中声明，由 rosdep 安装（apt `ros-humble-nav2-msgs`） | M2 |
| PyYAML | 读取设备配置（`sim_world`、启动文件，06 第 8 节） | 在 `package.xml` 中声明，由 rosdep 安装（apt `python3-yaml`） | M2 |
| ament_cmake_python | 安装 Python 包（`wcs_sim_py`） | 随 ROS2 安装，在 `package.xml` 中声明 | M2 |
| Nav2、nav2-bringup | 导航 | apt `ros-humble-navigation2`、`ros-humble-nav2-bringup` | M3 |
| TurtleBot3 仿真相关包 | 机器人模型与仿真 | apt（具体包名以安装时为准） | M3 |
| gazebo_ros_pkgs | Gazebo 与 ROS2 桥接 | apt `ros-humble-gazebo-ros-pkgs` | M3 |
| slam_toolbox | 建图（只用一次） | apt `ros-humble-slam-toolbox` | M3 |
| AWS RoboMaker Small Warehouse World | 仓库场景 | 克隆其 ROS2 分支到工作空间 | M3 |
| SQLite3 | 持久化 | apt `libsqlite3-dev` | M4 |
| Mosquitto | MQTT broker | apt `mosquitto`、`mosquitto-clients` | M5 |
| Eclipse Paho MQTT C++ | C++ MQTT 客户端 | 优先 apt `libpaho-mqttpp-dev`（Ubuntu 22.04 已收录，M5 安装时验证），不可用时源码编译 | M5 |
| nlohmann/json | JSON | apt `nlohmann-json3-dev` | M5 |
| libmodbus | C++ Modbus 客户端 | apt `libmodbus-dev` | M5 |
| paho-mqtt、pymodbus、jsonschema、pytest | Python 侧工具与测试 | pip | M5 |
| matplotlib | 实验图表 | pip | M7 |
| rosdep | 按各包 `package.xml` 安装依赖 | apt `python3-rosdep` | M1 |
| actions/checkout | 持续集成中取出源码 | GitHub 官方 action，工作流中按提交号固定（第 9 节），MIT | M1 |
| ROS 2 Humble 官方容器镜像 ros:humble | 持续集成的运行环境 | Docker Hub 官方镜像，由 GitHub Actions 拉取；Dockerfile 来自 osrf/docker_images（Apache-2.0） | M1 |

上表是计划，实测结果记在第 2.2 节；实测与上表不符时，先改本表再继续。

### 2.1 在新机器上安装依赖

前提：已配置 ROS2 Humble 的软件源并装好 ROS2（见第 1 节），并已取得本项目源码。

```bash
sudo apt install python3-rosdep
sudo rosdep init
rosdep update --rosdistro humble
cd ~/robot-workspace    # 换成你的工作区根目录（包含 src/ 的目录）
rosdep install --from-paths src --ignore-src -y --rosdistro humble
```

- 命令逐条执行，任一条失败就停下处理，不要接着执行后面的命令。例如 `cd` 失败时，后面的命令会在错误的目录里找 `src`。
- `sudo rosdep init`：整台机器只需执行一次；再次执行会提示默认源文件已存在，可以跳过。权限、证书、网络等其他错误需要单独处理。
- `rosdep update --rosdistro humble`：用普通用户执行，不加 `sudo`；需要访问 GitHub。只更新 Humble 的索引，与持续集成相同。
- `rosdep install`：按各包 `package.xml` 中声明的依赖安装。排查问题时可以加 `-r`，让它在某个依赖出错后继续安装其余的；`-r` 不保证把失败项集中列在最后，要逐项处理输出中的错误，处理完再用不带 `-r` 的命令复核一次。
- 各包按构建、运行、测试的用途，在 `package.xml` 中声明直接用到的依赖，优先使用 rosdep 能识别的名称。rosdep 识别不了、需要指定源码版本或属于独立工具的依赖，按上表单独安装。
- 漏声明的依赖可能在构建、测试或运行时才暴露，也可能被本机已装的包或其他包间接带入的依赖掩盖。

### 2.2 依赖实测记录

每个阶段第一次真正用到某个依赖，或版本发生变化时，在下表追加一行，不改旧行。版本取 `dpkg -s <包名>` 的 Version 行或工具自带的 `--version` 输出；源码安装写仓库和完整提交号；GitHub action 写固定的提交号；容器镜像写实际的 digest。[status.md](status.md) 第 5 节的验证栏只引用这里的记录。M2 开工的第一个任务补齐 M1 已用依赖和 `nav2_msgs`，并分清哪些是当时的证据、哪些是现在补测、哪些未核实。

| 日期 | 阶段与任务 | 依赖 | 实际包名 | 版本或提交 | 安装方式 | 验证环境与依据 |
| --- | --- | --- | --- | --- | --- | --- |
| 2026-12-19 | M1（任务 2.1 补记） | GoogleTest | `ros-humble-gtest-vendor` | 1.10.9006-1jammy.20260226.011046 | 随 ROS2 安装 | 现在补测：本机 `dpkg -s`；`wcs_core` 的 CMakeCache 显示 gtest 源码取自 `gtest_vendor`（本机另装的 `libgtest-dev` 没有用到）。当时只记到 1.10（[09](09_coding_standards.md) 第 5 节，提交 0d78e58） |
| 2026-12-19 | M1（任务 2.1 补记） | ament_cmake_gtest | `ros-humble-ament-cmake-gtest` | 1.3.15-1jammy.20261031.122400 | 随 ROS2 安装 | 现在补测：本机 `dpkg -s` |
| 2026-12-19 | M1（任务 2.1 补记） | yaml-cpp | `libyaml-cpp-dev` | 0.7.0+dfsg-8build1 | apt | 现在补测：本机 `dpkg -s`。当时只记到 0.7（`wcs_core` 的 CMakeLists.txt 注释，提交 c9dd68b） |
| 2026-12-19 | M1（任务 2.1 补记） | lcov | `lcov` | 1.15-1 | apt | 当时的证据：[07](07_testing.md) 第 7 节 2026-11-30 起各行记 lcov 1.15-1（提交 66aa009 起）；今天本机 `dpkg -s` 相同 |
| 2026-12-19 | M1（任务 2.1 补记） | rosdep | `python3-rosdep` | 0.27.0-1 | apt | 现在补测：本机 `dpkg -s`，`rosdep --version` 为 0.27.0 |
| 2026-12-19 | M1（任务 2.1 补记） | actions/checkout | `actions/checkout` | 提交 3d3c42e5aac5ba805825da76410c181273ba90b1（v7.0.1） | 工作流中按提交号固定 | 当时的证据：`.github/workflows/ci.yml` 从提交 ac5d727 起固定此提交号 |
| 2026-12-19 | M2，任务 2.1（补记 M1 依赖） | ros:humble 镜像 | Docker Hub `ros:humble` | sha256:c9216ad36f6d7c69994cb192df28f6d325766dc2e0851f0c2809f438d7e5c221 | GitHub Actions 拉取 | 现在补测：CI 运行 #75（提交 f905fd0）的原始日志。ros:humble 是浮动标签，每次运行重新拉取，digest 只代表这一次运行 |
| 2026-12-19 | M2，任务 2.1（补记 M1 依赖） | ament_cmake_gtest（持续集成） | `ros-humble-ament-cmake-gtest` | 1.3.15-1jammy.20261031.122400 | 镜像内或 rosdep 安装 | 现在补测：CI 运行 #75（提交 f905fd0）的原始日志 |
| 2026-12-19 | M2，任务 2.1（补记 M1 依赖） | yaml-cpp（持续集成） | `libyaml-cpp-dev` | 0.7.0+dfsg-8build1 | 镜像内或 rosdep 安装 | 现在补测：CI 运行 #75（提交 f905fd0）的原始日志 |
| 2026-12-19 | M1（任务 2.1 补记） | gtest_vendor、rosdep（持续集成） | `ros-humble-gtest-vendor`、`python3-rosdep` | 未核实 | 镜像内 | 未核实：工作流没有打印这两项的版本，现有步骤的固定输出中取不到 |
| 2026-12-19 | M2，任务 2.1 | rosidl_default_generators | `ros-humble-rosidl-default-generators` | 1.2.1-1jammy.20261105.193151 | 随 ROS2 安装 | 现在补测：本机 `dpkg -s`；`wcs_interfaces` 构建和测试通过 |
| 2026-12-19 | M2，任务 2.1 | rosidl_default_runtime | `ros-humble-rosidl-default-runtime` | 1.2.1-1jammy.20261105.191039 | 随 ROS2 安装 | 现在补测：同上 |
| 2026-12-19 | M2，任务 2.1 | builtin_interfaces | `ros-humble-builtin-interfaces` | 1.2.3-1jammy.20261105.194102 | 随 ROS2 安装 | 现在补测：同上 |
| 2026-12-19 | M2，任务 2.1 | action_msgs | `ros-humble-action-msgs` | 1.2.3-1jammy.20261105.194649 | 随 ROS2 安装 | 现在补测：同上 |
| 2026-12-19 | M2，任务 2.1 | nav2_msgs | `ros-humble-nav2-msgs` | 1.1.20-1jammy.20261110.094659 | apt（用户执行） | 现在补测：本机 `dpkg -s`；已安装，尚未在构建中使用（首次使用在任务 2.4） |
| 2026-12-19 | M2，任务 2.2 | yaml-cpp | `libyaml-cpp-dev` | 0.7.0+dfsg-8build1 | apt | 现在补测：本机 `dpkg -s`；`wcs_server` 构建和测试通过。0.7 版的 `LoadAll` 在完整文档后遇到多余逗号时不返回，本项目不用它 |
| 2026-12-21 | M2，任务 2.4 | rclcpp | `ros-humble-rclcpp` | 16.0.23-1jammy.20261110.085103 | 随 ROS2 安装 | 本机 `dpkg -s`；`wcs_sim` 构建和测试通过 |
| 2026-12-21 | M2，任务 2.4 | rclcpp_action | `ros-humble-rclcpp-action` | 16.0.23-1jammy.20261110.095009 | 随 ROS2 安装 | 同上 |
| 2026-12-21 | M2，任务 2.4 | rcl_interfaces | `ros-humble-rcl-interfaces` | 1.2.3-1jammy.20261105.195555 | 随 ROS2 安装 | 同上 |
| 2026-12-21 | M2，任务 2.4 | nav2_msgs | `ros-humble-nav2-msgs` | 1.1.20-1jammy.20261110.094659 | apt（用户执行） | 同上；首次在构建中使用，版本与任务 2.1 的记录相同 |
| 2026-12-22 | M2，任务 2.4 | PyYAML | `python3-yaml` | 5.4.1-1ubuntu1（`yaml.__version__` 为 5.4.1） | apt | 本机 `dpkg -s` 和 `yaml.__version__`；`wcs_sim_py` 构建和测试通过 |
| 2026-12-22 | M2，任务 2.4 | ament_cmake_python | `ros-humble-ament-cmake-python` | 1.3.15-1jammy.20261031.121503 | 随 ROS2 安装 | 本机 `dpkg -s`；`wcs_sim_py` 构建和测试通过 |
| 2026-12-23 | M2，任务 2.4 | rclpy | `ros-humble-rclpy` | 3.3.22-1jammy.20261105.222008 | 随 ROS2 安装 | 本机 `dpkg-query -W`；`wcs_sim_py` 构建和测试通过 |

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

只运行场景回放测试目标（场景回放和回放器自身的测试，需先构建）：`colcon test --packages-select wcs_core --ctest-args -R '^test_scenario_replay$'`。加 `--event-handlers console_direct+` 可以看到测试输出。

## 5. 运行（计划）

| 命令 | 作用 | 阶段 |
| --- | --- | --- |
| `ros2 launch wcs_bringup mock.launch.py` | mock 模式：不开 Gazebo，几秒内启动，开发和集成测试用 | M2 起 |
| `ros2 launch wcs_bringup sim.launch.py` | Gazebo + Nav2 + 全部设备仿真 | M3 起 |
| `ros2 launch wcs_bringup sim.launch.py driver_mode:=vda5050` | AMR 走 VDA 5050 | M5 起 |
| `ros2 launch wcs_bringup multi.launch.py` | 两车 Gazebo | M6 起 |
| `ros2 launch wcs_bringup lightweight.launch.py num_robots:=8` | 轻量后端多车 | M6 起 |

运行限制：WCS 接管期间，每台 AMR 的导航目标只能由 WCS 驱动下发和取消，其他客户端（包括 RViz 的导航面板、`goal_pose` 话题和命令行工具）不得向同一导航服务下发目标、取消目标或批量取消，只读观察不受限制；测试其他客户端取消或抢占导航目标时，在隔离的仿真环境中进行。理由和违反时的后果见 03 第 5 节。

编排节点发现程序自身错误后停止受理，进程保持运行供核实（04 第 4.6 节）；启动文件不得为它配置退出后自动重启（respawn）。停止后，M2–M3 按 04 第 4.7 节整体停机、核实、重新启动，M4 起的恢复见 [status.md](status.md) Q2。

一次运行与重新启动（M2–M3，04 第 4.7 节）：

- 运行单元的成员都不配置自动重启，也不单独重启；任何成员退出后按 04 第 4.7 节整体停机，再用启动文件从初值启动。
- 锁文件在 `~/.local/state/wcs/locks/`，程序不删除；手工删除会让单实例保护失效。需要并行测试时，给每套系统使用不同的有效域编号：`ROS_DOMAIN_ID` 没有设置或为空时按 0，其余只接受 `0` 或不以 0 开头的 1–232，`00`、`010`、`08` 都会启动失败。
- M2 的编排节点从 `config/wcs_params.yaml` 读取 `device_poll_period_sec`（正整数秒，初值 1，校验见 04 第 4.5 节），按这个间隔检查设备是否在线（03 第 5 节）。设备被强制结束后，通信图可能要等租约超时才删除它：Humble 默认的 Fast DDS 配置下约 20 秒（任务 2.4 用服务实测两次，都是 20.0 秒；动作服务器的延迟在任务 2.8 实测），还受轮询、调度和排队影响。内核处理离线事件之前，仍可能把新订单分配给这台设备：新操作首次下发前另做即时检查，检查不可用或报错、确认没有调用发送时，按原操作号代投一次失败；已经调用发送、还没有受理或拒绝应答时，按 04 第 4.5 节等待并报警。离线本身不终结操作，也不触发重发。M3 的在线、就绪条件见 [status.md](status.md) Q46。
- 工作站（编号、角色、导航位姿）和车辆在 `config/devices.yaml`，货物初值在 `config/sim_world.yaml`，格式和校验见 06 第 8 节；任一项不合法时，读取它的进程启动失败，运行单元没有全部启动，不开放受理（04 第 4.7 节）。启动期间不要改动这两个文件。启动文件提供启动参数，可以改用其他路径的文件（测试用）。
- 按 Ctrl-C 后等编排节点写完核实清单、自己退出，不要连按或强制结束；核对日志已经停写时它跳过核实清单，写到一半失败时不再写完，两种情况都照常退出，所以以进程退出为准，不要等清单出现；启动工具升级信号的时限见 03 第 7 节。核实清单在运行目录的 `wcs_server.jsonl` 中。编排节点的退出码为 0，只说明它按规定收尾并提交了核对日志，不说明运行中没有停止受理，也不说明核对通过：停止受理看停机前的 `status` 和报警、停机后的核实清单（03 第 7 节）。
- 每次启动在 `~/.local/state/wcs/runs/domain-<N>/` 下新建一个运行目录（名字是启动时的 UTC 时间和启动进程号），启动时在终端输出完整路径（04 第 8 节）。各进程的核对日志、提交标记和错误文件都在这里，文件名见 06 第 7 节。程序不删除运行目录，旧的运行目录会一直占用磁盘，需要手工清理（核实结论写进排障记录之后）；运行期间不要改动其中的文件。按操作号找相关的行：`grep '<操作号>' <运行目录>/*.jsonl`（快照中的操作号也会列出；只帮助找行，结论以核对工具为准）。
- 运行中某个进程自己的核对日志写入或刷新失败（例如磁盘写满）时，只有这个进程改变行为，其他进程不会自动跟着停下：工作站从此拒绝新的装卸目标（设备说明“核对日志已停写，本次未执行”）；编排节点停止受理（`status` 显示首个原因）；`sim_world` 不再应答移货请求。不论是哪一个，都由操作员按 04 第 4.7 节整体停机，核实范围按 04 第 8 节还原，不因进程已停下而缩小。

## 6. 命令行工具 wcsctl（计划，M2 起）

以下命令是独立示例，`--op` 的操作号须从本次查询取得：

- `resolve`：先用 `get` 确认查到订单且状态为 `NEEDS_RECONCILIATION`，记下完整的 `active_op_id`；再核实本次涉及的设备已停止、货物所在位置，并决定是否放弃订单；用 `--op` 原样提交该号。
- `release-amr`：先按车辆编号查询，确认车辆仍为 `QUARANTINED`，取得本次隔离的完整 `quarantine_op_id` 和它在外壳中的受理状态（用 `get-amr`；查询没有提供、查不到，或字段显示为不可用时不得解除）。受理状态为“等待受理”时不得解除；只有 05 第 1.3 节要求的字段都可用、受理状态为 1、3、4、5 之一时，才针对这次隔离核实车辆已停止、旧导航目标不会再启动或恢复（例如已按设备的操作流程停用并清除旧目标，确认没有执行中或待执行的旧目标），记录依据，再用 `--op` 原样提交该号。此刻速度为零、设备在线、取消已被受理或等待了一段时间，都不算核实；无法证明时保持隔离；M2–M3 按 04 第 4.7 节整体停机（04 第 3.4 节），M4 起按 [status.md](status.md) Q2。T24 的事件记录和报警只作辅助，原订单的 `last_error` 不能证明车辆仍在隔离中。
- 操作号或状态变化时，旧的确认作废：重新查询，仍需处理时重新核实现场后再提交。`wcsctl` 可以显示查询结果，不得自动填写或替换操作号。重复提交不保证返回第一次的应答，没收到应答时应重新查询，不得自动换号重发。
- 订单因命令送达无法确认，或受理后一直没有结果，而停在 `LOADING`、`TO_DEST`、`UNLOADING` 时，系统内没有处置途径，按 04 第 4.5 节“M2–M3 的已知局限”处理；停机、核实和重新受理的步骤见 04 第 4.7 节“整体停机与重新受理”。订单停在 `TO_SOURCE` 时可以先 `cancel`。
- 修改类命令的输出先显示 `outcome` 和 `reason_code`，再显示 `reason`（05 第 1.3 节）：只有 `outcome` 为 1 时才用 `accepted` 区分接受和业务拒绝；为 2 表示系统已停止受理或正在关闭，本次没有处理；为 3 表示结果不确定，能否证明本次设备命令没有发出看 `reason` 原文，两种说法都不证明设备已停止，须按 04 第 4.6、4.7 节核实；0、未定义的值或没有收到应答，都按结果不确定处理。不认识的 `reason_code` 原样显示并附 `reason`。工具不自动重试，也不换号重发。
- 系统已停止受理（程序自身错误，或 M2–M3 中编排节点的核对日志写入或刷新失败，04 第 4.6 节）时，修改类命令都会被拒绝。用 `status` 查看停止状态、首个原因和触发现场，只用 `get`、`get-amr` 等查询核实，查询结果只作线索，不得据此提交 `resolve`、`release-amr` 或重新提交订单；M2–M3 按 04 第 4.7 节整体停机、核实设备和货物后重新启动。
- M2–M3 中，装货或卸货返回 FAULT 而进入人工核验时，`resolve` 之前还要按这个操作号和本次运行编号查 `sim_world` 的日志（运行目录中的 `sim_world.jsonl`，查法见第 5 节；运行中的日志还没有提交标记，按 04 第 3.5 节核对运行编号、操作号和内容，不能只凭一次文本命中）；查不到确定的记录就不得在线核验，按整体停机处理（04 第 3.5 节）。
- 修改类命令等待服务最多若干秒，等不到就报错退出，不重试。M2–M3 中，旧运行的 `wcsctl`（包括 `watch`）在整体停机第 4 步结束，旧运行中取得的订单号和操作号在新运行中一律作废（04 第 4.7 节“旧请求失效”）。

```bash
python3 tools/wcsctl.py submit STATION_A STATION_B CARGO-01
python3 tools/wcsctl.py get ORD-000001
python3 tools/wcsctl.py cancel ORD-000001
python3 tools/wcsctl.py resolve ORD-000001 --op ORD-000001-06-UNLOAD --cargo-at amr --device-stopped
python3 tools/wcsctl.py get-amr robot1
python3 tools/wcsctl.py release-amr robot1 --op ORD-000001-01-NAV_SOURCE
python3 tools/wcsctl.py status
python3 tools/wcsctl.py watch
```

| 子命令 | 作用 |
| --- | --- |
| `submit` | 提交订单（自动生成 client_request_id） |
| `get` | 查询订单；列为不可用的字段显示为不可用 |
| `cancel` | 取消订单 |
| `resolve` | 人工核验：必须用 `--op` 给出 `get` 查到的当前操作号（缺少时报用法错误；与订单当前操作号不一致时被拒绝，T26），工具不会自动填写；`--cargo-at source/amr/dest`，必须加 `--device-stopped` 确认相关设备已停止（否则被拒绝，T26）；仅 `--cargo-at source` 时可加 `--abort`（其他位置带 `--abort` 被拒绝，T26） |
| `release-amr` | 解除车辆隔离：必须用 `--op` 给出本次隔离的操作号（缺少时报用法错误；与车辆记录的不一致时被拒绝），工具不会自动填写；操作员核实该车已停止、旧导航目标不会再启动或恢复（04 第 3.4 节）后提交，车辆恢复可用（V04）。隔离操作号和它的受理状态用 `get-amr` 查询 |
| `get-amr` | 按车辆编号查询：车辆状态、在线、就绪、持有的订单、隔离操作号及其受理状态；列为不可用的字段显示为不可用 |
| `status` | 查看系统状态（`SystemStatus`，用保留最后一条的 QoS 订阅）：运行编号、是否已停止受理、是否正在关闭、首个原因、触发现场和停止受理报警的 `seq`（0 表示还未分配）；收不到时显示为不可用 |
| `watch` | 打印订阅期间实际收到的订单事件、报警和系统通知，按 `run_id` 分组、`seq` 排序，`seq` 不连续时提示有缺口；订阅之前的事件看不到（05 第 1.3 节） |

## 7. 验证工具

| 命令 | 作用 | 阶段 |
| --- | --- | --- |
| `python3 tools/check_invariants.py` | 外部校验 I6、I7；M4 起增加 I1–I5、I9（I8 由内核检查器负责）。I1–I4、I9 从 M1 起由内核测试检查。M2–M3 停机后读运行单元各进程的日志离线核对，核对范围和日志要求见 04 第 8 节表后说明：逐单比对，未核实单独列出，日志不完整的部分单独列出且不算通过，实际比对数为 0 时判为失败。参数和退出码见 7.4 | M2 起 |
| `python3 tools/check_transition_coverage.py` | 比对 [04 规格](04_spec.md)第 9 节 M1 列的 T、V、E、A、I 编号与测试名，见 7.1 | M1 起 |
| `bash tools/run_checks.sh <子命令>` | 子命令 `coverage`、`sanitizer`、`clean <提交号>` 分别运行 7.2、7.3 节和第 8 节的检查；退出码 0 通过，1 不通过，2 用法错误 | M1 起 |
| `bash tools/crash_matrix.sh` | 崩溃注入矩阵 | M4 起 |
| `python3 tools/run_metrics.py` | 从 events 表计算指标 | M6 起 |

### 7.1 规格编号与测试名的比对（C1）

在工作区根目录执行。先删除 `wcs_core` 的旧构建和安装目录再构建：增量构建不重新编译没有改动的文件，也就不会再打印这些文件的警告，只有清空重建才能确认编译警告数；同时清掉上一次的测试记录，不会拿旧结果去运行脚本。

```bash
(
  [ -f src/wcs_core/package.xml ] || { echo "请在工作区根目录执行"; exit 1; }
  source /opt/ros/humble/setup.bash || exit 1
  set -e
  rm -rf build/wcs_core install/wcs_core
  colcon build --packages-up-to wcs_core
  test_rc=0
  colcon test --packages-select wcs_core --return-code-on-test-failure || test_rc=$?
  colcon test-result --test-result-base build/wcs_core --all --verbose
  if [ "$test_rc" -ne 0 ]; then exit "$test_rc"; fi
  python3 tools/check_transition_coverage.py
)
```

- 环境加载或构建失败时立即停止。测试失败时仍打印汇总和失败详情：汇总报错时以汇总的退出码结束，否则以测试的退出码结束；两种情况都不运行脚本。
- 编译警告数：`grep -ci warning log/latest_build/wcs_core/stdout_stderr.log`，输出 0 表示没有警告（计数为 0 时 grep 的退出码是 1，属正常）。

脚本读取 CTest 最近一次运行的记录（`build/wcs_core/Testing/TAG` 指向的 `Test.xml`）和 gtest 结果文件（`build/wcs_core/test_results/wcs_core/*.gtest.xml`），核对下面几点，任何一点不满足都报输入错误：

- CTest 记录中的每个 gtest 目标都通过，并且与结果文件一一对应。只运行了一部分目标时同样报错，要重新运行完整的 `colcon test`。
- 结果文件是 gtest 写出的格式：根元素 `testsuites`，其下是 `testsuite`，再下是 `testcase`；没有失败；每个测试的状态是“通过”“运行时跳过”“禁用”之一。
- 结果中的测试与测试源码中的测试宏一一对应；源码中同一个测试出现两次也报错。参数化测试（`TEST_P`）去掉实例名和参数名后按宏核对，只要有一个参数实例运行就算对应上。
- 测试目录（含子目录）的 `.cpp`、`.hpp` 中没有 `AddGlobalTestEnvironment`（[09](09_coding_standards.md) 第 5 节）。
- 结果不比源码旧：与 `src/wcs_core/`、`scenarios/` 下的全部文件和各层目录比较修改时间；用 `--tests-dir` 指定了测试目录时，这个目录也比较。目录的修改时间能反映文件的新建、删除和改名，所以在这两个目录中新建或删除任何文件（包括编辑器自动建的临时文件）后，都要重新运行 `colcon test`。修改时间与结果完全相同时不算过期。

测覆盖率的构建（7.2 节）和 Sanitizer 构建（7.3 节）也用这个脚本核对：`tools/run_checks.sh` 的 `coverage`、`sanitizer` 子命令最后会自动运行它。单独运行时把 `--build-dir` 指向对应目录，例如 `python3 tools/check_transition_coverage.py --build-dir coverage/build/wcs_core`。

| 退出码 | 含义 |
| --- | --- |
| 0 | M1 列的编号全部有通过的测试 |
| 3 | 有编号没有通过的测试 |
| 2 | 输入或格式有问题，没有得出结论：CTest 记录缺失、有没通过的目标或与结果文件对不上，测试结果缺失、过期、有失败或格式不对，测试结果与源码对不上，测试源码使用了全局 Environment，04 的表格读不懂，参数写错等 |
| 1 | 脚本自身出错 |

脚本防的是漏跑测试、结果过期这类疏忽，不防有意修改结果文件。它发现不了的情形：

- 改了代码却没有重新构建就运行测试：结果属于旧代码，所以不能省略构建。
- 改了文件又把修改时间改回更旧的值，例如用 `cp -p` 把旧文件就地覆盖回来，或把测试放进 `#if 0` 后恢复原来的修改时间。
- 手改结果文件，把普通测试写成参数化测试的名字（带 `/`），或反过来。
- 全局 Environment 写在 `.cpp`、`.hpp` 以外的文件中（本项目的头文件统一用 `.hpp`）。
- 同一个参数化测试只运行了部分参数实例，例如场景回放 `Scenarios/ScenarioReplay.Replay/<场景名>` 中的某个场景被过滤掉。规格编号的测试不用 `TEST_P`（[07](07_testing.md) 第 2 节），C1 的结论不受影响；场景是否都运行过，靠核对测试汇总的总数与上一次记录一致。

脚本只认下面的写法，不符合时报输入错误（退出码 2），不会漏报：

- 测试宏从行首写起（`TEST(`、`TEST_F(`、`TEST_P(`），放在 `src/wcs_core/test/` 这一层的 `.cpp` 中，不放子目录；不用 `TYPED_TEST`。
- 04 第 9 节的表格中，两个编号之间用 `–` 表示范围（如 `T01–T12`），用顿号、逗号、分号或括号分开表示各自独立的编号；用 `-`、`~`、`至` 等其他写法时报错。

### 7.2 内核库的覆盖率（C2）

在工作区根目录执行下面一行命令。脚本先用 `env -i` 在只带基础环境的 shell 中重新运行自己（不读取 ~/.bashrc，避免加载本工作区的编译结果），不用先手动进入干净的 shell；命令和参数见脚本中的 `run_coverage`。构建产物和报告都在 `coverage/` 下，不影响正常的 `build/`、`install/`，也不提交：

```bash
bash tools/run_checks.sh coverage
```

- 脚本每次先删除 `coverage/`。测试或汇总没有通过时不生成报告，直接以 1 结束；报告生成后，再对这次构建运行 C1 核对（7.1 节）。

- 结果取 `lcov --summary` 输出的 `lines` 一行。统计范围是 `src/wcs_core/src/` 和 `src/wcs_core/include/wcs_core/`，不含测试、gtest 和系统头文件。提取时用工作区的绝对路径（`pwd -P`）限定：只写 `*/src/wcs_core/src/*` 时，如果工作区所在的上层路径中恰好也有这一段，测试代码会被一起算进去。
- `--capture --initial` 先把所有行记为 0 次，没有被任何测试用到的文件才不会从总数中消失。核对 `lcov --list` 中有 `src/` 下的全部 `.cpp`。
- 只运行 gtest，不运行 lint：lint 不执行被测代码。
- gcov 的版本要与编译器一致（都是 11）。
- lcov 的版本以 `dpkg-query -W lcov` 为准：1.15-1 的 `lcov --version` 仍显示 1.14。
- `lcov --capture` 会打印若干条 `Subroutine … redefined`：这是 Ubuntu 22.04 的 lcov 1.15-1 打包时造成的提示（同一段代码在 `geninfo` 中出现了两次），不影响结果。

### 7.3 Sanitizer 构建

用 AddressSanitizer（含泄漏检查 LeakSanitizer）和 UndefinedBehaviorSanitizer 构建 `wcs_core` 和 `wcs_server`，运行两个包的全部 gtest，检查内存越界、释放后使用、内存泄漏和未定义行为（如有符号整数溢出）。

在工作区根目录执行下面一行命令；与 7.2 节一样，脚本自己进入干净环境。命令、编译选项和运行选项见脚本中的 `run_sanitizer`。构建产物在 `sanitizer/` 下，不影响 `build/`、`coverage/`，也不提交：

```bash
bash tools/run_checks.sh sanitizer
```

- 判定：脚本退出码为 0（测试、汇总、`wcs_server` 的结果文件检查和最后的 C1 核对都通过），并且 `test-result` 最后一行 Summary 的跳过数是 0。脚本不检查跳过数，要人工核对。Summary 的总数等于两个包的 gtest 测试数加上两个包的测试目标数：`--all` 把 CTest 的记录（`Testing/<时间>/Test.xml`，每个目标一项）也算在内。
- 不能只看 `*.gtest.xml`：泄漏在测试程序退出时才检查，这时 gtest 已经把测试记为通过；泄漏只体现在测试程序的退出码上，CTest 记录和 Summary 会记为失败。
- 报告写在 `sanitizer/build/<包名>/ament_cmake_gtest/<目标名>.txt` 中（包名为 `wcs_core` 或 `wcs_server`），带文件名和行号。出现报告时修复代码，不加抑制文件，也不关闭检查项。
- 每次先删除 `sanitizer/`：在同一个目录中只重新运行部分目标时，`test-result --all` 会把其余目标上一次的结果文件一起汇总。
- 构建后先确认两个包的每个测试程序都链接了 `libasan` 和 `libubsan`（任一个包没有测试程序也算失败），防止编译选项没有生效、测试却照常通过。`wcs_core` 的测试目标是否齐全，由最后的 C1 脚本核对（7.1 节）。
- 测试之后核对 `sanitizer/build/wcs_server` 中的每个测试程序都有对应的 gtest 结果文件：`wcs_server` 编译了却没有运行时，测试和汇总照样通过。这项检查只核对已经构建出来的程序，发现不了测试目标没有构建。
- 编译选项：`-fno-sanitize-recover=all` 不能省，否则 UBSan 只打印报告，测试程序仍以 0 退出；`-O1` 和 `-fno-omit-frame-pointer` 让报告中的调用栈完整，更高的优化级别可能把未定义行为优化掉；`Debug` 提供 `-g`。
- 运行选项：`detect_stack_use_after_return` 检查函数返回后继续使用它的局部变量；两项初始化顺序检查针对全局对象的初始化顺序；`halt_on_error=1` 与 `-fno-sanitize-recover=all` 作用相同，作为第二道保险。
- 只运行 gtest，不运行 lint：lint 不执行被测代码，正常构建（7.1 节）已经运行过。
- 发现不了的：测试没有执行到的代码路径；yaml-cpp 和 ROS 的库（系统中预编译，没有插桩）内部的越界读写，但它们的泄漏仍能发现；`vector` 在 size 之外、capacity 之内的越界访问；数据竞争（要用 ThreadSanitizer，它不能和 AddressSanitizer 同时使用）。GCC 的 `-fsanitize=undefined` 不包含 `float-cast-overflow` 等浮点检查，内核目前没有浮点运算，不需要另加。

### 7.4 离线核对（I6、I7）

M2–M3 停机并确认旧运行的进程都已退出之后（04 第 4.7 节整体停机第 3 步），在工作区根目录执行：

```bash
python3 tools/check_invariants.py <运行目录> --processes-exited "<谁、何时、怎样确认的>"
```

- `<运行目录>` 是启动时在终端输出的路径（第 5 节）。
- `--processes-exited` 是操作员的书面确认：旧运行的进程都已退出。至多给出一次，内容不能为空或只有空白，原文写进报告，工具不核对它是否属实。可以不带；不带时，如果有装卸操作在 `sim_world` 没有首次判定（例如被工作站拒绝的），它的结论是未知，整次不会通过；没有这样的操作时，不带也不影响结论（04 第 8 节“单个装卸操作的结论依据”）。
- 报告写到标准输出，用法和目录的错误写到标准错误；工具不写任何文件，也不改动运行目录；需要保存时自行重定向，不要保存到运行目录中。
- 报告的最后一行是下面四种之一：`结论：通过`、`结论：不通过`、`结论：未知（整次运行作废）`、`结论：未知（核实范围还原不了）`；后两种同时成立时写前一种。含义见 04 第 8 节“核对结论”。

| 退出码 | 含义 |
| --- | --- |
| 0 | 通过。报告写明还有待核实的条目时，仍要逐项核实 |
| 2 | 参数有误，或运行目录不存在、不是目录、列不出其中的文件；没有得出结论，不写结论行 |
| 3 | 不通过或未知 |

不用 1：它是 Python 未捕获异常的退出码，表示工具自身出错，同样没有得出结论。某一份日志打不开或读取出错时，不按参数有误处理，而是把这份日志判为不完整。

## 8. 干净构建检查

每个阶段结束、打标签之前，用一份新的克隆从零构建和测试，确认待打标签的提交在本机、已准备好本阶段外部依赖的条件下能够构建，并能通过实际运行的测试。

在工作区根目录执行下面一行命令，提交号填待打标签的提交（7–40 位）：

```bash
bash tools/run_checks.sh clean <待打标签的提交号>
```

脚本先用 `env -i` 在只带基础环境的 shell 中重新运行自己（不读取 `~/.bashrc`，避免自动加载原工作区的编译结果），然后依次执行：在 `/tmp` 下新建本次检查目录并打印路径；克隆本仓库当前分支已提交的内容，提交号与参数不符时停止；完整构建，失败时停止；运行全部测试并汇总，再做 C1 核对，以及 tools 的 flake8、pep257 和单元测试，其中某项失败时其余各项照常运行；最后打印汇总，列出不通过的项。命令见脚本中的 `run_clean`。

- `clean` 目前只适用于 M1–M2。M3 起要先按第 2 节把外部场景仓库放进克隆的 `src/`，届时扩展这个子命令。
- 检查目录任何情况下都保留。汇总另存为其中的 `summary.txt`，测试汇总、C1 和单元测试的输出也各存一份。
- 退出码为 0 只说明各项命令都成功。仍要核对本阶段应有的包和测试确实出现在输出中，Summary 的总数和跳过数与上一次记录一致，并记录警告数（脚本只统计构建日志中含 `warning` 的行数，不判失败，[09](09_coding_standards.md) 第 2.5 节），然后判定结果。`test-result` 只汇总已经生成的结果，不能证明应有的测试都运行过。
- 脚本最后打印删除命令，核对路径后只删除这个目录。
- 能发现的：漏提交、且本次构建或测试会用到的文件。发现不了的：只在启动或仿真时才读取的文件（如地图），由相应的启动和集成检查覆盖；`package.xml` 漏声明但本机已装的依赖，由持续集成（第 9 节）在新容器中按声明安装依赖来检查；漏声明的依赖若镜像已经带有，仍发现不了（见第 9 节）。

## 9. 持续集成

工作流文件是 `.github/workflows/ci.yml`。向 `main` 推送时运行，一次推送包含多个提交时只运行最新的提交。工作流有四个作业，同时运行，各在一个新的 `ros:humble` 容器中执行，超时都是 30 分钟，对仓库只有读权限；任何一个作业失败，这次运行都记为失败。

`wcs_core` 作业：正常构建，运行全部测试（含 lint）。

| 步骤 | 内容 | 与本机命令的关系 |
| --- | --- | --- |
| Check out | 取出触发本次运行的提交 | — |
| Install dependencies | `apt-get update`、`rosdep update --rosdistro humble`（失败时隔 30 秒重试，最多 10 次），按 `package.xml` 安装依赖 | 同第 2.1 节，另加重试；容器中以 root 运行，不用 `sudo`，镜像已执行过 `rosdep init` |
| Record environment | 打印用户、`HOME`、编译器、CMake 和测试相关软件包的版本 | 用于和本机比对 |
| Build | `colcon build --packages-up-to wcs_core` | 同第 7.1 节；新容器中没有旧目录，不用先删除 |
| Test | `colcon test`（含 lint），打印汇总和失败详情 | 同第 7.1 节 |
| Check spec coverage (C1) | `tools/check_transition_coverage.py` | 同第 7.1 节 |
| Check tools | `ament_flake8 tools`、`ament_pep257 tools`、脚本的单元测试 | 同 [09](09_coding_standards.md) 第 4 节 |

`sanitizer` 作业：用 Sanitizer 构建 `wcs_core` 和 `wcs_server`，只运行两个包的 gtest（第 7.3 节）。

| 步骤 | 内容 | 与本机命令的关系 |
| --- | --- | --- |
| Check out、Install dependencies | 与 `wcs_core` 作业相同 | 同上 |
| Record environment | 打印编译器、`libasan6`、`libubsan1` 的版本和 `vm.mmap_rnd_bits` | 用于和本机比对，以及排查下面“其他情况”中的启动崩溃 |
| Build | 在 `sanitizer/` 下构建到 `wcs_server`（含它依赖的 `wcs_core`），编译选项同第 7.3 节 | 同第 7.3 节；新容器中没有旧目录，不用先删除 |
| Check instrumentation | 确认两个包的每个测试程序都链接了 `libasan` 和 `libubsan` | 同第 7.3 节 |
| Test | 设置两个运行选项，只运行两个包的 gtest，打印汇总和失败详情 | 同第 7.3 节 |
| Check result files | 确认 `wcs_server` 的每个测试程序都有结果文件 | 同第 7.3 节 |
| Check spec coverage (C1) | `tools/check_transition_coverage.py --build-dir sanitizer/build/wcs_core` | 同第 7.3 节 |

`wcs_server` 作业：构建 `wcs_server` 及它依赖的包，运行 `wcs_server` 的全部测试（含 lint）。步骤为 Check out、Install dependencies（与 `wcs_core` 作业相同）、Build（`colcon build --packages-up-to wcs_server`）、Test（写法同 `wcs_core` 作业，包名和结果目录换成 `wcs_server`）。

`wcs_sim` 作业：构建 `wcs_interfaces`、`wcs_sim`、`wcs_sim_py`，运行三个包的全部测试（含 lint）。步骤为 Check out、Install dependencies（与 `wcs_core` 作业相同）、Record environment（打印 Python、PyYAML 和 ROS 依赖的版本）、Build、Test（写法同 `wcs_core` 作业，汇总三个包）、Check unittest counts：按测试输出核对 `src/wcs_sim_py/test/` 下每个 `test_*.py` 都运行过，并且每组至少有一个用例。

`wcs_core` 作业的 Build、Test、C1 与第 7.1 节一致；`sanitizer` 作业从 Build 到 C1 的命令与第 7.3 节一致，也就是与 `tools/run_checks.sh` 中 `run_sanitizer` 的命令一致（脚本多一步先删除 `sanitizer/`）；四个作业的 Check out 和 Install dependencies 相同。修改一处时同步其他各处。

**查看结果**：仓库页面的 Actions → CI → 按提交号找到运行。`wcs_core` 和 `sanitizer` 作业分别看 Test 一步末尾的 `Summary:` 行（测试总数、失败数、跳过数）和 C1 一步末尾的“结论”行，`wcs_server` 和 `wcs_sim` 作业看 `Summary:` 行。`wcs_sim` 的 Summary 总数是三个包之和，其中每组 unittest 固定计 2 项，不随用例数变化，用例数看 Check unittest counts 一步。`sanitizer` 的 Summary 总数是两个包的 gtest 测试数加上测试目标数（第 7.3 节）。

**修改工作流时**：容器中的步骤默认用 `sh`，工作流用 `defaults.run.shell: bash` 改为以 `-eo pipefail` 运行。每条命令单独一行，不用 `&&` 串联；不用 `continue-on-error`。`||` 只用在四处：四个作业的 Test 一步记下测试的退出码，测试失败后仍执行汇总。汇总失败时，该步立即以汇总的退出码结束；汇总成功时，以测试的退出码结束。所以测试或汇总任一失败，该步都失败；Check instrumentation、Check result files 和 Check unittest counts 三步在检查不通过时打印原因并以 1 退出；Record environment 一步读不到 `vm.mmap_rnd_bits` 时只打印提示，不让作业失败。

CI 不检查的项：

- 编译警告数（[09](09_coding_standards.md) 第 2.5 节，M7 起才改为警告即报错），仍按本机验收记录。
- 覆盖率（第 7.2 节）。
- 被跳过的测试：测试记为跳过时 CI 不会变红，核对 Test 一步汇总中的跳过数。
- lint 测试没有注册（例如 `package.xml` 删掉了 `ament_lint_common`）时测试总数变少，CI 不会变红，要靠核对 Test 一步的汇总数字发现。
- 镜像已经带有的依赖漏声明时发现不了。按 apt 的依赖关系，`wcs_core` 现在声明的依赖都随 ros-base 装在镜像中，所以目前对它们起不到检查作用。

其他情况：

- 没有运行记录不等于通过：工作流文件写错、额度用尽或 Actions 被停用时，可能不出现正常的运行记录。每次推送后核对有一条对应提交号的运行。
- 镜像中的 lint 工具版本与本机不同导致失败时，不放宽检查：先用 Record environment 打印的版本与本机比对，再决定处理办法。
- `rosdep update` 失败时自动重试（隔 30 秒，最多 10 次），10 次都失败时这一步失败。重试用尽，或者拉取镜像、apt、`rosdep install` 因网络问题失败时，运行记为失败；在 Actions 页面重新运行，连续失败时按日志排查。
- `xmllint` 检查每次都要从 `download.ros.org` 下载 `package.xml` 的格式定义，网络不通时会超时并记为失败，本机和持续集成都是如此。`package.xml` 没有改动、又只有这一项超时时，重新运行；不因此去掉这项检查。
- `sanitizer` 作业的测试程序一启动就崩溃（例如反复出现 `AddressSanitizer:DEADLYSIGNAL`）时，先看 Record environment 打印的 `vm.mmap_rnd_bits`：这个值大于 28 时，较旧的 AddressSanitizer（包括 GCC 11 带的版本）可能出现这种崩溃。容器中改不了这个值；出现时登记为待决事项，不关闭检查。
- README 开头的状态徽章显示 `main` 最近一次运行的结果。
