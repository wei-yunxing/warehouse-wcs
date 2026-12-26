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
| `/wcs/get_amr` | `GetAmr.srv` | wcs_server | M2 |
| `/wcs/order_events` | `OrderEvent.msg` | wcs_server | M2 |
| `/wcs/device_status` | `DeviceStatus.msg` | wcs_server | M2 |
| `/wcs/system_status` | `SystemStatus.msg` | wcs_server | M2 |
| `/stations/<station_id>/operate` | `StationOperation.action` | station_sim | M2 |
| `/stations/<station_id>/query_operation` | `QueryOperation.srv` | station_sim | M2 |
| `/sim_world/transfer_cargo` | `TransferCargo.srv` | sim_world | M2 |
| `/sim_world/get_cargo` | `GetCargo.srv` | sim_world | M2 |
| `navigate_to_pose`（在各 AMR 的命名空间下） | `nav2_msgs/action/NavigateToPose` | Nav2 或 mock_nav_server | M2 / M3 |

### 1.2 为什么用这种通信方式

| 方式 | 用在哪 | 理由 |
| --- | --- | --- |
| Service | 提交、取消、查询订单、人工核验、解除车辆隔离、按车辆查询隔离信息、操作查询 | 一次性请求，需要立即知道结果 |
| Action | 工作站作业、导航 | 耗时长，需要进度反馈，需要能取消 |
| Topic | 订单事件、设备状态、系统状态 | 持续的单向数据流，可能有多个订阅者 |

### 1.3 定义

下面定义中的中文注释是文档说明。`.msg` / `.srv` / `.action` 文件保留同样的中文注释（UTF-8）：在 Ubuntu 22.04、ROS2 Humble 上构建和 `ros2 interface show` 显示都正常。定义以本节为准，修改时接口文件与本文同步。

本节的应答类别、字段不可用、事件流和设备状态规则适用于 M2–M3。M4 起数据库时间字段的写入时点、`OrderEvent.seq` 与 events 表的对应见 [status.md](status.md) Q2。

**修改类服务的共同应答字段**

`SubmitOrder`、`CancelOrder`、`ResolveOrder`、`ReleaseAmr` 的应答都以下面这几个常量和字段开头（每个 `.srv` 文件各写一份），各服务特有的字段写在后面：

```
uint8 OUTCOME_PROCESSED=1       # 本次处理正常完成
uint8 OUTCOME_NOT_PROCESSED=2   # 本次请求未处理
uint8 OUTCOME_UNCERTAIN=3       # 处理期间停止受理或关闭，结果不确定
uint8 outcome                   # 默认值 0 和其他取值不对应任何结论
bool accepted
string reason_code              # 供程序判断的原因代码，取值见下面的代码表
string reason                   # 给人看的说明
```

`outcome` 与 [04 规格](04_spec.md)两张应答表的行对应，判定条件以 04 为准：

| `outcome` | 对应 04 的行 | `accepted` | `reason_code` |
| --- | --- | --- | --- |
| 1 | 第 4.6 节“正常”；第 4.7 节应答表第 3 行（这一批命令都执行完，或没有命令） | 内核给出的值 | 代码表中的业务代码 |
| 2 | 第 4.6 节“本次未处理”；第 4.7 节应答表第 1 行 | false | 停止受理为 `SYSTEM_STOPPED`，正常关闭为 `SHUTTING_DOWN` |
| 3 | 第 4.6 节“处理期间停止、结果不确定”；第 4.7 节应答表第 2 行 | false | 停止受理为 `STOPPED_DURING_PROCESSING`，正常关闭为 `SHUTDOWN_DURING_PROCESSING` |

