# 05 接口与协议

三层接口：对上是 ROS2 服务和话题；对设备是 ROS2 Action（取货站、M2–M4 的导航）、VDA 5050 / MQTT（M5 起的 AMR）、Modbus TCP（M5 起的放货站）。

接口是建议稿，在对应阶段实现时定稿。**定稿后修改需要用户确认，并同步更新本文。**

## 1. ROS2 接口（`wcs_interfaces`）

### 1.1 名称一览

| 名称 | 类型 | 提供方 | 阶段 |
| --- | --- | --- | --- |
| `/wcs/submit_order` | `SubmitOrder.srv` | wcs_server | M2 |
| `/wcs/cancel_order` | `CancelOrder.srv` | wcs_server | M2 |
| `/wcs/get_order` | `GetOrder.srv` | wcs_server | M2 |
| `/wcs/resolve_order` | `ResolveOrder.srv` | wcs_server | M2 |
| `/wcs/release_amr` | `ReleaseAmr.srv` | wcs_server | M2 |
| `/wcs/order_events` | `OrderEvent.msg` | wcs_server | M2 |
| `/wcs/device_status` | `DeviceStatus.msg` | wcs_server | M2 |
| `/stations/<station_id>/operate` | `StationOperation.action` | station_sim | M2 |
| `/stations/<station_id>/query_operation` | `QueryOperation.srv` | station_sim | M2 |
| `/sim_world/transfer_cargo` | `TransferCargo.srv` | sim_world | M2 |
| `/sim_world/get_cargo` | `GetCargo.srv` | sim_world | M2 |
| `navigate_to_pose`（在各 AMR 的命名空间下） | `nav2_msgs/action/NavigateToPose` | Nav2 或 mock_nav_server | M2 / M3 |

### 1.2 为什么用这种通信方式

| 方式 | 用在哪 | 理由 |
| --- | --- | --- |
| Service | 提交、取消、查询、人工核验、解除车辆隔离、操作查询 | 一次性请求，需要立即知道结果 |
| Action | 工作站作业、导航 | 耗时长，需要进度反馈，需要能取消 |
| Topic | 订单事件、设备状态 | 持续的单向数据流，可能有多个订阅者 |

### 1.3 定义

下面定义中的中文注释是文档说明。实际的 `.msg` / `.srv` / `.action` 文件里能否保留中文注释，以 M2 第一次构建的结果为准：如果构建报编码相关错误，接口文件里的注释改用英文，说明留在本文。

**SubmitOrder.srv**

```
string client_request_id    # 客户端生成；重复提交且参数完全相同时返回同一个订单号（T02）；参数不同时拒绝（A5）
string source_station
string dest_station
string cargo_id
---
bool accepted
string order_id
string reason               # 拒绝原因，例如站点不存在、恢复中
```

重复提交（T02）时，`accepted` 为 `true`，`order_id` 返回原订单号，不创建新订单。

**CancelOrder.srv**

```
string order_id
---
bool accepted
string reason               # 拒绝原因或接受时的说明，例如“当前订单状态不允许取消”（T23）、“正在取消”（T29）
```

订单处于 CANCELING 时，重复取消按 T29 返回 accepted=true、reason=“正在取消”。该应答表示取消请求已受理且仍在进行，不表示订单已取消完成；不重复发送 CancelNav，不重新启动或延长取消超时。订单已经结束时仍按 04 第 3.3 节返回“订单已结束”。

**GetOrder.srv**

```
string order_id
---
bool found
string state
string active_op_id
string cargo_location       # SOURCE / AMR / DEST / UNKNOWN
string last_error           # 最近一次异常转移的原因（04 第 2 节），不表示当前仍有故障；从未发生时为空
```

`found` 为 false 时其余字段的取值待定（[status.md](status.md) Q39）。订单处于 NEEDS_RECONCILIATION 时 `active_op_id` 一定非空，它是 ResolveOrder 中 `active_op_id` 的来源。

**ResolveOrder.srv**

