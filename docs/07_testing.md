# 07 验证体系

正确性靠确定性测试证明（L1–L4）。Gazebo 只证明“在接近真实的环境里也能跑”（L5），因为物理仿真每次结果不同，没法稳定复现某个故障时刻。

## 1. 测试分层

| 层 | 测什么 | 工具 | 确定性 | 何时跑 |
| --- | --- | --- | --- | --- |
| L1 单元测试 | 转移表每一行、资源管理、调度、判定表、路网算法、交通预约、死锁检测；内核测试每次 handle 后自动运行不变量检查器（故障注入后的那一次显式豁免）；M2 起外壳的停止受理逻辑（受保护的处理路径、整批预检、停止后的输入处理，04 第 4.6 节）、仿真设备的判断逻辑（04 第 4.7 节）、设备在线、就绪的推出逻辑（03 第 5 节）和对外的应答、事件、状态的生成逻辑（05 第 1.3 节，03 第 7 节）写成不依赖 ROS 的代码，用构造的输入测试 | gtest；Python 包用 unittest（M5 起 pytest） | 完全确定，毫秒级 | 每次推送到 main（CI） |
| L2 场景回放 | 内核接收 YAML 描述的事件序列，每一步比对应答、命令和订单状态，结束时比对最终状态；每一步后运行不变量检查器 | gtest + yaml-cpp | 完全确定 | 每次推送到 main（CI） |
| L3 集成测试 | 真实 ROS2 节点 + mock 导航 + 仿真工作站 + sim_world；端到端订单与故障注入；停止受理分两组验收（04 第 4.6 节）：常规组在全部场景中开启运行时不变量检查器，核对检查调用次数与事件数相符，进入停止受理的次数为 0；专项组用测试专用的组装（不进入生产启动配置）注入一次程序自身错误或重复批次，验证进程存活、恰好进入一次停止受理、之后不再发令、应答类别正确、退出后不自动重启 | bash + wcsctl + check_invariants.py | 基本确定，秒级 | CI（M7 起） |
| L4 崩溃注入矩阵 | 每个命名崩溃点 × 10 次，重启后校验 I1–I7、I9 | crash_matrix.sh | 确定 | 本地；M4 起每个阶段结束时跑 |
| L5 系统测试 | Gazebo 中的真实导航、多车会车、演示 | 演示脚本 + 录像 + run_metrics.py | 不确定，用重复次数统计 | 阶段结束 |

L3 中的命令发送异常测试（04 第 4.5 节）：分开控制服务器收到请求、客户端收到应答、实际执行和结果交付，用受控信号控制先后顺序，不得靠阻塞执行器制造超时；在驱动内注入的故障只证明驱动的处理逻辑，不算真实传输中丢失请求或应答的证据，报告中须标明证据层级。I7 按 04 第 8 节表后说明逐单比对。

启动参数的测试（03 第 7 节，M2）：

- L1：读取层注入文件不存在和读取失败；校验层分别传入空文件、YAML 格式错误、单个字段错误。按错误类别核对报告的路径、位置或参数名和原因；任何失败都不产生可用的配置。逐项测缺失、类型不对、未定义的参数名、本阶段不支持的 M4 参数；按字段测合法下界和它的前一个值（尝试次数 1 和 0，内核时长 0 和 -1，外壳时长 1 和 0），时长另测换算后的上界。用互不相同、且都不等于默认值的合法值启动，核对传给 `configure` 的五项、成功后 `params()` 的值和外壳保存的两项。注入 `configure` 返回 false，核对诊断为“内核拒绝启动配置”、启动失败、节点构造次数为 0。
- L3：分两例。缺参数时，核对诊断、非零退出，以及测试专用的调用记录中节点构造和设备通信入口的调用次数为 0（通信图只作辅助）；节点构造后注入轮询定时器创建失败时，核对报告参数名和原因、没有开始处理业务、非零退出，不要求节点自带的端点从未出现。两例都核对启动文件关闭整个运行单元、不自动重启，退出后两把锁都能重新取得。