- 停止受理和正常关闭都适用时，按 04 第 4.7 节“与停止受理的关系”取停止受理的行和代码。已经正常应答的前一个请求不追改。
- `reason`：类别 1 取内核原因的说明文字；类别 2、3 取 04 第 4.6、4.7 节规定的原文，类别 3 的末尾写明“本次的设备命令没有发出”或“设备命令可能已发出，须核实”。
- 类别 2、3 时，各服务特有的业务字段（`order_id`、`new_state`）一律为空，内核原来的应答只写日志（停止受理时还写进报警）。
- 各服务的正常业务应答（例如 T02 返回原订单号、T29 的“正在取消”、核验的 `new_state`）都以 `outcome` 为 1 为前提（04 第 4.6 节）。
- 调用方先看 `outcome`，再看 `accepted`。`outcome` 为 0 或未定义的值、没有收到应答，都按结果不确定处理。不认识的 `reason_code` 显示原码和 `reason`，不解析文字决定动作。任何情况下都不得依据类别 2、3 或没有应答自动重试、换号重发，或当作设备已停止的确认。

代码表（对外的值以本表为准）：

| `reason_code` | 含义 | 可能出现在 |
| --- | --- | --- |
| `NONE` | 接受，没有附加说明 | 四个服务 |
| `A3_EMPTY_FIELD` | 请求号或货物号为空 | SubmitOrder |
| `A5_REQUEST_ID_CONFLICT` | 请求号已用于内容不同的订单 | SubmitOrder |
| `A1_SOURCE_NOT_CONFIGURED` | 取货站不是已配置的站点 | SubmitOrder |
| `A1_SOURCE_CANNOT_LOAD` | 取货站不能装货 | SubmitOrder |
| `A1_DEST_NOT_CONFIGURED` | 放货站不是已配置的站点 | SubmitOrder |
| `A1_DEST_CANNOT_UNLOAD` | 放货站不能卸货 | SubmitOrder |
| `A2_SAME_STATION` | 取货站和放货站相同 | SubmitOrder |
| `A4_CARGO_HAS_ACTIVE_ORDER` | 货物已有活动订单 | SubmitOrder |
| `ORDER_SEQ_EXHAUSTED` | 订单序号已超过订单号能表示的范围 | SubmitOrder |
| `ORDER_NOT_FOUND` | 订单号为空或不存在 | CancelOrder、ResolveOrder |
| `ORDER_ALREADY_ENDED` | 订单已结束 | CancelOrder、ResolveOrder |
| `T23_CANCEL_NOT_ALLOWED_IN_STATE` | 当前订单状态不允许取消 | CancelOrder |
| `T29_CANCEL_IN_PROGRESS` | 接受：正在取消 | CancelOrder |
| `NOT_AWAITING_RECONCILIATION` | 订单不在人工核验状态 | ResolveOrder |
| `INVALID_CARGO_LOCATION` | 货物位置不是合法取值（外壳已把非法输入映射为 UNKNOWN，正常不会出现） | ResolveOrder |
| `T26_ACTIVE_OP_MISMATCH` | 请求的操作号不是订单当前操作号 | ResolveOrder |
| `T26_DEVICE_NOT_STOPPED` | 未确认设备已停止 | ResolveOrder |
| `T26_CARGO_LOCATION_UNSPECIFIED` | 未说明货物位置 | ResolveOrder |
| `T26_ABORT_NOT_AT_SOURCE` | 货不在取货站却带 abort | ResolveOrder |
| `T26_CARGO_CONFLICTS_WITH_RECORD` | 陈述与记录矛盾 | ResolveOrder |
| `AMR_NOT_FOUND` | 车辆编号为空或未登记 | ReleaseAmr |
| `AMR_NOT_QUARANTINED` | 车辆不在隔离中 | ReleaseAmr |
| `QUARANTINE_OP_MISMATCH` | 请求的隔离操作号不是车辆本次隔离的操作号 | ReleaseAmr |
| `SYSTEM_STOPPED` | 类别 2：系统已停止受理 | 四个服务 |
| `SHUTTING_DOWN` | 类别 2：系统正在关闭 | 四个服务 |
| `STOPPED_DURING_PROCESSING` | 类别 3：处理期间停止受理 | 四个服务 |
| `SHUTDOWN_DURING_PROCESSING` | 类别 3：处理期间系统关闭 | 四个服务 |

- 外壳用一个显式的映射函数从内核原因生成业务代码，不从枚举序号或说明文字推导。内核改名时对外的字符串不变；废弃的值不复用。
- 内核的程序自身错误原因不出现在对外代码中：它只与程序错误同时出现，按 04 第 4.6 节进入停止受理，应答为类别 3。

**字段不可用的表示**

