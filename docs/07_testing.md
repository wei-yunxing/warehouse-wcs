# 07 验证体系

正确性靠确定性测试证明（L1–L4）。Gazebo 只证明“在接近真实的环境里也能跑”（L5），因为物理仿真每次结果不同，没法稳定复现某个故障时刻。

## 1. 测试分层

| 层 | 测什么 | 工具 | 确定性 | 何时跑 |
| --- | --- | --- | --- | --- |
| L1 单元测试 | 转移表每一行、资源管理、调度、判定表、路网算法、交通预约、死锁检测；内核测试每次 handle 后自动运行不变量检查器（故障注入后的那一次显式豁免） | gtest | 完全确定，毫秒级 | 每次提交（CI） |
| L2 场景回放 | 内核接收 YAML 描述的事件序列，比对输出的命令和最终状态；每一步后运行不变量检查器 | gtest + yaml-cpp | 完全确定 | 每次提交（CI） |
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

```yaml
# scenarios/load_rejected_then_succeeds.yaml
name: 装货被拒后重试成功
covers: [T01, T03, T05, T11, T10]
initial:
  amrs: [robot1]
  stations: [STATION_A, STATION_B]
steps:
  - event: OrderSubmitted
    args: {client_request_id: req-1, source: STATION_A, dest: STATION_B, cargo_id: CARGO-01}
    expect_reply: {accepted: true, order_id: ORD-000001}
    expect_state: {ORD-000001: TO_SOURCE}
    expect_commands:
      - {type: SendNav, op_id: ORD-000001-01-NAV_SOURCE}
  - event: NavFinished
    args: {op_id: ORD-000001-01-NAV_SOURCE, result: SUCCEEDED}
    expect_state: {ORD-000001: LOADING}
    expect_commands:
      - {type: SendStationOp, op_id: ORD-000001-02-LOAD}
  - event: StationFinished
    args: {op_id: ORD-000001-02-LOAD, code: REJECTED}
    expect_state: {ORD-000001: LOADING}
    expect_commands:
      - {type: StartTimer}
  # ……后续步骤省略
```

下面的例子覆盖事件有效性规则：同一个结果到达两次（E2），以及已经过期的定时器（E3）。

```yaml
# scenarios/duplicate_result_and_stale_timer.yaml
name: 重复的装货结果与过期的退避定时器
covers: [T01, T03, T05, T11, E2, E3]
initial:
  amrs: [robot1]
  stations: [STATION_A, STATION_B]
steps:
  - event: OrderSubmitted
    args: {client_request_id: req-1, source: STATION_A, dest: STATION_B, cargo_id: CARGO-01}
    expect_state: {ORD-000001: TO_SOURCE}
    expect_commands:
      - {type: SendNav, op_id: ORD-000001-01-NAV_SOURCE}
  - event: NavFinished
    args: {op_id: ORD-000001-01-NAV_SOURCE, result: SUCCEEDED}
    expect_state: {ORD-000001: LOADING}
    expect_commands:
      - {type: SendStationOp, op_id: ORD-000001-02-LOAD}
  - event: StationFinished
    args: {op_id: ORD-000001-02-LOAD, code: REJECTED}
    expect_state: {ORD-000001: LOADING}
    expect_commands:
      - {type: StartTimer, timer_id: backoff-ORD-000001, generation: 2}
  # E2：同一个结果第二次到达，操作已离开 ISSUED，不扣第二次尝试次数，不启动第二个定时器
  - event: StationFinished
    args: {op_id: ORD-000001-02-LOAD, code: REJECTED}
    expect_state: {ORD-000001: LOADING}
    expect_commands: []
    expect_logged: 重复
  - event: TimerFired
    args: {timer_id: backoff-ORD-000001, generation: 2}
    expect_state: {ORD-000001: LOADING}
    expect_commands:
      - {type: SendStationOp, op_id: ORD-000001-03-LOAD}  # 新的尝试用新的操作号
  # E3：同一个定时器事件再到一次，订单代次已经变化，不发出过期的命令
  - event: TimerFired
    args: {timer_id: backoff-ORD-000001, generation: 2}
    expect_state: {ORD-000001: LOADING}
    expect_commands: []
    expect_logged: 过期
```

`expect_logged` 表示该事件只被记录、不改变订单状态，取值为“重复”或“过期”。

格式是建议稿，M1 实现回放器时定稿。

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
