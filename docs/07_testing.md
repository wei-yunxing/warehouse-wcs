# 07 验证体系

正确性靠确定性测试证明（L1–L4）。Gazebo 只证明“在接近真实的环境里也能跑”（L5），因为物理仿真每次结果不同，没法稳定复现某个故障时刻。

## 1. 测试分层

| 层 | 测什么 | 工具 | 确定性 | 何时跑 |
| --- | --- | --- | --- | --- |
| L1 单元测试 | 转移表每一行、资源管理、调度、判定表、路网算法、交通预约、死锁检测；内核测试每次 handle 后自动运行不变量检查器（故障注入后的那一次显式豁免） | gtest | 完全确定，毫秒级 | 每次提交（CI） |
| L2 场景回放 | 内核接收 YAML 描述的事件序列，每一步比对应答、命令和订单状态，结束时比对最终状态；每一步后运行不变量检查器 | gtest + yaml-cpp | 完全确定 | 每次提交（CI） |
| L3 集成测试 | 真实 ROS2 节点 + mock 导航 + 仿真工作站 + sim_world；端到端订单与故障注入 | bash + wcsctl + check_invariants.py | 基本确定，秒级 | CI（M7 起） |
| L4 崩溃注入矩阵 | 每个命名崩溃点 × 10 次，重启后校验 I1–I7、I9 | crash_matrix.sh | 确定 | 本地；M4 起每个阶段结束时跑 |
| L5 系统测试 | Gazebo 中的真实导航、多车会车、演示 | 演示脚本 + 录像 + run_metrics.py | 不确定，用重复次数统计 | 阶段结束 |

## 2. 测试命名

转移表相关的测试名**必须**包含 T 编号，`check_transition_coverage.py` 靠它比对转移表与测试：

```cpp
TEST(OrderTransition, T07_ToSourceNavFailedRetriesExhausted_Fails)
TEST(OrderTransition, T23_CancelAfterLoadIssued_Rejected)
TEST(Invariant, I2_StationHasAtMostOneActiveOrder)
```

格式：`<被测对象>, <编号>_<场景>_<期望结果>`。

V（车辆状态）、E（事件有效性）、A（受理规则）、I（不变量）编号的测试，测试名同样包含对应编号，例如：

```cpp
TEST(Vehicle, V03_CancelTimeout_Quarantined)
TEST(EventValidity, E2_DuplicateResult_Ignored)
TEST(Admission, A4_SameCargoActiveOrder_Rejected)
```

## 3. 场景文件格式（L2）

场景文件放在仓库根目录的 `scenarios/`，文件名只用小写字母和下划线，扩展名 `.yaml`。测试目标 `test_scenario_replay` 按清单（`src/wcs_core/test/test_scenarios.cpp` 中的 `SCENARIO_NAMES`）回放场景，清单与目录内容必须完全一致，新增场景时同时登记。目录位置由 CMake 传给测试。

每个场景的测试名是 `Scenarios/ScenarioReplay.Replay/<文件名>`，不带规格编号（第 2 节的命名规则不适用）；场景走到哪些编号写在 `covers` 中。场景不按测试名计入 C1，`covers` 是否计入在实现 `tools/check_transition_coverage.py` 时确定。

### 3.1 结构

| 位置 | 键 | 说明 |
| --- | --- | --- |
| 顶层（全部必填） | `name` | 场景的中文名称，不能为空 |
| | `covers` | 本场景走到的编号，不能为空、不能重复，只能取 [04 规格](04_spec.md)第 9 节 M1 列中的 T、V、E、A、I 编号 |
| | `initial`、`steps`、`expect_final` | `steps` 不能为空 |
| `initial` | `amrs`（必填） | 列表，每项 `{id, online, ready}`；`online`、`ready` 可省略，默认 `true`；`online: false` 时必须写 `ready: false`（设备离线时就绪标志如何处理见 [status.md](status.md) Q24） |
| | `stations`（必填） | 列表，每项 `{id, role, online, ready}`；`role` 必填，取 `LOAD`、`UNLOAD`、`BOTH`（A1 用） |
| | `params`（可选） | 内核参数 `nav_max_attempts`、`nav_backoff_sec`、`station_max_attempts`、`station_backoff_sec`、`cancel_timeout_sec`，没写的用默认值 |
| 步骤 | `event`、`args`（必填） | 事件类型名与字段，见 [03 架构](03_architecture.md)第 4.2 节（M1 不含 `QueryAnswered`、`RecoveryStarted`、`RecoveryFinished`，共十种）；键名与结构体字段同名，除 `note`、`reason` 外全部必填 |
| | `expect_state`（必填） | 订单号 → 状态，列出处理后的**全部**订单；没有订单写 `{}` |
| | `expect_commands`（必填） | 本步发出的命令，按顺序列出；没有命令写 `[]` |
| | `expect_reply` | 提交、取消、核验、解除车辆隔离必填，其他事件不能写：`accepted`、`reason`（应答原因的枚举名，无原因写 `NONE`）、`order_id`（不写表示应答中也没有） |
| | `expect_logged`（可选） | 见 3.2 |
| | `expect_vehicles`、`expect_held`（可选） | 车辆编号 → 车辆状态；资源编号 → 持有它的订单号。写了就要列全，没写不比较 |
| `expect_final`（全部必填） | `orders` | 订单号 → `{state, cargo_location}`，全部订单 |
| | `vehicles`、`held` | 全部车辆状态、全部持有关系 |