`GetOrder`、`GetAmr` 的应答和 `DeviceStatus` 都带 `string[] unavailable_fields`：

- 按消息定义中的字段顺序列出读不到、已损坏或关联矛盾的字段名，不重复；`found` 本身无法判断时列入 `found`。
- 列入的字段，值一律忽略：字符串为空，布尔值为 false，`uint8` 字段为 0。合法的空值（例如没有持有者、记录完好的订单没有当前操作号）不列入。不填造操作号。各消息中“原样返回”“为空”的规则只适用于记录完好时，本节列出的情形优先。
- 各接口列入的判据写在各自的定义之后。
- 发现这些损坏或矛盾时，按 04 第 4.6 节进入停止受理（第 5 个条件），已停止的保留首个原因。首次触发时，把能取得的原始损坏值写进停止受理报警和日志；已停止后新发现的损坏只追加日志，不追改或重发报警。本次应答仍返回能核实的字段。
- 调用方在 `found` 为 true、字段又没有列入 `unavailable_fields` 时，收到空的或不认识的状态、位置字符串，也按该字段不可用处理；收到 `run_id` 格式不符合 04 第 1.1 节的 `SystemStatus` 或 `OrderEvent`、`seq` 为 0 的 `OrderEvent`，按整条消息不可用处理。不可用的值不得用于核验、解除隔离，也不得据此推断系统正常。

查询服务（`GetOrder`、`GetAmr`）的读取时点：服务回调按 [03 架构](03_architecture.md)第 7 节先处理已排队的事实，再在同一回调内读取。M2–M3 中，按 04 第 4.7 节检查到关闭请求时，不再取下一条事实；回调仍能被处理、通信仍然可用时，查询在同一回调内直接读取内核和外壳当时已有的记录，照常应答。停止受理期间照常按冻结的内核状态回答（04 第 4.6 节）；是否已停止查 `SystemStatus`。

**SubmitOrder.srv**

```
string client_request_id    # 客户端生成；重复提交且参数完全相同时返回同一个订单号（T02）；参数不同时拒绝（A5）
string source_station
string dest_station
string cargo_id
---
# 共同应答字段（见上）
string order_id
```

重复提交（T02）时，`outcome` 为 1、`accepted` 为 true，`order_id` 返回原订单号，不创建新订单。

**CancelOrder.srv**

```
string order_id
---
# 共同应答字段（见上）
```

订单处于 CANCELING 时，重复取消按 T29 返回 `accepted` 为 true、`reason_code` 为 `T29_CANCEL_IN_PROGRESS`。该应答表示取消请求已受理且仍在进行，不表示订单已取消完成；不重复发送 CancelNav，不重新启动或延长取消超时。订单已经结束时仍按 04 第 3.3 节返回“订单已结束”。

**GetOrder.srv**

```
string order_id
---
bool found
string state                # 内核订单状态的枚举名：QUEUED / TO_SOURCE / LOADING / TO_DEST / UNLOADING / CANCELING / NEEDS_RECONCILIATION / COMPLETED / FAILED / CANCELED
string amr_id               # 这张订单当前持有的车辆，没有为空
string active_op_id
string cargo_location       # SOURCE / AMR / DEST / UNKNOWN
string last_error           # 最近一次异常转移的原因（04 第 2 节），不表示当前仍有故障；从未发生时为空
string[] unavailable_fields # 见“字段不可用的表示”
```

