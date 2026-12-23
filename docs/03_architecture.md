# 03 系统架构

## 1. 分层

```
┌────────────────────────────────────────────────────────────────────┐
│ 上游：wcsctl 命令行 / 模拟 WMS                                       │
└──────────────────────────────┬─────────────────────────────────────┘
                               │ ROS2 服务
┌──────────────────────────────▼─────────────────────────────────────┐
│ 外壳 wcs_server（ROS2 节点）                                          │
│   · 把服务请求、设备回调、定时器翻译成“事件”交给内核                 │
│   · 把内核输出的“变更集”写入 SQLite，提交成功后再执行“命令”          │
│   · 驱动：Nav2Driver / Vda5050Driver / RosStationDriver / ModbusDriver │
│ ┌────────────────────────────────────────────────────────────────┐ │
│ │ 内核 wcs_core（纯 C++）                                          │ │
│ │   handle(事件) → 变更集 + 命令                                    │ │
│ │   订单状态机 · 资源管理 · 调度 · 操作结果判定 · 交通与死锁          │ │
│ └────────────────────────────────────────────────────────────────┘ │
└──────┬──────────────────┬──────────────────┬──────────────────┬─────┘
 NavigateToPose          MQTT            ROS2 Action          Modbus TCP
       ▼                  ▼                   ▼                    ▼
 Nav2 接口（M2–M4） 车端 robot_agent（M5 起） 取货站 station_sim  放货站 plc_sim
       └──── Gazebo / 轻量后端 ────┘           └──── sim_world（货物真值）────┘
```

