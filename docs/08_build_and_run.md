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
| actions/checkout | 持续集成中取出源码 | GitHub 官方 action，工作流中按提交号固定（第 9 节），MIT | M1 |
| ROS 2 Humble 官方容器镜像 ros:humble | 持续集成的运行环境 | Docker Hub 官方镜像，由 GitHub Actions 拉取；Dockerfile 来自 osrf/docker_images（Apache-2.0） | M1 |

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

在工作区根目录执行。各步用 `&&` 连接：环境加载、构建或测试失败时就停下，不会拿上一次留下的结果去运行脚本：

```bash
source /opt/ros/humble/setup.bash &&
colcon build --packages-up-to wcs_core &&
colcon test --packages-select wcs_core --return-code-on-test-failure &&
python3 tools/check_transition_coverage.py
```

脚本读取 CTest 最近一次运行的记录（`build/wcs_core/Testing/TAG` 指向的 `Test.xml`）和 gtest 结果文件（`build/wcs_core/test_results/wcs_core/*.gtest.xml`），核对下面几点，任何一点不满足都报输入错误：

- CTest 记录中的每个 gtest 目标都通过，并且与结果文件一一对应。只运行了一部分目标时同样报错，要重新运行完整的 `colcon test`。
- 结果文件是 gtest 写出的格式：根元素 `testsuites`，其下是 `testsuite`，再下是 `testcase`；没有失败；每个测试的状态是“通过”“运行时跳过”“禁用”之一。
- 结果中的测试与测试源码中的测试宏一一对应；源码中同一个测试出现两次也报错。
- 测试目录（含子目录）的 `.cpp`、`.hpp` 中没有 `AddGlobalTestEnvironment`（[09](09_coding_standards.md) 第 5 节）。
- 结果不比源码旧：与 `src/wcs_core/`、`scenarios/` 下的全部文件和各层目录比较修改时间；用 `--tests-dir` 指定了测试目录时，这个目录也比较。目录的修改时间能反映文件的新建、删除和改名，所以在这两个目录中新建或删除任何文件（包括编辑器自动建的临时文件）后，都要重新运行 `colcon test`。修改时间与结果完全相同时不算过期。

测覆盖率的构建（7.2 节）和 Sanitizer 构建（7.3 节）也可以这样核对：把 `--build-dir` 分别指向 `coverage/build/wcs_core` 和 `sanitizer/build/wcs_core`，例如 `python3 tools/check_transition_coverage.py --build-dir coverage/build/wcs_core`。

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

脚本只认下面的写法，不符合时报输入错误（退出码 2），不会漏报：

- 测试宏从行首写起（`TEST(`、`TEST_F(`、`TEST_P(`），放在 `src/wcs_core/test/` 这一层的 `.cpp` 中，不放子目录；不用 `TYPED_TEST`。
- 04 第 9 节的表格中，两个编号之间用 `–` 表示范围（如 `T01–T12`），用顿号、逗号、分号或括号分开表示各自独立的编号；用 `-`、`~`、`至` 等其他写法时报错。

### 7.2 内核库的覆盖率（C2）

先按第 8 节第一步进入干净的 shell（不读取 ~/.bashrc，避免加载本工作区的编译结果），再整段执行。构建产物和报告都在 `coverage/` 下，不影响正常的 `build/`、`install/`，也不提交：

```bash
(
  source /opt/ros/humble/setup.bash || exit 1
  set -e
  cd ~/robot-workspace    # 换成你的工作区根目录
  workspace_root=$(pwd -P)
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
    "$workspace_root/src/wcs_core/src/*" \
    "$workspace_root/src/wcs_core/include/wcs_core/*" \
    --output-file coverage/wcs_core.info
  lcov --list coverage/wcs_core.info
  lcov --summary coverage/wcs_core.info
)
```

- 结果取最后一条命令输出的 `lines` 一行。统计范围是 `src/wcs_core/src/` 和 `src/wcs_core/include/wcs_core/`，不含测试、gtest 和系统头文件。提取时用工作区的绝对路径（`pwd -P`）限定：只写 `*/src/wcs_core/src/*` 时，如果工作区所在的上层路径中恰好也有这一段，测试代码会被一起算进去。
- `--capture --initial` 先把所有行记为 0 次，没有被任何测试用到的文件才不会从总数中消失。核对 `lcov --list` 中有 `src/` 下的全部 `.cpp`。
- 只运行 gtest，不运行 lint：lint 不执行被测代码。
- 只重新运行测试、不重新构建时，先执行 `lcov --zerocounters --directory coverage/build/wcs_core`，否则执行次数会累加。
- gcov 的版本要与编译器一致（都是 11）。
- lcov 的版本以 `dpkg-query -W lcov` 为准：1.15-1 的 `lcov --version` 仍显示 1.14。
- `lcov --capture` 会打印若干条 `Subroutine … redefined`：这是 Ubuntu 22.04 的 lcov 1.15-1 打包时造成的提示（同一段代码在 `geninfo` 中出现了两次），不影响结果。

### 7.3 Sanitizer 构建