- `found` 为 false（订单号为空或不存在）时，其余字段全部为空，`unavailable_fields` 为空。
- `amr_id` 取资源表中这张订单当前持有的车辆：`QUEUED`、终态，或车辆已因这张订单隔离而没有持有时为空；等待重试期间仍持有车辆的照常返回。不取订单记录中的车辆号：T17、T24 之后那里保留的是历史值。
- 记录完好时，`active_op_id` 原样返回订单记录中的当前操作号，没有就为空：从未分配就取消时为空，等待重试时可能是上次失败的操作号，终态时可能保留历史操作号。只在 NEEDS_RECONCILIATION 且记录完好时保证非空，是 ResolveOrder 中 `active_op_id` 的唯一来源；其他状态下只供参考，不能据此判断设备是否还在执行。
- 列入 `unavailable_fields` 的判据：`state`、`cargo_location` 不是合法枚举值时分别列入；核验中缺少当前操作号，或非空的当前操作号在操作表中不存在、不属于本订单时，列入 `active_op_id`；资源表中这张订单持有未登记的车辆或多台车时，列入 `amr_id`；这项检查核对完整的车辆持有表和车辆登记表，不能只看只返回一个车辆号的 `held_by`。
- M2–M3 的 `GetOrder` 不提供等待原因、尝试次数、预计重试时间、队列位置和阻塞资源；仅阻塞原因变化时不另发订单事件，也不新增去重。已知局限：等待受理应答和已受理、等待结果的两张订单，对外显示相同（同一状态、同一操作号、`BUSY`），不能凭 `GetOrder`、`OrderEvent`、`DeviceStatus` 区分。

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
# 共同应答字段（见上）
string new_state
```

M2 外壳显式映射 ResolveOrder 的位置值：1 → SOURCE，2 → AMR，3 → DEST，0 及其他 uint8 值 → UNKNOWN；禁止直接按数值强转。外壳和命令行工具不得自动用最新查询结果填写或替换 `active_op_id`，必须由调用方原样带回它核实现场时依据的操作号（04 第 3.5 节）。

`new_state`：`outcome` 为 1 时，在本次处理（包括收尾的调度轮询）完成之后、处理下一个事件之前，由外壳读取订单的状态，不从应答或拒绝前的副本推断。接受时是转移后的状态；拒绝时是订单的实际状态（核验中被拒为 NEEDS_RECONCILIATION，已结束为实际终态）；订单号为空或不存在时为空。`outcome` 为 2、3 时为空。

**ReleaseAmr.srv**

```
string amr_id
string quarantine_op_id     # 本次隔离记录的导航操作号，原样带回；与车辆当前记录的不一致（包括为空）时拒绝（04 第 3.4 节）
string note                 # 操作员备注，写入事件记录；目标不存在而被拒绝时不写记录（与提交被受理规则拒绝时一致）
---
# 共同应答字段（见上）
```

只对 `QUARANTINED` 的车辆有效：操作员确认该车已停止、且这次隔离的旧导航目标不会再启动或恢复（核实标准见 04 第 3.4 节），且 `quarantine_op_id` 与本次隔离记录的一致后，车辆回到 `AVAILABLE`（V04，04 第 3.4 节）。其他状态一律拒绝。M2 中按车辆编号在同一次查询中取得当前是否隔离、本次隔离操作号及其在外壳中的受理状态，用 `GetAmr`，这是 M2 允许人工解除的前提；外壳和命令行工具不得自动填写或替换 `quarantine_op_id`。

**GetAmr.srv**

```
string amr_id
---
uint8 SEND_STATE_UNSPECIFIED=0      # 未赋值；找到车辆、不在隔离中且不在 unavailable_fields 中时，表示“不适用”
uint8 SEND_STATE_NOT_SENT=1         # 确认未发出
uint8 SEND_STATE_WAITING_ACCEPT=2   # 已调用发送，等待受理应答（含发送调用报错、又不能证明没有发出）
uint8 SEND_STATE_ACCEPTED=3         # 已受理
uint8 SEND_STATE_REJECTED=4         # 已拒绝受理
uint8 SEND_STATE_ENDED=5            # 已收到动作的终结回调（含结果码非法的）