命令的字段全部必填：

| `type` | 字段 |
| --- | --- |
| `SendNav` | `op_id`、`amr_id`、`target` |
| `CancelNav` | `op_id` |
| `SendStationOp` | `op_id`、`station_id`、`amr_id`、`op_type`（`LOAD` / `UNLOAD`）、`cargo_id` |
| `StartTimer` | `timer_id`、`duration_sec`、`generation` |
| `CancelTimer` | `timer_id` |
| `RaiseAlarm` | `order_id`（与订单无关写 `""`）、`cause`（规格编号，如 `E4`） |

读取比 YAML 本身严格：不允许未知的键和重复的键；布尔值只接受不带引号的 `true`、`false`；整数只接受不带引号的十进制非负数；空值一律拒绝，空字符串写 `""`；一个文件只能有一个文档。格式错误的信息写明文件名、第几步、字段和行号。

### 3.2 执行与比对

执行顺序：

1. 登记车辆和工作站；有 `params` 时设置内核参数。任一步失败即场景失败。
2. 按文件顺序（先车辆后工作站）让设备上线、就绪。这些是真实的设备事件，不应产生命令和应答。
3. 逐步处理事件。每个事件（包括初始化事件）都经检查入口运行不变量检查器。某一步检查器报错或比对有差异，就停在这一步。
4. 比对 `expect_final`，核对 `covers`：T、E 编号要在某条事件记录原因的开头出现（`<编号>：`），A 编号要在某次应答原因的枚举名开头出现（`<编号>_`）；V、I 编号只校验格式和范围。声明了没走到算失败，走到了没声明不算。

比对规则：命令的条数、顺序、类型和字段必须完全一致；`RaiseAlarm` 例外，`order_id` 相等，且实际原因以 `<事件类型名>：<cause>：` 开头。

`expect_logged` 表示这个事件**只被记录**：恰好一条本事件的记录，订单状态前后相同，变更集中没有任何状态变更（命令由 `expect_commands` 比对）。

| 取值 | 记录原因的开头 | 可用于 |
| --- | --- | --- |
| `重复` | `E2：重复` | `NavFinished`、`StationFinished` |
| `过期` | `E1：过期` 或 `E3：过期` | `NavFinished`、`StationFinished`、`TimerFired` |
| `已放弃` | `E4：` | `NavFinished`、`StationFinished` |
| `已结束` | `E5：` | `NavFinished`、`StationFinished` |

没写 `expect_logged` 时，这一步不能是上表任何一种“只记录”；第一条记录属于重复、过期或已放弃时必须是“只记录”（这三种不改变任何状态）。

### 3.3 示例

下面是 [duplicate_result_and_stale_timer.yaml](../scenarios/duplicate_result_and_stale_timer.yaml) 的开头和其中两步；完整的主线见 [load_rejected_then_succeeds.yaml](../scenarios/load_rejected_then_succeeds.yaml)。