设备在线、就绪的测试（03 第 5 节，M2）：

- L1：由检查结果推出事件的逻辑，覆盖首次轮询、上线、离线、没有变化、同一轮既有上线又有离线（离线先投）、遍历顺序固定、检查报错按离线处理、停止受理期间只记录、关闭后不再检查，以及 `device_poll_period_sec` 缺失、类型不对、不是正数、换算后越界和合法的边界值；另用构造的创建失败结果，验证参数合法但轮询定时器创建失败的分支。各失败用例都要报告参数名和原因、启动失败，且不改用默认值。
- L3：在专用的设备状态测试中进行，不跑常规订单流程，与 04 第 4.7 节“一次运行内不单独重启设备”的常规流程隔离。分别正常结束、强制结束设备进程，记下通信图变化、首次检查为假、内核处理离线三个时刻；再按整体停机从初值启动，验证首次上线和就绪。注入检查结果的用例只证明外壳逻辑，不用来测量真实延迟。

对外接口的测试（05 第 1.3 节，M2）：

- L1：应答类别和代码。处理前复制出错、调用内核中出错、预检失败、已调用发送、只启动了定时器、关闭在三个检查点拦截、全部完成、停止与关闭重叠，各自的 `outcome`、`reason_code` 和后缀；代码表的每一项，以及程序自身错误的原因不出现在对外代码中；`ResolveOrder` 的 `new_state`（接受、核验中被拒、已结束被拒、订单不存在）。另覆盖清队列时触发停止、原业务应答被停止覆盖、类别 2、3 清空特有字段、未知值和没有应答；非法的内核枚举值在 L1 直接构造，另验 ROS 收到非法位置值时映射为 UNKNOWN。
- L1：`OrderEvent` 的种类和触发源（内核记录、`RaiseAlarm`、三种外壳报警、`ShuttingDown`），同一批内的发布顺序和 `seq`（包括 05 中的编号示例），`stop_triggering_batch`（触发停止的一次中，内核记录、`RaiseAlarm`、外壳报警和 `SystemStopped` 为 true，`ShuttingDown` 始终为 false），被关闭拦截的一批只压下内核记录和 `RaiseAlarm`；先停后关、先关后停、关闭与停止在同一次处理中三种情形，都逐条比对事件列表、标记和连续序号，命令执行前不得先发布 `RaiseAlarm`；停止后只发布照常的外壳报警和首次关闭通知；`stop_event_seq` 晚于首次停止快照赋值时再发布一次 `SystemStatus`。
- L1：`DeviceStatus` 的 `state` 推导（离线、隔离、持有、未就绪的各种组合）和 `current_op_id`（T24 → V04 → 同次 T03 再分配时只给新导航；装货时车辆为空；隔离车的旧导航离开 `ISSUED` 后为空）；`GetAmr` 受理状态 1–5 的对应（包括发送调用报错、导航以 UNKNOWN 结束）；字段不可用的各条判据，以及发现后进入停止受理；停止受理期间 `online`、`ready` 保持冻结值；`GetOrder` 的合法空值、历史操作号、等待重试期间仍持有的车辆；三个接口 `unavailable_fields` 的精确顺序和占位；FAULT 转人工后迟到结果的原始结果日志。
- L3：停止受理和正常关闭期间四个修改类服务的应答类别，分能收到应答和收不到应答两组；用 `GetAmr` 走一遍解除隔离（受理状态为 2 时按操作流程不提交，不断言服务端拒绝；为 3 且有核实依据时显式带号解除）；在不同时刻订阅 `SystemStatus`（保留最后一条）和 `DeviceStatus`（从下一个完整轮开始），按匹配时点核对，不设送达时限；关闭发生在设备状态发布之前、一轮中途时，分别核对收到零条和实际已发出的前缀。

一次运行、单实例锁和正常关闭的测试（04 第 4.7 节，M2–M3）：

