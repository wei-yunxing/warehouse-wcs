# 09 代码规范

总原则：**可读性优先于技巧**。这个项目的每一行代码都要能被作者在面试中讲清楚。

## 1. 语言约定

| 内容 | 语言 |
| --- | --- |
| 代码注释、文档 | 中文 |
| 变量名、函数名、类名、文件名 | 英文 |
| Git 提交信息 | 英文（格式见第 6 节），AI 起草时附中文翻译 |

所有文件统一 UTF-8 编码。

## 2. C++

### 2.1 基本

- 标准：C++17。
- 格式以 ROS2 代码风格为基础：缩进 2 个空格，每行不超过 100 个字符。
- 花括号：函数、类、结构体、枚举的定义另起一行；`if`、`for`、`while` 等的花括号不换行。
- 指针和引用：符号两边各一个空格，例如 `const std::string & name`。
- 头文件扩展名 `.hpp`，源文件 `.cpp`，头文件用 include guard（`WCS_CORE__RESOURCE_MANAGER_HPP_`）。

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

### 2.3 用法规则

| 规则 | 理由 |
| --- | --- |
| 不写裸 `new` / `delete`，用 `std::unique_ptr` / `std::shared_ptr` | 资源自动释放（RAII） |
| 枚举一律用 `enum class` | 不会和整数混用 |
| 事件和命令用 `std::variant`，用 `std::visit` 处理 | 漏处理某种事件时编译期就能发现 |
| 可能没有值的返回用 `std::optional` | 不用特殊值（如空字符串、-1）表示“没有” |
| 内核不用异常表达业务失败，用返回值表达 | 业务失败是正常情况，不是程序错误 |
| 异常只用于不可恢复的编程错误；ROS 回调中捕获所有异常并记录日志，**禁止**让异常逃出回调 | 防止节点意外崩溃 |
| 日志只在外壳中打（`RCLCPP_INFO` / `WARN` / `ERROR`）；内核不打日志，把原因写进事件记录 | 内核不依赖 ROS |
| 锁只允许出现在 `EventQueue` 中 | 单一写入者（[ADR-02](adr.md#adr-02)） |
| 不使用模板元编程、宏技巧、运算符重载、多重继承 | 可读性 |

### 2.4 ROS2 包的代码检查

`ros2 pkg create` 生成的包默认带 `ament_lint_auto`，会做版权声明等检查。建包时（M1）决定保留哪些检查，并记录在本节。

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
| `test(core): add tests for T01-T23` | 测试（内核）：为 T01–T23 添加测试 |
| `fix(server): handle late nav result` | 修复（编排节点）：处理迟到的导航结果 |
| `docs: update state machine spec` | 文档：更新状态机规格 |

### 6.4 规则

- 小步提交，每次只做一件事；不要把几天的改动塞进一次提交。
- 提交到 `main` 前确保能编译、测试通过。
- 每完成一个阶段打一个标签：M3 完成打 `v0.3`，M4 完成打 `v0.4`，依此类推。
- 禁止提交的文件见 `.gitignore`。

## 7. AI 协作

使用 AI 编程助手时，它生成的代码同样必须遵守本规范，并且作者必须能逐行解释后才能合入。
