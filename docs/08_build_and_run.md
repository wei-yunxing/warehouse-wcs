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
| rosdep | 按各包 `package.xml` 安装依赖 | apt `python3-rosdep` | M1 |

### 2.1 在新机器上安装依赖

前提：已配置 ROS2 Humble 的软件源并装好 ROS2（见第 1 节），并已取得本项目源码。

```bash
sudo apt install python3-rosdep
sudo rosdep init
rosdep update
cd ~/robot-workspace    # 换成你的工作区根目录（包含 src/ 的目录）
rosdep install --from-paths src --ignore-src -y --rosdistro humble
```

- 命令逐条执行，任一条失败就停下处理，不要接着执行后面的命令。例如 `cd` 失败时，后面的命令会在错误的目录里找 `src`。
- `sudo rosdep init`：整台机器只需执行一次；再次执行会提示默认源文件已存在，可以跳过。权限、证书、网络等其他错误需要单独处理。
- `rosdep update`：用普通用户执行，不加 `sudo`；需要访问 GitHub。
- `rosdep install`：按各包 `package.xml` 中声明的依赖安装。排查问题时可以加 `-r`，让它在某个依赖出错后继续安装其余的；`-r` 不保证把失败项集中列在最后，要逐项处理输出中的错误，处理完再用不带 `-r` 的命令复核一次。
- 各包按构建、运行、测试的用途，在 `package.xml` 中声明直接用到的依赖，优先使用 rosdep 能识别的名称。rosdep 识别不了、需要指定源码版本或属于独立工具的依赖，按上表单独安装。
- 漏声明的依赖可能在构建、测试或运行时才暴露，也可能被本机已装的包或其他包间接带入的依赖掩盖。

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

## 7. 验证工具

| 命令 | 作用 | 阶段 |
| --- | --- | --- |
| `python3 tools/check_invariants.py` | 外部校验 I6、I7；M4 起增加 I1–I5、I9（I8 由内核检查器负责）。I1–I4、I9 从 M1 起由内核测试检查 | M2 起 |
| `python3 tools/check_transition_coverage.py` | 比对 [04 规格](04_spec.md)第 9 节 M1 列的 T、V、E、A、I 编号与测试名，见 7.1 | M1 起 |
| `bash tools/crash_matrix.sh` | 崩溃注入矩阵 | M4 起 |
| `python3 tools/run_metrics.py` | 从 events 表计算指标 | M6 起 |

### 7.1 规格编号与测试名的比对（C1）

在工作区根目录，按顺序执行：

```bash
source /opt/ros/humble/setup.bash
colcon build --packages-up-to wcs_core
colcon test --packages-select wcs_core
python3 tools/check_transition_coverage.py
```

脚本读取测试结果文件，并与测试源码核对是否齐全、是否过期。改了代码却没有重新构建就运行测试时，结果属于旧代码，脚本发现不了，所以不能省略构建。

| 退出码 | 含义 |
| --- | --- |
| 0 | M1 列的编号全部有测试 |
| 3 | 有编号没有测试 |
| 2 | 输入或格式有问题，没有得出结论：测试结果缺失、过期或有失败，测试结果与源码对不上，04 的表格读不懂，参数写错等 |
| 1 | 脚本自身出错 |

### 7.2 内核库的覆盖率（C2）

先按第 8 节第一步进入干净的 shell（不读取 ~/.bashrc，避免加载本工作区的编译结果），再整段执行。构建产物和报告都在 `coverage/` 下，不影响正常的 `build/`、`install/`，也不提交：