- L1：仿真设备的判断逻辑（`station_sim` 的运行编号核对、操作表和结果码判定，`sim_world` 的运行编号核对、移动判断和日志的三类处理）覆盖 04 第 4.7 节各张表的每一行，包括 TransferCargo 应答为默认值或非法值时按“没有查明”处理、`sim_world` 写日志失败后不再应答。以下各条是 L3，验证真实进程、信号和请求路径。
- 运行编号分三种情形构造输入：设备都还没有绑定时，接受第一个有效编号；只有工作站绑定了 A 时，带 B 的目标被拒绝，不调用 TransferCargo，操作表不变；工作站和 `sim_world` 都绑定了 A 时，另用受控请求直接向 `sim_world` 先发 B、再发 A，B 被拒，A 照常处理。另验证原编号下已在执行的目标照常做完，因编号被拒的目标不进操作表，没有收到异号请求的设备状态不变。
- 单实例锁分三种情形验证：启动文件试探之后、编排节点加锁之前被另一个编排节点抢先；启动进程先被强制结束、停止受理的编排节点还在，第二次启动在拉起节点之前失败；旧编排节点已退出、旧设备还在（锁发现不了，只能靠整体停机第 3 步）。另验证 `ROS_DOMAIN_ID` 为 `00`、`010`、`08` 或超出 0–232 时启动失败，`HOME` 不是绝对路径时启动失败。
- 正常关闭：三个检查点（取下一个事件之前、调用内核之前、每条命令发送之前）各至少覆盖一次，用受控信号控制关闭请求到达的时刻，不靠阻塞执行器；修改类服务的三种应答都要出现；核实清单写出，内容与当时的操作记录一致；关闭期间由通信上下文关闭引起的异常不进入停止受理。
- I6、I7 的离线核对：正常日志判为通过，正常的同号重发不算重复移动；删掉一条中间记录、删掉结束记录、改动总数、删掉设备名单上某台设备的整份日志时，报告把相关部分列为日志不完整，不判为通过；重放引用的记录序号不指向同号同内容的首次判定时，报为异常。

`wcs_core` 的测试目录中直接调用 `Orchestrator::handle` 的只有两处：检查入口 `handle_with_check`（`handle_and_check` 是它只返回结果的简便写法）和豁免入口 `handle_exempt_after_fault_injection`。`wcs_server` 的测试经外壳的处理路径调用内核，直接调用的只有启动参数测试中的一处，用来构造处理过事件之后 `configure` 返回 false 的情形。

## 2. 测试命名

转移表相关的测试名**必须**包含 T 编号，`check_transition_coverage.py` 靠它比对转移表与测试：

```cpp
TEST(OrderTransition, T07_ToSourceNavFailedRetriesExhausted_Fails)
TEST(OrderTransition, T23_CancelLoading_Rejected)
TEST(Invariant, I2_StationHasAtMostOneActiveOrder)
```

格式：`<被测对象>, <编号>_<场景>_<期望结果>`。一个测试同时验证几个编号时，编号连写在开头，例如 `T06T07_ThreeFailuresWithDefaultParams_FailedOnThird`。

V（车辆状态）、E（事件有效性）、A（受理规则）、I（不变量）编号的测试，测试名同样包含对应编号，例如：

```cpp
TEST(Vehicle, V03_CancelTimeout_Quarantined)
TEST(EventValidity, E2_DuplicateResult_Ignored)
TEST(Admission, A4_SameCargoActiveOrder_Rejected)
```

`check_transition_coverage.py` 从测试名取编号的规则：