bool found
string state                        # AVAILABLE / ASSIGNED / QUARANTINED
bool online                         # 内核中这台车的标志
bool ready
string order_id                     # 持有这台车的活动订单，没有为空；隔离的车没有持有者
string quarantine_op_id             # 仅 QUARANTINED 时非空
uint8 quarantine_op_send_state      # 隔离操作在外壳中的受理状态
string[] unavailable_fields         # 见“字段不可用的表示”
```

- 一次查询同时取得车辆状态、隔离操作号和它的受理状态，满足 04 第 3.4 节“在同一次查询中取得”的要求。
- `found` 为 false（车辆编号为空或未登记）时，其余字段为空、false 或 0。
- 字段来源：`state`、`online`、`ready`、`order_id`（`owner_of_amr`）、`quarantine_op_id` 取内核；只有 `quarantine_op_send_state` 取外壳的操作记录。停止受理期间内核字段都是冻结值，受理状态仍按收到的事实更新；停止后外壳轮询到的在线变化只写日志和外壳的设备状态记录，不改写对外的 `online`、`ready`（04 第 4.6 节：停止后外壳收到的事实与冻结的内核状态分开显示）。
- 受理状态的取法：按车辆记录中完整的隔离操作号，查本次运行外壳中这个原导航目标的记录，核对操作号、设备和订单一致；不取取消回包，也不取这台车最近一次的发送。1–5 与 04 第 4.5 节的发送阶段对应：1 为调用发送前确认没有发出（包括被停止受理或关闭拦截）；2 为已调用发送、还没收到受理或拒绝，包括发送调用报错又不能证明没有发出（04 第 4.5 节目标请求表第 4 行，不是记录损坏）；3 为已受理、还没收到终结回调；4 为收到明确的拒绝受理；5 为已收到终结回调。
- 作为解除依据：只有 `found` 为 true、`state` 为 `QUARANTINED`、`quarantine_op_id` 非空、受理状态为 1、3、4、5 之一，且这几个字段都不在 `unavailable_fields` 中时，查询结果才能作为 04 第 3.4 节的依据。受理状态为 2（请求可能还在路上）、0 或未定义的值时一律不得解除。为 3 或 5 时，目标曾被服务器受理却没有有效终结结果（正常受理期间，有效的终结结果会按 E5、V04 自动解除隔离，导航以 UNKNOWN 结束则不解除，04 第 3.1 节；停止受理之后内核不再处理结果，不能从仍在隔离推断没有收到有效结果），须有针对这个旧目标已停用并清除的核实依据。任何一个值都不能推出车辆已停止。停止受理期间修改类请求一律按类别 2 应答，查询结果只作核实线索。
- 列入 `unavailable_fields` 的判据：隔离车辆的隔离操作号为空，或所指操作在内核中不存在、不是导航、所属订单不存在、执行设备不是本车时，同时列入 `quarantine_op_id` 和 `quarantine_op_send_state`；内核关联完好、只是外壳中这个目标的记录缺失或订单、设备对不上时，`quarantine_op_id` 照常返回，只列入 `quarantine_op_send_state`。

调用流程（ResolveOrder、ReleaseAmr 共用，04 第 3.4、3.5 节）：调用 ResolveOrder 前，先用 GetOrder 确认 `found` 为 true 且 `state` 为 `NEEDS_RECONCILIATION`，取得 `active_op_id`，再核实相关设备已停止、货物位置，并决定是否 abort。调用 ReleaseAmr 前，先用 GetAmr 确认车辆仍在隔离中，取得完整的 `quarantine_op_id` 及其受理状态，再针对本次隔离核实车辆已停止、旧目标不会再启动或恢复（受理状态的使用见 GetAmr）。两种请求都原样带回所取的操作号。状态或操作号变化时，原确认作废，须重新查询并核实现场。应答丢失、断线后只有旧值时重新查询，不得自动换号重发。协议无法验证现场陈述是否属实、是何时观察的，由操作员负责。

**SystemStatus.msg**

QoS 为可靠、保留最后一条（transient local，深度 1）；需要最近值的订阅端使用相同的 QoS。

```
string run_id                 # 本次运行的运行编号（04 第 1.1、4.7 节）
bool stopped                  # 是否已停止受理（04 第 4.6 节），进程结束前不会变回 false
bool shutting_down            # 是否已提出正常关闭请求（04 第 4.7 节）
string stop_reason            # 停止受理的首个原因，未停止为空
string stop_trigger           # 触发停止的输入、所处步骤和能核实的订单号、操作号，未停止为空
uint64 stop_event_seq         # 停止受理报警在 OrderEvent 中的 seq；0 表示未分配，不能据此判断是否停止
```

- 修改类请求能否被处理由 `stopped` 和 `shutting_down` 共同决定，不另设字段。首次停止时锁存首个原因和触发现场；`stop_event_seq` 在给停止受理报警分配 `seq` 时锁存，此前为 0；正常关闭不清除停止字段。编排节点启动时发布一次，之后任一字段变化时发布，包括 `stop_event_seq` 赋值后再发布一次；关闭期间能发布才发布。M2–M3 中，运行期间发布失败的，按 04 第 4.6 节“对外输出出错”再发布当时的最新内容。停止受理立即生效，不为等待编号而推迟。
- 运行和停止信息只由这个话题提供，`GetOrder`、`GetAmr` 不重复这些字段。查询结果与本话题之间可能有短暂的时间差；持续发布失败或已经关闭时，订阅端可能一直看到旧内容：停止之后修改类请求一律按类别 2 应答，查询结果只作核实线索，所以这个时间差不会导致误操作。
- 订阅端没有收到本话题时，显示为不可用，不从没有消息、默认值或旧缓存推断系统正常。
- 只读，不提供任何控制，与 04 第 4.7 节“不为关闭或停止受理新增服务”不冲突。

**OrderEvent.msg**

QoS 为可靠、不保留历史（volatile）。

```
uint8 KIND_STATE_CHANGE=1     # 订单状态变化
uint8 KIND_RECORD=2           # 不改变订单状态的事件记录（拒绝、过期、重复、迟到的结果、进入等待重试、退避重发、V04、E6 等）
uint8 KIND_ALARM=3            # 报警
uint8 KIND_SYSTEM=4           # 系统通知：提出正常关闭

