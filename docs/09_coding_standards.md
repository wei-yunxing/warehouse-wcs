# 09 代码规范

总原则：**可读性优先于技巧**。每一行代码都应能被维护者直接读懂并说明其用途。

## 1. 语言约定

| 内容 | 语言 |
| --- | --- |
| 代码注释、文档 | 中文；接口定义文件（`.msg` / `.srv` / `.action`）的注释见 [05 接口与协议](05_interfaces.md)第 1.3 节 |
| 变量名、函数名、类名、文件名 | 英文 |
| Git 提交信息 | 英文（格式见第 6 节） |

所有文件统一 UTF-8 编码。

## 2. C++

### 2.1 基本

- 标准：C++17。
- 格式以 ROS2 代码风格为基础：缩进 2 个空格，每行不超过 100 个字符。
- 花括号：函数、类、结构体、枚举的定义另起一行；`if`、`for`、`while` 等的花括号不换行。
- 指针和引用：符号两边各一个空格，例如 `const std::string & name`。
- 头文件扩展名 `.hpp`，源文件 `.cpp`，头文件用 include guard（`WCS_CORE__RESOURCE_MANAGER_HPP_`）。

**文件组织**

- 每个类对应一对文件：`include/<包名>/xxx.hpp` 放声明，`src/xxx.cpp` 放实现。例外：类的实现过长、能按职责清楚分开时，可以拆到多个 `src/xxx_<职责>.cpp`（例如 `orchestrator_cancel.cpp`），头文件仍只有一个。只在一个 `.cpp` 中使用的辅助函数放在该文件的匿名命名空间；多个 `.cpp` 共用的，声明放在 `src/` 下不安装的内部头文件（例如 `src/orchestrator_internal.hpp`），实现只写一份。
- 头文件只放类型定义、函数声明和注释。函数实现一律写在 `.cpp` 中；例外只有结构体成员的默认值，以及不超过 3 行的简单读取函数。
- 头文件中禁止 `using namespace`。
- `#include` 顺序：对应的头文件 → 尖括号中以 `.h` 结尾的系统头文件和第三方头文件（如 `<sys/wait.h>`、`<gtest/gtest.h>`、`<yaml-cpp/yaml.h>`；cpplint 把它们当作 C 系统头文件，要求排在 C++ 标准库之前）→ C++ 标准库 → 其他第三方库与 ROS → 本项目其他头文件，各组之间空一行。
- ROS 头文件（`.hpp` 和 `.h`）一律用双引号包含：尖括号的 ROS `.h` 头文件会被 cpplint 当作 C 系统头文件。
- 下列违规 cpplint 检不出，靠人工核对：ROS 头文件与本项目其他头文件两组颠倒；对应头文件与 `.h` 组之间缺空行；`.h` 组与 C++ 标准库之间缺空行；C++ 标准库与 ROS 头文件之间缺空行；ROS 头文件与本项目其他头文件之间缺空行。
- 只包含实际用到的头文件。

### 2.2 命名

| 对象 | 风格 | 例子 |
| --- | --- | --- |
| 文件 | 小写下划线 | `resource_manager.hpp` |
| 命名空间 | 小写 | `wcs::core`、`wcs::server` |
| 类、结构体、枚举类型 | 大驼峰 | `ResourceManager`、`OrderState` |
| 函数、变量 | 小写下划线 | `try_acquire_all`、`order_id` |
| 成员变量 | 小写下划线 + 结尾下划线 | `owners_` |
| 枚举值、常量 | 全大写下划线 | `OrderState::TO_SOURCE`、`MAX_ATTEMPTS` |

枚举值和规格中的状态名保持一致，方便对照 [04 规格](04_spec.md)。

补充规则：

| 规则 | 例子 |
| --- | --- |
| 函数名以动词开头 | `try_acquire_all`、`handle`、`release` |
| 布尔变量和返回布尔的函数用 `is_` / `has_` / `can_` 开头 | `is_terminal`、`has_owner` |
| 带单位的数值在名字里写单位 | `timeout_sec`、`distance_m` |
| 不用缩写，约定俗成的除外 | 允许：`id`、`op`、`amr`、`seq`；不允许：`ord`、`stn`、`mgr` |

### 2.3 用法规则