- 只认名字开头的一串编号，并且紧跟 `_`：`T07_…` 计 T07，`T06T07_…` 计 T06 和 T07。
- 其他位置的编号是在描述场景，不计入：`E3_CancelTimeoutAfterT09_Stale` 只计 E3。
- 开头像编号、后面却不是 `_` 的（如 `T01ToT17_…`、`T26ThenAccepted_…`）不计入，由脚本逐个列出。
- 位数不对的（如 `T7_…`）同样不计入，由脚本列出；开头是 04 中没有的编号（如 `T99_…`）时，脚本报输入错误（退出码 2）。
- 套件 `InvariantPositive` 验证不变量检查器不误报，名字中的编号只说明走过的流程，整个套件不计入。套件改名时，同步修改脚本。
- 名字开头是编号的测试只用 `TEST` 或 `TEST_F`，不用参数化测试 `TEST_P`（位数不对的、禁用的也算），否则脚本报输入错误：参数化测试的实例被过滤掉时，结果中看不出这个编号的情形是否都运行过。
- 编号的覆盖统计和拼写检查只看通过的测试：运行时跳过或禁用的测试不计入编号，名字开头的编号写错了也不报错。上一条关于 `TEST_P` 的限制直接检查源码，对禁用、跳过或没有实例运行的参数化测试同样生效。

## 3. 场景文件格式（L2）

场景文件放在仓库根目录的 `scenarios/`，文件名只用小写字母和下划线，扩展名 `.yaml`。测试目标 `test_scenario_replay` 按清单（`src/wcs_core/test/test_scenarios.cpp` 中的 `SCENARIO_NAMES`）回放场景，清单与目录内容必须完全一致，新增场景时同时登记。目录位置由 CMake 传给测试。

每个场景的测试名是 `Scenarios/ScenarioReplay.Replay/<文件名去掉 .yaml>`，不带规格编号（第 2 节的命名规则不适用）；场景走到哪些编号写在 `covers` 中。场景不计入 C1：C1 只认测试名开头的编号（第 2 节），场景的测试名不带编号；`covers` 只说明场景走过哪些编号，不作为 C1 的证据。

### 3.1 结构

| 位置 | 键 | 说明 |
| --- | --- | --- |
| 顶层（全部必填） | `name` | 场景名称，不能为空，不能全是空白字符（ASCII 空白和全角空格）。用中文写是编写约定，程序不检查 |
| | `covers` | 本场景走到的编号，不能为空、不能重复，只能取 [04 规格](04_spec.md)第 9 节 M1 列中的 T、V、E、A、I 编号 |
| | `initial`、`steps`、`expect_final` | `steps` 不能为空 |
| `initial` | `amrs`（必填） | 列表，每项 `{id, online, ready}`；`online`、`ready` 可省略，默认 `true`；`online: false` 时必须写 `ready: false`（初始离线的设备视同刚登记，不发送任何设备事件；回放步骤中，设备离线期间仍可报告就绪，见 [04](04_spec.md) 第 2.1 节） |
| | `stations`（必填） | 列表，每项 `{id, role, online, ready}`；`role` 必填，取 `LOAD`、`UNLOAD`、`BOTH`（A1 用） |
| | `params`（可选） | 内核参数 `nav_max_attempts`、`nav_backoff_sec`、`station_max_attempts`、`station_backoff_sec`、`cancel_timeout_sec`，没写的用默认值 |
| 步骤 | `event`、`args`（必填） | 事件类型名与字段，见 [03 架构](03_architecture.md)第 4.2 节（M1 不含 `QueryAnswered`、`RecoveryStarted`、`RecoveryFinished`，共十种）；键名与结构体字段同名，除 `note`、`reason` 外全部必填；`StationFinished` 只接受 `op_id`、`code`，不接受 `detail`，回放时 `detail` 为空 |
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
| `RaiseAlarm` | `order_id`（与订单无关写 `""`）、`cause`（规格编号，如 `E4`，取值范围与 `covers` 相同） |

场景只支持带规格编号的报警。不带规格编号的报警（例如设备未登记、定时器编号无法识别）没有对应的写法，会产生这类报警的步骤不能写成场景。

