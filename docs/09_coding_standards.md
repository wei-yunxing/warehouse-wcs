# 09 代码规范

总原则：**可读性优先于技巧**。每一行代码都应能被维护者直接读懂并说明其用途。

## 1. 语言约定

| 内容 | 语言 |
| --- | --- |
| 代码注释、文档 | 中文 |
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

- 每个类对应一对文件：`include/<包名>/xxx.hpp` 放声明，`src/xxx.cpp` 放实现。
- 头文件只放类型定义、函数声明和注释。函数实现一律写在 `.cpp` 中；例外只有结构体成员的默认值，以及不超过 3 行的简单读取函数。
- 头文件中禁止 `using namespace`。
- `#include` 顺序：对应的头文件 → C++ 标准库 → 第三方库与 ROS → 本项目其他头文件，各组之间空一行。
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
| 异常只用于不可恢复的编程错误；ROS 回调中捕获所有异常并记录日志，**禁止**让异常逃出回调。捕获异常后按 [03 架构](03_architecture.md)第 6 节的错误出口处理，捕获不等于继续运行 | 防止节点意外崩溃，同时不在出错的状态下继续运行 |
| 日志只在外壳中打（`RCLCPP_INFO` / `WARN` / `ERROR`）；内核不打日志，把原因写进事件记录 | 内核不依赖 ROS |
| 业务内核不使用锁。跨线程通信队列（事件队列、驱动命令队列）可以在内部封装同步，且不得共享可变业务状态 | 单一写入者（[ADR-02](adr.md#adr-02)） |
| 回调中禁止同步等待：ROS 与网络请求一律异步发起（例如不在回调里等待 future、不做阻塞式服务调用），结果作为后续事件进入内核 | 回调一旦阻塞，单线程执行器上的其他回调（包括定时器和其他设备的结果）都被卡住 |
| 不使用模板元编程、宏技巧、运算符重载、多重继承 | 可读性 |

### 2.4 ROS2 包的代码检查

`wcs_core` 包保留 `ament_lint_common` 中除 copyright 以外的全部检查：cppcheck、cpplint、uncrustify、lint_cmake、xmllint、flake8、pep257。lint 包和 gtest 在 `package.xml` 中只作为 `<test_depend>`。下面几处与默认行为不同，写在 `src/wcs_core/CMakeLists.txt` 的测试部分：

| 检查 | 处理 | 原因 |
| --- | --- | --- |
| copyright | 用 `set(ament_cmake_copyright_FOUND TRUE)` 关闭 | 仓库尚未选定许可证，没有可写入文件的版权声明。选定许可证后打开（[Q22](status.md)） |
| cpplint | 加入 `AMENT_LINT_AUTO_EXCLUDE`，再单独调用 `ament_cpplint(FILTERS "-legal/copyright")` | cpplint 自带的 `legal/copyright` 规则要求每个文件有版权声明，与上一行同一原因。只过滤这一条，其他规则照常检查。选定许可证、加上版权声明后，与 copyright 检查一起打开并去掉过滤项（[Q22](status.md)） |
| cppcheck | 加入 `AMENT_LINT_AUTO_EXCLUDE`，单独调用 `ament_cppcheck()`，紧接着用 `set_tests_properties(cppcheck PROPERTIES ENVIRONMENT "AMENT_CPPCHECK_ALLOW_SLOW_VERSIONS=1")` | Ubuntu 22.04 自带 cppcheck 2.7，`ament_cppcheck` 对 1.88 和 2.x 版本因性能问题默认跳过，测试结果显示为“跳过”（`ament_cppcheck/main.py` 的 `AMENT_CPPCHECK_ALLOW_SLOW_VERSIONS` 开关）。设置环境变量后照常运行。写在 CMake 里，使用者不需要自己设置环境变量，也不升级 cppcheck |
| flake8、pep257 | 保留 | 只检查 Python 文件。包里有 Python 文件后才生效；目前 `wcs_core` 没有 Python 文件，测试结果里不会出现这两项 |

cpplint 和 cppcheck 不用 `ament_lint_auto` 自动调用，是因为自动调用无法传入过滤项，也无法设置环境变量。

### 2.5 防御性编程

**输入校验**

- 所有来自外部的输入（服务请求、设备结果、配置文件、场景文件）在内核入口处校验：空字符串、未知站点、未知订单号、非法枚举值、数值范围（如超时和重试次数不能为负）。
- 校验失败时返回明确的拒绝原因，或记录为事件。**禁止**崩溃，**禁止**静默忽略。
- 设备返回无法识别的结果码时，按 `FAULT` 处理（[04 规格](04_spec.md)第 5 节）。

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
- 违反不变量属于程序错误：测试中立即失败；运行时记录错误并拒绝继续处理该订单，并报警（见 [03 架构](03_architecture.md)的错误出口），运行时策略见 [Q15](status.md)。

**外部资源**

- 文件、数据库、网络调用必须检查返回值或捕获异常，失败时有明确的处理方式。

**编译警告**

- 开启 `-Wall -Wextra -Wpedantic`。提交前不得有新增警告。
- M7 起，`wcs_core` 改为警告即报错（`-Werror`）。M1–M6 不这样做，是因为第三方头文件（ROS、gtest）中的警告无法修改，代码也还在快速变化。

**测试要求**

- 每个公开函数的测试至少覆盖三类输入：正常输入、边界值（空、0、最大值）、非法输入。

## 3. 注释

| 规则 | 说明 |
| --- | --- |
| 写“为什么”，不写“做什么” | `i++; // i 加 1` 是无用注释 |
| 实现规格时标注编号 | `// T07`、`// I2`、`// ADR-05` |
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
- 注释和文档字符串用中文。
- 只用于仿真设备、工具和测试脚本，不写产品逻辑。

## 5. 测试

- 测试命名见 [07 验证体系](07_testing.md)第 2 节。
- 一个测试只验证一件事。
- 测试不依赖执行顺序，不依赖真实时间（内核测试用假时钟事件）。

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
- 提交到 `main` 前确保能编译、测试通过。
- 每完成一个阶段打一个标签：M3 完成打 `v0.3`，M4 完成打 `v0.4`，依此类推。
- 禁止提交的文件见 `.gitignore`。