```yaml
name: 重复的装货结果与过期的退避定时器
covers: [T01, T03, T05, T11, E1, E2, E3]
initial:
  amrs:
    - {id: robot1}
  stations:
    - {id: STATION_A, role: LOAD}
    - {id: STATION_B, role: UNLOAD}
steps:
  - event: OrderSubmitted
    args: {client_request_id: req-1, source_station: STATION_A, dest_station: STATION_B,
           cargo_id: CARGO-01}
    expect_reply: {accepted: true, reason: NONE, order_id: ORD-000001}
    expect_state: {ORD-000001: TO_SOURCE}
    expect_commands:
      - {type: SendNav, op_id: ORD-000001-01-NAV_SOURCE, amr_id: robot1, target: STATION_A}
  # ……导航成功、装货被拒（启动代次 2 的退避定时器）两步省略
  # E2：同一个结果第二次到达，该操作已有终结结果，不扣第二次尝试次数，不启动第二个定时器
  - event: StationFinished
    args: {op_id: ORD-000001-02-LOAD, code: REJECTED}
    expect_state: {ORD-000001: LOADING}
    expect_commands: []
    expect_logged: 重复
  # ……退避定时器到期、重发装货一步省略
  # E3：同一个定时器事件再到一次，订单代次已经变为 3，不发出过期的命令
  - event: TimerFired
    args: {timer_id: backoff-ORD-000001, generation: 2}
    expect_state: {ORD-000001: LOADING}
    expect_commands: []
    expect_logged: 过期
  # ……后续步骤和 expect_final 省略
```

## 4. 崩溃点（L4）

外壳中埋入命名崩溃点。环境变量 `WCS_CRASH_AT=<点名>:<第几次命中>` 命中时调用 `std::abort()`。

| 崩溃点 | 位置 | 要验证的情况 |
| --- | --- | --- |
| `before_commit` | 内核处理完、事务提交前 | 变更丢失，设备什么都没收到 |
| `after_commit_before_send` | 事务提交后、命令发出前 | 数据库说 ISSUED，设备没收到（应得 NOT_FOUND 并重发） |
| `after_send_before_result` | 命令发出后、收到结果前 | 设备可能已经做完（应查询后按结果推进） |
| `after_result_before_commit` | 收到结果后、结果落库前 | 设备做完了但数据库不知道（应查询得到 SUCCEEDED） |
| `during_recovery` | 恢复流程中途 | 恢复本身必须幂等 |

每个崩溃点覆盖装货和卸货两种操作，各跑 10 次。

## 5. 声明 → 证据 → 复现

README 和对外文档中的每一条能力声明、每一个数字，都必须对应下表的一行。没有对应行的不写。“实测后填”的数字只能来自实际运行。

| 编号 | 声明 | 证据 | 复现 |
| --- | --- | --- | --- |
| C1 | [04 规格](04_spec.md)第 9 节 M1 列中的每一项都有测试 | 测试名中的编号集合覆盖 M1 列的全部 T、V、E、A、I 编号 | `colcon test` + `tools/check_transition_coverage.py` |
| C2 | `wcs_core` 行覆盖率（实测后填） | lcov 报告 | 开启覆盖率编译后运行 lcov |
| C3 | 崩溃后不重复装卸 | 崩溃矩阵中 I6、I7 的违反次数（实测后填，目标 0） | `tools/crash_matrix.sh` |
| C4 | 结果丢失、设备卡死、设备重启都能正确处理 | F4、F5、F9 的场景与集成测试 | L2 + L3 |
| C5 | VDA 5050 消息符合官方 schema | 车端发出的全部消息通过 jsonschema 校验 | pytest |
| C6 | Modbus 握手幂等 | 重复写同一序号，PLC 日志中执行次数为 1 | pytest |
| C7 | 多车运行无冲突 | I8 违反次数；safety_monitor 记录的最小车间距（实测后填） | L2 + L5 |
| C8 | 吞吐、等待时间、死锁解除率 | run_metrics.py 从 events 表计算 | `tools/run_metrics.py` |
| C9 | 任何人拉下代码都能构建并通过测试 | CI 徽章与日志 | GitHub Actions |

## 6. 量化实验（M6–M7）

用轻量后端（不开 Gazebo）运行，固定随机种子；报告中给出不同种子之间的波动。结论如果是“差别不大”，照实写。

| 编号 | 自变量 | 观察指标 | 设置 |
| --- | --- | --- | --- |
| X1 规模 | 车数 2 / 4 / 6 / 8 | 吞吐（单/小时）、平均与 P95 等待时间、死锁次数 | 每组 50 单 × 3 个种子 |
| X2 调度策略 | 严格先进先出、有界跳过先进先出 | 平均与最大等待时间 | 同上 |
| X3 死锁解除 | 开、关 | 完成率、卡死次数 | 同上 |
| X4 恢复 | 崩溃点 | 恢复耗时 P50 / P95、重复执行次数 | 每个点 10 次 |

## 7. 测试结果

尚无。每完成一个阶段，在这里记录：日期、提交号、环境、运行的命令、结果、发现并修复的问题。

| 日期 | 提交 | 范围 | 结果 |
| --- | --- | --- | --- |
| — | — | — | — |