读取比 YAML 本身严格：不允许未知的键和重复的键；布尔值只接受不带引号的 `true`、`false`；整数只接受不带引号、不带正负号的十进制数：单个 `0`，或以 1–9 开头的数字串，数值不能超出 `int` 的范围；空值一律拒绝，空字符串写 `""`；块文字（`|`、`>`）算作字符串；不支持显式 tag（如 `!!str`、`!foo`、`!<?>`）、anchor、alias 和合并键（`<<`，带引号也不行）；一个文件只能有一个文档，必须是不带 BOM、不含 NUL 字节的 UTF-8。

格式错误的定位分两层：

- 结构层（内容能读成 YAML，但不合上面的规则）：写明文件名、第几步、字段和行号；不在步骤中的没有步号，缺少步骤自身的字段时只写步号和行号。显式 tag、anchor、alias 只写文件名和行号；多个文档写文件名和第二个文档的起始行；编码不对、没有内容只写文件名。
- YAML 语法层（yaml-cpp 报错，包括未定义的 alias）：写明文件名和 yaml-cpp 给出的行列。

文件打不开或没有读完整时，只写文件名。

### 3.2 执行与比对

执行顺序：

1. 登记车辆和工作站；有 `params` 时设置内核参数。任一步失败即场景失败。
2. 按文件顺序（先车辆后工作站）让设备上线、就绪。这些是真实的设备事件，不应产生命令和应答。
3. 逐步处理事件。每个事件（包括初始化事件）都经检查入口运行不变量检查器。某个事件没有通过检查（有不变量违反，或 `program_error` 为 true），或某一步比对有差异，就停在那里。
4. 比对 `expect_final`，核对 `covers`（只看步骤中的事件，初始化事件不算）：T、E 编号要在某条事件记录原因的开头出现（`<编号>：`），A 编号要在某次应答原因的枚举名开头出现（`<编号>_`）；V、I 编号只校验格式和范围。声明了没走到算失败，走到了没声明不算。

比对规则：命令的条数、顺序、类型和字段必须完全一致；`RaiseAlarm` 例外，`order_id` 相等，且实际原因以 `<事件类型名>：<cause>：` 开头。

`expect_logged` 表示这个事件**只被记录**。每一步先判定这个事件应当怎样处理，再核对期望和实际结果。

判定只看输入事件和处理前的状态，不看处理结果和记录的原因。规则来自 [04 规格](04_spec.md)第 3.1 节：设备结果缺少操作号或查不到操作时按 E1，否则按 E4 → E5 → E2 → E1 的顺序判断。本表只适用于场景能写出的合法结果码；结果码不是合法取值时，先按 04 第 3.1 节和 09 第 2.5 节处理，非法导航结果不会进入本表的 E1 或 V04 判断。下表从上到下取第一个成立的行：

| 输入 | 处理前的状态 | 应当怎样处理 |
| --- | --- | --- |
| 设备结果 | 缺少操作号，或查不到操作（E1） | 只记录：`过期` |
| 设备结果 | 操作为 `ABANDONED`（E4） | 只记录：`已放弃` |
| `NavFinished` | 操作所属的订单是终态，且有车辆为 `QUARANTINED`、隔离操作号等于输入的操作号（E5） | 解除这台车的隔离（V04） |
| 设备结果 | 操作所属的订单是终态（E5） | 只记录：`已结束` |
| 设备结果 | 操作已有终结结果（E2） | 只记录：`重复` |
| 设备结果 | 操作不是订单的当前操作，或不处于 `ISSUED`（E1） | 只记录：`过期` |
| `TimerFired` | 按编号格式（[03 架构](03_architecture.md)第 4.3 节）得到的订单存在，且代次与订单的代次不同（E3） | 只记录：`过期` |
| 其余情况、其他事件 | | 不被拦截 |

判定之后，按写没写 `expect_logged` 分别核对：

| 应当怎样处理 | 写了 | 没写 |
| --- | --- | --- |
| 只记录 | 种类必须与判定相同，并且这一步符合下面“只记录的核对” | 算差异 |
| 解除隔离 | 写哪一种都算差异 | 必须符合下面“解除隔离的核对” |
| 不被拦截 | 写哪一种都算差异 | 任何一条记录的原因都不能以下表的开头开始（不论事件类型） |