```bash
(
  source /opt/ros/humble/setup.bash || exit 1
  set -e
  cd ~/robot-workspace    # 换成你的工作区根目录
  rm -rf coverage
  colcon --log-base coverage/log build \
    --build-base coverage/build --install-base coverage/install \
    --packages-up-to wcs_core \
    --cmake-args -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS=--coverage
  lcov --capture --initial --directory coverage/build/wcs_core \
    --output-file coverage/base.info
  colcon --log-base coverage/log test \
    --build-base coverage/build --install-base coverage/install \
    --packages-select wcs_core --return-code-on-test-failure \
    --ctest-args -L '^gtest$'
  colcon --log-base coverage/log test-result \
    --test-result-base coverage/build/wcs_core --all
  lcov --capture --directory coverage/build/wcs_core \
    --output-file coverage/test.info
  lcov --add-tracefile coverage/base.info --add-tracefile coverage/test.info \
    --output-file coverage/total.info
  lcov --extract coverage/total.info \
    '*/src/wcs_core/src/*' '*/src/wcs_core/include/wcs_core/*' \
    --output-file coverage/wcs_core.info
  lcov --list coverage/wcs_core.info
  lcov --summary coverage/wcs_core.info
)
```

- 结果取最后一条命令输出的 `lines` 一行。统计范围是 `src/wcs_core/src/` 和 `src/wcs_core/include/wcs_core/`，不含测试、gtest 和系统头文件。
- `--capture --initial` 先把所有行记为 0 次，没有被任何测试用到的文件才不会从总数中消失。核对 `lcov --list` 中有 `src/` 下的全部 `.cpp`。
- 只运行 gtest，不运行 lint：lint 不执行被测代码。
- 只重新运行测试、不重新构建时，先执行 `lcov --zerocounters --directory coverage/build/wcs_core`，否则执行次数会累加。
- gcov 的版本要与编译器一致（都是 11）。
- lcov 的版本以 `dpkg-query -W lcov` 为准：1.15-1 的 `lcov --version` 仍显示 1.14。

## 8. 干净构建检查

每个阶段结束、打标签之前，用一份新的克隆从零构建和测试，确认待打标签的提交在本机、已准备好本阶段外部依赖的条件下能够构建，并能通过实际运行的测试。

第一步，进入一个只带基础环境的 shell（不读取 `~/.bashrc`，避免自动加载原工作区的编译结果）：

```bash
env -i HOME="$HOME" PATH=/usr/local/bin:/usr/bin:/bin LANG=C.UTF-8 bash --noprofile --norc
```

第二步，在这个 shell 中创建本次检查目录并克隆。核对输出的提交号就是待打标签的提交，不一致时停止。命令失败时会退出这个 shell，已打印的检查目录保留：

```bash
check_dir=$(mktemp -d /tmp/wcs_clean_check.XXXXXXXX) || exit 1
printf '本次检查目录：%s\n' "$check_dir"
git clone "$HOME/robot-workspace" "$check_dir/ws" || exit 1
git -C "$check_dir/ws" log -1 --oneline
```

第三步，M1–M2 直接执行下面的命令。M3 起，先按第 2 节把外部场景仓库放进 `$check_dir/ws/src/`，确认本阶段需要的外部包都已就位，再执行：

```bash
(
  source /opt/ros/humble/setup.bash || exit 1
  set -e
  cd "$check_dir/ws"
  colcon build
  test_rc=0
  colcon test --return-code-on-test-failure || test_rc=$?
  colcon test-result --all --verbose
  exit "$test_rc"
)
```

- 环境加载或构建失败时立即停止；测试失败时仍打印结果。检查目录保留，便于查看原因。
- 核对本阶段应有的包和测试确实出现在输出中，记录警告数、失败数和跳过数，然后判定结果。`test-result` 只汇总已经生成的结果，不能证明应有的测试都运行过。
- 检查结束后，核对打印出的本次检查目录路径，只删除这个目录：`rm -rf <本次检查目录>`。
- 能发现的：漏提交、且本次构建或测试会用到的文件。发现不了的：只在启动或仿真时才读取的文件（如地图），由相应的启动和集成检查覆盖；`package.xml` 漏声明但本机已装的依赖，计划由 M7 的持续集成在新环境中按声明安装依赖来检查。