string run_id                 # 本次运行的运行编号
uint64 seq                    # 本次运行内从 1 起连续递增
uint8 kind
string order_id               # 与订单无关的为空
string from_state
string to_state
string trigger                # 触发源类型（I4）
string trigger_op_id          # 内核记录带有的成功推进操作号，没有为空
string reason
bool stop_triggering_batch    # 属于触发停止受理的那一次处理，只供诊断
builtin_interfaces/Time stamp # 外壳发布时的系统时间，只供人看
```

- 内核记录逐字段复制，可选值缺省为空串。`to_state` 有值且与 `from_state` 不同（包括 T01 订单创建，`from_state` 为空）为 `KIND_STATE_CHANGE`，其余为 `KIND_RECORD`。T03 的触发源是 `SchedulePoll`。只有内核记录带 `trigger_op_id` 时才填（T05、T10、T14、T17），不用订单处理后的当前操作号代替。内核记录中的订单状态不是合法取值时（只会出现在触发停止受理的那一次处理中），写成 `INVALID_<原值>`（例如 `INVALID_99`）并写一条警告日志，不留空；种类仍按内核的原始取值判断。
- 内核报警（`RaiseAlarm` 命令）：`trigger` 固定为 `RaiseAlarm`，`order_id` 和 `reason` 取命令中的值，前后状态和 `trigger_op_id` 为空；不解析原因，也不去猜它对应哪条记录。
- 外壳报警（04 第 4.5、4.6 节）：`trigger` 按来源取下表的固定名称；能可靠关联时填订单号，原操作号填进 `trigger_op_id`，否则为空；前后状态为空，`reason` 写明设备和具体事实。同一操作的同一原因只报警一次（04 第 4.5 节）；T24 的隔离报警由内核发出，与外壳报警互不替代。

  | `trigger` | 来源 |
  | --- | --- |
  | `GoalResponsePending` | 等待受理应答超时，或发送调用报错又不能证明没有发出（两者算同一次报警，04 第 4.5 节） |
  | `StationResultContract` | 工作站结果契约（04 第 4.5 节） |
  | `SystemStopped` | 进入停止受理，包括重复的目标命令（04 第 4.5、4.6 节） |

- 系统通知：执行器线程首次看到关闭请求时（不论此前是否已停止受理；不在信号处理函数里发布，03 第 7 节），能发布就发一条 `KIND_SYSTEM`：`trigger` 为 `ShuttingDown`，`reason` 为“系统正在关闭，不再处理新的请求”，`order_id`、前后状态、`trigger_op_id` 为空，`stop_triggering_batch` 为 false。进入停止受理由 `SystemStopped` 报警表示，不另发系统通知。
- 一次处理的发布时机和顺序：本批设备命令和定时器命令全部执行完，或因停止受理、正常关闭中断之后，再统一发布本批的事件：先按变更集中记录的原顺序发布内核记录，再按命令的原顺序发布 `RaiseAlarm`，再按发生顺序发布本批的外壳报警和系统通知。停止受理立即生效，不等发布完成；执行中断时不补做命令；没有取得变更集（例如 `handle` 抛出异常）时不补造记录。
- 被正常关闭拦截的那一次处理（04 第 4.7 节应答表第 2 行，且没有进入停止受理）：本批的内核记录和 `RaiseAlarm` 只写日志和核实清单，不发布；本批已产生的外壳报警照常发布；`ShuttingDown` 通知照上条发一次。
- 触发停止受理的那一次处理（包括命令执行中途出现内部异常，以及查询或发布时发现记录损坏）：本次发布的内核记录、`RaiseAlarm`、本批的外壳报警和 `SystemStopped` 报警，`stop_triggering_batch` 都为 true，表明它们不能当作正常处理完成的证据；`ShuttingDown` 通知始终为 false，即使与停止受理发生在同一次处理中；其他时候发布的事件都为 false。一次处理完成之后，在输出中才出现程序自身错误的，只有新增的 `SystemStopped` 报警为 true（04 第 4.6 节“对外输出出错”）。`SystemStopped` 报警只发一次，首个原因重复出现时不再报警。
- 停止受理之后：不再产生内核记录；被拒绝或只记录的输入只写日志和外壳记录，不发布（04 第 4.6 节）；照常发布的只有 04 第 4.6 节规定照常的外壳报警（`GoalResponsePending`、`StationResultContract`）、首次看到关闭请求时的 `ShuttingDown` 通知，以及停止之前已经处理完的那一次还没有输出的事件（04 第 4.6 节“对外输出出错”）。
- 因装卸返回 FAULT（包括非法结果码按 FAULT 处理）进入人工核验后，同一操作号迟到或矛盾的结果：按 04 第 3.1 节的判断顺序处理，拦截产生的记录照常为 `KIND_RECORD`，E4 的报警照常为 `KIND_ALARM`，不另发通知、报警，也不另做去重；不自动退出核验、不释放资源、不重发。E2 的记录不保留合法迟到结果的结果码和设备说明，原始结果查外壳日志（03 第 7 节）；货物是否移动按 04 第 3.5 节核对 `sim_world` 日志。
- `seq` 由外壳的一个计数器分配，所有种类共用，一次运行内按发布顺序从 1 起连续递增。例：进入本次处理前为 n，一次处理依次产生设备记录、调度错误记录、内核报警并因此停止受理，则编号依次为 n+1、n+2、n+3、n+4（停止受理报警），`SystemStatus.stop_event_seq` 为 n+4。外壳独立产生的报警（例如等待受理超时）在执行器处理这个事实时按同一规则编号。先后顺序以 `seq` 为准；`run_id` 区分不同的运行（M2–M3 每次运行都从 1 开始）。M2–M3 中，发布失败的事件不重发，它的 `seq` 不再使用，订阅端可能看到编号不连续。
- `stamp` 是系统时间，系统时间被调整时可能不单调，排序只用 `seq`；超时计时用单调时钟（04 第 4.5 节），与 `stamp` 无关。
- 事件流只是通知，不是状态的权威来源：后连上或丢了消息的客户端，用 `GetOrder`、`GetAmr`、`SystemStatus` 和 `DeviceStatus` 查当前状态，但已经错过的事件无法从当前状态还原。没有事件记录的拒绝（例如 A3、核验不存在的订单）只体现在服务应答中。
- 订阅端收到 `kind` 为 0 或未定义的值时，显示为不可用，不归入任何种类。

**DeviceStatus.msg**

QoS 为可靠、不保留历史。枚举从 1 开始，默认值 0 不对应任何状态；内核的设备状态枚举不能按数值直接转换。

```
uint8 READY=1
uint8 BUSY=2
uint8 ERROR=3
uint8 OFFLINE=4