| 取值 | 记录原因的开头 | 可用于 |
| --- | --- | --- |
| `重复` | `E2：重复` | `NavFinished`、`StationFinished` |
| `过期`（设备结果） | `E1：过期` | `NavFinished`、`StationFinished` |
| `过期`（定时器） | `E3：过期` | `TimerFired` |
| `已放弃` | `E4：` | `NavFinished`、`StationFinished` |
| `已结束` | `E5：` | `NavFinished`、`StationFinished` |

只记录的核对，全部成立（命令由 `expect_commands` 比对）：

1. 恰好一条记录，触发源是本事件，订单状态前后相同，变更集中没有任何状态变更；
2. 记录的原因以上表的开头开始，`过期` 按事件类型只认一种；
3. 记录关联的订单正确：设备结果是操作所属的订单，定时器是编号中的订单，前后状态都等于该订单处理前的状态；查不到操作时，记录不带订单号和状态。

解除隔离的核对，全部成立：

1. 第一条记录的原因以 `E5：` 开头，触发源是 `NavFinished`，关联操作所属的订单，前后状态都等于该订单处理前的状态；
2. 处理后这台车仍在车辆表中、不再是 `QUARANTINED`，并且在变更集中；
3. 其余记录都是调度：触发源为 `SchedulePoll`，订单由 `QUEUED` 到 `TO_SOURCE`，原因以 `T03：` 开头；
4. 变更只属于第 3 条中的订单：变更的订单、操作、持有关系都是它们的；除解除隔离的车外，变更的车辆处理后由它们持有；订单序号没有变更；
5. 解除隔离的车，以及处理后由第 3 条中的订单持有的车，在线、就绪标志都与处理前一致。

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

README 和对外文档中的每一条能力声明、每一个数字，都必须对应下表的一行。没有对应行的不写。“实测后填”的数字只能来自实际运行。“阶段”一列是开始有证据的阶段，尚未到达的阶段只是计划，对外不写。

| 编号 | 声明 | 阶段 | 证据 | 复现 |
| --- | --- | --- | --- | --- |
| C1 | [04 规格](04_spec.md)第 9 节 M1 列中的每个 T、V、E、A、I 编号都有通过的测试 | M1 | 通过的测试中，名字开头的编号（第 2 节）覆盖 M1 列的全部 T、V、E、A、I 编号 | `colcon test` + `tools/check_transition_coverage.py`，步骤见 [08](08_build_and_run.md) 第 7.1 节 |
| C2 | `wcs_core` 内核库（`src/` 和 `include/wcs_core/`）行覆盖率 97.2%（3129 / 3218 行） | M1 | lcov 汇总的 `lines` 一行，提交号和环境见第 7 节中最近一次列出该数字的记录 | [08](08_build_and_run.md) 第 7.2 节 |
| C3 | 崩溃后不重复装卸 | M4 | 崩溃矩阵中 I6、I7 的违反次数（实测后填，目标 0） | `tools/crash_matrix.sh` |
| C4 | 结果丢失、设备卡死、设备重启都能正确处理 | M4–M5 | F4、F5、F9 的场景与集成测试 | L2 + L3 |
| C5 | VDA 5050 消息符合官方 schema | M5 | 车端发出的全部消息通过 jsonschema 校验 | pytest |
| C6 | Modbus 握手幂等 | M5 | 重复写同一序号，PLC 日志中执行次数为 1 | pytest |
| C7 | 多车运行无冲突 | M6 | I8 违反次数；safety_monitor 记录的最小车间距（实测后填） | L2 + L5 |
| C8 | 吞吐、等待时间、死锁解除率 | M6 | run_metrics.py 从 events 表计算 | `tools/run_metrics.py` |
| C9 | 在干净环境（CI 使用的 `ros:humble` 容器）中，按 08 的步骤能从源码构建并通过全部测试 | M1 起 | GitHub Actions 中推送到 main 的运行记录与日志；仓库公开后在 README 加状态徽章 | `.github/workflows/ci.yml`，步骤见 [08](08_build_and_run.md) 第 9 节 |
| C10 | `wcs_core` 的全部 gtest 在 AddressSanitizer（含泄漏检查）和 UndefinedBehaviorSanitizer 下通过，没有报告 | M1 | 08 第 7.3 节命令的 Summary 行和 C1 结论，提交号和环境见第 7 节中最近一次列出该结果的记录；CI 中 `sanitizer` 作业（原名 `wcs_core_sanitizer`）的运行记录 | [08](08_build_and_run.md) 第 7.3 节；CI 见 08 第 9 节 |