```
uint8 CARGO_AT_SOURCE=1
uint8 CARGO_ON_AMR=2
uint8 CARGO_AT_DEST=3

string order_id
string active_op_id         # 所针对的那次核验的操作号：订单处于 NEEDS_RECONCILIATION 时用 GetOrder 查到的 active_op_id，原样带回；与订单当前操作号不一致（包括为空）时拒绝（T26）
uint8 cargo_location        # 操作员陈述的货物位置，只能取上面三个值；其他值（包括默认值 0）视为未说明，拒绝（T26）
bool device_stopped         # 操作员确认相关设备已停止；为 false 时一律拒绝（T26）
bool abort                  # 仅对 CARGO_AT_SOURCE 有效：放弃订单（T20）；货物位置为其他值时带 abort，拒绝（T26）
string note                 # 操作员备注，写入事件记录；目标不存在而被拒绝时不写记录（与提交被受理规则拒绝时一致）
---
bool accepted
string new_state
string reason               # 拒绝原因，例如请求的操作号不是订单当前操作号、未确认设备已停止、未说明货物位置、货不在取货站却带 abort、陈述与记录矛盾（T26）
```

M2 外壳显式映射 ResolveOrder 的位置值：1 → SOURCE，2 → AMR，3 → DEST，0 及其他 uint8 值 → UNKNOWN；禁止直接按数值强转。外壳和命令行工具不得自动用最新查询结果填写或替换 `active_op_id`，必须由调用方原样带回它核实现场时依据的操作号（04 第 3.5 节）。

**ReleaseAmr.srv**

```
string amr_id
string quarantine_op_id     # 本次隔离记录的导航操作号，原样带回；与车辆当前记录的不一致（包括为空）时拒绝（04 第 3.4 节）
string note                 # 操作员备注，写入事件记录；目标不存在而被拒绝时不写记录（与提交被受理规则拒绝时一致）
---
bool accepted
string reason               # 拒绝原因，例如车辆不存在、车辆不在隔离中、隔离操作号不一致
```

只对 `QUARANTINED` 的车辆有效：操作员确认该车已停止、且这次隔离的旧导航目标不会再启动或恢复（核实标准见 04 第 3.4 节），且 `quarantine_op_id` 与本次隔离记录的一致后，车辆回到 `AVAILABLE`（V04，04 第 3.4 节）。其他状态一律拒绝。M2 中按车辆编号在同一次查询中取得当前是否隔离、本次隔离操作号及其在外壳中的受理状态的途径由 [status.md](status.md) Q16、Q39 决定，这是 M2 允许人工解除的前提；外壳和命令行工具不得自动填写或替换 `quarantine_op_id`。

调用流程（ResolveOrder、ReleaseAmr 共用，04 第 3.4、3.5 节）：调用 ResolveOrder 前，先用 GetOrder 确认 `found` 为 true 且 `state` 为 `NEEDS_RECONCILIATION`，取得 `active_op_id`，再核实相关设备已停止、货物位置，并决定是否 abort。调用 ReleaseAmr 前，先按车辆编号确认车辆仍在隔离中，取得完整的 `quarantine_op_id` 及其受理状态，再针对本次隔离核实车辆已停止、旧目标不会再启动或恢复（隔离操作还在等待受理应答时不得解除，04 第 3.4 节）。两种请求都原样带回所取的操作号。状态或操作号变化时，原确认作废，须重新查询并核实现场。应答丢失时重新查询，不得自动换号重发。协议无法验证现场陈述是否属实、是何时观察的，由操作员负责。

**OrderEvent.msg**

```
uint64 seq                  # 与数据库 events 表的 seq 一致
string order_id
string from_state
string to_state
string trigger_op_id        # 触发这次变化的操作号，没有则为空（I4）
string reason
builtin_interfaces/Time stamp
```

**DeviceStatus.msg**

```
uint8 READY=0
uint8 BUSY=1
uint8 ERROR=2
uint8 OFFLINE=3

string device_id            # AMR 和工作站的编号全局唯一，事件只带编号，不带设备类型
string protocol             # nav2 / vda5050 / ros2_action / modbus_tcp
uint8 state
string current_op_id
```

**StationOperation.action**

```
# 目标
uint8 LOAD=1
uint8 UNLOAD=2
string op_id                # 设备按它去重（设备契约第 1 条）
string order_id
uint8 op_type
string cargo_id
string amr_id               # 货物装到或卸自哪台车；Modbus 驱动不下发此字段
string run_id               # M2–M3：本次运行的运行编号（04 第 1.1、4.7 节），由外壳填入；工作站先核对它，再按 op_id 去重
---
# 结果
uint8 SUCCEEDED=0
uint8 REJECTED=1            # 未执行，例如设备忙、运行编号不符
uint8 FAILED=2              # 执行失败且无物理效果
uint8 FAULT=3               # 可能产生了部分物理效果
uint8 code                  # 工作站驱动原样转换为内核的结果码，不先判断取值；0–3 以外的取值按 04 第 3.1 节处理
string detail               # 设备说明，可为空；驱动原样传给内核（04 第 2 节“最近错误”）
---
# 反馈
float32 progress            # 0.0 ~ 1.0
```