| 规则 | 理由 |
| --- | --- |
| 不写裸 `new` / `delete`，用 `std::unique_ptr` / `std::shared_ptr` | 资源自动释放（RAII） |
| 枚举一律用 `enum class` | 不会和整数混用 |
| 事件和命令用 `std::variant`，用 `std::visit` 处理 | 漏处理某种事件时编译期就能发现 |
| 可能没有值的返回用 `std::optional` | 不用特殊值（如空字符串、-1）表示“没有” |
| 内核不用异常表达业务失败，用返回值表达 | 业务失败是正常情况，不是程序错误 |
| 异常只用于不可恢复的编程错误；ROS 回调中捕获所有异常并记录日志，**禁止**让异常逃出回调（例外：`station_sim`、`sim_world` 的回调不捕获未预期的异常，由包住整个执行循环的一处统一捕获，记录日志后以非零状态退出，见 [03 架构](03_architecture.md)第 5 节；M2–M3 编排节点的服务和定时器回调中，`ServerShell` 没有接住的异常，以及进入它之前转换请求时的异常，由执行循环外层接住，见 03 第 7 节，驱动回调仍须当场接住并锁存，见 04 第 4.6 节）。捕获异常后按 [03 架构](03_architecture.md)第 6 节的错误出口处理，捕获不等于继续运行 | 防止节点意外崩溃，同时不在出错的状态下继续运行 |
| 日志只在外壳中打（`RCLCPP_INFO` / `WARN` / `ERROR`）；内核不打日志，把原因写进事件记录 | 内核不依赖 ROS |
| 业务内核不使用锁。跨线程通信队列（事件队列、驱动命令队列）可以在内部封装同步，且不得共享可变业务状态 | 单一写入者（[ADR-02](adr.md#adr-02)） |
| 回调中禁止同步等待：ROS 与网络请求一律异步发起（例如不在回调里等待 future、不做阻塞式服务调用），结果作为后续事件进入内核 | 回调一旦阻塞，单线程执行器上的其他回调（包括定时器和其他设备的结果）都被卡住 |
| 不使用模板元编程、宏技巧、运算符重载、多重继承 | 可读性 |
| 可能抛出异常的调用先存进局部变量，不直接写在花括号初始化列表中（例如组装一条记录时）；只会因内存分配失败而抛出的（例如复制字符串）除外 | GCC 11 在花括号初始化中途抛出异常时，不析构已经建好的成员，造成内存泄漏 |

### 2.4 ROS2 包的代码检查

`wcs_core` 包保留 `ament_lint_common` 中除 copyright 以外的全部检查：cppcheck、cpplint、uncrustify、lint_cmake、xmllint、flake8、pep257。lint 包和 gtest 在 `package.xml` 中只作为 `<test_depend>`。下面几处与默认行为不同，写在 `src/wcs_core/CMakeLists.txt` 的测试部分：

| 检查 | 处理 | 原因 |
| --- | --- | --- |
| copyright | 用 `set(ament_cmake_copyright_FOUND TRUE)` 关闭 | 仓库尚未选定许可证，没有可写入文件的版权声明。选定许可证后打开（[Q22](status.md)） |
| cpplint | 加入 `AMENT_LINT_AUTO_EXCLUDE`，再单独调用 `ament_cpplint(FILTERS "-legal/copyright")` | cpplint 自带的 `legal/copyright` 规则要求每个文件有版权声明，与上一行同一原因。只过滤这一条，其他规则照常检查。选定许可证、加上版权声明后，与 copyright 检查一起打开并去掉过滤项（[Q22](status.md)） |
| cppcheck | 加入 `AMENT_LINT_AUTO_EXCLUDE`，单独调用 `ament_cppcheck()`，紧接着用 `set_tests_properties(cppcheck PROPERTIES ENVIRONMENT "AMENT_CPPCHECK_ALLOW_SLOW_VERSIONS=1")` | Ubuntu 22.04 自带 cppcheck 2.7，`ament_cppcheck` 对 1.88 和 2.x 版本因性能问题默认跳过，测试结果显示为“跳过”（`ament_cppcheck/main.py` 的 `AMENT_CPPCHECK_ALLOW_SLOW_VERSIONS` 开关）。设置环境变量后照常运行。写在 CMake 里，使用者不需要自己设置环境变量，也不升级 cppcheck |
| flake8、pep257 | 保留 | 只检查 Python 文件。包里有 Python 文件后才生效；目前 `wcs_core` 没有 Python 文件，测试结果里不会出现这两项 |

cpplint 和 cppcheck 不用 `ament_lint_auto` 自动调用，是因为自动调用无法传入过滤项，也无法设置环境变量。

`wcs_interfaces` 只有接口定义，没有手写的 C++ 和 Python 源文件，针对源码的检查没有对象，所以不用 `ament_lint_auto`，只在 `BUILD_TESTING` 中显式调用 `ament_xmllint()`、`ament_lint_cmake()`（`package.xml` 中对应两个 `test_depend`）。

`wcs_sim_py` 只有 Python 代码，用 `ament_cmake` 构建、`ament_cmake_python` 安装。它不用 `ament_lint_auto`，在 `BUILD_TESTING` 中显式调用 `ament_flake8()`、`ament_pep257()`、`ament_xmllint()`、`ament_lint_cmake()`（`package.xml` 中对应四个 `test_depend`）。

`wcs_server`、`wcs_sim` 的检查设置与 `wcs_core` 相同；yaml-cpp 是它的生产依赖，在 `package.xml` 中声明为 `<depend>`。测试文件沿用 `wcs_core` 的写法：辅助函数放在匿名命名空间，`TEST` 写在命名空间外面，cppcheck 2.7 认不出命名空间里的 `TEST`。

### 2.5 防御性编程

**输入校验**

- 所有来自外部的输入（服务请求、设备结果、配置文件、场景文件）在内核入口处校验：空字符串、未知站点、未知订单号、非法枚举值、数值范围（如超时和重试次数不能为负）。
- 校验失败时返回明确的拒绝原因，或记录为事件。**禁止**崩溃，**禁止**静默忽略。
- 设备返回无法识别的结果码时：装卸结果按 `FAULT` 继续判断（[04 规格](04_spec.md)第 3.1 节；未被 E1、E2、E4、E5 拦下时按第 3.3 节 T13、T19 处理），并在事件记录的原因中注明结果码不是合法取值及其取值，本事件产生的报警原因中同样注明；导航结果没有 `FAULT` 可以对应，只记录并报警，不查找操作、不关联订单、不当作终结结果，也不解除车辆隔离，交给人工核查。M4 起，查询答复中无法判定的答复按 04 第 5 节处理。

**容器与取值**

- 从 `map` / `unordered_map` 读取时用 `find` 或 `at`，**禁止**用 `[]` 读取（`[]` 在键不存在时会悄悄插入一个新元素）。
- `vector` 用下标访问前先检查范围，或使用范围 for 循环。
- `std::optional` 取值前必须先检查 `has_value()`。

**枚举与分支**

- `switch` 处理枚举时列出全部枚举值，不写 `default`。这样新增枚举值后，编译器会提示哪里漏了处理。
- `std::visit` 必须处理 `variant` 中的每一种类型。

**整数**

- 不混用有符号和无符号整数做比较。
- 会回绕的计数器（如 Modbus 序号）只做相等比较，并在注释中说明理由。

**前置条件与不变量**

- 修改状态前先检查前置条件，不满足时返回错误，不修改任何状态（不留下“改了一半”的状态）。
- 违反不变量属于程序错误：测试中立即失败；运行时（M2 起）整个编排节点停止受理并报警，见 [04 规格](04_spec.md)第 4.6 节和 [03 架构](03_architecture.md)的错误出口。

**外部资源**

- 文件、数据库、网络调用必须检查返回值或捕获异常，失败时有明确的处理方式。
- 代码、launch 文件、配置文件中**禁止**写死绝对路径和用户名。包内文件（地图、参数、场景）按包名定位，例如 launch 中的 `FindPackageShare`；运行时文件的路径通过参数传入：数据库的默认位置和 M4 起的锁文件见 [06 数据模型](06_data_model.md)第 6 节，发送日志的默认位置见 06 第 4 节。M2–M3 的两个锁文件例外：位置由 [04 规格](04_spec.md)第 4.7 节固定（主目录下的相对路径，运行时由 `HOME` 解析，不写死用户名），不通过参数传入，以保证启动文件和编排节点解析到同一个文件。
- 测试读取的文件（如 `scenarios/*.yaml`）的位置，由 CMake 根据源码或构建目录计算后传给测试；禁止手写开发机路径，也不依赖运行测试时的当前目录。

**编译警告**

- 开启 `-Wall -Wextra -Wpedantic`。提交前不得有新增警告。
- M7 起，`wcs_core` 改为警告即报错（`-Werror`）。M1–M6 不这样做，是因为第三方头文件（ROS、gtest）中的警告无法修改，代码也还在快速变化。

**测试要求**

- 每个公开函数的测试至少覆盖三类输入：正常输入、边界值（空、0、最大值）、非法输入。

### 2.6 对象与线程的生命周期

**对象所有权**（M1 起）

- 默认用值成员或 `std::unique_ptr` 表达独占所有权；确实需要共享生命周期时才用 `std::shared_ptr`，并在注释中写明谁共享、为什么。
- 跨过可能修改容器的调用之后，统一按编号重新查找元素，不继续使用之前取得的指针、引用或迭代器。原因：`vector` 重新分配存储时，原有元素的指针、引用和迭代器全部失效；`map` 删除元素时，指向被删元素的那些失效。逐个判断哪些仍有效容易出错，所以统一重查。

**ROS 节点**（M2 起）

- 捕获 `this` 的回调，只能交给该对象自己持有的定时器、订阅、服务和 action 端；**禁止**交给寿命比该对象长的对象（如全局对象、其他节点）。
- 节点类中，回调要用到的成员变量，声明在定时器、订阅、服务等回调持有者**之前**。C++ 按声明的相反顺序析构成员，回调持有者会先释放。这只是一层保护：释放句柄不会让已经开始执行的回调退出，所以还必须遵守下一条。
- 先让执行器停止，并确认 `spin` 已经返回，再销毁节点；`spin` 在其他线程运行时，由负责关闭的线程等待该线程退出。其他仍可能访问节点的回调和线程也都退出后，才能销毁节点及其成员。
- 正常关闭时，进行中设备操作的业务处理：M2–M3 见 [04 规格](04_spec.md)第 4.7 节“正常关闭”，外壳的实现方式见 [03 架构](03_architecture.md)第 7 节；M4 起随 [status.md](status.md) Q2 确定。

**自建线程**（M5 起）

- 自建线程由所属对象管理，**禁止** `detach`：分离后无法再通过这个线程对象等待它结束，它可能在对象销毁后仍在访问对象。
- 每个自建线程都有明确的停止方式：停止标志在线程之间安全传递（如 `std::atomic<bool>`）；在队列上等待的线程要能被唤醒；阻塞 I/O 要设超时或有可靠的中断方式，否则通知停止后 `join` 可能一直等下去。
- 由工作线程以外的关闭方通知停止，再 `join`；只对仍可 `join` 的线程调用，不重复 `join`。
- 关闭顺序：先阻止新的业务请求和设备命令进入；需要 ROS 通信的步骤，在 ROS 上下文仍可用时完成；再停止外部回调和自建线程向事件队列投递，并等待它们退出；确认 `spin` 已返回；所有读写方都退出后，最后销毁事件队列和命令队列。已有设备操作、待发命令和已排队事件的处置：M2–M3 按 04 第 4.7 节“正常关闭”，M4 起随 [status.md](status.md) Q2 确定。

## 3. 注释

| 规则 | 说明 |
| --- | --- |
| 写“为什么”，不写“做什么” | `i++; // i 加 1` 是无用注释 |
| 实现规格时标注编号 | `// T07`、`// I2`、`// ADR-05` |
| 只引用仓库内有定义的编号 | 引用的编号及其含义要与定义处一致（前缀见[文档索引](README.md)的“编号约定”），也可以直接引用文档章节。仓库外文件的章节、开发批次名、只在任务内部使用的编号不写进注释；开发经过写进 status.md 和提交信息 |
| 每个文件开头说明职责 | 一两句话 |
| 公开的类和函数用 Doxygen 格式（`///`） | 写用途、参数、返回值、可能的失败 |
| 不明显的地方必须注释 | 边界条件、线程相关、为什么不用更简单的写法 |
| 改代码时同步改注释 | 过时的注释比没有注释更糟 |

示例：

```cpp
/// 尝试一次性锁定订单所需的全部资源（AMR、取货站、放货站）。
/// 要么全部拿到，要么一个都不拿（ADR-05），以此破坏死锁的“占有并等待”条件。
/// @param order_id  申请资源的订单
/// @param resources 需要锁定的资源列表
/// @return 全部锁定成功返回 true；任一资源被占用则返回 false，且不锁定任何资源
bool ResourceManager::try_acquire_all(
  const std::string & order_id,
  const std::vector<ResourceId> & resources)
{
  // 先检查再锁定：只要有一个资源被占用就直接返回。
  // 不能先锁一部分再回滚，否则中途失败会留下“半锁”状态。
  for (const auto & r : resources) {
    if (owner_of(r).has_value()) {
      return false;
    }
  }
  for (const auto & r : resources) {
    owners_[r] = order_id;
  }
  return true;
}
```

## 4. Python

- 遵循 PEP 8：缩进 4 个空格，函数和变量小写下划线，类名大驼峰。
- 注释和文档字符串用中文。文档字符串第一行以英文句点 `.` 结尾（pep257 的 D400、D415 不接受中文句号），其余用中文标点。
- 只用于仿真设备、工具和测试脚本，不写产品逻辑。
- `tools/` 在所有包之外，`colcon test` 的 flake8、pep257 检查不到。提交前在工作区根目录运行 `ament_flake8 tools` 和 `ament_pep257 tools`，要求没有问题。脚本的测试用标准库 `unittest`：`python3 -m unittest discover -s tools`。
- `wcs_sim_py` 的测试放在包内 `test/`，用 `unittest`，每个测试文件用 `ament_add_test` 注册为一个测试，结果用 `colcon test-result` 汇总。汇总按文件计数，用例数看 `python3 -B -m unittest discover -s test -v` 的输出（在包目录下运行）。

## 5. 测试

- 测试命名见 [07 验证体系](07_testing.md)第 2 节。
- 一个测试只验证一件事。
- 测试不依赖执行顺序，不依赖真实时间（内核测试用假时钟事件）。单个 ROS 节点的测试（07 第 1 节）只能用真实时间：等到条件成立为止并设上限，不用固定睡眠代替等待条件。
- 要收发 ROS 消息的测试只在本机通信（`ROS_LOCALHOST_ONLY=1`），每个包用一个单独的域编号，在 `CMakeLists.txt` 中设置：`wcs_sim` 用 77，`wcs_sim_py` 用 78，`wcs_server` 用 79，新增的包另选。`colcon test` 会并行运行各包的测试，同一个域中同名的服务会收到对方的请求。
- 测试不使用全局 Environment（不调用 `::testing::AddGlobalTestEnvironment`），多个测试共用的准备工作放在测试夹具或辅助函数中。原因：gtest 1.10 中，全局 Environment 的 `SetUp` 调用 `GTEST_SKIP()` 时，所有测试都不运行，进程仍返回 0，结果文件却把它们记为通过，C1 的核对分不出来。`check_transition_coverage.py` 在测试源码中见到这个名字就报输入错误（[08](08_build_and_run.md) 第 7.1 节）。

## 6. Git 提交

### 6.1 格式

```
类型(模块): 做了什么
```

| 类型 | 中文 | 什么时候用 |
| --- | --- | --- |
| `feat` | 新功能 | 加了新功能 |
| `fix` | 修复 | 修了 bug |
| `test` | 测试 | 加了或改了测试 |
| `docs` | 文档 | 改了文档 |
| `refactor` | 重构 | 调整结构，功能不变 |
| `build` | 构建 | 改了 CMakeLists、package.xml、依赖 |
| `ci` | 持续集成 | 改了 CI 工作流 |
| `chore` | 杂项 | 其他零碎改动 |

模块填包名的简写：`core`、`storage`、`server`、`agent`、`sim`、`bringup`、`interfaces`、`tools`。

### 6.2 常用动词

| 英文 | 中文 |
| --- | --- |
| add | 添加 |
| implement | 实现 |
| fix | 修复 |
| handle | 处理 |
| update | 更新 |
| remove | 删除 |
| rename | 重命名 |

### 6.3 例子

| 提交信息 | 中文意思 |
| --- | --- |
| `feat(core): add order state machine` | 新功能（内核）：添加订单状态机 |
| `test(core): add transition table tests` | 测试（内核）：添加状态转移表测试 |
| `fix(server): handle late nav result` | 修复（编排节点）：处理迟到的导航结果 |
| `docs: update state machine spec` | 文档：更新状态机规格 |

### 6.4 规则

- 小步提交，每次只做一件事；不要把几天的改动塞进一次提交。
- 代码、构建配置或运行资源有改动时，提交到 `main` 前确保相关构建和测试通过；只改文档文字时，核对改动内容，并在变更记录中如实写明验证范围。
- 每完成一个阶段打一个标签：M3 完成打 `v0.3`，M4 完成打 `v0.4`，依此类推。
- 禁止提交的文件见 `.gitignore`。