C1 的范围：

- C1 说明每个编号至少有一个通过的测试，名字开头的编号（第 2 节）中有它；不说明该编号的每个分支都测到，也不说明断言是否充分。
- T13、T19 在 M1 只实现部分分支（04 第 9 节），测试名分不出走的是哪个分支。M4 加入“判定无法确定”和“硬超时”分支后，这两个编号在 C1 中仍会显示为已覆盖，新分支要另行核对。
- M1 列中没有编号的事项不在 C1 内，要另有证据。“超时（4.4 节）”在 M1 只有退避定时器和取消超时，证据是以下通过的测试：退避时长取自参数（`NavResult.T06_ConfiguredBackoff_UsedInStartTimer`，以及装卸与导航取不同参数值的 `StationResult.T11_LoadRejectedAttemptsLeft_WaitingRetry`、`StationResult.T18_UnloadRejectedAttemptsLeft_WaitingRetry`）；到期后用新操作号重发（`Timer.T06_BackoffFired_NavSourceReissuedNewOpId`、`Timer.T11_BackoffFired_LoadReissuedNewOpId`、`Timer.T15_BackoffFired_NavDestReissued`、`Timer.T18_BackoffFired_UnloadReissued`）；过期的定时器只记录（`EventValidity.E3_SameBackoffTimerTwice_SecondStale`、`EventValidity.E3_SameLoadBackoffTimerTwice_SecondStale`、`EventValidity.E3_SameNavDestBackoffTimerTwice_SecondStale`、`EventValidity.E3_SameUnloadBackoffTimerTwice_SecondStale`、`EventValidity.E3_CancelTimeoutAfterT09_Stale`）；取消超时的时长取自参数（`Cancel.T08_ConfiguredCancelTimeout_UsedInStartTimer`），到期按 T24 处理（`Timer.T24_CancelTimeout_CanceledStationsReleasedAlarm`）。这些测试改名或删除时 C1 发现不了，阶段验收时按名字核对。

C10 的范围：

- 只说明测试执行到的代码路径上没有检测到内存错误、泄漏和未定义行为，不说明没有执行到的代码。
- 不包括 yaml-cpp 内部（系统中预编译的库，没有插桩），不包括数据竞争（ThreadSanitizer，见 [status.md](status.md) Q35）。

## 6. 量化实验（M6–M7）

用轻量后端（不开 Gazebo）运行，固定随机种子；报告中给出不同种子之间的波动。结论如果是“差别不大”，照实写。

| 编号 | 自变量 | 观察指标 | 设置 |
| --- | --- | --- | --- |
| X1 规模 | 车数 2 / 4 / 6 / 8 | 吞吐（单/小时）、平均与 P95 等待时间、死锁次数 | 每组 50 单 × 3 个种子 |
| X2 调度策略 | 严格先进先出、有界跳过先进先出 | 平均与最大等待时间 | 同上 |
| X3 死锁解除 | 开、关 | 完成率、卡死次数 | 同上 |
| X4 恢复 | 崩溃点 | 恢复耗时 P50 / P95、重复执行次数 | 每个点 10 次 |

## 7. 测试结果

每完成一个阶段，在这里记录：日期、提交号、环境、运行的命令、结果、发现并修复的问题。