string device_id              # AMR 和工作站的编号全局唯一，事件只带编号，不带设备类型
string protocol               # nav2 / vda5050 / ros2_action / modbus_tcp
uint8 state
bool online                   # 内核标志原样给出，“离线且就绪”的组合也能看出
bool ready
string current_op_id
string[] unavailable_fields   # 见“字段不可用的表示”
```

- `state` 按顺序取第一条符合的：不在线为 `OFFLINE`；车辆处于 `QUARANTINED` 为 `ERROR`；被活动订单持有，或未就绪，为 `BUSY`；其余为 `READY`。离线优先，会遮住隔离：按车辆查隔离以 `GetAmr` 为准。M2 的仿真工作站没有故障状态，不会是 `ERROR`；拒绝状态的工作站，只要检查结果为真，就按上面的规则显示，不另设状态（04 第 4.7 节）。
- `current_op_id` 沿当前归属查找，不扫描操作表，分两种情况核实后取值，核实不通过时列入 `unavailable_fields`：
  - 隔离的车（没有持有者）：隔离操作号非空，所指操作存在、是导航、所属订单存在、执行设备是本车；该操作为 `ISSUED` 时输出完整操作号，已离开 `ISSUED` 时为空。
  - 其他设备：没有持有者时为空。有持有者（`owner_of_amr` 或 `owner_of_station`）时，持有订单存在且是活动订单，订单的 `active_op_id` 非空、所指操作存在且属于这张订单；该操作的执行设备就是本设备且为 `ISSUED` 时输出完整操作号，否则为空（例如装货时车辆的当前操作在工作站上，或操作已离开 `ISSUED`）。
  - 解除隔离后，旧的隔离操作号立即不再作为候选。
- 设备状态与持有、隔离关系矛盾时（例如隔离的车同时仍有持有者），另把 `state` 列入 `unavailable_fields`。隔离操作号指向别的车、而车辆本身隔离且没有持有者时，只列入 `current_op_id`。
- 发布时点：每轮设备轮询（03 第 5 节）中，这一轮产生的设备事件全部交给内核处理完（包括各自收尾的调度轮询）之后，按同一时刻的内核标志和资源归属发布全部设备，先车辆后工作站，各按编号排序；没有变化也发布（关闭时的例外见下）。轮询中途进入停止受理时，整轮按停止期间的规则取值。不承诺送达时限：需要显示全部设备的订阅端读取同一份设备配置名单，从匹配之后的下一个完整发布轮（按上述固定顺序识别）开始收集，没收齐的设备显示为未知。
- 停止受理期间：执行器可用且未提出关闭时继续轮询，结果只写日志和外壳的设备状态记录，关闭后不再开始新的一轮（03 第 5 节）。照常发布，全部字段取冻结的内核状态，与 GetAmr 相同；此时 `online`、`ready`、`current_op_id` 只表示冻结时的内核记录，不能证明设备现在仍在线或操作仍在执行。
- 执行器首次看到关闭请求后，不再开始设备轮询，也不再开始发布下一条 `DeviceStatus`；已发出的不撤回，没发完的一轮不补发，订阅端把没收齐的设备显示为未知。
- M3 的在线、就绪来源见 [status.md](status.md) Q46。
- 订阅端收到 `state` 为 0 或未定义的值时，显示为不可用。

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

结果契约（04 第 4.5 节）：`station_sim` 正常完成的业务应答，动作外层状态一律为 SUCCEEDED，由 `code` 表达成功、拒绝、失败或 FAULT；`REJECTED` 只在确定没有执行时返回，运行编号相同、内容一致的同一 `op_id` 重复请求返回原结果或继续原来的执行，不得启动第二次。只有外层为 SUCCEEDED 且有结果体时，`code`、`detail` 才作为业务结果交给内核（原始内容照样写进核对日志，06 第 7.4 节）；外层为其他状态时，无论结果体内容如何都不是业务结果。动作层拒绝受理目标只用于测试时的故障注入。M2–M3 的 `station_sim` 先核对 `run_id`，再查操作表；同号异内容的答复、结果码的判定和拒绝状态见 04 第 4.7 节。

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

查到的是查询时刻的位置，不能证明设备已停，也不能代替按操作号核对 `sim_world` 的移动记录（04 第 4.7 节）。`sim_world` 的核对日志停写之后照常回答，供操作员查实现场；日志完整与否仍按 04 第 8 节判定。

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