用 AddressSanitizer（含泄漏检查 LeakSanitizer）和 UndefinedBehaviorSanitizer 构建 `wcs_core` 并运行全部 gtest，检查内存越界、释放后使用、内存泄漏和未定义行为（如有符号整数溢出）。

先按第 8 节第一步进入干净的 shell，再整段执行。构建产物在 `sanitizer/` 下，不影响 `build/`、`coverage/`，也不提交：

```bash
(
  source /opt/ros/humble/setup.bash || exit 1
  set -e
  cd ~/robot-workspace    # 换成你的工作区根目录
  rm -rf sanitizer
  colcon --log-base sanitizer/log build \
    --build-base sanitizer/build --install-base sanitizer/install \
    --packages-up-to wcs_core \
    --cmake-args -DCMAKE_BUILD_TYPE=Debug \
    "-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -O1"
  test_bins=$(find sanitizer/build/wcs_core -maxdepth 1 -type f -executable -name 'test_*' | sort)
  if [ -z "$test_bins" ]; then echo "没有找到测试程序"; exit 1; fi
  for bin in $test_bins; do
    libs=$(ldd "$bin")
    grep -q libasan <<< "$libs" || { echo "没有链接 libasan：$bin"; exit 1; }
    grep -q libubsan <<< "$libs" || { echo "没有链接 libubsan：$bin"; exit 1; }
  done
  export ASAN_OPTIONS=detect_leaks=1:check_initialization_order=1:strict_init_order=1:detect_stack_use_after_return=1
  export UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
  test_rc=0
  colcon --log-base sanitizer/log test \
    --build-base sanitizer/build --install-base sanitizer/install \
    --packages-select wcs_core --return-code-on-test-failure \
    --ctest-args -L '^gtest$' || test_rc=$?
  colcon --log-base sanitizer/log test-result \
    --test-result-base sanitizer/build/wcs_core --all --verbose
  if [ "$test_rc" -ne 0 ]; then exit "$test_rc"; fi
  python3 tools/check_transition_coverage.py --build-dir sanitizer/build/wcs_core
)
```

- 判定：test 一步的退出码为 0，`test-result` 最后一行 Summary 的失败数和跳过数都是 0，最后 C1 脚本的结论为通过。Summary 的总数等于 gtest 测试数加上测试目标数：`--all` 把 CTest 的记录（`Testing/<时间>/Test.xml`，每个目标一项）也算在内。
- 不能只看 `*.gtest.xml`：泄漏在测试程序退出时才检查，这时 gtest 已经把测试记为通过；泄漏只体现在测试程序的退出码上，CTest 记录和 Summary 会记为失败。
- 报告写在 `sanitizer/build/wcs_core/ament_cmake_gtest/<目标名>.txt` 中，带文件名和行号。出现报告时修复代码，不加抑制文件，也不关闭检查项。
- 每次先删除 `sanitizer/`：在同一个目录中只重新运行部分目标时，`test-result --all` 会把其余目标上一次的结果文件一起汇总。
- 构建后先确认每个测试程序都链接了 `libasan` 和 `libubsan`，防止编译选项没有生效、测试却照常通过。测试目标是否齐全，由最后的 C1 脚本核对（7.1 节）。
- 编译选项：`-fno-sanitize-recover=all` 不能省，否则 UBSan 只打印报告，测试程序仍以 0 退出；`-O1` 和 `-fno-omit-frame-pointer` 让报告中的调用栈完整，更高的优化级别可能把未定义行为优化掉；`Debug` 提供 `-g`。
- 运行选项：`detect_stack_use_after_return` 检查函数返回后继续使用它的局部变量；两项初始化顺序检查针对全局对象的初始化顺序；`halt_on_error=1` 与 `-fno-sanitize-recover=all` 作用相同，作为第二道保险。
- 只运行 gtest，不运行 lint：lint 不执行被测代码，正常构建（7.1 节）已经运行过。
- 发现不了的：测试没有执行到的代码路径；yaml-cpp（系统中预编译的库，没有插桩）内部的越界读写，但它的泄漏仍能发现；`vector` 在 size 之外、capacity 之内的越界访问；数据竞争（要用 ThreadSanitizer，它不能和 AddressSanitizer 同时使用）。GCC 的 `-fsanitize=undefined` 不包含 `float-cast-overflow` 等浮点检查，内核目前没有浮点运算，不需要另加。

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
- 能发现的：漏提交、且本次构建或测试会用到的文件。发现不了的：只在启动或仿真时才读取的文件（如地图），由相应的启动和集成检查覆盖；`package.xml` 漏声明但本机已装的依赖，由持续集成（第 9 节）在新容器中按声明安装依赖来检查；漏声明的依赖若镜像已经带有，仍发现不了（见第 9 节）。

## 9. 持续集成

工作流文件是 `.github/workflows/ci.yml`。向 `main` 推送时运行，一次推送包含多个提交时只运行最新的提交。工作流有两个作业，同时运行，各在一个新的 `ros:humble` 容器中执行，超时都是 30 分钟，对仓库只有读权限；任何一个作业失败，这次运行都记为失败。