| 日期 | 提交 | 范围 | 结果 |
| --- | --- | --- | --- |
| 2026-11-30 | `cb75eccbff748772b2f0a68a6ba2db5b13a72a59` | M1：`wcs_core` 的 L1 单元测试和 L2 场景回放。Ubuntu 22.04，GCC 11.4.0，lcov 1.15-1；命令见 [08](08_build_and_run.md) 第 7.1、7.2 节 | 768 项全部通过（gtest 615 项），编译警告 0 条；C1：48 个编号全部有测试；C2：行覆盖率 97.0%（3066 / 3160），函数覆盖率 100.0%（241 / 241，仅供参考）；没有发现需要修复的问题。未运行节点和仿真 |
| 2026-12-05 | `a34ac1e22d976e745c172f904a184a3e9c47b44c` | M1：`wcs_core` 的 L1 单元测试和 L2 场景回放。Ubuntu 22.04，GCC 11.4.0，lcov 1.15-1；命令见 [08](08_build_and_run.md) 第 7.1、7.2 节 | 768 项全部通过（gtest 615 项），编译警告 0 条；C1：48 个编号全部有通过的测试，正常构建和覆盖率构建各核对一次；C2：行覆盖率 97.0%（3066 / 3160），函数覆盖率 100.0%（241 / 241，仅供参考），统计范围改用工作区的绝对路径限定；修复了 C1 核对脚本对测试结果、测试源码和规格表格的校验（见 [status.md](status.md) 任务 1.9），被测代码没有变化。未运行节点和仿真 |
| 2026-12-08 | `31f79425ce9cb72cf3d743abc2a56f660f62a1bc` | M1：`wcs_core` 的 L1 单元测试和 L2 场景回放，以及 Sanitizer 构建。Ubuntu 22.04，GCC 11.4.0，lcov 1.15-1；命令见 [08](08_build_and_run.md) 第 7.1、7.2、7.3 节 | 769 项全部通过（gtest 616 项），编译警告 0 条；C1：48 个编号全部有通过的测试，正常构建、覆盖率构建和 Sanitizer 构建各核对一次；C2：行覆盖率 97.1%（3069 / 3160），函数覆盖率 100.0%（241 / 241，仅供参考）；Sanitizer 构建：gtest 616 项全部通过，没有 AddressSanitizer、LeakSanitizer、UndefinedBehaviorSanitizer 报告，编译警告 0 条；CI 的 `wcs_core_sanitizer` 作业在运行 #5 中通过，临时分支上故意加入的有符号溢出和内存泄漏两个探针在运行 #6 中被检测出来；没有发现需要修复的问题。未运行节点和仿真 |
| 2026-12-10 | `2d808b7489258a82132980a67d76ddfb6eb774f3` | M1 阶段验收：`wcs_core` 的 L1 单元测试和 L2 场景回放、覆盖率构建、Sanitizer 构建，以及新克隆的干净构建。Ubuntu 22.04.5，GCC 11.4.0，cmake 3.22.1，lcov 1.15-1，cppcheck 2.7-1；命令为 `tools/run_checks.sh` 的 `clean`、`coverage`、`sanitizer`（[08](08_build_and_run.md) 第 8、7.2、7.3 节） | 干净构建：781 项全部通过（gtest 628 项），跳过 0，编译警告 0 条，tools 单元测试 125 项通过；C1：48 个编号全部有通过的测试，正常构建、覆盖率构建和 Sanitizer 构建各核对一次；C2：行覆盖率 97.2%（3129 / 3218），函数覆盖率 100.0%（243 / 243，仅供参考）；Sanitizer 构建：639 项全部通过（gtest 628 项加 11 个测试目标），跳过 0，没有报告；该提交的 CI 运行 #26 两个作业通过。阶段验收中整体审查发现的问题已在任务 1.14 中修复（见 [status.md](status.md)）。从该提交到 v0.1 标签之间的提交只改工作流注释和文档。未运行节点和仿真 |