结果契约（04 第 4.5 节）：`station_sim` 正常完成的业务应答，动作外层状态一律为 SUCCEEDED，由 `code` 表达成功、拒绝、失败或 FAULT；`REJECTED` 只在确定没有执行时返回，运行编号相同、内容一致的同一 `op_id` 重复请求返回原结果或继续原来的执行，不得启动第二次。驱动只在外层为 SUCCEEDED 且有结果体时读取 `code`、`detail`；外层为其他状态时，无论结果体内容如何都不是业务结果。动作层拒绝受理目标只用于测试时的故障注入。M2–M3 的 `station_sim` 先核对 `run_id`，再查操作表；同号异内容的答复、结果码的判定和拒绝状态见 04 第 4.7 节。

**QueryOperation.srv**

```
uint8 NOT_FOUND=0
uint8 RUNNING=1
uint8 SUCCEEDED=2
uint8 FAILED=3
uint8 FAULT=4

string op_id
---
uint8 status
string detail
```

答复遵守 [04 规格](04_spec.md)第 3.1 节的事件有效性规则。

M2–M3 的 `station_sim` 按自己的操作表回答：执行中（包括正在查明结果的期间）答 RUNNING；成功、失败、FAULT 分别答 SUCCEEDED、FAILED、FAULT；“已拒绝，未执行”答 FAILED，`detail` 写“已拒绝，未执行”及原因；表中没有这个 `op_id` 时答 NOT_FOUND，只说明这张表里没有，不代表别的进程没有做过。因运行编号被拒的目标不进操作表（04 第 4.7 节）。`detail` 同时写出本设备绑定的运行编号，还没有绑定时写“尚未收到”。

**TransferCargo.srv**（只给仿真设备用）

```
string op_id                # 按它去重：同一个 op_id 只移动一次
string run_id               # station_sim 从 StationOperation 目标原样带上（04 第 4.7 节）
string cargo_id
string from_location        # 站点 id 或 AMR id
string to_location
---
uint8 MOVED=1               # 本操作号移动了货物
uint8 NOT_MOVED=2           # 本操作号没有移动货物
uint8 REJECTED_RUN_ID=3     # 运行编号为空、格式不对或与记住的不同，本次请求没有移动
uint8 REJECTED_CONFLICT=4   # 操作号已用于不同内容，本次请求没有移动，原记录不变

uint8 result                # 取上面四个值之一；默认值 0 和其他取值不对应任何结论
string detail               # 货物不在来源位置时写出实际位置
```

`sim_world` 的处理见 04 第 4.7 节：先核对 `run_id`，再按 `op_id` 去重；“同内容”指 `cargo_id`、`from_location`、`to_location` 都相同。`MOVED`、`NOT_MOVED` 是对整个操作号的结论，同号请求再来多少次都不变；两种拒绝只说明这一次请求没有移动货物。运行编号通过、且是新操作号时，货物或位置不认识、来源与目标相同也答 `NOT_MOVED`；同号请求先按内容返回原结论或拒绝。`sim_world` 在一次回调内完成判断、移动、记录和写日志（刷新到磁盘）之后才应答；日志写入或刷新失败后不再应答。`station_sim` 收到默认值或其他非法值时，按“没有查明”处理。

**GetCargo.srv**（只读：给验证工具用，也供操作员在人工核验前、整体停机前查实货物位置）

```
string cargo_id
---
bool found
string location
```

查到的是查询时刻的位置，不能证明设备已停，也不能代替按操作号核对 `sim_world` 的移动记录（04 第 4.7 节）。

## 2. VDA 5050 子集（M5）

### 2.1 版本

锁定为官方仓库中的 **2.0.0** JSON schema。3.0.0 已于 2026 年 2 月 17 日被 VDMA 与 VDA 正式采纳，列为后续升级项；选 2.0.0 是因为开源工具和资料最成熟。