`wcs_core` 作业：正常构建，运行全部测试（含 lint）。

| 步骤 | 内容 | 与本机命令的关系 |
| --- | --- | --- |
| Check out | 取出触发本次运行的提交 | — |
| Install dependencies | `apt-get update`、`rosdep update`，按 `package.xml` 安装依赖 | 同第 2.1 节；容器中以 root 运行，不用 `sudo`，镜像已执行过 `rosdep init` |
| Record environment | 打印用户、`HOME`、编译器、CMake 和测试相关软件包的版本 | 用于和本机比对 |
| Build | `colcon build --packages-up-to wcs_core` | 同第 7.1 节 |
| Test | `colcon test`（含 lint），打印汇总和失败详情 | 测试命令同第 7.1 节，先记退出码再汇总的写法同第 8 节 |
| Check spec coverage (C1) | `tools/check_transition_coverage.py` | 同第 7.1 节 |
| Check tools | `ament_flake8 tools`、`ament_pep257 tools`、脚本的单元测试 | 同 [09](09_coding_standards.md) 第 4 节 |

`wcs_core_sanitizer` 作业：Sanitizer 构建，只运行 gtest（第 7.3 节）。

| 步骤 | 内容 | 与本机命令的关系 |
| --- | --- | --- |
| Check out、Install dependencies | 与 `wcs_core` 作业相同 | 同上 |
| Record environment | 打印编译器、`libasan6`、`libubsan1` 的版本和 `vm.mmap_rnd_bits` | 用于和本机比对，以及排查下面“其他情况”中的启动崩溃 |
| Build | 在 `sanitizer/` 下构建，编译选项同第 7.3 节 | 同第 7.3 节；新容器中没有旧目录，不用先删除 |
| Check instrumentation | 确认每个测试程序都链接了 `libasan` 和 `libubsan` | 同第 7.3 节 |
| Test | 设置两个运行选项，只运行 gtest，打印汇总和失败详情 | 同第 7.3 节 |
| Check spec coverage (C1) | `tools/check_transition_coverage.py --build-dir sanitizer/build/wcs_core` | 同第 7.3 节 |

`wcs_core` 作业的 Build、Test、C1 与第 7.1 节一致，`wcs_core_sanitizer` 作业从 Build 到 C1 的命令与第 7.3 节一致，两个作业的 Check out 和 Install dependencies 相同。修改一处时同步其他各处。

**查看结果**：仓库页面的 Actions → CI → 按提交号找到运行。两个作业分别看 Test 一步末尾的 `Summary:` 行（测试总数、失败数、跳过数）和 C1 一步末尾的“结论”行。`wcs_core_sanitizer` 的 Summary 总数是 gtest 测试数加上测试目标数（第 7.3 节）。

**修改工作流时**：容器中的步骤默认用 `sh`，工作流用 `defaults.run.shell: bash` 改为以 `-eo pipefail` 运行。每条命令单独一行，不用 `&&` 串联；不用 `continue-on-error`。`||` 只用在三处：两个作业的 Test 一步记下测试的退出码，打印汇总后仍以它退出；Check instrumentation 一步在检查不通过时打印原因并以 1 退出；Record environment 一步读不到 `vm.mmap_rnd_bits` 时只打印提示，不让作业失败。

CI 不检查的项：

- 编译警告数（[09](09_coding_standards.md) 第 2.5 节，M7 起才改为警告即报错），仍按本机验收记录。
- 覆盖率（第 7.2 节）。
- 被跳过的测试：测试记为跳过时 CI 不会变红，核对 Test 一步汇总中的跳过数。
- lint 测试没有注册（例如 `package.xml` 删掉了 `ament_lint_common`）时测试总数变少，CI 不会变红，要靠核对 Test 一步的汇总数字发现。
- 镜像已经带有的依赖漏声明时发现不了。按 apt 的依赖关系，`wcs_core` 现在声明的依赖都随 ros-base 装在镜像中，所以目前对它们起不到检查作用。

其他情况：

- 没有运行记录不等于通过：工作流文件写错、额度用尽或 Actions 被停用时，可能不出现正常的运行记录。每次推送后核对有一条对应提交号的运行。
- 镜像中的 lint 工具版本与本机不同导致失败时，不放宽检查：先用 Record environment 打印的版本与本机比对，再决定处理办法。
- 拉取镜像、apt 或 rosdep 因网络问题失败时，运行记为失败；在 Actions 页面重新运行，连续失败时按日志排查。
- `wcs_core_sanitizer` 的测试程序一启动就崩溃（例如反复出现 `AddressSanitizer:DEADLYSIGNAL`）时，先看 Record environment 打印的 `vm.mmap_rnd_bits`：这个值大于 28 时，较旧的 AddressSanitizer（包括 GCC 11 带的版本）可能出现这种崩溃。容器中改不了这个值；出现时登记为待决事项，不关闭检查。
- 仓库私有期间状态徽章对外不可见，公开后再在 README 中添加；公开之前，[07](07_testing.md) 第 5 节的 C9 不对外引用。