核心原则：**内核只认事件和命令，所有协议都在外壳里翻译**（[ADR-01](adr.md#adr-01)、[ADR-08](adr.md#adr-08)）。

## 2. 包与职责

| 包 | 语言 | 依赖 ROS | 阶段 | 职责 |
| --- | --- | --- | --- | --- |
| `wcs_core` | C++ | 否 | M1 | 包含两个库：`wcs_core`（内核逻辑）和 `wcs_storage`（SQLite 存储，M4） |
| `wcs_interfaces` | 接口定义 | 是 | M2 | 全部自定义 msg / srv / action |
| `wcs_server` | C++ | 是 | M2 | 编排进程：事件翻译、持久化、驱动、命令执行 |
| `wcs_robot_agent` | C++ | 是 | M5 | 车端代理：VDA 5050 / MQTT ↔ Nav2 或轻量后端 |
| `wcs_sim` | C++ | 是 | M2 | 仿真设备：`station_sim`、`mock_nav_server`、`fake_robot_node`、`simple_follower` |
| `wcs_sim_py` | Python | 是 | M2 | 仿真设备与工具节点：`sim_world`、`plc_sim`、`fault_injector`、`safety_monitor` |
| `wcs_bringup` | launch | 是 | M2 | 启动文件、参数、地图、场景、RViz 配置 |

## 3. 依赖规则

| 包 / 库 | 允许依赖 | 禁止依赖 |
| --- | --- | --- |
| `wcs_core`（库） | C++ 标准库 | rclcpp 及任何 ROS 头文件、sqlite3、网络、文件、系统时钟 |
| `wcs_storage`（库） | `wcs_core`、sqlite3 | rclcpp 及任何 ROS 头文件 |
| `wcs_interfaces` | ROS 标准消息 | — |
| `wcs_server` | `wcs_core`、`wcs_storage`、`wcs_interfaces`、rclcpp、rclcpp_action、nav2_msgs、MQTT 库、JSON 库、libmodbus、yaml-cpp（读取配置文件） | `wcs_sim`、`wcs_sim_py`、`wcs_robot_agent` |
| `wcs_robot_agent` | rclcpp、rclcpp_action、nav2_msgs、MQTT 库、JSON 库 | `wcs_core`、`wcs_server` |
| `wcs_sim`、`wcs_sim_py` | rclcpp、rclcpp_action（`wcs_sim`）、rclpy（`wcs_sim_py`）、`wcs_interfaces`、ROS 标准消息、nav2_msgs、pymodbus、PyYAML（`sim_world` 读取配置文件） | `wcs_core`、`wcs_server` |
| `wcs_bringup` | 运行时引用其他包，PyYAML（读取设备配置） | 不含业务逻辑：启动文件只含启动逻辑、运行单元锁和运行目录的建立（04 第 4.7、8 节），不引用其他包的代码 |

两条理由：

- 内核不依赖 ROS，才能脱离 ROS 做确定性测试（NFR-03）。
- 仿真设备和车端代理**不得**依赖编排器的代码。它们扮演的是“外部设备”，一旦共享代码，测试就不再能证明系统能和独立的设备配合。因此编排节点、启动文件和仿真设备共同遵守的格式（运行编号、锁文件的位置和名字，04 第 1.1、4.7 节；M2–M3 的运行目录和核对日志，04 第 8 节、06 第 7 节；M2–M3 的配置文件，06 第 8 节）都直接写在规格里，由各方分别实现。

## 4. 内核接口（M1 已按代码定稿）

### 4.1 入口

```cpp
namespace wcs::core
{

/// 内核处理一个事件后的全部输出
struct HandleResult
{
  ChangeSet changes;               // 需要持久化的变更：订单、操作、事件记录、资源占用、车辆状态、下一个订单序号（next_order_seq，对应 06 的 meta 表）
  std::vector<Command> commands;   // 需要外壳执行的命令（必须在 changes 落库后执行）
  std::optional<Reply> reply;      // 对服务请求的应答（提交、取消、核验、解除车辆隔离）
  bool program_error = false;      // 本次处理发现了程序自身错误（INTERNAL_ERROR、调度轮询自身出错）时为 true，此时不执行收尾的调度轮询（04 第 6 节）；外壳拿到后按 04 第 4.6 节停止受理
};

/// 内核参数（04 第 4.3 节），默认值即该节的初值
struct CoreParams
{
  int nav_max_attempts = 3;
  int nav_backoff_sec = 2;
  int station_max_attempts = 3;
  int station_backoff_sec = 2;
  int cancel_timeout_sec = 10;
};

class Orchestrator
{
public:
  /// 登记一台车辆（离线、未就绪）。编号为空或已被使用时返回错误，不改任何状态
  ResourceResult add_vehicle(const std::string & amr_id);

  /// 登记一个工作站及其角色（StationRole，供 A1 使用）：离线、未就绪。
  /// 编号为空、角色两项都为 false、或编号已被使用时返回错误，不改任何状态
  ResourceResult add_station(const std::string & station_id, StationRole role);

  /// 设置内核参数。只能在处理第一个事件之前调用（登记设备不算事件）。
  /// 任一 max_attempts 小于 1、任一时长为负，或已处理过任何事件（包括被拒绝的）时返回 false，不改任何状态
  bool configure(const CoreParams & params);

  /// 当前生效的参数
  const CoreParams & params() const;

  /// 处理一个事件。不做任何 I/O，不读时钟；同样的状态 + 同样的事件，输出必然相同。
  HandleResult handle(const Event & event);

  /// 只读查询（测试和不变量检查器用）。找不到时返回空
  std::optional<Order> find_order(const std::string & order_id) const;
  std::optional<Operation> find_operation(const std::string & op_id) const;
  std::optional<StationRole> find_station_role(const std::string & station_id) const;
  const std::map<std::string, Order> & orders() const;
  const std::map<std::string, Operation> & operations() const;
  const ResourceManager & resources() const;
  int next_order_seq() const;  // 下一个订单序号（06 meta 表），不变量检查器核对变更集时用

  /// 重启时用数据库中的记录恢复内部状态（M4，尚未实现；Snapshot 尚未定义）
  void restore(const Snapshot & snapshot);
};

}  // namespace wcs::core
```

### 4.2 事件（外壳 → 内核）

| 事件 | 来源 | 主要字段 |
| --- | --- | --- |
| `OrderSubmitted` | SubmitOrder 服务 | client_request_id、source_station、dest_station、cargo_id |
| `CancelRequested` | CancelOrder 服务 | order_id |
| `ResolveRequested` | ResolveOrder 服务 | order_id、active_op_id、cargo_location、device_stopped、abort、note |
| `ReleaseAmrRequested` | ReleaseAmr 服务 | amr_id、quarantine_op_id、note |
| `NavFinished` | 导航驱动 | op_id、结果（成功 / 失败 / 被取消，`Nav2Driver` 的映射见第 5 节）、原因（设备说明，可为空；T06、T07、T15、T16、T30、T31 时附在事件记录原因末尾，见 04 第 2 节“最近错误”） |
| `StationFinished` | 工作站驱动 | op_id、结果码（SUCCEEDED / REJECTED / FAILED / FAULT，数值与 05 `StationOperation` 相同；动作外层状态为 SUCCEEDED 且有结果体时，驱动把其中的 `code` 原样转换传入，不先判断取值；外层为其他状态时不是业务结果，不投递（04 第 4.5 节“工作站结果契约”）；0–3 以外的取值由内核按 09 第 2.5 节处理；只适用于 `StationOperation` 的结果，其他来源的结果码不套用）、设备说明（`detail`，可为空；T11、T12、T13、T18、T19 时附在事件记录原因末尾，见 04 第 2 节“最近错误”） |
| `QueryAnswered`（M4 起） | 工作站驱动 | op_id、答复（NOT_FOUND / RUNNING / SUCCEEDED / FAILED / FAULT / 不可达） |
| `TimerFired` | 外壳定时器 | timer_id、代次（E3：与 `StartTimer` 带的代次相同） |
| `DeviceOnline` / `DeviceOffline` | 外壳（M2，由轮询推出，见第 5 节）或驱动（M5 起，设备自报） | device_id（E6；离线时同时清除就绪标志，见 04 第 2.1 节） |
| `DeviceReadyChanged` | 外壳（M2，由轮询推出，见第 5 节）或驱动（M5 起，设备自报） | device_id、ready（E6；设备离线期间也照常记录） |
| `RecoveryStarted` / `RecoveryFinished`（M4 起） | 外壳启动流程 | — |

标注“M4 起”的事件在 M1 代码中尚未定义，到 M4 再加入 `Event`。

### 4.3 命令（内核 → 外壳）

| 命令 | 执行者 | 主要字段 |
| --- | --- | --- |
| `SendNav` | AMR 驱动 | op_id、amr_id、目标（站点或节点） |
| `CancelNav` | AMR 驱动 | op_id |
| `CancelAllNav`（M4 起） | AMR 驱动 | amr_id（重启恢复时清掉旧目标） |
| `SendStationOp` | 工作站驱动 | op_id、station_id、amr_id、LOAD / UNLOAD、cargo_id |
| `QueryOp`（M4 起） | 工作站驱动 | op_id、station_id |
| `StartTimer` / `CancelTimer` | 外壳 | timer_id；`StartTimer` 另带时长和代次（外壳在 `TimerFired` 中原样带回，E3）。M1 内核作废定时器靠代次加一（E3），不发出 `CancelTimer`，外壳仍须能执行这种命令 |
| `RaiseAlarm` | 外壳（日志 + 事件流） | order_id、原因 |

标注“M4 起”的命令在 M1 代码中尚未定义，到 M4 再加入 `Command`。

`SendNav`、`SendStationOp` 不携带 order_id：外壳在整批预检中按 op_id 查到操作和订单，连同运行编号写成已解析的目标资料（第 5 节 `NavGoal`、`StationGoal`）交给驱动，由驱动填入 `StationOperation` 目标（[05 接口](05_interfaces.md)）。驱动不读取内核，也不从操作号字符串中切出订单号。取不到对应的操作或订单时，属于外壳自身的关联错误，按 [04 规格](04_spec.md)第 4.6 节停止受理，不猜测订单号，也不代投失败。

定时器编号由内核生成，格式为“种类前缀-订单号”：退避定时器为 `backoff-<订单号>`（如 `backoff-ORD-000001`），取消超时定时器为 `cancel-<订单号>`（如 `cancel-ORD-000001`）。同一订单同一种类的定时器编号相同，新旧定时器靠代次区分（[04 规格](04_spec.md)第 3.1 节 E3）。外壳在 `TimerFired` 中原样带回编号和代次。

时间只以两种方式进入内核：`StartTimer` 请求外壳计时，`TimerFired` 告诉内核时间到了。内核从不读取时钟，这是测试可以完全确定的前提。

### 4.4 不变量检查器

`include/wcs_core/invariant_checker.hpp`，属于 `wcs_core` 库。只读，不修改内核状态；不依赖 gtest，返回违反列表，如何处理由调用方决定。

```cpp
namespace wcs::core
{

/// 检查项。I 编号对应 04 第 8 节；资源集合、货物位置、取值合法、变更集的两项和命令一项没有 I 编号
enum class InvariantCheck
{
  I1, I2, I3, I4, I9,
  HELD_RESOURCES_BY_STATE,  // 资源集合（04 第 2 节）
  CARGO_LOCATION_BY_STATE,  // 货物位置（04 第 2 节）
  VALUES_VALID,             // 取值合法
  CHANGES_MATCH_MEMORY,     // 变更集与内存相同
  CHANGES_COMPLETE,         // 变更集完整
  COMMANDS_MATCH_STATE      // 命令与状态一致
};

/// 一条违反记录
struct InvariantViolation
{
  InvariantCheck check = InvariantCheck::CHANGES_MATCH_MEMORY;
  std::string subject;                       // 涉及的对象
  std::optional<std::size_t> record_number;  // 第几条事件记录（从 1 起）；与记录无关时为空
  std::string expected;                      // 期望
  std::string actual;                        // 实际
};

/// 把违反记录写成一行文字：检查项、对象、第几条事件记录、期望与实际
std::string describe_violation(const InvariantViolation & violation);

/// 复制订单、操作、车辆、两张持有者表、已登记工作站的编号和下一个订单序号。
/// 持有者表原样复制（ResourceManager::amr_owners()、station_owners()），不按登记表过滤
CoreStateCopy copy_core_state(const Orchestrator & orchestrator);

/// 依次执行全部检查项，返回违反列表；为空表示全部满足
std::vector<InvariantViolation> check_after_handle(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after);

}  // namespace wcs::core
```

每次 `handle` 前后各复制一份状态，连同输入事件和 `HandleResult` 交给 `check_after_handle`。检查项：

- [04 规格](04_spec.md)第 8 节的 I1、I2、I3、I4、I9：
  - I1 含隔离操作号（指向这台车的导航操作，隔离期间不变）、进入隔离的来源（V03：取消超时；来源成立时，隔离操作号等于处理前持有者订单的当前操作号）、解除隔离的来源（V04；操作员解除时，请求中的隔离操作号还须等于处理前这台车记录的隔离操作号，且两者都非空，处理后车辆是空闲还是在同一次处理中被分配都核对；按导航结果解除时还要求结果合法、操作未放弃、所属订单已结束，即 E4、E5）；
  - I2 核对持有者表中的每个工作站已登记，持有者是存在的活动订单，且是它的取货站或放货站；
  - I3 按 `changes.events` 的顺序逐条回放，对照检查器另写的 M1 转移表；订单状态为非法枚举值也由 I3 报告；
  - I4 核对记录的触发源；成功推进由当前操作的有效成功结果触发，处理后旧操作为 SUCCEEDED、仍属于该订单，T05、T10、T14 之后换成新建的、属于该订单、没有终结结果的下一阶段操作；其他边按 [04 规格](04_spec.md)第 3.3 节“事件”列核对事件内容（设备结果的操作属于该订单；核验边 T20、T21、T22 还要求请求中的 active_op_id 等于处理前订单的非空当前操作号，不看应答是否被接受），不核对依赖计数和调度的条件；T16 与 T31 的原状态、新状态、触发源都相同，按输入结果推导应执行的编号（失败为 T16，已取消为 T31），不从记录的原因反推；检查器原则上不解析原因文字（原因是写给人看的，措辞改动不算违反），T16、T30、T31 三条边例外：只读原因开头的编号，并核对处理后操作的状态和终结结果，因为 T16 与 T31 执行错时只有这几处不同，而原因还会写入 `last_error` 和报警，操作员靠它区分导航失败与被取消；第一条 SchedulePoll 记录之后不得再有其他记录（04 第 6 节）；另核对人工核验期间的当前操作号不变：处理后为 NEEDS_RECONCILIATION 的订单，当前操作号必须与处理前相同，按订单号比较，不依赖本次是否有该订单的事件记录，覆盖进入核验的边（T13、T16、T19、T30、T31）和停留期间的任何处理（T26 自环、T23、被拦截的结果、设备状态事件等）；
- 资源集合：活动订单的取货站不等于放货站（A2），QUEUED 订单没有 `amr_id` 和当前操作号，活动订单持有的自己的车和站与订单状态相符（[04 规格](04_spec.md)第 2 节“持有的资源”）；
- 货物位置：订单的货物位置与订单状态相符（[04 规格](04_spec.md)第 2 节“货物位置”一列）；`NEEDS_RECONCILIATION` 再按当前操作区分：当前操作是去取货站的导航、终结结果为已取消（T30）时只能是 SOURCE，其他情况只能是 AMR 或 UNKNOWN；当前操作不存在或其字段是非法枚举值时，只按订单状态检查；订单状态或货物位置是非法枚举值时跳过，由 I3、“取值合法”报告；
- 取值合法：处理后订单的货物位置、车辆状态、操作的类型、状态和终结结果是合法枚举值；同一个非法值只由一个检查项报告：处理后的非法值由“取值合法”报（订单状态由 I3 报），其他检查项遇到它跳过；核对处理前操作的字段时，只有处理后同一操作不存在或同一字段仍是非法值才跳过，处理后已经合法时按前置条件不成立报告；
- 变更集与处理后的内存逐字段相同，处理前后有变化的内容都出现在变更集中（[06 数据模型](06_data_model.md)第 3 节）。
- 命令与状态一致：`commands` 中的 SendNav、SendStationOp、CancelNav、StartTimer 各对应本次处理中同一订单的一条会产生这种命令的事件记录（[04 规格](04_spec.md)第 3.3 节“动作”一列，以及退避到期后用新操作号重发），一条记录不产生多余的命令；应有的命令按记录的状态和触发源、输入事件、处理前后的订单和操作推导，不解析原因文字，退避定时器按输入代次区分有效到期与重复到期（E3）。SendNav、SendStationOp 指向处理前不存在、处理后为 ISSUED 的订单当前操作，车辆、站点、操作类型、货物与操作和订单一致；CancelNav 指向处理后为 CANCELING 的订单当前的 ISSUED 导航操作；StartTimer 的编号和代次与所属订单一致，不核对时长。M1 没有产生 CancelTimer 的边，出现即违反；RaiseAlarm 不核对；不核对缺少的命令。无从判断的订单，本次的命令全部不再核对（包括与记录的对应）：记录无法回放的订单由 I3 报告；成功推进（T05、T10、T14）的后置条件不成立、或处理后当前操作含非法值的订单由 I4、“取值合法”报告；所属订单查不到、而这些订单还有同种记录没有对应的命令，同样不再核对。

每条违反记录写明检查项、涉及的对象、第几条事件记录、期望与实际。测试中经检查入口调用 `handle`：`program_error` 为 true 或有任何违反，测试即失败；只有故障注入之后的那一次 `handle` 显式豁免。运行时（M2 起）由外壳在每个事件之后调用，`program_error` 为 true 时不调用；发现任何违反时按 [04 规格](04_spec.md)第 4.6 节停止受理。

## 5. 驱动接口

```cpp
namespace wcs::server
{

/// 动作服务器的可用性，发送前的即时检查和设备轮询共用
enum class ServerCheck
{
  READY,        // 可用
  NOT_READY,    // 不可用
  CHECK_FAILED  // 检查本身报错；检查不发请求，所以能确认没有发出目标
};

/// 一次发送调用的情况，只说明调用本身，不说明设备是否受理。
/// 通信异常由驱动就地捕获后写成返回值；从驱动抛出的异常一律算内部错误（04 第 4.6 节）
enum class SendCall
{
  CALLED,         // 调用正常返回
  CALL_FAILED,    // 调用报错，不能证明请求没有发出
  CONTEXT_CLOSED  // 通信上下文已关闭，调用没能完成
};

/// 已解析的导航目标。订单号取自内核的操作记录，不从操作号中切出
struct NavGoal
{
  std::string op_id;
  std::string order_id;
  std::string amr_id;
  std::string target;
};

/// 已解析的装卸目标。订单号的来源同上，运行编号由外壳提供
struct StationGoal
{
  std::string op_id;
  std::string order_id;
  std::string run_id;
  std::string station_id;
  std::string amr_id;
  core::OpType op_type = core::OpType::LOAD;  // 只允许 LOAD 或 UNLOAD，由整批预检保证
  std::string cargo_id;
};

/// AMR 驱动：把导航目标翻译成具体协议
class AmrDriver
{
public:
  virtual ~AmrDriver() = default;

  /// 驱动是否认识这台车，整批预检用
  virtual bool has_device(const std::string & amr_id) const = 0;

  /// 检查这台车的服务器是否可用，不发请求，不阻塞
  virtual ServerCheck check_server(const std::string & amr_id) = 0;

  /// 异步发送目标。受理、拒绝和结果由回调写成事实，放进外壳的待处理队列（03 第 7 节）
  virtual SendCall send_nav(const NavGoal & goal) = 0;

  /// 异步发送定向取消，只取消这个操作号对应的目标，它必须已被受理
  virtual SendCall cancel_nav(const std::string & op_id) = 0;

  // M4 起随 core::CancelAllNav 加入：virtual void cancel_all(const core::CancelAllNav & cmd) = 0;
};

/// 工作站驱动：把装卸目标和查询命令翻译成具体协议
class StationDriver
{
public:
  virtual ~StationDriver() = default;

  /// 驱动是否认识这个工作站，整批预检用
  virtual bool has_device(const std::string & station_id) const = 0;

  /// 检查这个工作站的服务器是否可用，不发请求，不阻塞
  virtual ServerCheck check_server(const std::string & station_id) = 0;

  /// 异步发送目标，应答和结果的上报方式同 AmrDriver::send_nav
  virtual SendCall send_op(const StationGoal & goal) = 0;

  // M4 起随 core::QueryOp 加入：virtual void query_op(const core::QueryOp & cmd) = 0;
};

}  // namespace wcs::server
```

| 实现 | 协议 | 阶段 |
| --- | --- | --- |
| `Nav2Driver` | NavigateToPose 动作客户端 | M2 |
| `Vda5050Driver` | VDA 5050 over MQTT | M5 |
| `RosStationDriver` | StationOperation 动作客户端，目标中填入本次运行的运行编号（04 第 4.7 节）；QueryOperation 服务（M4 起使用） | M2 |
| `ModbusStationDriver` | Modbus TCP，独立线程轮询 | M5 |

驱动收到设备的应答和结果后，只能把看到的原始内容写成事实，放进外壳的待处理队列（第 7 节），不能直接修改任何状态。把结果翻译成内核事件由外壳在处理队列时完成。

导航结果的映射（驱动上报动作外层状态，由外壳翻译）：NavigateToPose 的 SUCCEEDED、ABORTED、CANCELED 分别投递为 `NavFinished` 的成功、失败、已取消；UNKNOWN 及其他取值投递为一个固定的非法导航结果码（不在 `NavResult` 的取值内；不原样转换，原值 0 会被当作成功），由内核按 09 第 2.5 节只记录并报警。导航的中间状态（已受理、执行中、取消中）不投递结果。

`mock_nav_server` 的行为（M2）：一律受理目标，不检查位姿，不发送反馈。从受理起经过 `travel_time_ms`（06 第 8.2 节）后以成功结束；取消一律受理，随后以已取消结束，与到达同时成立时以已取消为准。还有目标在执行时收到新目标，原目标立即以中止结束（已受理取消的以已取消结束），新目标从自己受理时重新计时。进程退出时不为进行中的目标补发结果，调用方看到的是“已受理没有结果”（04 第 4.7 节）。

`station_sim` 的 ROS 端点（M2）：动作层一律受理目标，业务上的拒绝按 04 第 4.7 节用结果码 `REJECTED` 答复；取消请求一律不同意，已开始的装卸照常做完，因为中途停下会把一次能确定的动作变成“不知道货动没动”；不发送反馈。没有收到应答的 TransferCargo 请求一直保留，不主动删除，迟到的应答才能写进核对日志。进程退出时不为正在执行的目标补发结果，调用方看到的是“已受理没有结果”（04 第 4.7 节），所以动作服务器要先于目标句柄销毁。

`station_sim`、`sim_world` 的进程（M2）：自己接管中断信号和终止信号，处理函数只置标志，不安装 ROS 默认的信号处理（默认处理收到信号就关闭通信上下文，Python 还会在写日志的中途抛出异常）。执行循环每次最多等 100 ms 就检查一次标志，正在执行的回调总是做完；循环返回之后按 04 第 8 节“结束与完整”提交核对日志。退出码：正常结束并且核对日志已提交为 0；启动失败、回调中出现未预期的异常，或核对日志没有提交（包括运行期间已经停写）为 1。回调中出现未预期的异常时不提交核对日志：状态已经不可信，日志按不完整处理。

导航控制权（部署约束）：WCS 接管期间，每台 AMR 的导航目标只能由 WCS 驱动下发和取消；其他客户端不得向同一导航服务下发目标、取消目标或批量取消，只读观察不受限制。单凭“已取消”结果无法判断取消方：订单处于 `TO_SOURCE` 或 `TO_DEST`、当前导航不处于内核发起的取消流程、且首个有效终结结果为“已取消”时，分别按 T30、T31 转人工核验（04 第 3.3 节）；订单已处于 `CANCELING` 时按 T09 等待原导航的有效终结结果，取消超时按 T24 处理；M4 起，导航硬超时、导航查询和重启恢复发起的取消分别按 04 第 4.4、5、7 节处理。其他客户端下发新目标抢占时，原目标通常以中止结束，按导航失败处理并可能重发，内核无法识别这种情况，不在本约定的保护范围内。

设备在线、就绪状态的上报约定（04 第 2.1 节）：内核每次处理离线事件都会清除就绪标志，所以设备重新连接后，驱动要重新上报当前的就绪状态；就绪状态只在设备在线期间上报；同一设备的上线、离线、就绪事件按发生顺序投递，旧连接迟到的就绪报告由驱动丢弃。内核无法识别迟到的旧报告，这一点完全靠驱动保证。

**设备在线、就绪的产生方式（M2）**：M2 的仿真设备（`station_sim`、`mock_nav_server`）没有独立的在线、就绪信号，由外壳依据动作服务器的可用性代报：

- 外壳用一个定时器，每隔 `device_poll_period_sec` 秒（04 第 4.5 节）检查一轮。每一轮按固定顺序（先车辆、后工作站，各自按设备编号排序），对每台已登记的设备调用对应驱动的可用性检查：驱动用现有的动作客户端调用 `action_server_is_ready()`，车辆查 NavigateToPose，工作站查 StationOperation。这个检查只看通信图（Humble 中要求三个动作服务都能发现、反馈和状态两个话题都有匹配的发布端），不发请求，不阻塞。返回真为在线，返回假为离线；检查本身报错时就地捕获，记一条警告，这台设备本轮按离线处理，继续检查其余设备，不进入停止受理（与 04 第 4.5 节发送前检查报错的处理一致）。
- 在线即就绪：M2 的就绪只表示设备满足通信条件，不表示一定能受理目标。设备忙、工作站的拒绝状态和单次操作结果都不改变就绪。
- 外壳为每台设备保存上一轮的检查结果，初值全部为离线，只和这份记录比较，不读内核的标志。每一轮先查完所有设备，再更新记录、投递事件：先按固定顺序投递本轮所有从在线变为离线的 `DeviceOffline`，再按固定顺序投递所有从离线变为在线的设备，每台依次投递 `DeviceOnline` 和 `DeviceReadyChanged(true)`；没有变化不投递。先投离线是为了不把本轮已经看到离线的设备分配出去。
- 事件放进外壳的待处理队列，按第 7 节的顺序交给内核，每个事件单独调用一次 `handle`。就绪由外壳当场推出，M2 不存在旧连接迟到的就绪报告。
- 上线、离线只影响新的分配，不改动在途操作，不产生终结结果，也不触发重发。首次下发前的即时检查（04 第 4.5 节）不复用轮询结果，也不更新轮询记录和内核标志。
- 设备状态的对外发布（`DeviceStatus`）：每轮投递的事件全部交给内核处理完（包括各自收尾的调度轮询）之后，按同一时刻的内核标志和资源归属发布全部设备，取值和顺序见 [05 接口](05_interfaces.md)第 1.3 节。停止受理期间照常发布，取冻结的内核状态，本轮的检查结果只写日志和外壳的设备状态记录。执行器首次看到关闭请求后，不再开始新的一轮，也不再开始发布下一条设备状态；已发出的不撤回，没发完的一轮不补发（05 第 1.3 节）。
- M3 起 Nav2 的在线、就绪条件见 [status.md](status.md) Q46；M5 的设备自报状态见 Q8、Q9。

## 6. 一个事件的处理流程

```
1. 事件到达（服务请求 / 设备回调 / 定时器）
2. 外壳复制内核状态，调用 core.handle(event)，得到 { changes, commands, reply, program_error }；
   program_error 为 false 时再复制一次状态，运行不变量检查器，并对整批命令做预检（M2 起，04 第 4.6 节）。
   任一步发现程序自身错误，转入 04 第 4.6 节的处理，不再执行后续的正常流程
3. （M4 起）外壳在一个 SQLite 事务里写入 changes 并提交
4. 外壳逐条执行 commands（M4 起须在第 3 步提交成功后执行；单条命令的通信异常就地捕获，不中断后续命令），并记录 op_id、发送情况（没有调用发送 / 已调用、结果不明 / 收到应答）：M2–M3 写进核对日志（06 第 7 节），M4 起写进发送日志，另记发送时已提交到的事件序号（06 第 4 节）。M2–M3 中开始发送记录写不进时这条命令不调用，任何一条记录写不进时同一批剩下的命令都不再执行（04 第 4.6 节第 6 项）
5. 正常出口和错误出口都按 04 第 4.6、4.7 节判定本次处理的结果，能应答时按 05 第 1.3 节生成 `outcome`、`reason_code`；本批设备命令和定时器命令执行完、被拦截或因错误中断之后，统一按 05 第 1.3 节发布本批的 OrderEvent（命令执行前不先发布 `RaiseAlarm`）。只因正常关闭被拦截、且本次没有进入停止受理时，内核记录和 `RaiseAlarm` 只写日志和核实清单，已产生的外壳报警和首次关闭通知照常；没有变更集时不补造记录。M2–M3 中，正常处理完的这一次先写快照（04 第 8 节取样时点），再确定应答和发布事件；快照写不进时按 04 第 4.6 节第 6 项处理
```

M2–M3 中，执行器在取下一个事件之前、调用内核之前、每条命令发送之前检查关闭请求，检查到时按 [04 规格](04_spec.md)第 4.7 节“正常关闭”处理，实现方式见第 7 节。

### 错误出口

各类异常按下表处理：

| 出错位置 | 处理 |
| --- | --- |
| 持久化失败（第 3 步） | 不执行第 4 步的任何命令，记录错误并退出。重启后按恢复流程处理（[04 规格](04_spec.md)第 7 节） |
| 命令发送失败、被拒绝受理或送达无法确认，以及取消请求的各种应答（第 4 步） | 按 [04 规格](04_spec.md)第 4.5 节处理。失败的代投只适用于新操作号的首次目标下发，具体条件见该节。同一操作号重发（M4 起）见 [status.md](status.md) Q48 |
| 正常关闭请求提出之后，由通信上下文关闭引起的异常 | 不算程序自身错误，不进入停止受理；相关命令按实际阶段记录（[04 规格](04_spec.md)第 4.7 节“正常关闭”） |
| 核对日志在运行期间写入或刷新失败（M2–M3；运行期间的起止见 04 第 8 节“记录与刷新”） | 不是程序自身错误，借用停止受理的处理：按 [04 规格](04_spec.md)第 4.6 节第 6 项进入停止受理，触发这一次的处理见该节；启动阶段的失败按启动失败处理，执行循环返回之后的失败只处理日志，都见 04 第 8 节 |
| 程序自身错误（`program_error` 为 true、不变量检查器报告违反、处理路径中的内部异常、重复的目标命令、外壳自身的记录或关联缺失或矛盾） | 测试中立即失败（故障注入后的那一次显式豁免）；运行时（M2 起）整个编排节点停止受理，见 [04 规格](04_spec.md)第 4.6 节 |

## 7. 线程模型

| 阶段 | 模型 | 说明 |
| --- | --- | --- |
| M1 | 测试程序串行调用内核 | 不涉及 ROS |
| M2–M4 | ROS2 单线程执行器 | 所有回调在同一线程中依次执行，天然满足单一写入者 |
| M5 起 | 单线程执行器 + 事件队列 | MQTT 库的回调线程、Modbus 轮询线程只向线程安全的 `EventQueue` 投递事件；执行器线程中的 10 ms 定时器取出事件交给内核 |

**锁的规则**：业务内核不使用锁。跨线程通信队列（事件队列、驱动命令队列）可以在内部封装同步，且不得共享可变业务状态。

命令执行也在执行器线程中完成，ROS 调用始终在执行器线程里发生。发往 Modbus 的命令放进 Modbus 驱动自己的命令队列，由它的线程完成阻塞 I/O。

**回调中禁止同步等待**：ROS 与网络请求一律异步发起（例如不在回调里等待 future、不做阻塞式服务调用），结果由外壳按下述顺序处理，符合第 4.2 节定义的事件交给内核。原因：回调里一旦阻塞，单线程执行器上的其他回调（包括定时器和其他设备的结果）都被卡住。

**外壳的处理顺序（M2 起）**：驱动回调（动作的受理应答、取消应答、结果）只把看到的事实放进外壳的待处理队列（同一线程内，不需要跨线程同步），由执行器在回调返回后另行调度处理；禁止在驱动回调里调用 `handle`、发送命令或补发取消；驱动回调写核对日志失败时（M2–M3），回调当场锁存失败和能核实的现场，事实照常入队，停止受理在回调返回之后、任何下一项业务处理之前生效（04 第 4.6 节第 6 项）。原因：Humble 的动作客户端在回调中持有锁，在回调里再次发送有自锁风险，回调里抛出的异常还会打断该目标的取结果流程。外壳的所有输入串行处理：服务请求和定时器到期的回调，先按顺序处理完队列中已有的事实，再处理自己。清队列一直进行到队列为空：其间新产生的代投失败和时长为 0 的业务定时器到期，都放到队尾并在同一次处理完；自己处理完之后新产生的事实，留给执行器的下一次调度。队列不为空时由外壳另行安排清队列，不等下一个外部回调。退避为 0、尝试次数很大且服务器不可用时，一次清队列可能持续很久，期间新的服务请求要等它结束（已知局限）。队列中的事实由外壳处理：受理、拒绝、取消应答和报警只更新外壳的操作记录，并执行 [04 规格](04_spec.md)第 4.5 节规定的动作（如定向取消）；只有第 4.2 节已定义的内核事件（代投的失败、设备结果、设备状态事件）才交给 `handle`。设备轮询的定时器回调同样先处理完队列中已有的事实，再查关闭标志：关闭请求已经提出就直接返回，不再检查，也不再投递；停止受理期间，执行器还能用时照常检查，与外壳保存的上一轮结果比较，有变化时只更新设备状态记录并写日志，不交给 `handle`（第 5 节）。调用发送之前确认没有发出时的代投同样走队列，不递归调用 `handle`。停止受理之后（[04 规格](04_spec.md)第 4.6 节），出队处理、服务和定时器回调、关闭分支执行前先查停止状态：队列中的事实只写日志，并按事实的类型记入外壳的操作记录或设备状态记录（设备状态事件不需要操作号，也不改变已经保存的本轮检查结果），不交给 `handle`，不代投、不定向取消，也不发起其他业务发送；04 第 4.6 节规定保留的等待受理应答报警和工作站结果契约报警照常执行。不新增线程。

**按操作记录（M2 起）**：外壳按操作号记录所属订单和设备、受理状态（确认未发出、等待受理、已受理、已拒绝或已结束）、目标句柄、取消意图、是否已尝试取消及其回包，以及是否已经报警。收到受理或拒绝后，等待受理的计时作废，到期回调按操作号复查状态后退出。停止受理时，因停止受理才没有调用的命令记为“未发送（停止受理拦截）”，此前已经因其他原因确定不调用的保留原来的事实，已调用的按实际阶段记录（04 第 4.6 节）。外壳日志（M2–M3 为核对日志，06 第 7 节）另记下设备回调实际收到的原始结果（动作外层状态、是否有结果体、原始 `code` 和 `detail`），连同运行编号和操作号；装卸返回 FAULT 转人工核验后的迟到或矛盾结果，核实时以这份日志为准，不以事件记录代替（05 第 1.3 节）。M2–M3 中，记录在一次运行内全部保留，进程结束时丢弃，还需要核实的操作写进核实清单（[04 规格](04_spec.md)第 4.7 节）。

**对外的应答、事件和状态（M2 起）**：都在执行器线程中生成和发布，格式和取值以 [05 接口](05_interfaces.md)第 1.3 节为准，外壳按下面的方式实现：

- `reason_code` 由一个显式的映射函数从内核的应答原因得到（每个取值一个分支，不写 default，[09 代码规范](09_coding_standards.md)第 2.5 节）；类别 2、3 的代码和原因原文由外壳按 04 第 4.6、4.7 节的应答表给出。
- `OrderEvent.seq` 由外壳的一个计数器分配，只在执行器线程中递增；`run_id` 取启动时生成的运行编号。
- 查询服务（`GetOrder`、`GetAmr`）的回调先按本节的顺序处理完队列中已有的事实，再在同一回调内读取内核和外壳的记录。
- `SystemStatus` 在启动时发布，之后任一字段变化时发布，关闭期间能发布才发布。首次停止受理时锁存首个原因和触发现场；`stop_event_seq` 在给 `SystemStopped` 报警分配 `seq` 时锁存，此前已发布过序号为 0 的停止状态时，赋值后再发布一次；不为等待编号推迟停止。首次看到关闭请求时置 `shutting_down`，不清除停止字段。
- `ShuttingDown` 通知由执行器线程在执行循环中首次看到关闭标志时登记一次，按本批的发布顺序能发就发，不在信号处理函数里发布。
- 这些生成逻辑（应答类别和代码的选择、事件的种类和顺序、`seq`、`current_op_id` 和字段不可用的判定、设备状态的推导）写成不依赖 ROS 的代码，用构造的输入测试（[07 验证](07_testing.md)第 1 节）。

**正常关闭（M2–M3）**：规则见 [04 规格](04_spec.md)第 4.7 节“正常关闭”，外壳按下面的方式实现：

- 关闭请求由外壳自己接管：调用 `rclcpp::init` 时传入 `SignalHandlerOptions::None`，不安装 rclcpp 默认的信号处理（默认处理收到信号就关闭通信上下文，之后的通信异常无法与程序自身错误区分），改为外壳自己处理中断信号和终止信号。信号处理函数里只把一个无锁的原子标志置位，不做其他事。
- 执行循环用带超时的单次执行（`spin_once`，超时不超过 100 ms），每轮先处理上一轮回调中锁存的核对日志写入失败（进入停止受理，04 第 4.6 节第 6 项），再查关闭标志，不靠信号唤醒执行器；这一轮直接进入关闭路径，或因异常离开执行循环时，也先处理锁存的失败。04 规定的三个检查点（取下一个事件之前、调用内核之前、每条命令发送之前）都查同一个标志。
- 执行循环外层捕获全部异常，先查有没有关闭请求。没有关闭请求时，按 04 第 4.6 节进入停止受理，进程不退出：执行器还能用时，按第 4.6 节停止受理后的规则继续处理（不再调用内核、不发业务命令，只读查询照常回答，修改请求被拒绝，设备事实照常登记，报警照常），并轮询关闭标志；执行器已经损坏时不再使用它，尽量记下首个原因和不可用的范围，由主线程等待退出信号，操作员按整体停机处理。已经有关闭请求时，只有能确认由通信上下文关闭引起的异常不进入停止受理，其他异常先按第 4.6 节记下停止状态和首个原因（已有的首个原因不变）。走到关闭路径的，都在执行循环返回后由主线程写核实清单，再按 [09 代码规范](09_coding_standards.md)第 2.6 节的顺序退出；不得因异常跳过核实清单；只有核对日志已经停写时跳过，写到一半失败时不再追加，然后照常按同一顺序退出（04 第 4.7 节“核实清单”）。
- 核实清单写完，或因核对日志停写而跳过、中止之后，才关闭通信上下文。所以正常关闭时，通信上下文先于关闭标志失效的情况只在进程被外部强制结束时出现，这时不写核实清单（04 第 4.7 节已知局限）。
- 启动工具收到中断信号后，会先等待各进程退出，超时后升级为终止信号，再超时就强制结束（Humble 默认各约 5 秒，M2 第一次运行时核实）。写核实清单必须在这个时限内完成；不够时在启动文件中放宽这两个时限，不得取消升级。

**启动参数（M2 起）**：规则见 [04 规格](04_spec.md)第 4.3、4.5 节，外壳按下面的方式实现：

- 编排节点在进程入口（`main`）中加锁之后、构造 ROS 节点对象之前，读取 `config/wcs_params.yaml` 和设备配置 `config/devices.yaml`（06 第 8 节）并完成全部校验，所以任何一项失败时，都还没有开放服务、话题或设备通信。文件路径分别用命令行参数 `--wcs-params <路径>`、`--wcs-devices <路径>` 传入；M2–M3 中运行目录另用 `--wcs-log-dir <路径>` 传入（04 第 8 节）：去掉程序名和 ROS 参数后解析，任一参数缺失、重复、缺值、空值，或出现这几个以外的参数时启动失败；`--wcs-params`、`--wcs-devices` 的相对路径按进程的当前目录解析，`--wcs-log-dir` 必须是已存在目录的绝对路径。
- 两个文件的读取和校验都分成两层，都写成不依赖 ROS 的函数，用构造的输入测试（[07 验证](07_testing.md)第 1 节）：读取层只读文件，读不到时报告路径和原因；校验层输入文件内容，YAML 解析失败时报告路径、能得到的位置和原因，字段错误逐项报告参数名和原因；设备配置的校验规则见 06 第 8.2 节。
- 读取、校验、命令行解析、传给内核和登记设备这几步放在 `wcs_server` 包内不依赖 ROS 的静态库 `wcs_server_logic` 中。
- M2–M3 的参数限于 `CoreParams` 的五项（第 4.1 节）和 04 第 4.5 节的两个外壳参数，七项都必须写出。软、硬超时参数从 M4 加入，之前出现时报“本阶段不支持”；其他未定义的参数名一律拒绝，防止拼错的参数名被默默忽略、实际用了默认值。参数文件只能有一个 YAML 文档，顶层是映射，七个参数名直接写在顶层：`nav_max_attempts`、`nav_backoff_sec`、`station_max_attempts`、`station_backoff_sec`、`cancel_timeout_sec` 对应 `CoreParams` 的同名成员，`goal_response_timeout_sec`、`device_poll_period_sec` 由外壳保存；取值只接受不带引号、没有类型标签的十进制整数。
- 取值范围：内核参数必须能用 `int` 表示，两项尝试次数至少为 1，三项时长至少为 0（与 `configure` 的检查一致）；两个外壳参数按 04 第 4.5 节为正整数秒，并检查换算成时长后不越界。
- 校验通过后，在处理第一个事件之前把五项内核参数传给 `Orchestrator::configure`，两个外壳参数由外壳保存，不传入内核。`configure` 仍返回 false 时，报告“内核拒绝启动配置”，不推断是哪个参数（它不给出原因）。
- 以上任一失败都以非零状态退出，不沿用已有参数或默认值。
- 本节只适用于开始处理事件之前的启动阶段：节点构造之后，先创建启动必需的资源（例如设备轮询定时器），再发布初始的 `SystemStatus`、开始处理业务。资源创建失败时报告资源和原因（轮询定时器注明 `device_poll_period_sec`），以非零状态退出（04 第 4.5 节）。开始处理事件之后出现的程序自身错误按 04 第 4.6 节处理，进程不自行退出。

**单实例锁的实现（M2–M3）**：规则见 [04 规格](04_spec.md)第 4.7 节“单实例锁”。启动文件（Python）和编排节点（C++）各自实现，不共享代码（第 3 节），所以锁目录、文件名和域编号的规则都直接写在 04 中，两边逐字照做。

- 两边都用 `flock`，以独占、不等待的方式加锁，打开时带“执行新程序时关闭”的标志，句柄不被子进程继承。这个标志只在子进程执行新程序时起作用，所以两边都不得派生不执行新程序、继续运行的子进程。
- 启动文件用 `os.open` 取得运行单元锁的整数句柄，并在启动进程的整个生命期内保留：整数句柄不会被垃圾回收自动关闭。不得用 `open()` 返回的文件对象持锁，对象被回收时文件会被关闭，锁随之放开。试探编排器锁时打开的句柄，放开后立即关闭。
- 编排节点在进程入口（`main`）中、构造 ROS 节点对象之前加锁：节点对象一构造就会创建 `/rosout`、参数服务等自带端点。拿不到锁就退出。句柄由 `main` 持有到进程结束，不作为节点的成员，因为节点对象析构时进程可能还没有退出。
- 不按“先拉起编排节点、确认持锁后再拉起设备”的顺序启动：启动文件在拉起任何节点之前已经试探过编排器锁，之后被抢先的窗口只剩启动文件试探和编排节点加锁之间；运行单元锁防住了同时启动两套系统，剩下的情形是有人绕过启动文件直接运行编排节点，发生时本次的编排节点启动失败，启动文件关闭整个运行单元。三种情形（试探之后输掉竞争、启动进程先死、旧编排节点已退出但设备还在）在 M2 的集成测试中分别验证。

## 8. 多车与路网（M6）

- 调度层使用拓扑路网（`config/topology.yaml`：节点 + 边），车端使用 Nav2 的栅格地图。
- 交通资源是路网上的节点和边，逐段预约。VDA 5050 订单中只有已预约的部分标为已放行（base），其余作为预览（horizon）。
- **局限**：Nav2 不保证严格沿拓扑边行驶。缓解方式是车端逐个节点导航，每个目标只是下一个节点，全局路径短而贴近边。交通逻辑的正确性在轻量后端上验证（严格沿边行驶），Gazebo 只证明在真实导航下也能工作。

## 9. 仓库目录

```
robot-workspace/
├── README.md
├── docs/                      # 本文档
├── config/                    # devices.yaml、sim_world.yaml、topology.yaml、wcs_params.yaml
├── scenarios/                 # 内核回放场景（YAML），由测试目标 test_scenario_replay 读取，
│                              # 格式见 07 第 3 节
├── tools/                     # wcsctl.py、check_invariants.py、check_transition_coverage.py、
│                              # run_checks.sh、crash_matrix.sh、run_metrics.py
├── .github/workflows/         # 持续集成（M1 起），见 08 第 9 节
└── src/
    ├── wcs_core/              # 内核库 wcs_core + 存储库 wcs_storage
    │   ├── include/wcs_core/
    │   ├── src/
    │   └── test/
    ├── wcs_interfaces/
    ├── wcs_server/
    ├── wcs_robot_agent/       # M5
    ├── wcs_sim/
    ├── wcs_sim_py/
    └── wcs_bringup/
```

目录在对应阶段才创建，不提前建空目录。