- 官方仓库：[VDA5050/VDA5050](https://github.com/VDA5050/VDA5050)

### 2.2 MQTT 主题

格式：`interfaceName/majorVersion/manufacturer/serialNumber/topic`

例子：`uagv/v2/wcs-sim/robot1/order`

### 2.3 实现范围

| 消息 | 方向 | 实现 | 不实现 |
| --- | --- | --- | --- |
| `order` | 调度 → 车 | orderId、orderUpdateId、nodes（nodeId、sequenceId、released、nodePosition）、edges（edgeId、sequenceId、released、startNodeId、endNodeId） | 节点和边上的动作、轨迹、corridor |
| `instantActions` | 调度 → 车 | cancelOrder、startPause、stopPause | 其余动作类型 |
| `state` | 车 → 调度 | orderId、orderUpdateId、lastNodeId、lastNodeSequenceId、nodeStates、edgeStates、driving、paused、actionStates、agvPosition、batteryState、errors，以及 schema 要求的必填字段 | 其余可选字段 |
| `connection` | 车 → 调度 | ONLINE、OFFLINE、CONNECTIONBROKEN（遗嘱消息） | — |
| `factsheet`、`visualization` | — | — | 全部 |

### 2.4 规则来源

- orderId 与 orderUpdateId 的接受、拒绝规则，以规范原文为准，不凭记忆实现。
- `docs/vda5050_trace.md`（M5 创建）逐条记录：规范章节 → 实现函数 → 验证测试。
- 车端发出的每条消息在测试中用官方 JSON schema 校验（C5）。

### 2.5 编排器侧的映射

| 内核命令 / 事件 | VDA 5050 |
| --- | --- |
| `SendNav` | 发布 `order`（M6 起只把已预约路段标为 released） |
| `CancelNav` / `CancelAllNav` | 发布 `instantActions: cancelOrder` |
| `NavFinished`（成功） | `state` 中 lastNodeId 等于目标节点，driving 为假，nodeStates 为空 |
| `DeviceOffline` | `connection` 为 CONNECTIONBROKEN 或 OFFLINE |
| 导航查询 | 读取最近一条 `state` |

## 3. Modbus TCP 寄存器表（M5，放货站 PLC）

### 3.1 寄存器

| 区域 | 地址 | 名称 | 含义 |
| --- | --- | --- | --- |
| 保持寄存器（WCS 写） | HR0 | `cmd_seq` | 命令序号，每个新操作加一，跳过 0 |
| 保持寄存器 | HR1 | `cmd_type` | 1 = LOAD，2 = UNLOAD |
| 保持寄存器 | HR2 | `cargo_code` | 货物编号（WCS 维护 cargo_id 到编号的映射） |
| 输入寄存器（PLC 写） | IR0 | `state` | 0 READY，1 BUSY，2 ERROR，3 MANUAL |
| 输入寄存器 | IR1 | `active_seq` | 正在执行的序号，0 表示无 |
| 输入寄存器 | IR2 | `last_done_seq` | 最近完成的序号（断电保持） |
| 输入寄存器 | IR3 | `last_result` | 1 SUCCEEDED，2 FAILED，3 FAULT（断电保持） |
| 输入寄存器 | IR4 | `heartbeat` | 每 100 ms 加一 |
| 输入寄存器 | IR5 | `error_code` | 故障码 |

### 3.2 握手规则

1. WCS 用功能码 16 一次写入 HR0–HR2，一个请求写完，PLC 不会看到半条命令。
2. PLC 只在 `cmd_seq ≠ last_done_seq`、`cmd_seq ≠ active_seq` 且 `state = READY` 时执行；等于 `last_done_seq` 说明是重发，忽略。
3. 查询：`seq = last_done_seq` → 按 `last_result`；`seq = active_seq` → RUNNING；否则 → NOT_FOUND。
4. `heartbeat` 超过 1 秒不变即判定 PLC 失效，即使 TCP 连接还在。
5. 操作号与（工作站，序号）的对应关系存在 WCS 数据库中（`operations.device_seq`）。同一操作号重发用同一序号，新操作号用新序号。

### 3.3 设计理由

- **为什么用序号而不用单个握手位**：一个位分不清“新命令”和“重启后重发的旧命令”，序号可以。
- **为什么 uint16 回绕是安全的**：只做相等比较，而且每个工作站同时只有一个未完成操作（[ADR-05](adr.md#adr-05)），新序号永远不等于上一个完成的序号。
- **为什么要心跳**：TCP 连着不代表 PLC 程序还在运行。
