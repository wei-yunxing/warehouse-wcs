# 项目状态

本文件记录项目的当前进度。每完成一个模块任务后更新，保证下一次开发能从这里接上。

## 1. 当前阶段

**M1 核心引擎（纯 C++）**

| 项目 | 内容 |
| --- | --- |
| 阶段目标 | 建立 `wcs_core` 包，按 [04 规格](04_spec.md)实现订单状态机、车辆状态、资源管理、调度和测试；不依赖 ROS |
| 前置工作 | **开始任务 1.1 之前，先完成第 2 节的规格修订任务 R1–R10**（R1–R10 已全部完成，2026-11-11） |
| 本阶段范围 | 第 2 节规格修订任务，以及第 3 节 M1 任务清单 |
| 本阶段不做 | 任何 ROS 节点和接口（M2）；数据库与恢复（M4）；[04 规格](04_spec.md)第 9 节中不属于 M1 列的内容 |
| 完成标准 | 两张任务清单全部完成；`colcon test --packages-select wcs_core` 全部通过；[04 规格](04_spec.md)第 9 节“M1”列中的每一项都有实现和测试 |

## 2. 规格修订任务（开始 M1 编码前完成）

规格审查后，[04 规格](04_spec.md)已经修订（转移表扩展为 T01–T29，新增车辆状态 V01–V05、事件有效性规则 E1–E6、受理规则 A1–A6、不变量 I9、各阶段生效范围）。下面的任务把其余文档同步到修订后的规格。**以 04 为准**；发现 04 本身有问题，按规格修改流程提出，不要自行改 04。

| # | 文件 | 修改内容 | 状态 |
| --- | --- | --- | --- |
| R1 | [05_interfaces.md](05_interfaces.md) | `ResolveOrder.srv` 增加 `bool device_stopped`（3.5 节）；新增 `ReleaseAmr.srv`（服务名 `/wcs/release_amr`，请求：`amr_id`、`note`；应答：`accepted`、`reason`），用于 V04 的人工解除车辆隔离；`StationOperation.action` 的目标增加 `string amr_id`，说明货物装到或卸自哪台车；`QueryOperation` 补一句“答复受 04 规格 E1 约束”；名称一览表同步 | 已完成（2026-11-10）。`ResolveOrder` 增加 `device_stopped`；新增 `ReleaseAmr.srv` 及名称一览表、1.2 节条目；`StationOperation` 目标增加 `amr_id`（注明 Modbus 驱动不下发）；`QueryOperation` 补 E1 说明 |
| R2 | [06_data_model.md](06_data_model.md) | `operations`：操作号改为新格式（04 第 1.1 节）；增加 `round`、`first_issued_at`（硬超时起点）；`status` 增加 `ABANDONED`；`orders`：增加 `current_round`、`next_op_seq`、`timer_generation`；新增 `vehicles` 表（`amr_id`、`state`、`online`、`ready`、`quarantine_op_id`），说明隔离车辆记录在 `vehicles` 而不是 `resources`；用部分唯一索引保证同一 `cargo_id` 最多一个活动订单（I9）；修正“`resources` 主键守住了 I1、I2、I8”的表述，改为“只保证一个资源最多一行占用，跨表一致性由检查器验证” | 已完成（2026-11-10）。`orders` 增加 `current_round`、`next_op_seq`、`timer_generation`；`operations` 改新操作号格式并增加 `round`、`first_issued_at`、`ABANDONED`；新增 `vehicles` 表；增加 I9 部分唯一索引；修正 `resources` 的保证范围表述。`schema_version` 仍为 1（数据库到 M4 才实现，尚无已存在的库） |
| R3 | [03_architecture.md](03_architecture.md) | 4.2 事件表增加 `ReleaseAmrRequested`、设备就绪状态事件；4.3 `SendStationOp` 增加 `amr_id`；新增“回调中禁止同步等待：ROS 与网络请求一律异步发起，结果作为后续事件进入内核”；新增“错误出口”：持久化失败时不执行命令并退出、命令发送失败作为失败事件进入内核、不变量违反时测试立即失败且运行时停止处理该订单并报警；第 7 节锁的表述改为“业务内核不使用锁；跨线程通信队列（事件队列、驱动命令队列）可以封装同步，且不得共享可变业务状态” | 已完成（2026-11-10）。事件表增加 `ReleaseAmrRequested`、`DeviceReadyChanged`，`ResolveRequested` 补 `device_stopped`、`note`，`TimerFired`/`StartTimer` 补代次；`SendStationOp` 增加 `amr_id`；第 6 节新增“错误出口”并修正对 04 恢复流程的引用（第 5 节改为第 7 节）；第 7 节改写锁的规则并新增“回调中禁止同步等待”。无法确认是否送达的命令在 M2、M3 的处理记为待决事项 Q13 |
| R4 | [09_coding_standards.md](09_coding_standards.md) | 2.3 节锁规则按 R3 的表述修改；增加“回调中禁止同步等待（如等待 future、阻塞式服务调用）”；异常规则补充：捕获异常后按 03 的错误出口处理，不等于继续运行 | 已完成（2026-11-10）。2.3 节：锁规则与 03 逐字一致，新增“回调中禁止同步等待”，异常规则补充错误出口；2.5 节：违反不变量时补“并报警”；第 6.3 节提交信息例子去掉旧编号范围 |
| R5 | [02_requirements.md](02_requirements.md) | NFR-03 改为：“`wcs_core` 内核库不包含任何 ROS 头文件、不依赖 ROS 运行时，可以用 ament_cmake / colcon 构建；场景回放器属于测试目标，不属于内核库”；F3 分为装货前（失败并释放资源）和装货后（转人工）两种；FR-01 引用受理规则 A1–A5；FR-03 补充取消超时时车辆隔离；FR-04 补充人工核验必须确认设备已停止；新增 FR-16：解除车辆隔离；NFR-01（02 第 29 行）的不变量编号范围，原写 I1–I8：要对照 04 第 9 节和相关规则确定应包含哪些不变量，不要一律替换成 I1–I9 | 已完成（2026-11-10）。NFR-03、F3、FR-01、FR-03、FR-04 按任务修改，新增 FR-16；NFR-01 改为 I1–I9 并注明各自从 04 第 9 节规定的阶段起生效。经用户批准另改：F2（被拒计入尝试次数）、F5 与 FR-08（硬超时区分装卸和导航）、FR-03 验收加 T24、T25、T29、FR-04 写全 T26 的两种拒绝原因 |
| R6 | [07_testing.md](07_testing.md)、[08_build_and_run.md](08_build_and_run.md) | C1 改为“04 规格第 9 节 M1 列中的每一项都有测试”；测试命名与场景示例中的操作号改为新格式（如 `ORD-000001-01-NAV_SOURCE`）；场景示例补上 E 规则相关的用例（重复结果、过期定时器）；07 第 12 行 L4 重启后校验的不变量范围（原写 I1–I7，可能有原因）和 08 第 99 行 `check_invariants.py` 校验的不变量范围（原写 I1–I8）：要对照 04 第 9 节和相关规则确定应包含哪些不变量，不要一律替换成 I1–I9 | 已完成（2026-11-10）。07：C1 改为 04 第 9 节 M1 列，证据覆盖 T、V、E、A、I 编号，第 2 节补 V、E、A、I 的命名规则；场景示例操作号改新格式并新增 E2、E3 示例（含 `expect_logged` 字段）；L4 校验范围改为 I1–I7、I9。08：`check_invariants.py` 改为“外部校验 I6、I7；M4 起增加 I1–I5、I9（I8 由内核检查器负责）”；经用户批准另改 `wcsctl`：`resolve` 增加 `--device-stopped`，新增 `release-amr`。任务 1.9 的脚本是否检查 V、E、A、I 编号，到 1.9 时由用户决定 |
| R7 | [10_glossary.md](10_glossary.md)、[docs/README.md](README.md) | 编号约定改为 T01–T29、I1–I9，并新增前缀 E（事件有效性）、A（受理规则）、V（车辆状态）；术语表增加：终结结果、轮次、尝试次数、代次、车辆隔离、已放弃的操作；10_glossary.md 第 33 行“不变量”的定义由 I1–I8 直接改为 I1–I9（这是不变量的定义，不涉及阶段）；第 30 行“软超时 / 硬超时”的说明按 04 第 4.4 节改为区分导航和装卸 | 已完成（2026-11-10）。README：04 的内容说明与编号约定改为 T01–T29、I1–I9，新增 V、E、A 前缀；术语表：新增终结结果、轮次、尝试次数、代次、车辆隔离、已放弃的操作，第 30、33 行按批准修改。经用户批准另改：术语表“人工核验”补“确认相关设备已停止”，编号约定补 Q1–Q13（不补 R，修订任务做完即不再需要） |
| R8 | 根目录 [README.md](../README.md) | 顶部增加“当前状态”表，分为“已实现 / 开发中 / 计划”三栏；首段“保证不重复装卸、不丢货”改为“目标是在明确的故障模型和设备契约下验证……”；“核心设计”表增加“阶段”一列；转移表数量等数字与 04 一致 | 已完成（2026-11-10）。首段改为“目标是在明确的故障模型和设备契约下验证……”；新增“当前状态”表（已实现 / 开发中 / 计划）；“核心设计”表增加“阶段”列；文档表中 04 的说明补 T01–T29、I1–I9。经用户批准另改：系统组成图补“解除车辆隔离”，“已知局限”补“不检查货物是否真在取货站”“设备答复被视为可信”。阶段切换时需同步更新 README 的“当前状态”表 |
| R9 | [02_requirements.md](02_requirements.md)、[03_architecture.md](03_architecture.md)、[05_interfaces.md](05_interfaces.md)、[06_data_model.md](06_data_model.md)、[08_build_and_run.md](08_build_and_run.md)、[09_coding_standards.md](09_coding_standards.md)、[10_glossary.md](10_glossary.md)、[docs/README.md](README.md)、[adr.md](adr.md)、status.md | A 级，同步已有规格；其中 ADR-02 为 C 级，已获作者批准。行号以登记时（2026-11-11）为准，施工时按内容定位。（1）05 第 167 行：查询答复改为“遵守 04 第 3.1 节的事件有效性规则”，不在 05 中自行列举分类；（2）10 第 30 行“硬超时”：导航类改为“先请求取消；收到已取消结果后按导航失败处理；取消超时按 T27、T28 处理”，注明软超时和硬超时都从 M4 起生效；（3）02 第 47 行 F3 末句改为“装卸操作返回 FAULT 时直接转人工核验（T13、T19）；导航查询得到 FAULT 时按 04 第 5 节处理（M4）”；（4）02 第 52 行 F8、05 第 41 行字段注释：补上“且参数完全相同”，参数不同时拒绝（A5）；（5）02 第 50 行 F6 改为“上线后按 04 第 5 节重新处理当前操作”，02 第 73 行设备契约第 4 条补“确认取消完成后再重发；取消超时时不重发”；（6）03 第 7 节线程表拆分为“M1：测试程序串行调用内核，不涉及 ROS”和“M2–M4：ROS2 单线程执行器”；（7）03 第 69 行 ChangeSet 注释、06 第 112 行事务规则：在列举的变更里补上“车辆状态”；（8）03 第 4.3 节：说明外壳根据 op_id 关联的订单取得 order_id，用来构造 StationOperation 目标（SendStationOp 命令不新增字段）；（9）08 第 102 行改为“比对 04 第 9 节 M1 列的 T、V、E、A、I 编号与测试名”，与 07 第 132 行一致；08 第 101 行补一句“I1–I4、I9 从 M1 起由内核测试检查”；（10）docs/README.md 第 36 行改为不写范围的“Q 编号”，以后新增待决事项时不用再改这里；（11）adr.md ADR-02 的“理由”改为“业务状态只由一个线程修改，业务代码不需要锁；只有跨线程通信队列（事件队列、驱动命令队列）在内部封装同步，且不共享可变业务状态。”，“决策”一行不变；（12）在 03 第 173 行和 09 第 101 行（违反不变量的说法）后面注明“运行时策略见 Q15”；（13）status.md 的 Q13、Q8 补充、新增 Q15、Q16 和第 2 节完成标准补句，已随本任务的登记完成 | 已完成（2026-11-11）。12 条按内容定位逐条修改，涉及 02、03、05、06、08、09、10、docs/README.md、adr.md；其中 docs/README.md 的编号约定写作 `Qxx`，第 12 条的 Q15 写为指向 status.md 的链接；第 8 条的句子为“`SendStationOp` 不携带 order_id：外壳根据 op_id 关联的订单取得 order_id，填入 `StationOperation` 目标” |
| R10 | [04_spec.md](04_spec.md)、[01_overview.md](01_overview.md)、[03_architecture.md](03_architecture.md)、[05_interfaces.md](05_interfaces.md)、[06_data_model.md](06_data_model.md)、status.md | B 级，改变 04 的规则：需先按规格修改流程把方案写进待决事项，经审查和作者批准后才改文档。（1）受理检查顺序：现在 A4 排在 A5 之前，订单还在执行时，同一请求的原样重发会被 A4 拒绝，到不了 T02。改为按 A6 → A3 → A5 → A1 → A2 → A4 的顺序检查（先判断是否在恢复中、请求号是否为空，再做幂等判断，最后检查站点和货物）。编号不变，只改第 3.2 节的检查顺序说明；（2）事件有效性规则的优先级：在第 3.1 节写明，对设备结果事件按 E4 → E5 → E2 → E1 的顺序判断，命中一条即停：已放弃的操作报警（E4）；终态订单只记录，隔离车辆的旧导航结果按 V04 处理（E5）；已有终结结果的操作记为“重复”（E2）；其余不满足条件的记为“过期”（E1）；（3）04 第 224 行、01 第 70 行、03 第 23 行的“M1–M4 直连 Nav2”：改为“M2–M4 导航设备按 Nav2 接口接入（M2 为虚拟设备，M3 起为 Nav2）；M1 只在测试中模拟导航事件”（03 第 23 行的系统图按其措辞相应调整）。经用户批准扩展：第（2）条同步 04 第 5 节第 220 行，并给 E5 的例外补“当前仍处于隔离”；第（3）条增加 05 第 3 行。审查后追加：（2）增加 E2 补充说明，06 的 `operations` 表增加 `terminal_result`（A 级，随 R10 一起做）；（3）01 第 70 行的实现列和阶段列同时补齐 | 已完成（2026-11-11）。作者批准 Q17–Q19 的最终方案（第 6.1 节）后，按最终文字修改：04（3.2 节检查顺序与追加说明、3.1 节判断顺序与 E2 补充说明、E5 改后文字、E4 措辞、第 5 节查询答复与导航接入的阶段表述）、01 第 70 行（实现列、协议列、阶段列）、03 系统图、05 第 3 行；06 的 `terminal_result` 已先行增加（A 级） |

R1–R8 完成标准：用 `grep -rnE "T01[–-]T23|I1[–-]I8" docs README.md` 检查，不再有旧的编号范围（本文件中对旧范围的描述除外）；另外人工搜索 I8、T23，检查中文写法的旧范围；各文档对同一事物的说法与 04 一致。

R1–R8 的修改已落地；最终交叉审查发现的问题由 R9、R10 处理。R9 完成标准：用 grep 确认上述行已修改，R1–R8 的检查命令仍无旧编号范围。R10 按规格修改流程执行。

## 3. M1 任务清单

| # | 任务 | 规格 | 状态 | 说明 |
| --- | --- | --- | --- | --- |
| 1.1 | 建立 `wcs_core` 包（ament_cmake，内核库不依赖 ROS），配好 gtest | NFR-03 | 已完成（2026-11-11） | `src/wcs_core/`：package.xml（lint 与 gtest 仅 `<test_depend>`）、CMakeLists.txt（静态库 `wcs_core`，开启 PIC，不链接任何库；cpplint、cppcheck 单独调用）、占位库 `library_info` 与 1 个占位测试（任务 1.2 加入真实代码后删除占位文件）。lint 配置见 09 第 2.4 节，Q1 已决定，许可证相关事项见 Q22 |
| 1.2 | 领域类型：订单状态、车辆状态、操作类型、操作状态（enum class）；订单、操作、车辆结构；事件与命令（std::variant）；操作号生成（订单内序号、轮次、尝试次数） | 04 第 1、2、4 节；03 第 4 节 | 已完成（2026-11-11） | 新增 `enums.hpp/.cpp`（8 个 `enum class`，含 `TerminalResult`；`op_type_name`）、`models.hpp`（`Order`、`Operation`、`Vehicle`）、`events.hpp`（10 个事件 + `Event` variant）、`commands.hpp`（6 个命令 + `Command` variant）、`ids.hpp/.cpp`（`make_order_id`、`make_op_id`）；24 个测试。M4 才用的事件和命令（`QueryAnswered`、`RecoveryStarted`、`RecoveryFinished`、`QueryOp`、`CancelAllNav`）未定义；`ChangeSet`、`Reply`、`HandleResult`、`Snapshot` 留给 1.5。结构体不含时间字段（内核不读时钟）；“等待重试”不是状态，由“没有 `ISSUED` 的当前操作”表示；`idempotent` 由 `OpType` 推出，不存字段。订单序号超过 999999 时 `make_order_id` 返回空（04 第 1.1 节只规定 6 位，为本任务的解释） |
| 1.3 | 订单状态转移：按转移表实现，非法转移返回错误；表驱动测试，测试名带 T 编号 | 04 第 9 节 M1 列中的 T 编号 | 已完成（2026-11-11） | 新增 `order_transition.hpp/.cpp`：纯函数 `decide_transition(当前状态, 事件, 条件)`，返回 `TransitionResult`（T 编号、种类 `TRANSITION / NO_CHANGE / REJECTED / ILLEGAL`、下一状态、拒绝原因）；覆盖 T01–T26、T29，T13、T19 只做 FAULT 和"尝试用尽"分支，T27、T28 未做（M4）。只做判断，不做动作：动作由 1.5（T01–T03）、1.6（T04–T29）按返回的 T 编号执行，条件（尝试是否用尽、有无进行中的导航、是否持有取货站、能否调度）由它们算出后传入。52 个测试（`test_order_transition`）。人工核验先检查 `device_stopped`（T26），再看货物位置；货物位置为 `UNKNOWN` 返回 `ILLEGAL`（Q23）；T21、T22 忽略 `abort`（Q23）；终态订单的取消或核验返回"订单已结束"，非人工核验状态的核验返回"不在人工核验状态"，两者没有 T 编号。Q23 落地后（2026-11-15）：人工核验时货物位置为 `UNKNOWN` 不再返回 `ILLEGAL`，货在 AMR 或放货站却带 `abort` 不再被忽略，三者均按 T26 拒绝，新增拒绝原因 `CARGO_LOCATION_UNSPECIFIED`、`ABORT_NOT_AT_SOURCE`；检查顺序为设备已停止 → 货物位置 → abort 与取货站持有；未定义的内核枚举值仍返回 `ILLEGAL`；`test_order_transition` 由 52 个变为 53 个 |
| 1.4 | 资源与车辆管理：工作站全有或全无申请、只能由持有者释放；车辆状态 V01–V05 | ADR-05、I1、I2、V01–V05 | 已完成（2026-11-13） | 新增 `resource_manager.hpp/.cpp`（`ResourceManager`、`ResourceResult`、`HeldResources`）和 `models.hpp` 中的 `Station`；68 个测试（`test_resource_manager`）。设备登记（车辆和工作站的编号全局唯一）；在线与就绪标志（V05、E6，离线不改 ready，见 Q24）；`is_amr_available` / `is_station_idle`（04 第 6 节）；`try_acquire_all`（先检查后一次性写入，全有或全无，ADR-05、V01）；`release_station`、`release_amr`、`release_all`（V02），只有持有者能释放；`quarantine_amr`（V03）、`release_quarantine_by_nav_result`（V04，操作号须与本次隔离记录的一致）、`release_quarantine_by_operator`（V04）。业务错误用 `ResourceResult` 返回，失败时不改任何状态。持有者表、车辆状态、`quarantine_op_id` 同时修改，一致性由 1.7 验证（I1）。只提供状态操作，谁在什么时候调用留给 1.6：`quarantine_amr` 只处理 AMR，工作站由调用方另行释放；是否为导航终结结果由 1.6 判断（E5）。工作站标志是否持久化见 Q25 |
| 1.5 | `Orchestrator::handle` 骨架：受理规则 A1–A5、提交幂等、严格先进先出调度、一次性锁资源、生成操作号、发出导航命令 | FR-01、FR-07、T01–T03、A1–A5 | 已完成（2026-11-13） | 补充：A1 需要知道站点能装货还是能卸货（站点角色），任务 1.2、1.4 的类型中都没有存放它的字段；开始前决定：给 Station 增加字段，或另建配置结构。开始于 2026-11-13，分三批：批次一为结果类型、`Orchestrator` 的登记与查询函数和事件分派（十种事件先全部走"尚未实现"处理）；批次二为受理 A3→A5→A1→A2→A4 与 T01、T02；批次三为调度 T03 与设备事件。已决定：站点角色由 `Orchestrator` 单独保存（`StationRole`，登记时检查），不改 `Station`；调度轮询只在 04 第 6 节列出的时机触发。本任务**包含**设备上线、离线、就绪事件的处理（E6、V05），原先归在 1.6。`Snapshot`、`restore` 推迟到 M4，不在 1.5 定义。批次一已完成（2026-11-13）：新增 `handle_result.hpp/.cpp`（`EventRecord`、`ChangeSet`、`ReplyReason`、`Reply`、`HandleResult`、`reply_reason_text`）、`orchestrator.hpp/.cpp`（`StationRole`、`Orchestrator`：`add_vehicle`、`add_station`、`handle`、查询函数、十种事件的分派），`enums` 追加 `is_terminal`；31 个测试（`test_orchestrator`）。十种事件目前全部走“尚未实现”处理：留下一条事件记录和一条 `RaiseAlarm`，服务请求得到被拒绝的应答，不修改订单、操作、资源、车辆。批次二已完成（2026-11-13）：`OrderSubmitted` 换成真实处理，按 A3→A5→A1→A2→A4 检查，T01、T02 经 `decide_transition` 判定；被拒绝的提交只回应答；T02 写一条前后状态相同的事件记录；受理后订单停在 `QUEUED`（调度在批次三）；`ReplyReason` 追加 `INTERNAL_ERROR`（转移判断与受理检查不一致时报警并拒绝）；`test_orchestrator` 共 54 个测试。订单序号用尽和 `INTERNAL_ERROR` 两类防御分支无法在测试中构造，未覆盖。批次三拆成 3a、3b、3c 三小批（3c 不并入 3b）。3a 已完成（2026-11-13）：`DeviceOnline`、`DeviceOffline`、`DeviceReadyChanged` 换成真实处理（V05、E6）：只更新标志，车辆放进 `changes.vehicles`，工作站标志只在内存（Q25）；设备编号为空或未登记时不改状态，记录并报警。3b 已完成（2026-11-13）：新增调度轮询 `schedule_poll` 与 T03：严格先进先出（按订单号取第一个 `QUEUED` 的订单），选车取编号最小的可用车，队头拿不到车或站点时立即结束、后面的订单不看；T03 经 `decide_transition`，先生成操作号、再 `try_acquire_all`、最后写订单（`TO_SOURCE`、`amr_id`、`active_op_id`、`next_op_seq` 加一、`timer_generation` 加一）、新建 `NAV_SOURCE` 操作、发 `SendNav`（目标为取货站），事件记录的触发源为 `SchedulePoll`（04 I4 的“调度”）；轮询的触发点只有 T01 受理后、`DeviceOnline` 成功后、`DeviceReadyChanged(true)` 成功后；轮询出错时保留原应答、出错那一单不写任何东西、追加事件记录和 `RaiseAlarm`、停止轮询，同一次轮询中已分配的订单保留；`test_orchestrator` 共 79 个测试。轮询的三处出错分支无法在测试中构造，未覆盖。3c 已完成（2026-11-13）：03 第 4 节补 D1、D2，D3 按 `orchestrator.hpp` 定稿（去掉“建议稿”，补登记函数、查询函数和只读访问器，`restore`、`Snapshot` 注明 M4）；04 第 1.1 节补 S5；05 的 `SubmitOrder.srv` 补 S6；06 的 `events.trigger` 补 D5。任务 1.5 全部完成。Q26 落地后（2026-11-15）：调度轮询不再由受理和设备事件各自触发，改由 `handle` 在分派事件之后统一执行一次（04 第 6 节）；被拒绝的提交、T02、未知设备、设备离线或变为未就绪、尚未实现的事件之后同样执行。`HandleResult` 增加 `program_error`（默认 false），只在 `INTERNAL_ERROR` 的处理和轮询自身出错时置为 true，为 true 时不执行收尾轮询。`finish_device_event` 去掉 `run_schedule_poll` 参数。测试 `T03_NonTriggerEvents_NoCommandNoOrderChange` 改名为 `T03_HeadStillBlocked_ExtraEventsDoNotDispatch`，新增 `T03_AfterT01InSameHandle_ReplyKeptAndT01RecordFirst`，`test_orchestrator` 由 79 个变为 80 个。补齐程序错误出口的测试：`orchestrator.hpp` 增加测试专用友元声明 `OrchestratorTestAccess`（类只在测试中定义）；`handle` 的统一收尾抽成私有函数 `finish_handle`，`make_internal_error_result` 由匿名命名空间改为私有静态函数，运行时行为不变。轮询中操作号生成失败、资源申请在检查后仍失败两处，用友元构造内部不一致后经 `handle` 触发，验证置 `program_error`、追加 `SchedulePoll` 错误记录和报警、停止当前轮询、出错那一单不写任何东西，并保留原应答、原事件的变更和同一次轮询中已完成的分配；`INTERNAL_ERROR` 验证 `make_internal_error_result` 置 `program_error`、`finish_handle` 在其为 true 时不轮询。新增 6 个测试，`test_orchestrator` 共 86 个。仍未覆盖：受理时转移判断未得到 T01 或 T02、调度未得到 T03 三处：`decide_transition` 是纯函数，输入固定，不替换它就无法触发；本次未采用替换（需要单独的测试程序和链接替身），只能靠阅读代码保证。 |
| 1.6 | 完整主线与失败分支：导航、装货、卸货结果；重试与退避；取消（含取消超时与车辆隔离）；人工核验；事件有效性规则 | T04–T29 中的 M1 部分、E1–E6 | 已完成（2026-11-23） | 预计改动量大，开始前先提出拆分方案。设备事件得到 `ILLEGAL`（`decide_transition` 的返回）时记录并报警，不崩溃、不静默丢弃。`NAV_CANCELED` 出现在 TO_SOURCE、TO_DEST 时，M1 返回 `ILLEGAL`，M4 起按导航失败处理（04 第 4.4 节）；`CANCEL_TIMEOUT` 出现在这两个状态时，M1 返回 `ILLEGAL`，M4 起按 T27、T28 处理。"尝试是否用尽"等条件由本任务算出后传给 `decide_transition`。补充：T24 调用 release_station 和 quarantine_amr 时，要先完成全部检查，或者先隔离、再释放，避免隔离失败时工作站已被释放，留下改了一半的状态。1.5 已完成设备事件（`DeviceOnline`、`DeviceOffline`、`DeviceReadyChanged`，E6）的处理，本任务不用再做。本任务需要：（1）替换 1.5 中取消、核验、解除隔离、导航结果、装卸结果、定时器六种事件的"尚未实现"处理，以真实处理的测试替换对应的桩测试，并去掉 `ReplyReason::NOT_IMPLEMENTED_YET`；（2）补上 1.5 中构造不出来的 3 个测试：`Orchestrator, T02_ResubmitOldRequestAfterOrderEnded_ReturnsOldOrderId`（旧订单结束后，同一货物已有新活动订单，重发旧请求只返回旧订单号）、`Admission, A4_SameCargoAfterPreviousEnded_Accepted`、`Schedule, T03_ResourceReleased_NextQueuedOrderDispatched`（资源释放后重新轮询）；（3）调度轮询由 handle 统一收尾，处理事件时不得再单独调用；（4）Q23、Q26 已于 2026-11-15 落地。补充：取消、核验、解除隔离请求中的订单号或车辆编号不存在时，按 09 第 2.5 节返回明确的拒绝原因（需新增对应的 ReplyReason）。补充：借助 `OrchestratorTestAccess` 补上 `ORDER_SEQ_EXHAUSTED`（订单序号用尽）的测试。开始于 2026-11-16。分十九批：B0-1 测试辅助函数搬移，B0-2 参数入口（`CoreParams`、`configure`）与订单序号用尽的测试，B1 取消，B2a 设备结果过滤与去取货站的导航，B2b 取消完成与等待重试中取消，B3a-1 定时器编号解析、E3 与退避重发，B3a-2 取消超时与车辆隔离（T24、V03），B3b 解除隔离，B4a-1 装卸结果入口与装货 FAULT（T13），B4a-2 装货被拒与失败（T11、T12），B4a-3 装货成功与取货站释放（T10），B4b-1a 去放货站的导航成功（T14），B4b-1b 去放货站的导航失败（T15、T16），B4b-2a 卸货成功与完整主线（T17），B4b-2b 卸货被拒、失败与 FAULT（T18、T19），B5a-1 核验的入口校验与订单状态拒绝，B5a-2 核验的 T26 拒绝（Q23），B5b-1 核验被接受（T20–T22），并删除“尚未实现”处理（`make_unhandled_result`、`ReplyReason::NOT_IMPLEMENTED_YET`、`Skeleton` fixture），B5b-2 E4 与收尾（收尾包括：按 09 第 3 节清理 `wcs_core` 的 src、include、test 中的注释：只在仓库外定义的编号（PE、D 开头的编号）、与 07 中可验证声明 C4、C5 同名而含义不同的编号（如“入口校验，C4”“C5：ILLEGAL 不算接受”）、开发批次名、引用仓库外文件章节的说法和开发经过的描述，一律改为直接写明含义；“任务 1.x”字样按逐处决定删除、改写或保留；文件头职责说明改为现状；只改注释，不改代码逻辑）。B0-1 已完成（2026-11-16）：测试辅助函数 `describe_state`、`make_submit`、`submit_accepted`、`bring_up`、`register_scheduling_devices`、`bring_up_all`、`send_online`、`send_ready`、`only_send_nav` 和 `OrchestratorTestAccess` 从 `test_orchestrator.cpp` 搬到 `test/orchestrator_test_support.hpp/.cpp`（命名空间 `wcs_test`，`OrchestratorTestAccess` 仍在 `wcs::core`）；`test_orchestrator` 同时编译该 `.cpp`。只做搬移，函数体、断言、测试名不变；gtest 仍为 231 项。 B0-2 已完成（2026-11-18）：`orchestrator.hpp` 新增 `CoreParams`（导航和装卸各自的最大尝试次数与退避秒数，以及取消超时，默认值取 04 第 4.3 节的初值）、`configure`（取值非法或已处理过任何事件时返回 false，不改任何状态）、`params()`，私有成员 `params_`、`has_handled_event_`（`handle` 开头置位）；`OrchestratorTestAccess` 增加 `operation()` 和 `set_next_order_seq()`；为 `orchestrator_test_support.hpp/.cpp` 补文件头注释；新增 8 个测试（`Params` 6 个，`Admission` 的订单序号 2 个），`test_orchestrator` 由 86 个变为 94 个。03 第 4.1 节已同步。CoreParams 的默认值只供测试和未配置时使用；按 04 第 4.3 节，M2 外壳启动时须读取 config/wcs_params.yaml 并调用 configure，configure 返回 false 时启动失败，不得静默改用默认值。 B1 已完成（2026-11-18）：取消请求换成真实处理：T04（排队订单直接取消，代次加一）、T08（进入 CANCELING，下发 CancelNav，以加一后的代次启动取消超时 `cancel-<订单号>`）、T29（Q29：accepted 为 true，原因“正在取消”，不产生新动作）、订单已结束、订单号为空或不存在（只回应答，不写记录）；T23、T25 暂走“尚未实现”处理，B2b 实现。`ReplyReason` 增加 `ORDER_NOT_FOUND`、`ORDER_ALREADY_ENDED`、`T29_CANCEL_IN_PROGRESS`，`handle_result.hpp` 三处注释按 Q29 同步；`Orchestrator` 增加私有函数 `cancel_queued_order`、`cancel_order_with_active_nav`。新建测试程序 `test_cancel`（16 个测试，含 1.5 遗留的 `A4_SameCargoAfterPreviousEnded_Accepted`、`T02_ResubmitOldRequestAfterOrderEnded_ReturnsOldOrderId`），删除 2 个取消桩测试，`test_orchestrator` 由 94 个变为 92 个。03 第 4.3 节补充定时器编号格式。B2a 已完成（2026-11-18）：导航结果换成真实处理。入口校验：导航结果不是合法取值时记录并报警，不是程序错误（C4）。之后按 04 第 3.1 节依次判断：操作号为空或找不到（按 E1 记为“过期”）、操作关联的订单不存在（程序错误）、E5（只记录）、E2（以 `terminal_result` 为准，记为“重复”）、E1（记为“过期”）；E4 在 B5b 加入。T05：进入 LOADING，下发装货，代次加一，记录带 `trigger_op_id`。T06：操作记为 FAILED，代次不变，以当前代次启动退避定时器 `backoff-<订单号>`。T07：释放三项资源，订单 FAILED，代次加一。设备事件得到 `ILLEGAL` 时记录并报警，program_error 为 false；ILLEGAL 等于“不处理”，不算接受了终结结果，不写 `terminal_result`，操作保持 ISSUED（C5）。T07 之后订单保留 `amr_id` 和 `active_op_id`，资源归属以持有者表为准；后续的 T09、T12、T25 等照此处理。导航结果中的 T09、T14–T16 暂走“尚未实现”处理（B2b、B4b-1 实现）；装卸结果仍为“尚未实现”（B4a）。`Orchestrator` 新增私有函数 `handle_device_result`、`apply_device_transition`、`start_loading`、`wait_for_retry`、`fail_and_release_all`、`holds_all_three_resources`、`make_next_operation`、`make_operation_command`、`make_program_error_result`。新建测试程序 `test_device_result`（19 个测试），删除导航结果桩测试，`test_orchestrator` 由 92 个变为 91 个。仍未覆盖：设备结果得到 NO_CHANGE、REJECTED 或预期以外的 T 编号（按程序错误处理）、`release_all` 的结果与检查不一致（PE5）、`make_operation_command` 返回空，三处均无法构造，只能靠阅读代码保证；导航结果中 T09 的过渡处理已能经 `handle` 到达，没有测试，B2b 替换。 B2b 已完成（2026-11-18）：T09、T25、T23 换成真实处理。T09：CANCELING 收到导航终结结果（成功、失败、已取消），先检查操作状态能否对应、名下恰好三项资源（PE4），再释放全部资源，操作状态和 `terminal_result` 按结果写入，订单 CANCELED，代次加一，不发任何命令（不发 CancelTimer），货物位置、`amr_id`、`active_op_id` 保留。T25：等待重试中的订单（TO_SOURCE，当前导航已失败）取消，先检查名下恰好三项资源（PE4），再释放，订单 CANCELED，代次加一，不发任何命令（不发 CancelTimer、CancelNav），失败的操作 01 不改，应答 accepted 为 true。T23：`ReplyReason` 增加 `T23_LOAD_ALREADY_ISSUED`（“装货已下发”），应答被拒绝，写一条前后状态相同的记录，不改状态、不发命令、不报警，`program_error` 为 false。`Orchestrator` 新增私有函数 `cancel_after_nav_result`、`cancel_waiting_order`、`release_all_resources`（只负责释放的写入部分，返回成败，出错结果由调用方生成；`fail_and_release_all` 改为调用它，行为不变，B2a 的 19 个测试断言未改）。`apply_device_transition` 只保留 T14–T16 的过渡处理。新增 9 个测试：`test_device_result` 5 个（24 个），`test_cancel` 4 个（20 个），gtest 由 271 变为 280。至此 1.5 遗留的 3 个测试全部补齐（本批补 `Schedule, T03_ResourceReleased_NextQueuedOrderDispatched`）。仍未覆盖：`operation_status_for_nav_result` 的非导航终结结果分支、`release_all_resources` 的结果与检查不一致（PE5）、T25 得到转移却没有下一状态，三处均无法构造；T23 经 `handle` 只覆盖 LOADING。B3a-1 已完成（2026-11-19）：定时器事件换成真实处理。判断顺序：编号无法解析（前缀不是 `backoff-` 或 `cancel-`，含空串）、编号中的订单不存在，均记录并报警，program_error 为 false；E3：代次与订单当前代次不同，记为“过期”，不报警；之后按种类分派。退避定时器：订单状态须为 TO_SOURCE、LOADING、TO_DEST、UNLOADING 之一，且当前操作须存在、不处于 ISSUED，否则记录并报警（false）；当前操作号为空或找不到（PE7）、当前操作不是 FAILED、当前操作类型与订单状态不对应、没有 `amr_id`（PE3）、操作号生成失败（PE2），按程序错误处理，什么都不写。其中“不是 FAILED”“类型与状态不对应”两项为计划外的一致性检查，经确认加入，防止已成功的装卸被重发、或在错误的状态下发出装卸命令。重发：同一轮次、同一类型、同一设备，尝试次数为失败操作的加一，用新操作号，当前操作号更新，代次加一，失败的旧操作不改。代次相符的取消超时暂走“尚未实现”处理，B3a-2 实现。`Orchestrator` 新增私有函数 `reissue_after_backoff`。新建测试程序 `test_timer`（14 个测试），删除定时器桩测试，`test_orchestrator` 由 91 个变为 90 个，gtest 由 280 变为 293。仍未覆盖：`make_operation_command` 返回空，无法构造；LOADING、TO_DEST、UNLOADING 的退避重发在 B4a、B4b-1、B4b-2 经正常流程覆盖；订单状态为非法枚举值时走“种类与状态不符”，未单独测试。B3a-2 已完成（2026-11-20）：代次相符的取消超时换成真实处理。经 `decide_transition` 判断：得到 ILLEGAL（如 TO_SOURCE 中）记录并报警，program_error 为 false，不改任何状态；得到 T24 时先完成全部检查，再依次 `quarantine_amr`（记下当前导航操作号，V03）、释放取货站、释放放货站，订单 CANCELED，代次加一，`RaiseAlarm`；当前导航操作保持 ISSUED、不写终结结果（Q2），不发 CancelNav、CancelTimer、StartTimer（04 第 3.4 节）；收尾轮询时车辆已是 QUARANTINED（Q26）。`Orchestrator` 新增私有函数 `apply_cancel_timeout`。`test_timer` 新增 11 个测试（14 → 25），gtest 由 293 变为 304。T24 的检查依次为：订单名下恰好是自己的车、取货站、放货站（`holds_all_three_resources`，同时挡住两站相同的情形，与 T07、T09、T25 相同）；车辆为 ASSIGNED；当前操作号有值；当前操作能在操作表中找到；当前操作处于 ISSUED 且是导航（NAV_SOURCE 或 NAV_DEST）。最后两项为计划外的检查，经确认加入：隔离须记下取消超时的那个导航操作，只有它的终结结果才能经 V04 解除隔离。另有 4 个计划外的测试：`Timer, T24_StationNotHeldByOrder_ProgramErrorNothingChanged`、`Timer, T24_ActiveOpMissing_ProgramErrorNothingChanged`（为计划内的两项检查补测试），`Timer, T24_ActiveOpNotFound_ProgramErrorNothingChanged`、`Timer, T24_ActiveOpNotIssuedNav_ProgramErrorNothingChanged`（对应上述两项计划外的检查）。仍未覆盖：“车辆为 ASSIGNED”的检查（持有者表有这台车时状态必为 ASSIGNED，构造不出来）、检查通过后资源写入仍失败、取消超时得到 T24 和 ILLEGAL 以外的判断，三处只能靠阅读代码保证；两站相同的情形本批未单独测试。B3b 已完成（2026-11-20）：解除隔离换成真实处理（V04 两条路径）。E5 的例外：订单已是终态、事件是导航结果、操作的执行设备（`device_id`，不取订单的 `amr_id`）是已登记的车辆、该车为 QUARANTINED、`quarantine_op_id` 等于本操作号，全部满足才调用 `release_quarantine_by_nav_result`，否则照旧只记录；记录关联原订单，前后状态都是 CANCELED，不报警。解除隔离请求：车辆编号为空或未登记（含工作站编号）返回 `AMR_NOT_FOUND`，只回应答、不写记录；车辆不是 QUARANTINED 返回 `AMR_NOT_QUARANTINED`，写一条不关联订单的记录，不报警；否则调用 `release_quarantine_by_operator`，应答 accepted，记录不关联订单，原因写车辆编号、隔离时记下的操作号和备注（备注为空照样受理）。两条路径都只改车辆，解除的车辆放进 `changes.vehicles`；订单和操作都不改，原订单代次不变，隔离时记下的导航操作仍为 ISSUED（Q2）；排队订单由收尾轮询分配（Q26）。`ReplyReason` 增加 `AMR_NOT_FOUND`（“车辆不存在”）、`AMR_NOT_QUARANTINED`（“车辆不在隔离中”）；`Orchestrator` 新增私有函数 `release_quarantine_after_nav_result`，匿名命名空间新增 `is_nav_result_event`。`test_timer` 新增 11 个测试（25 → 36），删除解除隔离桩测试，`test_orchestrator` 由 90 个变为 89 个，gtest 由 304 变为 314。仍未覆盖：两处“检查通过后解除隔离仍失败”（导航结果路径为程序错误，解除隔离请求为 `INTERNAL_ERROR`），以及 E5 例外中“事件不是导航结果”“操作的执行设备不是已登记的车辆”两项（装卸结果尚未实现，终态订单还不会带装卸操作），四处只能靠阅读代码保证。B4a-1 已完成（2026-11-21）：装卸结果换成真实处理，与导航结果共用 `handle_device_result`（E5 → E2 → E1 → 转移表）。入口：结果码不是合法取值时按 FAULT 处理并继续判断，不另报警（09 第 2.5 节）。T13（FAULT 分支）：装货操作记为 UNDETERMINED、`terminal_result` 为 FAULT，货物位置 UNKNOWN，资源保持，订单 NEEDS_RECONCILIATION，代次加一，`RaiseAlarm`，不发设备命令；之后同一操作的结果按 E2 记为“重复”，不报警（Q20 未决）。转移表给出的 T10–T12、T17–T19 暂走“尚未实现”处理（记录并报警，program_error 为 false，不改状态，不写 `terminal_result`，操作保持 ISSUED），T10 由 B4a-3、T11–T12 由 B4a-2、T17–T19 由 B4b-2 替换；T10–T12 的过渡处理已能经 `handle` 到达，按决定不为它写测试。`Orchestrator` 新增私有函数 `escalate_after_fault`，匿名命名空间新增 `classify_station_result`。`test_device_result` 新增 6 个测试（24 → 30），`test_cancel` 新增 1 个（20 → 21），`test_timer` 新增 1 个（36 → 37），删除装卸结果桩测试，`test_orchestrator` 由 89 个变为 88 个，gtest 由 314 变为 321。`EventValidity, E2_UndeterminedWithoutTerminalResult_RecordedStale` 用 TestAccess 构造的是 M4 的合法状态（转人工、操作 UNDETERMINED、没有终结结果），不列入 1.7 的豁免清单。仍未覆盖：T17–T19 的过渡分支（要先经过 T14，正常流程到不了），只能靠阅读代码保证。经确认加入（计划外）：无法识别的结果码在事件记录的原因中注明“结果码不是合法取值，按 FAULT 处理”；测试 `EventValidity, E5_StationResultWithQuarantineOpId_StaysQuarantined`（装卸结果的操作号即使等于本次隔离记下的操作号，也不解除隔离），补上 B3b 记录的“事件不是导航结果”一项。B4a-2 已完成（2026-11-21）：T11、T12 换成真实处理。T11：操作记为 FAILED，`terminal_result` 按结果写 REJECTED 或 FAILED，订单状态、当前操作号、代次都不变，复用 `wait_for_retry`，退避时长取装卸的 `station_backoff_sec`，`StartTimer` 带当前代次，订单不进 `changes.orders`。T12：复用 `fail_and_release_all`，先检查名下恰好三项资源，再释放，订单 FAILED，货物位置 SOURCE，代次加一，记录原因写 T12。T17–T19 仍走“尚未实现”处理（T10 已由 B4a-3 替换）。尝试是否用尽按操作类型选上限（装卸用 `station_max_attempts`），测试用 `configure` 把导航与装卸设成不同的值，两个方向都验证了用的是装卸那一组。`test_device_result` 新增 6 个测试（30 → 36），`test_timer` 新增 2 个（37 → 39），`test_cancel` 新增 1 个（21 → 22），gtest 由 321 变为 330；`reissue_after_backoff`、`handle_device_result` 的判断顺序和取消处理未改，装货退避重发与 T23 在 LOADING 等待重试中的行为由新增测试验证，与现有逻辑一致。仍未覆盖：T17–T19 的过渡分支。B4a-3 已完成（2026-11-21）：T10 换成真实处理，B4a（装货结果）全部完成。先检查四项（取货站归本订单、有 `amr_id`、去放货站的导航操作号生成成功、导航命令生成成功），任一项不满足为程序错误，什么都不写；再依次写入：`release_station(取货站)`，装货操作 02 记为 SUCCEEDED 并写 `terminal_result`，插入新操作 03（NAV_DEST，第 1 轮第 1 次），订单改为 TO_DEST、货物位置 AMR、当前操作 03、`next_op_seq` 加一、代次加一。`holdings` 写资源管理器释放后实际查到的结果（{robot1, [放货站]}），车辆没变，不进 `vehicles`；命令只有 `SendNav`（目标为放货站）；记录 LOADING → TO_DEST，带 `trigger_op_id`（I4）。取货站释放后，等它的排队订单由收尾轮询分配，用两台车验证（T10 记录在前、T03 在后，ORD-1 代次 2→3，ORD-2 代次 0→1）。`Orchestrator` 新增私有函数 `start_nav_to_dest`。`test_device_result` 新增 5 个测试（36 → 41），gtest 由 330 变为 335。T10 的三个程序错误测试：`StationResult, T10_SourceNotHeld_ProgramErrorNothingWritten`、`T10_AmrIdMissing_ProgramErrorNothingWritten`、`T10_OpIdCannotBeMade_ProgramErrorNothingWritten`。另有 2 个计划外的 T10 测试，经确认加入：`StationResult, T10_AmrIdMissing_ProgramErrorNothingWritten`、`StationResult, T10_OpIdCannotBeMade_ProgramErrorNothingWritten`（为 T10 的“有 `amr_id`”“操作号生成成功”两项检查补测试）。仍未覆盖：释放取货站在检查后仍失败、命令生成返回空（操作类型是合法值时构造不出来），只能靠阅读代码保证。剩余：B4b-1–B5b。 B4b-1a 已完成（2026-11-21）：T14 换成真实处理。先检查四项（放货站归本订单、有 `amr_id`、卸货操作号生成成功、卸货命令生成成功），任一项不满足为程序错误，什么都不写；再依次写入：去放货站的导航操作 03 记为 SUCCEEDED 并写 `terminal_result`，插入新操作 04（UNLOAD，设备为放货站，第 1 轮第 1 次），订单改为 UNLOADING、当前操作 04、`next_op_seq` 加一、代次加一；T14 不释放任何资源，货物位置不变（T10 已记为 AMR），所以不写 holdings、vehicles；命令只有 `SendStationOp`（放货站、车辆、UNLOAD、货物号）；记录 TO_DEST → UNLOADING，带 `trigger_op_id`（I4）。`Orchestrator` 新增私有函数 `start_unloading`。T15、T16 仍走“尚未实现”处理（记录并报警，不改状态，不写 `terminal_result`）；TO_DEST 中收到导航“已取消”、代次相符的取消超时，沿用现有处理，经转移表得到 ILLEGAL，记录并报警，program_error 为 false，操作保持 ISSUED，本批只加测试确认，逻辑未改。`test_device_result` 新增 5 个测试（41 → 46），`test_cancel` 新增 1 个（22 → 23），`test_timer` 新增 1 个（39 → 40），gtest 由 335 变为 342。经确认加入（计划外）：“有 `amr_id`”一项检查；3 个程序错误测试 `NavResult, T14_DestNotHeld_ProgramErrorNothingWritten`、`NavResult, T14_AmrIdMissing_ProgramErrorNothingWritten`、`NavResult, T14_OpIdCannotBeMade_ProgramErrorNothingWritten`（四项检查中能构造的三项各一个）。仍未覆盖：卸货命令生成返回空（操作类型是合法值时构造不出来）；T15、T16、T17–T19 的过渡分支：T17–T19 现在能经 `handle` 走到（要先经过 T14），按决定不为它写测试，T15、T16 由 B4b-1b 替换。剩余：B4b-1b、B4b-2、B5a、B5b。 B4b-1b 已完成（2026-11-21）：T15、T16 换成真实处理，B4b-1（去放货站的导航）全部完成。T15：操作记为 FAILED，`terminal_result` 写 FAILED，订单状态、当前操作号、代次都不变，复用 `wait_for_retry`，退避时长取导航的 `nav_backoff_sec`，`StartTimer` 带当前代次，订单不进 `changes.orders`。T16：新增私有函数 `escalate_after_exhausted`（与 `escalate_after_fault` 并列、互不调用，后者未改）：设备明确报告失败，操作记为 FAILED（不是 UNDETERMINED），`terminal_result` 按结果写入，货物位置保持 AMR，订单 NEEDS_RECONCILIATION，代次加一，当前操作号不变，资源保持（不写 holdings、vehicles），命令只有一条 `RaiseAlarm`（没有 `StartTimer`、`SendStationOp`、`SendNav`），记录不带 `trigger_op_id`，没有预检查。尝试是否用尽由 `handle_device_result` 按操作类型取导航上限，未改；`reissue_after_backoff`、取消处理、转移表都未改。`wait_for_retry` 的注释改为“（T06、T11、T15 共用）”。`test_device_result` 新增 3 个测试（46 → 49），`test_timer` 新增 2 个（40 → 42），gtest 由 342 变为 347。测试中用 `configure` 把导航与装卸设成不同的值，两个方向都验证了用的是导航那一组：`NavResult, T15_NavDestFailedAttemptsLeft_WaitingRetry`（导航上限 3、退避 5，装卸上限 1、退避 7；用错会变成 T16 或时长为 7）、`NavResult, T16_NavDestFailedExhausted_NeedsReconciliationAlarm`（导航上限 1、装卸上限 3；用错会变成 T15）；这两处与计划原有的构造不同，经确认修改。另外临时改坏代码做了两次变异验证后已恢复：T15 退避改用装卸时长，T15 测试失败；尝试上限一律改用装卸那组，T15、T16 两个测试都失败。仍未覆盖：T17–T19 的过渡分支（T14 之后能经 `handle` 走到，按决定不写测试），由 B4b-2 替换。剩余：B4b-2、B5a、B5b。 B4b-2a 已完成（2026-11-21）：T17 换成真实处理，卸货成功后订单完成。先检查订单名下恰好是自己的车和放货站（新写私有函数 `holds_amr_and_dest_station`；不复用 `holds_all_three_resources`，它要求两个工作站，T17 时取货站已在 T10 释放），不满足为程序错误，什么都不写；再依次写入：`release_all` 并核对释放结果恰好是 {这台车, [放货站]}，卸货操作 04 记为 SUCCEEDED 并写 `terminal_result`，订单 COMPLETED、货物位置 DEST、代次加一，`amr_id` 和 `active_op_id` 保留；`holdings` 写空结构，`vehicles` 写 robot1（回到 AVAILABLE）；记录 UNLOADING → COMPLETED，带 `trigger_op_id`（I4）；不发任何命令，不调用轮询（排队订单由收尾轮询分配）。`Orchestrator` 新增私有函数 `complete_after_unload`、`holds_amr_and_dest_station`；`holds_all_three_resources`、`release_all_resources`、`fail_and_release_all` 都未改，T07、T09、T12、T25 的行为和测试断言未动。T18、T19 仍走“尚未实现”处理（记录并报警，不改状态，不写 `terminal_result`，操作保持 ISSUED），由 B4b-2b 替换。`test_device_result` 新增 6 个测试（49 → 55），`test_cancel` 新增 1 个（23 → 24），gtest 由 347 变为 354：`StationResult, T17_UnloadSucceeded_CompletedReleased`、`Schedule, T17_Completed_NextQueuedOrderDispatched`、`Orchestrator, T01ToT17_HappyPath_CommandSequence`（只用公开事件推进，代次依次为 0 到 5）、`StationResult, T17_HoldingsNotAsExpected_ProgramError`、`Cancel, T23_UnloadingOrder_Rejected`；经确认加入（计划外）：`StationResult, T17_AmrNotHeldByOrder_ProgramError`、`StationResult, T17_AmrIdMissing_ProgramError`。三个 T17 程序错误测试每个只让一项检查失败，构造后先确认其余各项仍满足，并断言什么都没写。仍未覆盖：“名下多出取货站”（ResourceManager 没有单独申请一个站的接口）、释放结果与检查不一致，无法构造，只能靠阅读代码保证；T18、T19 的过渡分支能经 `handle` 走到，按决定不写测试，由 B4b-2b 替换。剩余：B4b-2b、B5a、B5b。 B4b-2b 已完成（2026-11-22）：T18、T19 换成真实处理，删除 `apply_device_transition` 中最后的“尚未实现”过渡分支，B4b-2（卸货与完整主线）全部完成，装卸结果和导航结果的处理全部实现。T18：复用 `wait_for_retry`，退避时长取装卸的 `station_backoff_sec`，订单状态、当前操作号、代次都不变，`StartTimer` 带当前代次。T19：转移表对两个分支给出同一个编号，按 `terminal_result` 区分：FAULT（含无法识别的结果码，入口已按 FAULT 处理）调用 `escalate_after_fault`，04 记为 UNDETERMINED，货物位置 UNKNOWN；被拒或失败（本轮已用尽）调用 `escalate_after_exhausted`，04 记为 FAILED，货物位置保持 AMR；两种情况都是资源保持（车和放货站）、一条 `RaiseAlarm`、代次加一、当前操作号不变、记录不带 `trigger_op_id`；终结结果是其他值时为程序错误，什么都不写（兜底检查）。尝试是否用尽由 `handle_device_result` 按操作类型取装卸上限，未改。`escalate_after_fault`、`escalate_after_exhausted`、`wait_for_retry` 只改注释（T13、T19 共用，T16、T19 共用，T06、T11、T15、T18 共用），代码未改；`reissue_after_backoff`、`handle_device_result` 的判断顺序、取消处理、转移表都未改，T13、T16 的现有测试断言未动。文件头改为“核验请求仍走‘尚未实现’处理”。`test_device_result` 新增 5 个测试（55 → 60），`test_timer` 新增 2 个（42 → 44），gtest 由 354 变为 361：`StationResult, T18_UnloadRejectedAttemptsLeft_WaitingRetry`、`StationResult, T19_UnloadFailedExhausted_NeedsReconciliationCargoOnAmr`、`StationResult, T19_UnloadFault_NeedsReconciliationUndetermined`、`EventValidity, E2_DuplicateUnloadRejected_NoSecondTimer`、`Timer, T18_BackoffFired_UnloadReissued`、`EventValidity, E3_SameUnloadBackoffTimerTwice_SecondStale`；经确认加入（计划外）：`StationResult, T19_UnknownResultCode_TreatedAsFault`。测试中用 `configure` 把导航与装卸设成不同的值，两个方向都验证了用的是装卸那一组：T18 测试（导航上限 1、退避 5；装卸上限 3、退避 7）断言 `StartTimer` 时长为 7，用错会变成 T19 或时长为 5；T19 用尽的测试（装卸上限 1、导航上限 3）用错会变成 T18；这两处与计划原有的构造不同，经确认修改。两个 T19 测试另断言：命令只有一条 `RaiseAlarm`、记录不带 `trigger_op_id`、车和放货站仍归本订单、当前操作号仍为 04、`program_error` 为 false。另外临时改坏代码做了两次变异验证后已恢复：T18 退避改用导航时长，T18 测试失败；尝试上限一律改用导航那组，T18、T19 用尽等 6 个测试失败。仍未覆盖：T19 终结结果不是 FAULT、被拒、失败的兜底检查（转移表只会对这三种结果给出 T19，构造不出来），只能靠阅读代码保证。剩余：B5a、B5b。 B5a-1 已完成（2026-11-23）：核验请求换成真实处理的第一部分，B5a 拆为 B5a-1、B5a-2（分批由十七批改为十八批）。判断顺序：（1）货物位置不是合法枚举值（未定义的值，不含合法的 UNKNOWN）：应答 `INVALID_CARGO_LOCATION`，写一条记录（订单存在时关联它，前后状态相同；不存在时不关联，订单号写在原因里），报警，program_error 为 false；这一步在“订单是否存在”之前；（2）订单号为空或不存在：`ORDER_NOT_FOUND`，只回应答，不写记录；（3）算出“订单仍持有取货站”，连同陈述交给 `decide_transition`，判断顺序由转移表保证：订单已结束返回 `ORDER_ALREADY_ENDED`，不在人工核验状态返回 `NOT_AWAITING_RECONCILIATION`，两者都是一条前后状态相同、带操作员备注的记录（格式“<原因>，拒绝核验；备注：<备注>”），不报警、不发命令，订单的状态、货物位置、轮次、操作、代次、资源都不变；（4）得到 ILLEGAL 等预期以外的判断为程序错误（INTERNAL_ERROR），写法与取消相同。T26 的四种拒绝和被接受的分支（T20–T22）暂走“尚未实现”处理；T26 的过渡分支放在拒绝原因转换之前，不会被当成程序错误；两者都能经 `handle` 走到，按决定不写测试，分别由 B5a-2、B5b 替换。`ReplyReason` 增加 `INVALID_CARGO_LOCATION`（“货物位置取值非法”）、`NOT_AWAITING_RECONCILIATION`（“订单不在人工核验状态”）；匿名命名空间新增 `is_valid_cargo_location`、`reply_reason_for_resolve_rejection`（switch 列出 `RejectReason` 全部取值，T26 的四种暂时返回空）。新建测试程序 `test_resolve`（8 个测试，其中 2 个计划外，经确认加入：`Resolve, InvalidStoredState_ProgramError`、`Resolve, InvalidCargoLocationEnumWithUnknownOrder_ReturnsInvalidCargoLocation`），删除核验桩测试 `Skeleton.NotYetHandled_ResolveRequested_RejectedAlarmedNoStateChange`，`test_orchestrator` 由 88 个变为 87 个，gtest 由 361 变为 368；`Skeleton` 上方的分节注释改为现状，fixture 代码未动。仍未覆盖：转换函数对 `NONE`、`LOAD_ALREADY_ISSUED` 返回空、转移判断给出预期以外的 T 编号，两处无法构造，只能靠阅读代码保证。剩余：B5a-2、B5b。 B5a-2 已完成（2026-11-23）：T26 的四种拒绝换成真实处理，B5a（核验被拒）全部完成。`ReplyReason` 增加 `T26_DEVICE_NOT_STOPPED`（“未确认设备已停止”）、`T26_CARGO_LOCATION_UNSPECIFIED`（“未说明货物位置”）、`T26_ABORT_NOT_AT_SOURCE`（“货不在取货站，不能放弃订单”）、`T26_CARGO_CONFLICTS_WITH_RECORD`（“陈述与记录矛盾”），“未说明货物位置”“货不在取货站，不能放弃订单”两句取 Q23 定下的文字，另两句取 05 的原文；`reply_reason_for_resolve_rejection` 补齐这四个值；删除 `handle_event(const ResolveRequested &)` 中 T26 的过渡分支，T26 与订单已结束、不在核验状态走同一条业务拒绝路径：一条前后状态相同的记录，原因格式“T26：<原因文字>，拒绝核验；备注：<备注>”（另两种没有“T26：”前缀），不报警、不发命令，订单的状态、货物位置、轮次、操作、代次、资源都不变。`decide_resolve` 未改，没有另加矛盾检查（Q27 未定）。只剩被接受的分支（T20–T22）仍走“尚未实现”处理，由 B5b 替换。`test_resolve` 新增 8 个测试（8 → 16），gtest 由 368 变为 376：`Resolve, T26_DeviceNotStopped_Rejected`、`T26_DeviceNotStoppedWithUnknownCargoAndAbort_ReturnsDeviceNotStopped`、`T26_CargoLocationUnknown_RejectedStateUnchanged`、`T26_CargoLocationUnknownWithAbort_ReturnsUnspecified`、`T26_AbortWithCargoOnAmr_RejectedStateUnchanged`、`T26_AbortWithCargoAtDest_RejectedStateUnchanged`、`T26_CargoAtSourceAfterSourceReleased_RejectedConflict`、`HandleResult, T26_ReplyReasonText_Q23Wording`。第 2、4 个测试断言原因的先后顺序（设备未停止先于货物位置和 abort，未说明货物位置先于 abort）；NR-D 布置（导航上限设为 1，去放货站的导航失败，取货站已释放）用于矛盾测试。无新的程序错误测试，1.7 不追加。仍未覆盖：T20–T22 的过渡分支（能经 `handle` 走到，按决定不写测试），由 B5b 替换。剩余：B5b。 B5b-1 已完成（2026-11-23）：核验被接受（T20–T22）换成真实处理，B5b 拆为 B5b-1、B5b-2（分批由十八批改为十九批）。新增私有函数 `apply_resolution`（四个分支共用的检查与分派）、`start_new_round_after_resolution`（T20 不带 abort、T21）、`end_order_after_resolution`（T20 带 abort、T22）；已有函数（含 `holds_all_three_resources`、`holds_amr_and_dest_station`、`release_all_resources`）都未改，T07、T09、T12、T17、T25 的行为和测试断言未动。共用的检查依次为：当前操作号有值、当前操作能在操作表中找到、订单有 `amr_id`、名下恰好是车、取货站、放货站三项（由 T13 进入人工核验）或车、放货站两项（由 T16、T19 进入），任一项不满足为程序错误（INTERNAL_ERROR），什么都不写；T20 不带 abort 另查名下是三项，T20 不带 abort 与 T21 另查新一轮的导航操作号和命令能否生成。写入顺序为资源管理器、操作表、订单表：当前操作记为 ABANDONED，终结结果保留；货物位置按操作员陈述写入；代次只加一，不发 StartTimer、CancelTimer。T20 不带 abort、T21：轮次加一后生成新一轮第 1 次的导航操作（T20 去取货站，T21 去放货站），`next_op_seq` 加一，命令只有 `SendNav`；T21 在名下还有取货站时先释放它，holdings 写释放后实际查到的结果。T20 带 abort、T22：按释放前查到的资源核对 `release_all` 的结果（三项或两项），订单 FAILED 或 COMPLETED，`amr_id`、当前操作号、轮次保留，holdings 写空结构，vehicles 写回到 AVAILABLE 的车，不发命令。记录原因格式“T2x：核验被接受，……；备注：<备注>”，不带 `trigger_op_id`（I4）；应答 accepted 为 true，原因为空；不调用轮询，排队订单由收尾轮询分配。删除 `make_unhandled_result`、`ReplyReason::NOT_IMPLEMENTED_YET`（含文字）、`Skeleton` fixture 与 `run_and_expect_unhandled`；`StateDescription_ChangesWhenDeviceAdded` 改为普通测试 `TestSupport, StateDescription_ChangesWhenDeviceAdded`；`Normal_ReplyReasonText_EveryRealReasonHasText` 按枚举顺序列出除 NONE 以外的全部 22 个取值。`test_resolve` 新增 13 个测试（16 → 29），`test_orchestrator` 仍为 87 个，gtest 由 376 变为 389：`Resolve, T20_CargoAtSourceHoldsSource_NewRoundNavSource`、`T20_Abort_FailedAllReleased`、`T20_AbortAfterSourceReleased_Failed`、`T21_CargoOnAmrHoldsSource_SourceReleasedNavDest`、`T21_CargoOnAmrSourceAlreadyReleased_NavDest`、`T22_CargoAtDest_CompletedAllReleased`、`T26ThenAccepted_OldOpAbandonedOnlyAfterAccept`、`T21_ActiveOpMissing_ProgramErrorNotAccepted`、`Schedule, T21_SourceReleasedOnResolve_OrderWaitingForSourceDispatched`；经确认加入（计划外）：`Resolve, T22_ActiveOpNotFound_ProgramErrorNotAccepted`、`T21_AmrIdMissing_ProgramErrorNotAccepted`（没有 `amr_id` 时名下资源的检查同样不通过，两项拆不开，测试断言记录原因是 `amr_id` 那一项的文字）、`T22_HoldingsNotAsExpected_ProgramErrorNotAccepted`、`T20_OpIdCannotBeMade_ProgramErrorNotAccepted`。新增布置 NR-U（卸货返回 FAULT 后转人工核验，代次 5）。过渡期行为：E4 尚未加入，已放弃操作的迟到结果暂时按 E5 或 E2 只记录、不报警，由 B5b-2 的 E4 替换。仍未覆盖：T20 不带 abort 时“名下是三项”的检查（共用检查已确认名下是三项或两项之一、且转移表要求仍持有取货站，取货站与放货站不同时名下必是三项，只作防御；只有借助 TestAccess 破坏 A2 才能构造，按决定不写测试）；T22 从 NR-L 进入（Q27 未定的情形）未单独测试，三项资源的释放由 `Resolve, T20_Abort_FailedAllReleased` 覆盖同一段代码；T21 释放取货站在检查后仍失败、`release_all` 的结果与释放前查到的资源不一致、导航命令生成返回空、分派时得到预期以外的 T 编号与下一状态组合，四处无法构造，只能靠阅读代码保证。剩余：无。 B5b-2 已完成（2026-11-23）：E4 与收尾，B5b 全部完成，任务 1.6 全部完成。E4：在 `handle_device_result` 中加在“操作关联的订单不存在”之后、E5 之前（顺序 E4 → E5 → E2 → E1）：操作状态为 ABANDONED 时记录并报警，记录关联订单、前后状态都是订单的当前状态，原因为“E4：操作已放弃，又收到结果，不处理，需要核查设备是否仍在执行旧操作（操作号：……）”，订单、操作、代次、资源都不变，program_error 为 false。E4 先于 E5：T20 带 abort、T22 之后订单已是终态，迟到结果也要报警；先于 E2：被放弃的操作保留了第一个终结结果，不会因此被记为“重复”。M1 中已放弃的操作不可能是车辆隔离记下的操作（隔离只在 T24 发生，ABANDONED 只出现在人工核验的订单上），所以 E4 与 E5 的例外（V04）不冲突。B5b-1 记录的过渡期行为（已放弃操作的迟到结果按 E5 或 E2 只记录、不报警）由 E4 替换。`test_resolve` 新增 3 个测试（29 → 32），`test_orchestrator` 仍为 87 个，gtest 由 389 变为 392：`EventValidity, E4_ResultAfterT22_AlarmedOrderStaysCompleted`、`E4_OldLoadResultAfterT20_AlarmedNewRoundUnaffected`、`E4_AbandonedOpWithTerminalResult_AlarmedNotDuplicate`（另断言操作 03 的终结结果仍在，记录原因是 E4 的文字而不是“重复”）；三个测试都逐个断言代次。无新的程序错误测试，1.7 不追加。收尾：按 09 第 3 节清理 `wcs_core` 的 src、include、test 中的注释（涉及 13 个文件），除 E4 的 6 行代码外只改注释，去掉注释后每个文件改前改后的代码逐行相同。删除只在仓库外定义的编号（PE、D 开头的编号）、与 07 中可验证声明同名而含义不同的编号（C4、C5）、开发批次名（含分节标题和 `test_resource_manager.cpp` 的“批次一、二、三”）、“计划 x.x 节”“计划外，经确认加入”等引用仓库外文件和开发经过的说法，一律改为直接写明含义。“任务 1.x”字样逐处处理：开发经过的删除或改写为 `Orchestrator` 等，保留 3 处：`orchestrator.cpp` 中“任务 1.2 的决定”和 `test_device_result.cpp` 中“status.md 1.6 说明栏”（指向 status.md 中记录的决定）、`resource_manager.hpp` 中“任务 1.7 的不变量检查器”（指向尚未完成的任务，1.7 完成后再改）。文件头职责说明改为现状：`orchestrator.hpp`、`orchestrator.cpp`、`test_orchestrator.cpp` 去掉分批实现的说明，`test_device_result.cpp` 补全 T10–T12、T14–T16，`test_timer.cpp` 按实际覆盖的内容补全，`test_resolve.cpp` 补全核验被接受和 E4。Q27、Q33 按决定不处理，仍为待处理。仍未覆盖：无新增，B5b-1 记录的各项不变。 整体代码审查后的修复（分 B6a、B6b、B6c 三批，1.6 状态保持已完成）：B6a 完成（2026-11-23）：测试辅助函数 `describe_state` 补全全部字段——参数（`params()` 的五项）、下一个订单序号、订单的全部字段（含自身订单号、请求号、两个站、货物号、`last_error`）、操作的全部字段（含 `terminal_result`、`op_type`、`device_id`、轮次、`order_id`）、车辆和工作站的全部字段、持有者和工作站角色；字符串加引号并转义，optional 无值写不带引号的 `null`，与任何真实字符串（包括 "-"、"null"）都不同；没有给生产代码的结构体加运算符；`OrchestratorTestAccess` 新增只读函数 `next_order_seq`。`test_orchestrator` 新增 5 个自检测试（87 → 92；开工报告原计划 3 个，多出的 2 个是车辆和工作站字段、参数两组，按全部字段补全后这两组需要各自的自检）：`TestSupport, StateDescription_ChangesWhenOrderFieldChanges`（订单每个字段和下一个订单序号，每个子情形用新的 `Orchestrator`、只改一个字段）、`StateDescription_ChangesWhenOperationFieldChanges`（操作每个字段，终结结果分别改为另一个值和无值）、`StateDescription_ChangesWhenVehicleOrStationChanges`（车辆和工作站的在线、就绪、持有者、隔离及记下的操作号、新增站点的角色）、`StateDescription_ChangesWhenParamsChange`、`StateDescription_DistinguishesNoValueFromDashString`（`last_error`、`amr_id`、`active_op_id` 和排队订单的 `amr_id`、`active_op_id`：无值、"-"、"null" 三份描述两两不同）。gtest 由 392 变为 397；扩充描述后原有 392 个测试全部通过，没有改任何断言和生产代码。车辆和工作站自身的编号字段无法单独改（`ResourceManager` 只给只读引用），这两个字段没有单独的自检。 B6b 完成（2026-11-23）：（1）取消请求按转移表得到 T25（TO_SOURCE 且没有进行中的导航）后，`cancel_waiting_order` 在资源检查之前核对当前操作确实是失败的去取货站导航：有当前操作号、能找到、状态是 FAILED、类型与订单状态对应（TO_SOURCE 对应 NAV_SOURCE，用 `retry_op_type_for_state` 判断）；任一项不满足为程序错误（INTERNAL_ERROR、置 `program_error`、什么都不写、不做收尾调度）。T04、T08、T23、T29 的代码路径和测试断言都没有改。“找不到操作”这一项经 `handle` 走不到（`handle_event(CancelRequested)` 在查转移表之前已按同样的程序错误拦下），`cancel_waiting_order` 中的这一项只作防御，无法构造。（2）新增 `is_valid_order_state`；设备结果入口在“关联订单不存在”之后、E4 之前，定时器入口（退避、取消超时共用）在“订单不存在”之后、E3 之前，订单状态不是合法枚举值时按程序错误处理（记录、报警、`program_error` 为 true、不做收尾调度）；合法状态下 E4、E5、E2、E1、E3 的顺序和“合法状态下转移表得到 ILLEGAL 仍只记录和报警、`program_error` 为 false”的行为一字未改。`reissue_after_backoff` 中“订单状态是非法枚举值时也走这里”的注释同步改为“到不了这里”；B3a-1 记录的“订单状态为非法枚举值时走种类与状态不符”已更正为程序错误，由 `Timer, BackoffInvalidStoredState_ProgramError` 覆盖。（3）三处注释：T09 写终结结果处（之后同一操作的结果先由 E5 处理）、`handle_result.hpp` 文件头（外壳从 M2 起，写数据库从 M4 起）、`release_all` 的调用转移列表补上 T17。新增 7 个测试（gtest 397 → 404）：`test_cancel` 4 个（`Cancel, T25_ActiveOpMissing_ProgramError`、`T25_ActiveOpNotFound_ProgramError`、`T25_ActiveOpNotFailed_ProgramError`（SUCCEEDED、CANCELED、UNDETERMINED、ABANDONED 四个子情形）、`T25_ActiveOpTypeNotMatchingState_ProgramError`（LOAD、NAV_DEST、UNLOAD 三个子情形）），每个只破坏一项检查，构造后先断言其余条件仍满足，并带一个排队的订单 2，断言车辆没有被分给它；`test_device_result` 1 个（`NavResult, InvalidStoredState_ProgramError`，含“当前操作仍在进行”和“已有终结结果，不能记为重复”两个子情形）；`test_timer` 2 个（`Timer, BackoffInvalidStoredState_ProgramError`，含代次相符和代次不符（不能记为过期）两个子情形；`Timer, CancelTimeoutInvalidStoredState_ProgramError`）；订单状态损坏的三个测试另有第二辆车 robot2 和排队的订单 2，构造后让 robot2 就绪，断言订单 2 仍排队、没有发生收尾调度。`Cancel, T08_ActiveOpMissing_ProgramError` 改名为 `Cancel, T08_ActiveOpNotFound_ProgramError`（构造的是“找不到操作”，内容不变）。先写测试再确认失败：临时换回改动前的 `orchestrator.cpp`，7 个新测试中 6 个失败（`T25_ActiveOpNotFound` 在旧代码上已通过，它修正测名并补上 T25 的覆盖）；恢复后全部通过。 B6c 完成（2026-11-23），审查修复全部完成，只改测试，没有改生产代码：（1）经真实重试进入核验后再核验，新一轮的尝试次数重置：`Resolve, T20_AfterLoadRetried_NewRoundRestartsAttempts`（装货第 1 次被拒（T11）、退避到期重发第 2 次、第 2 次 FAULT（T13）、核验货在取货站：被拒的 02 原样保留（轮次 1、尝试次数 1、FAILED、终结结果 REJECTED，不在变更集里），被放弃的 03 保留轮次 1、尝试次数 2、终结结果 FAULT，新操作 04 为第 2 轮第 1 次；代次在核验这一次 handle 中 4 → 5，下一个操作序号 5）、`Resolve, T21_AfterNavDestExhausted_NewRoundRestartsAttempts`（默认参数，去放货站的导航连续失败至第 3 次（T15、T15、T16）、核验货在车上：03、04 原样保留，被放弃的 05 保留尝试次数 3 和终结结果 FAILED，新操作 06 为第 2 轮第 1 次；代次 6 → 7，下一个操作序号 7）。（2）`StationResult, T17_ExtraSourceStationHeld_ProgramError`：到 UNLOADING 后，用 `OrchestratorTestAccess` 取得 `ResourceManager`，先 `release_all` 再 `try_acquire_all`（robot1、A、B）构造“名下多出取货站”，构造后先断言只多了取货站（车和放货站仍归本订单、车辆 ASSIGNED、订单和操作 04 没动），再断言程序错误、什么都没写、三项资源都没有释放。B4b-2a 记录的“名下多出取货站无法构造，只能靠阅读代码保证”已更正：可以构造，由这个测试覆盖。（3）三个端到端测试补上此前只有同边测试覆盖的分支，各自断言终结结果、操作状态、订单状态和代次：`StationResult, T12_LoadRejectedExhausted_FailedAllReleased`（装卸上限 1，被拒：02 为 FAILED、终结结果 REJECTED，订单 FAILED，代次 2 → 3，三项资源释放）、`StationResult, T18_UnloadFailedAttemptsLeft_WaitingRetry`（失败：04 为 FAILED、终结结果 FAILED，订单仍为 UNLOADING，代次仍为 4，装卸退避 7 秒）、`StationResult, T19_UnloadRejectedExhausted_NeedsReconciliationCargoOnAmr`（装卸上限 1，被拒：04 为 FAILED、终结结果 REJECTED，订单 NEEDS_RECONCILIATION，代次 4 → 5，货物位置仍为 AMR）。（4）未先检查就取值的测试代码：`test_orchestrator.cpp`、`test_resource_manager.cpp` 各自在文件内加 `find_vehicle_or_fail`、`find_station_or_fail`（`test_orchestrator.cpp` 另加 `find_order_or_fail`），失败时 `ADD_FAILURE` 并返回默认值，替换了直接对 `find_*` 返回值用 `->` 的位置：`test_orchestrator.cpp` 24 处，`test_resource_manager.cpp` 48 处，另有 3 处先存局部变量再直接解引用的位置改为同样的取值方式；`test_cancel.cpp` 的 `Cancel, T25_HoldingsNotAsExpected_ProgramError` 在测试体内补 `ASSERT_TRUE(result.reply.has_value())`，共 1 处；其余测试文件已在用文件内的 `*_or_fail`，没有需要处理的位置；替换只改取值方式，断言的比较内容不变。变异检查：临时让新一轮沿用旧操作的尝试次数，原有的 4 个 T20、T21 测试仍通过，新增的 2 个失败；临时把 T17 的资源检查放宽为只要求持有放货站，原有的 3 个 T17 程序错误测试仍通过，新增的 1 个失败；检查后已恢复。gtest 由 404 变为 410（`test_resolve` 32 → 34，`test_device_result` 61 → 65）。 B7 完成（2026-11-23），按 Q33 的决定拆分 `orchestrator.cpp`，只搬移、不改逻辑；`Orchestrator` 的类、公开接口、`orchestrator.hpp` 和全部测试文件都没有改动：`orchestrator.cpp` 保留登记、配置、查询、`handle`、`finish_handle`、提交订单、解除车辆隔离（V04 的两条入口）、设备事件、调度轮询和多个文件共用的资源与操作辅助成员（2483 行变为 830 行）；新增 `orchestrator_cancel.cpp`（取消请求，T04、T08、T25）、`orchestrator_device_result.cpp`（导航结果和装卸结果的入口、共用的过滤 E4 → E5 → E2 → E1、T05–T19）、`orchestrator_timer.cpp`（定时器编号的生成和解析、E3、退避重发、T24）、`orchestrator_resolve.cpp`（核验请求、T26 的拒绝、T20–T22）；多个文件共用的 8 项（`make_rejected_result`、`make_unchanged_order_result`、`make_record_only_result`、`retry_op_type_for_state`、`is_valid_order_state`、两个定时器编号前缀、`make_timer_id`）声明在不安装的 `src/orchestrator_internal.hpp`，实现各只有一份；两个前缀由 `constexpr` 改为 `extern const`，除此之外没有改动任何一行代码和函数内的注释。核对：按函数名提取改前和改后的 74 个定义（函数 68、类型 4、常量 2）逐个比较，72 个完全相同，2 个只差链接方式（两个前缀），内容不同、漏搬、多出、重复定义都是 0；`schedule_poll(` 仍只在 `finish_handle` 中调用。`CMakeLists.txt` 的 `add_library` 加入 4 个新源文件。gtest 仍为 410 个，全部通过；09 第 2.1 节增加“一个类可以拆成多个 `.cpp`”的例外，Q33 改为已决定。1.6 状态保持已完成。 |
| 1.7 | 不变量检查器，测试中每次 handle 后自动执行 | I1–I4、I9 | 已完成（2026-11-25） | 补充：Q26 的程序错误测试借助 `OrchestratorTestAccess` 构造内部不一致（如排队订单的 `next_op_seq` 为 0、取货站等于放货站），故意触发程序自身错误；检查器在每次 handle 后自动执行时，这几个测试须明确豁免方式。其余测试中 `program_error` 为 true 按测试失败处理（Q26 的 M1 过渡做法）。 任务 1.6 新增的同类测试：`Cancel, T04_QueuedOrderHoldsResources_ProgramError`、`Cancel, T08_ActiveOpNotFound_ProgramError`、`Cancel, InvalidStoredState_ProgramError`。 任务 1.6 B2a 新增的同类测试：`DeviceResult, OperationWithoutOrder_ProgramErrorNoReply`、`NavResult, T05_OpIdCannotBeMade_ProgramErrorNothingWritten`、`NavResult, T05_AmrIdMissing_ProgramErrorNothingWritten`、`NavResult, T05_SourceNotHeld_ProgramErrorNothingWritten`、`NavResult, T07_HoldingsNotAsExpected_ProgramErrorNothingWritten`。 任务 1.6 B2b 新增的同类测试：`NavResult, T09_HoldingsNotAsExpected_ProgramError`、`Cancel, T25_HoldingsNotAsExpected_ProgramError`。检查 I1 时只比对持有者表和活动订单，终态订单保留的 `amr_id` 不算占用。 任务 1.6 B3a-1 新增的同类测试：`Timer, T06_BackoffActiveOpMissing_ProgramError`、`Timer, T06_BackoffActiveOpNotFound_ProgramError`、`Timer, T06_BackoffAmrIdMissing_ProgramErrorNothingWritten`、`Timer, T06_BackoffOpIdCannotBeMade_ProgramErrorNothingWritten`、`Timer, T06_BackoffOpTypeNotMatchingState_ProgramError`、`Timer, T06_BackoffOpNotFailed_ProgramError`。 任务 1.6 B3a-2 新增的同类测试：`Timer, T24_AmrNotHeldByOrder_ProgramErrorNothingChanged`、`Timer, T24_StationNotHeldByOrder_ProgramErrorNothingChanged`、`Timer, T24_ActiveOpMissing_ProgramErrorNothingChanged`、`Timer, T24_ActiveOpNotFound_ProgramErrorNothingChanged`、`Timer, T24_ActiveOpNotIssuedNav_ProgramErrorNothingChanged`。 任务 1.6 B4a-3 新增的同类测试：`StationResult, T10_SourceNotHeld_ProgramErrorNothingWritten`、`StationResult, T10_AmrIdMissing_ProgramErrorNothingWritten`、`StationResult, T10_OpIdCannotBeMade_ProgramErrorNothingWritten`。 任务 1.6 B4b-1a 新增的同类测试：`NavResult, T14_DestNotHeld_ProgramErrorNothingWritten`、`NavResult, T14_AmrIdMissing_ProgramErrorNothingWritten`、`NavResult, T14_OpIdCannotBeMade_ProgramErrorNothingWritten`。 任务 1.6 B4b-2a 新增的同类测试：`StationResult, T17_HoldingsNotAsExpected_ProgramError`、`StationResult, T17_AmrNotHeldByOrder_ProgramError`、`StationResult, T17_AmrIdMissing_ProgramError`。 任务 1.6 B5a-1 新增的同类测试：`Resolve, InvalidStoredState_ProgramError`。 任务 1.6 B5b-1 新增的同类测试：`Resolve, T21_ActiveOpMissing_ProgramErrorNotAccepted`、`Resolve, T22_ActiveOpNotFound_ProgramErrorNotAccepted`、`Resolve, T21_AmrIdMissing_ProgramErrorNotAccepted`、`Resolve, T22_HoldingsNotAsExpected_ProgramErrorNotAccepted`、`Resolve, T20_OpIdCannotBeMade_ProgramErrorNotAccepted`。 任务 1.6 B6b 新增的同类测试：`Cancel, T25_ActiveOpMissing_ProgramError`、`Cancel, T25_ActiveOpNotFound_ProgramError`、`Cancel, T25_ActiveOpNotFailed_ProgramError`、`Cancel, T25_ActiveOpTypeNotMatchingState_ProgramError`、`NavResult, InvalidStoredState_ProgramError`、`Timer, BackoffInvalidStoredState_ProgramError`、`Timer, CancelTimeoutInvalidStoredState_ProgramError`。 任务 1.6 B6c 新增的同类测试：`StationResult, T17_ExtraSourceStationHeld_ProgramError`。 检查器同时核对变更集与内存：每次 handle 后，`changes.orders`、`changes.operations`、`changes.vehicles` 的每一项，与 handle 结束后按同一键从内存取得的对象逐字段相同；`changes.holdings` 的每一项与 `held_by` 的结果相同；handle 前后内存中有变化的订单、操作、车辆、持有关系和 `next_order_seq`，都必须出现在变更集中。没有变化却出现在变更集中的项不算错误（例如设备状态事件写入的车辆快照）。`program_error` 为 true 的豁免测试不做这项核对。 经作者批准，1.7 另做两项核对：（1）资源集合（04 第 2 节“持有的资源”）：每个活动订单对自己的车、取货站、放货站的持有情况与订单状态相符（QUEUED 都不持有；TO_SOURCE、LOADING、CANCELING 三项都持有；TO_DEST、UNLOADING 持有车和放货站、不持有取货站；NEEDS_RECONCILIATION 持有车和放货站，取货站可有可无）；持有别人的资源、终态订单仍持有资源由 I1、I2 报告，不重复报；不使用 I 编号，测试名和违反记录写“资源集合（04 第 2 节）”。（2）解除隔离的来源核对，归在 I1 下：处理前 QUARANTINED、处理后不再 QUARANTINED 的车，本次输入必须是对这台车被接受的 `ReleaseAmrRequested`（应答存在且 accepted 为 true、amr_id 是这台车），或操作号等于这台车处理前隔离操作号的 `NavFinished`（V04）。 开始于 2026-11-24，分 B1–B7 七批进行。 B1 已完成（2026-11-24）：新增公开头文件 `invariant_checker.hpp` 与 `src/invariant_checker.cpp`（进 `wcs_core` 库，不依赖 gtest，返回违反列表）：状态副本 `CoreStateCopy` 与 `copy_core_state`、按持有者表汇总的 `held_resources_of`、订单、操作、车辆、持有资源四个结构的逐字段比较函数（共 28 个字段，不加比较运算符）、`event_type_name`、`describe_event`、`describe_violation`，检查项“变更集与内存相同”“变更集完整”和汇总函数 `check_after_handle`；`orchestrator.hpp` 增加只读函数 `next_order_seq()`；测试辅助新增判定函数 `expect_handle_check_passed`、检查入口 `handle_and_check`、豁免入口 `handle_exempt_after_fault_injection`（要求 `program_error` 为 true），现有测试尚未接线；新增测试目标 `test_invariant_checker`，15 个测试（`FieldCompare` 4、`ChangeSetCheck` 7、`CheckEntry` 4），gtest 由 410 变为 425。入口自身的测试用手工构造的结果和违反列表测判定函数，没有新增程序错误测试，豁免清单仍为 50 个。剩余：B2 I1、I2、I9、资源集合与解除隔离来源核对；B3 I3；B4 I4 与正向测试；B5、B6 接线；B7 变异检查。 B2 已完成（2026-11-24）：检查器新增 `check_i1`（直接遍历持有者表逐项核对，一个订单持有两台车也能发现；ASSIGNED 当且仅当有持有者，持有者是存在的活动订单且 amr_id 一致；QUARANTINED 有隔离操作号、其他状态没有；处理前隔离、处理后不再隔离的车必须来自对它被接受的 `ReleaseAmrRequested` 或带它隔离操作号的 `NavFinished`）、`check_i2`、`check_i9`、`check_held_resources_by_state`（资源集合，04 第 2 节：只核对活动订单自己的车、取货站、放货站，NEEDS_RECONCILIATION 的取货站可有可无；持有别人的资源和终态订单仍持有资源由 I1、I2 报告，不重复报）；`check_after_handle` 增加输入事件参数；`resource_manager.hpp` 中指向检查器的注释改为现状；03 第 4.1 节增加 `next_order_seq()`。`test_invariant_checker` 由 15 个变为 31 个（新增 I1 7、I2 2、I9 2、资源集合 4，补“处理后不再持有任何资源”的变更集完整核对 1 个；`Complete_OperationRemovedFromMemory_Violation` 扩为操作、订单、车辆三个子情形并改名为 `Complete_EntryRemovedFromMemory_Violation`），gtest 由 425 变为 441。剩余：B3 I3；B4 I4 与正向测试；B5、B6 接线；B7 变异检查。 B3 已完成（2026-11-24）：检查器新增 `check_i3`：另写 M1 边表（04 第 3.3 节中“阶段”为 M1、改变订单状态的 20 行，每行为（原状态, 新状态, 触发源）并标 T 编号，T27、T28 不在表中），按 `changes.events` 的顺序逐条回放：起点为处理前的状态（新订单为空），每条关联订单的记录 from_state 须等于回放到的状态、须有 to_state，状态改变的记录须在边表中，自环只要求与回放一致，回放终点须等于处理后的状态；处理前后状态不同或新增的订单没有记录、不关联订单的记录带状态、记录指向处理前后都不存在的订单，均为违反；处理前存在、处理后消失的订单交给变更集“完整”核对，不重复报；逐行比较取值查表，订单状态为非法枚举值时只是查不到并报违反。加入 I3 后，B1、B2 的负向测试仍只报一项。`test_invariant_checker` 由 31 个变为 38 个（I3 7 个），gtest 由 441 变为 448。剩余：B4 I4 与正向测试；B5、B6 接线；B7 变异检查。 B4 已完成（2026-11-24）：检查器新增 `check_i4`，与 I3 的分工为：状态改变、但（原状态, 新状态, 触发源）不在 M1 边表中的记录，以及关联订单却没有 to_state 的记录，只由 I3 报，I4 跳过；状态不变的记录和不关联订单的记录，trigger 须等于本次输入事件的类型名、不能是 SchedulePoll；在边表中的记录，T03 的触发源由表规定为 SchedulePoll，其余 trigger 须等于本次输入事件的类型名；成功推进 T05、T10、T14、T17 按处理前的订单当前操作、操作状态和终结结果核对（trigger_op_id 有值，等于输入 NavFinished 或 StationFinished 的操作号和处理前订单的当前操作号，该操作处理前为 ISSUED、没有终结结果、类型与边对应，输入结果为成功）；其他记录的 trigger_op_id 为空。不解析 reason 文字。负向测试另断言违反记录的期望或实际中含对应的说明。加入 I4 后，B1–B3 的负向测试仍只报一项。新增正向测试 6 个（`InvariantPositive`：T01 与 T03 同次、完整主线 T01–T17、T20 新一轮、T24 后旧订单保留 amr_id 而车辆隔离、V04 两条路径后车被新订单持有、自环与过期）。`test_invariant_checker` 由 38 个变为 51 个（I4 7 个、正向 6 个），gtest 由 448 变为 461。剩余：B5、B6 接线；B7 变异检查。 B5 已完成（2026-11-24）：接线一。`orchestrator_test_support` 中经过 handle 的 5 处（`submit_accepted`、`bring_up` 两次、`send_online`、`send_ready`）改走检查入口 `handle_and_check`，新增事件构造函数 `make_ready`（`send_ready` 与豁免调用共用，事件与原写法相同）；`test_orchestrator.cpp` 的 32 处和 `test_cancel.cpp` 的 5 处全部改走检查入口，其中故障注入后的那一次 handle 改用豁免入口 `handle_exempt_after_fault_injection`：`test_cancel.cpp` 8 个测试（`Cancel, T04_QueuedOrderHoldsResources_ProgramError`、`T08_ActiveOpNotFound_ProgramError`、`InvalidStoredState_ProgramError`、`T25_HoldingsNotAsExpected_ProgramError`、`T25_ActiveOpMissing_ProgramError`、`T25_ActiveOpNotFound_ProgramError`、`T25_ActiveOpNotFailed_ProgramError`、`T25_ActiveOpTypeNotMatchingState_ProgramError`），`test_orchestrator.cpp` 5 个测试（`Schedule, T03_PollErrorOpIdFails_…`、`T03_PollErrorAcquireFails_NothingHeld`、`T03_PollErrorAfterT01_ReplyAndT01ChangesKept`、`T03_PollErrorOnSecondOrder_FirstDispatchKept`、`T03_PollErrorOnHead_LaterOrderNotDispatched`）；`T03_InternalErrorResult_ProgramErrorSetAndPollSkipped` 不经过 handle，没有豁免调用。只改调用方式，没有改任何断言、测试名，没有增删测试；三个文件中除两个入口外不再有 `.handle(`。`test_device_result.cpp`、`test_timer.cpp`、`test_resolve.cpp` 经 support 的辅助函数的调用同时开始被检查，它们自己的 `send_*` 和故障注入仍待 B6。gtest 仍为 461 个，全部通过，没有测试被检查器判为失败。剩余：B6 接线二；B7 变异检查。 B6 已完成（2026-11-24）：接线二。`test_device_result.cpp`、`test_timer.cpp`、`test_resolve.cpp` 中经过 handle 的 `send_*` 和直接调用全部改走检查入口 `handle_and_check`，故障注入后的那一次 handle 改用豁免入口 `handle_exempt_after_fault_injection`：`test_device_result.cpp` 17 个测试（18 个调用点，`NavResult, InvalidStoredState_ProgramError` 的两个子情形各一次）、`test_timer.cpp` 13 个测试（14 个调用点，`Timer, BackoffInvalidStoredState_ProgramError` 两个子情形、`T24_StationNotHeldByOrder_ProgramErrorNothingChanged` 和 `T24_ActiveOpNotIssuedNav_ProgramErrorNothingChanged` 的循环各一次）、`test_resolve.cpp` 6 个测试（6 个调用点），事件构造函数 `make_nav_result`、`make_station_result`（test_device_result）、`make_timer`（test_timer）、`make_resolve`（test_resolve）构造的事件与原 `send_*` 逐字段相同；只改调用方式，不改任何断言、测试名，不增删测试。核对：测试目录中除 `orchestrator_test_support.cpp` 的两个入口外不再有 `.handle(`；含豁免调用的测试共 49 个（`test_cancel` 8、`test_device_result` 17、`test_orchestrator` 5、`test_resolve` 6、`test_timer` 13），加上不含豁免调用的 `Schedule, T03_InternalErrorResult_ProgramErrorSetAndPollSkipped`，与本说明栏逐名列出的 44 个加 6 个原 Q26 测试共 50 个完全一致（脚本在仓库外，不提交；`CheckEntry, ExemptCallWithoutProgramError_Fails` 是豁免入口自身的测试，故意在没有程序错误的调用上使用豁免入口，不属于清单）。03 新增第 4.4 节（不变量检查器）、07 第 1 节 L1 行补充检查器和豁免的说明、1.9 说明栏补充 `InvariantPositive` 不计入转移覆盖。没有测试被检查器判为失败，gtest 仍为 461 个。剩余：B7 变异检查。 B7 已做完变异检查（2026-11-24），全部用编辑改回原样，`git diff HEAD -- src/wcs_core` 为空，清空后构建警告 0，580 项测试全部通过，gtest 461：每项临时改动一处生产代码，构建后运行全部测试可执行文件。（1）T10 不把持有关系写进变更集：44 个测试被“变更集完整”报出；（2）T03 不把车辆写进变更集：216 个测试被报出，其中“变更集完整”215 个、“变更集与内存相同”9 个（T07 等先释放车辆、同一次 handle 的 T03 又重新分配，变更集里留着旧状态）；（3）T03 记录的触发源写成 OrderSubmitted：216 个测试被 I3 报出，I4 没有重复报，另有 1 个被豁免的测试只靠自己的断言失败；（4）T05 不填 trigger_op_id：91 个测试被 I4 报出；（5）T24 少释放放货站：20 个测试被 I2 报出，同时“变更集与内存相同”也报出；（6）T10 不释放取货站：44 个测试被“资源集合”报出，其中 4 个因 T17 的既有防御触发程序错误，同时出现 `program_error` 和 I3；（7）T21 不释放取货站：2 个测试被“资源集合”报出；（8）E5 解除隔离时不核对隔离操作号：只去掉 `orchestrator_device_result.cpp` 中的条件（8a）时，ResourceManager 的 `QUARANTINE_OP_MISMATCH` 仍拒绝释放，车辆保持隔离，没有发生不合法的解除，1 个测试被 `program_error` 判失败，I1 没有可报的内容；再去掉 `resource_manager.cpp` 中的第二道核对（8b）后，车辆被不合法地放出，`EventValidity, E5_OldOpWhileQuarantinedForAnotherOp_StaysQuarantined` 被 I1 的解除隔离来源核对报出，另有 2 个 ResourceManager 测试靠原有断言失败。第（8）项经用户确认认定为按期望发现：8a 没有产生不合法状态，程序错误已由检查入口判失败；8b 证明 I1 的来源核对有效。1.7 于 2026-11-25 标为已完成。 整体代码审查后的修复（分 B8a、B8b、B8c、B8d 四批，1.7 状态保持已完成），范围：（1）I4 核对非成功推进的事件内容：取消（T04、T08、T25）请求的订单号是记录的订单；设备结果（T07、T09、T12、T13、T16、T19）的操作号是处理前订单的当前操作号，结果类别与 04 第 3.3 节“事件”列相符（T07、T16 只能是导航失败；T09 为成功、失败、已取消之一；T12 为被拒或失败；T13 为 FAULT；T19 为被拒、失败或 FAULT；无法识别的装卸结果码按 FAULT 处理），处理前该操作存在、为 ISSUED、没有终结结果、类型与边对应；取消超时（T24）的定时器是该订单的取消超时定时器，代次等于处理前订单的代次（E3）；人工核验（T20–T22）的订单号一致、确认设备已停止、货物位置与边相符、abort 与新状态相符，T20 回到取货站时处理前订单持有取货站；T08 要求处理前当前操作是进行中的导航，T25 要求不是；T01 的订单字段与输入一致。不核对“条件”列中依赖计数和调度的部分（尝试是否用尽、先进先出、资源是否空闲），不调用 `decide_transition`，不解析 reason。（2）I4 成功推进（T05、T10、T14、T17）另按处理后的状态核对：操作属于记录的订单，处理后为 SUCCEEDED、终结结果为 SUCCEEDED；T05、T10、T14 之后当前操作是新建的、类型对应的 ISSUED 操作；T17 之后的当前操作号 04 没有规定，不核对。同一次处理的记录中，第一条 SchedulePoll 记录之后不得再出现其他记录（04 第 6 节）。（3）I1 隔离相关：按导航结果解除隔离（V04）时，结果须是合法的导航终结结果，隔离操作处理前存在、是这台车的导航操作、不是 ABANDONED（E4）、所属订单已是终态（E5）；处理后为 QUARANTINED 的车，隔离操作号指向这台车的导航操作；处理前后都隔离时隔离操作号不变；进入隔离（V03）时本次输入须是 TimerFired，且处理前持有这台车的订单本次有状态改变的记录。（4）状态副本直接复制 ResourceManager 的两张持有者表（新增只读函数 `amr_owners()`、`station_owners()`，补测试专用友元）。（5）新增检查项“取值合法”：处理后订单的货物位置、车辆状态、操作的类型、状态和终结结果是合法枚举值；订单状态的合法性由 I3 报告；其他检查项遇到非法值不重复报。（6）资源集合补充：活动订单的取货站不等于放货站（A2），QUEUED 订单没有 `amr_id` 和当前操作号。（7）测试：负向测试同时匹配违反的具体原因和第几条事件记录；审查中构造的漏检反例全部转为回归测试；补充合法流程的正向测试；新增代码的布尔命名按 09 第 2.2 节修正。B8a 已完成（2026-11-25）：（7）中的测试加强、正向测试和命名修正，新增 4 个测试，`test_invariant_checker` 由 51 个变为 55 个，gtest 由 461 变为 465。 B8b 已完成（2026-11-26）：（1）中的事件内容核对。检查器新增 `check_event_content` 及取消、取消超时、核验、受理、设备结果五类内容核对（结果类别由列出全部取值的 switch 归类：导航结果分成功、失败、已取消、非法；装卸结果分成功、被拒或失败、FAULT 或无法识别），只在记录的触发源等于输入事件的类型时核对；`check_i4` 增加处理后状态参数（T01 核对订单字段用）。新增 6 个负向测试（共 34 个子情形，每个子情形只报 I4 一条，匹配具体原因和第 1 条事件记录）：`I4_RequestNotForRecordOrder_Violation`、`I4_CancelActiveNavNotMatchingEdge_Violation`、`I4_DeviceResultNotCurrentIssuedOperation_Violation`、`I4_DeviceResultCategoryNotMatchingEdge_Violation`、`I4_CancelTimeoutTimerNotMatching_Violation`、`I4_ResolveStatementNotMatchingEdge_Violation`；加入检查前这 34 个子情形检查器全部返回空。各边内容合法的情形由接线后的业务测试和 `InvariantPositive` 覆盖，没有误报。`test_invariant_checker` 由 55 个变为 61 个，gtest 由 465 变为 471。剩余：B8c（（2）、（3））、B8d（（4）–（6））。 B8c 已完成（2026-11-26）：（2）、（3）。I4：成功推进另按处理后的状态核对（成功推进的规则表增加推进后新建操作的类型，T17 为空）；记录循环中遇到第一条 SchedulePoll 记录之后，再出现其他记录即违反。I1：处理后 QUARANTINED 的车，隔离操作号指向处理后存在的、这台车的导航操作；处理前后都隔离时隔离操作号不变；V03 进入隔离的来源；V04 按导航结果解除隔离时另核对合法终结结果、E4、E5。新增 7 个测试：负向 `I4_SuccessAdvanceAfterStateNotMatching_Violation`（10 个子情形）、`I4_PollRecordBeforeEventRecord_Violation`（同一订单的组合子情形断言违反项正好是 I3、I4 两项，新增辅助函数 `expect_exactly_checks_fail`；跨订单子情形只报 I4）、`I1_QuarantineReleasedByInvalidNavResult_Violation`（6）、`I1_QuarantineOpIdNotValidOperation_Violation`（3）、`I1_QuarantineOpIdChangedWhileQuarantined_Violation`（2）、`I1_QuarantineEnteredWithoutCancelTimeout_Violation`（3），正向 `I1_QuarantineReleasedByEachNavResult_NoViolation`；加入检查前，单目标的 25 个子情形检查器全部返回空，组合子情形只报 I3。`I3_RecordsOutOfOrder_Violation` 只改构造：由“T03 的记录排在 T01 之前”改为“T08 之后追加一条 CANCELING 自环再颠倒”，测试名和断言目标不变。`test_invariant_checker` 由 61 个变为 68 个，gtest 由 471 变为 478。剩余：B8d（（4）–（6））。 B8d 已完成（2026-11-26）：（4）–（6）。`resource_manager.hpp` 增加只读函数 `amr_owners()`、`station_owners()` 和测试专用友元 `OrchestratorTestAccess`（注释同步，`resource_manager.cpp` 不变），`copy_core_state` 直接复制两张持有者表；测试辅助新增 `set_amr_owner`、`set_station_owner`。新增检查项“取值合法”（`InvariantCheck::VALUES_VALID`，`check_values_valid`）：处理后订单的货物位置、车辆状态、操作的类型、状态和终结结果；订单状态归 I3：自环记录带非法值、没有记录的订单前后都是同一个非法值时单独报。I1、I4（成功推进的处理前后核对、设备结果和取消的内容核对）、隔离操作号核对、V04 的条件遇到非法值都跳过，不重复报。资源集合补充 A2 和 QUEUED 订单的 `amr_id`、当前操作号。新增 5 个测试：`CopyCoreState, OwnerEntriesOfUnregisteredResources_ReportedByI1AndI2`（直接复制只报 I1、I2；经过检查入口用 `EXPECT_NONFATAL_FAILURE` 断言失败，不是程序错误测试，不登记豁免清单）、`ValuesValid, InvalidEnumInState_Violation`（12 个子情形）、`Invariant, I3_InvalidStateWithoutEdge_Violation`（3）、`HeldResourcesByState, SourceEqualsDest_Violation`（1）、`HeldResourcesByState, QueuedOrderWithAmrOrActiveOp_Violation`（2）；修复前这些子情形检查器返回空，或由其他检查项重复报出。`test_invariant_checker` 由 68 个变为 73 个，gtest 由 478 变为 483。整体代码审查后的修复全部完成（2026-11-26）。 复核后的修复（分 B9a、B9b 两批，1.7 状态保持已完成）。B9a 已完成（2026-11-27）：只补测试，不改检查器。步骤类子情形增加事件记录序号的匹配（成功推进和非法状态自环指向第 1 条记录）；补 T01 取货站、放货站与输入不同，进入隔离（V03）的两个来源条件各自单独违反，T08 当前操作是进行中的装货；正向补 T09 成功、失败两种结果与 V04 已取消结果之后同一次处理中分配排队订单。新增 1 个测试，`test_invariant_checker` 由 73 个变为 74 个，gtest 由 483 变为 484；7 项临时改动检查器的变异演示均被发现。剩余：B9b（修改检查器）。 B9b 已完成（2026-11-27）：核对处理前操作的状态、类型、终结结果时，只有处理后同一操作不存在或同一字段仍是非法值才跳过，处理后已合法时按前置条件不成立报告（成功推进、非成功推进的设备结果、T08 和 T25、V04 按导航结果解除隔离四条路径；新增三个判断函数，`nav_release_problem`、取消和设备结果的核对增加处理后状态参数）；成功推进后旧操作仍属于记录的订单，T05、T10、T14 新建的当前操作属于记录的订单、没有终结结果；非成功推进的设备结果操作属于记录的订单；进入隔离（V03）的来源成立且隔离操作号本身合法时，隔离操作号等于处理前持有者订单的当前操作号（持有者订单处理前不存在时跳过）。在现有 7 个测试中新增 14 个子情形，测试数不变（`test_invariant_checker` 74 个，gtest 484）；修复前其中 13 个返回空或多报 I4，1 个（新建操作的非法终结结果只由取值合法报）修复前后都通过；11 项临时改动检查器的变异演示均被发现；现有子情形的预期没有改变。`invariant_checker.hpp` 注释和 03 第 4.4 节同步。复核后的修复（B9a、B9b）全部完成。 |
| 1.8 | 场景回放器（读 `scenarios/*.yaml`，属于测试目标）与至少 8 个场景 | 07 第 3 节 | 已完成（2026-11-28） | 补充：场景格式（07 第 3 节）的 initial 没有写设备的在线、就绪标志，而 ResourceManager 登记的设备默认离线、未就绪，订单永远不会被分配；开始前决定：在 initial 里写明初始标志，或规定回放器默认让设备上线、就绪。 开始于 2026-11-27，分六批：1a 接入 yaml-cpp、场景数据结构、严格读取、`initial` 与事件参数的解析；1b 各项期望、最终状态、`covers` 与整个场景文件的解析；1c 比对函数；1d 执行器、场景清单与目录核对、07 第 3 节的两个示例场景及该节定稿；2a 失败、尝试用尽、FAULT 与人工核验场景；2b 取消、车辆隔离、先进先出场景与收尾文档。 1a 已完成（2026-11-27）：新增测试目标 `test_scenario_replay`（yaml-cpp 只链接到它，package.xml 只加 `<test_depend>`）；`test/scenario_model.hpp/.cpp`（场景数据结构、名字与枚举对照）、`test/scenario_parser.hpp/.cpp`（`parse_initial_text`、`parse_event_text`，拒绝未知键、重复键、yes/on 之类的布尔写法、前导零等整数写法、空值和多文档）、`test/test_scenario_parser.cpp` 15 个测试；gtest 由 484 变为 499；6 项临时改动解析器的变异演示均被发现。内核库和公开头文件没有改动。剩余：1b–2b。 1b 已完成（2026-11-28）：解析器支持整个场景文件：顶层结构、每步的应答、订单状态、命令（报警写 `order_id` 和规格编号 `cause`）、`expect_logged`、车辆和持有关系、`expect_final`，`covers` 的写法、M1 范围和重复检查；`parse_scenario_text`、`load_scenario_file` 的失败信息写明文件名、第几步、字段和行号；新增 15 个测试，`test_scenario_replay` 30 个，gtest 由 499 变为 514；10 项临时改动解析器的变异演示均被发现。剩余：1c–2b。 1c 已完成（2026-11-28）：新增 `test/scenario_compare.hpp/.cpp`（纯函数 `compare_step`、`compare_final`，返回全部差异；比对应答、订单状态、命令、`expect_logged`、可选的车辆状态和持有者、最终状态）和 `test/test_scenario_compare.cpp` 19 个测试；解析器的失败信息去掉 `steps[i]`，只写第几步、字段路径和行号；`test_scenario_replay` 49 个，gtest 由 514 变为 533；18 项临时改动比对函数的变异演示均被发现。剩余：1d–2b。 1d 已完成（2026-11-28）：比对函数补两处（同一编号出现在两张持有者表时报差异；没写 `expect_logged` 时，重复、过期、已放弃的记录伴随状态变更要报差异）；新增 `test/scenario_runner.hpp/.cpp`（`run_scenario`：登记、`configure`、设备上线就绪、逐步经检查入口执行并比对、最终状态、`covers` 核对）、`test/test_scenarios.cpp`（场景清单、目录核对、场景回放、执行器测试）、仓库根目录 `scenarios/` 下 2 个场景；场景目录由 CMake 以 `WCS_SCENARIO_DIR` 传入；`test_scenario_replay` 63 个，gtest 由 533 变为 547；14 项临时改动的变异演示均被发现。07 第 1 节 L2 行与第 3 节场景文件格式已定稿（2026-11-28）。剩余：2a、2b。 2a 已完成（2026-11-28）：`scenarios/` 新增 7 个场景（去取货站导航、装货、去放货站导航、卸货各自尝试用尽，装货和卸货 FAULT 后的人工核验与迟到结果），共 9 个；清单下限设为 8（`ScenarioFiles.ListHasEnoughScenarios`）；`test_scenario_replay` 71 个，gtest 由 547 变为 555；运行结果与按 04 推算的期望一致，生产代码没有改动；8 项临时改动清单和场景期望的变异演示均被发现。剩余：2b。 2b 场景已完成（2026-11-28）：`scenarios/` 新增 6 个场景（重复提交与装货前后的取消、导航途中取消、等待重试时取消、取消超时后分别由导航结果和操作员解除隔离、两个订单严格先进先出），共 15 个；`test_scenario_replay` 77 个，gtest 由 555 变为 561；运行结果与按 04 推算的期望一致，生产代码没有改动；8 项临时改动场景期望的变异演示均被发现。收尾文档（03 第 9 节、08 第 4 节、09 第 2.1 节与 1.9 说明栏）已写入。 审查后的修复（分 a1、a2、b1、b2 四批，1.8 状态保持已完成），范围：a1 检查入口返回本次检查结果并计数，执行器不再用累计的 `HasFailure`，`covers` 只看步骤中的事件；a2 比对函数：“过期”按事件类型只认一个编号，“只记录”核对记录所属的订单，没写 `expect_logged` 时 E5 只有按 V04 由导航结果解除隔离这一种例外；b1 解析器：拒绝显式 tag、anchor、alias、合并键、BOM，行号更准，检查读取是否完整，报警 `cause` 限于 M1 编号，名称不能全是空白；b2 名字对照测试、规范整理与 07 的文字修改。 a1 已完成（2026-11-28）：`orchestrator_test_support` 新增 `handle_with_check`（返回 `CheckedHandle`：结果、处理前后状态、本次是否通过）、`is_handle_check_passed`、`checked_handle_count`，`handle_and_check` 改为调用前者；`run_scenario` 的 `has_failure` 参数换成处理事件的函数；`covers` 不收集初始化事件；`strict_fifo_two_orders` 的 `covers` 去掉 V05（步骤中只有工作站就绪）；新增 8 个测试，替换 1 个（`CheckerFailure_StopsAtThatPoint`）；`test_scenario_replay` 81 个，`test_invariant_checker` 77 个，gtest 由 561 变为 568；11 项临时改动的变异演示均被发现。剩余：a2、b1、b2。 a2 已完成（2026-11-28）：`compare_step` 增加处理前状态的参数（执行器传入检查器用的那一份）；`expect_logged: 过期` 对设备结果只认 E1、对定时器只认 E3；写了 `expect_logged` 时核对记录所属的订单和状态（设备结果按操作号查，查不到操作时记录不得关联订单；定时器按 03 第 4.3 节的编号格式反推订单）；没写 `expect_logged` 时任何一条记录都不能是 E1–E5 的“只记录”原因，E5 只有按 V04 由导航结果解除隔离、其余记录和变更都来自同一次处理中的调度这一种例外；新增 14 个测试，原来以装卸结果表示 V04 的正例改为负例；`test_scenario_replay` 95 个，gtest 由 568 变为 582；40 项临时改动的变异演示均被发现（其中 1 项先发现缺少负例，补上后被发现）。剩余：b1、b2。 b1 已完成（2026-11-28）：比对函数补一处：写了 `expect_logged: 已结束` 而车辆正因这个导航操作隔离时报差异（应当按 V04 解除）；解析器加载前先扫描 YAML 事件流，拒绝显式 tag（看原文首字符）、anchor、alias，拒绝合并键、BOM 和 NUL 字节；事件名错误、离线却就绪、多个文档的行号指向出错处；`read_all` 检查读取是否完整；报警 `cause` 限于 M1 编号；名称不能全是空白；新增 9 个测试；`test_scenario_replay` 104 个，gtest 由 582 变为 591；32 项临时改动的变异演示均被发现。剩余：b2。 b2 代码部分已完成（2026-11-28）：名字与枚举值的对照测试改为逐项写死、两个方向分别核对（替换 `Names_RoundTripAndUnknownRejected`）；名字转换函数补 Doxygen 说明；`is_covered` 对空串和不认识的前缀返回 false；删除未用的 include，补直接包含的标准库头文件；新增 3 个测试，替换 1 个；`test_scenario_replay` 106 个，gtest 由 591 变为 593；13 项临时改动的变异演示均被发现。07 第 1 节和第 3 节的文字已写入（2026-11-29），1.8 的审查后修复全部完成。 复核修复分 c1a、c1b、c2 三批。c1a 已完成（2026-11-29）：比对函数新增 `required_handling`，只由输入事件和处理前的状态按 04 第 3.1 节判定应当只记录（哪一种）、应当按 V04 解除隔离，还是不被拦截，写了和没写 `expect_logged` 两个方向都按它核对；应当解除隔离时第一条记录必须是该订单的 E5，其余记录的原因必须以 `T03：` 开头；手工样本改为各种类前提成立的状态；新增 17 个测试，`test_scenario_replay` 123 个，gtest 由 593 变为 610；18 项计划内和 4 项附加的临时改动变异演示均被发现；15 个场景未改，生产代码未改。剩余：c1b（解除隔离时车辆标志不变、检查入口的回归测试）、c2（注释、测试写法与 07 的文字；07 第 3.2 节将在 c2 同步，在那之前落后于实现）。 c1b 已完成（2026-11-29）：解除隔离的车和同一次调度分配的车，在线、就绪标志必须与处理前一致；子进程测试 `ScenarioRunnerDeathTest` 先真的留下一条失败，再回放正确的场景，守住检查结果只看本次；`CheckEntry.ResultReflectsThisCallOnly` 的匹配文字收紧到具体字段；新增 5 个测试，`test_scenario_replay` 128 个，gtest 由 610 变为 615；4 项计划内和 2 项附加的临时改动变异演示均被发现；15 个场景未改，生产代码未改。剩余：c2。 c2 代码部分已完成（2026-11-29）：`read_all` 的说明写明只支持默认异常掩码的流；`CheckEntry.ResultReflectsThisCallOnly` 处理事件之后重新取订单；`orchestrator_test_support.hpp` 中本任务新增的公开声明改为 Doxygen 说明；没有行为变化，测试数不变（`test_scenario_replay` 128 个，gtest 615）。07 的文字待确认。 c2 已完成（2026-11-29）：07 第 3.1 节整数写法、第 3.2 节只记录与解除隔离的判定和核对已与实现同步；1.8 的复核修复全部完成。 |
| 1.9 | `tools/check_transition_coverage.py`；用 lcov 测覆盖率并记录 | C1、C2 | 已完成（2026-11-30） | 补充：测试套件 `InvariantPositive`（`test_invariant_checker.cpp`）验证的是不变量检查器不误报，测试名中的 T 编号只说明它走过的流程，不是对该转移本身的测试；统计 C1 时不计入，C2 统计全部 gtest 测试执行到的行。场景不计入 C1，`covers` 不作为证据；场景回放器自身的测试名（`ScenarioParser`、`ScenarioCompare`、`ScenarioRunner`、`ScenarioFiles`）不含编号，不计入。 审查后的修复（分六批，1.9 状态保持已完成），范围：规格解析：定义行和第 9 节的表格行允许正常空白和列对齐，表头去掉空白后比较，分隔线每格是三个以上的 -（两端可带冒号），第 9 节的表格遇到任何级别的标题停止，M1 列没有编号时报错，单元格中相邻两个编号之间只认 –（范围，两侧可有空白）和顿号、逗号、分号、括号（分开），其他连接写法报错，定义编号只从 04 第 2.1、3.1、3.2、3.3、8 节读取，规格的反例改用独立样本、只有一个测试读真实的 04 并按定义顺序精确比较；CTest 记录与过期检查：核对 CTest 最近一次运行的记录，gtest 目标全部通过并与结果文件一一对应，`--build-dir` 可指向覆盖率构建，过期检查用纳秒并包括各层目录和实际的测试目录；结果文件：只接受“testsuites → testsuite → testcase”的层次，套件的失败计数必须为 0，条目的 classname 必须是“wcs_core.所在套件名”，根或套件带不为 0 的 skipped 属性时报错，测试状态只接受白名单组合；测试源码：拒绝 `AddGlobalTestEnvironment`，普通测试名与源码完全相同，参数化测试的全部实例通过才计入，名字以编号开头的测试不能用 `TEST_P`，源码中同一测试出现两次时报错并写出文件名，没有运行的测试也检查编号；文档：07 第 2、5 节，08 第 7.1 节，09 第 5 节；按新的 08 第 7.2 节重测覆盖率，记入 07 第 7 节。 规格解析已完成（2026-12-05）：定义编号只读五个定义小节，表格行允许缩进和列对齐，表头去掉空白后比较，分隔线每格三个以上的 -，第 9 节的表格遇到任何级别的标题停止，M1 列为空、编号之间的连接写法不认识时报错，规格的反例改用独立样本；unittest 由 87 项变为 97 项；脚本退出码 0，48 / 48。剩余：CTest 记录与过期检查、结果文件、测试源码、文档、覆盖率重测。 CTest 记录与过期检查已完成（2026-12-05）：新增 `read_ctest_record`、`check_ctest_record`、`_parse_xml`，核对 `Testing/TAG` 指向的 CTest 最近一次运行的记录，标签为 gtest 的目标全部通过并与结果文件一一对应；参数 `--results-dir` 改为 `--build-dir`（默认 `build/wcs_core`），结果目录和 CTest 记录都由它算出；过期检查改用整数纳秒，源码目录本身和各层子目录、`--tests-dir` 指定的目录也参与比较，时间相同不算过期，时间差写到纳秒；输出新增 CTest 记录一行；unittest 由 97 项变为 110 项；脚本退出码 0，48 / 48，`--build-dir coverage/build/wcs_core` 同样 0，48 / 48。剩余：结果文件、测试源码、文档、覆盖率重测。 结果文件已完成（2026-12-05）：`_read_result_file` 只接受“testsuites → testsuite → testcase”的层次，根下出现 testsuite 以外的元素、套件下出现 testcase 以外的元素（包括直接的 failure、error）时报错，条目只从这一层取；根和每个套件的 failures、errors 必须为 0，带 skipped 属性时也必须为 0；条目的 classname 必须是“wcs_core.所在套件名”；测试状态只接受 run/completed（通过）、run/skipped（可带 skipped 子元素）和 notrun/suppressed（没有运行），其他组合报错；新增 `_check_counts`、`_read_case`；unittest 由 110 项变为 117 项；脚本退出码 0，48 / 48。剩余：测试源码、文档、覆盖率重测。 测试源码与编号已完成（2026-12-05）：测试目录（含各层子目录）中的 .cpp、.hpp 出现 `AddGlobalTestEnvironment` 时报错，注释中出现也算；`read_source_tests` 返回“（套件名，测试名）→（宏名，文件名）”，同一个测试在源码中出现两次时报错并写出两个文件名；名字开头是编号的测试（先去掉 `DISABLED_`，位数不对的也算）用了 `TEST_P` 时报错；文件头的退出码说明改为“有通过的测试”。与原定范围的调整：参数化测试改为“名字开头是编号的测试不能用 TEST_P”，不再按实例统计；测试名与源码的严格对应（宏的种类、带 / 的写法）、没有运行的测试的编号检查不做，改为在文档中记为局限。测试目录的实际组成：本层 18 个 .cpp（13 个 `test_*.cpp`、5 个辅助源文件）、5 个 .hpp，没有子目录。unittest 由 117 项变为 125 项；脚本退出码 0，601 个测试宏，48 / 48。剩余：文档与覆盖率重测。 文档与覆盖率重测已完成（2026-12-05）；行覆盖率 97.0%（3066 / 3160）；审查后的修复全部完成。 |
| 1.10 | M1 收尾整理：不变量检查器中 17 个旧的 TriggerCase 补上 violation_count；为检查器中“新车辆不在变更集合中”的未覆盖检查补测试；README 的“当前状态”和“快速开始”按 M1 现状更新 | I1–I4、I9 | 已完成（2026-12-07） | 只补测试和文档，不改内核逻辑；完成后重测 C1。开始于 2026-12-07。17 个 TriggerCase 补上 violation_count；新增测试 ChangeSetCheck, Complete_NewVehicleNotInChanges_Violation；README“当前状态”“快速开始”按 M1 现状更新；C1 重测 48 / 48 |
| 1.11 | 持续集成：GitHub Actions 在 `ros:humble` 容器中构建 `wcs_core`，运行全部测试和规格编号核对脚本 | 07 C9 | 未开始 | 推送到 main 时运行 |
| 1.12 | Sanitizer 构建：用 AddressSanitizer 和 UndefinedBehaviorSanitizer 构建并运行全部 gtest，发现问题即修复；之后把这项检查加入持续集成 | — | 未开始 | 修改内核代码时重测 C1；任务完成时统一重测 C2，并在 07 第 5、7 节更新记录 |
| 1.13 | M1 规格定案：Q27、Q28、Q30、Q34；04 第 9 节 T13、T19 一行的 A 级修改，以及引用这行原文的单元测试；确定“超时（4.4 节）”一行在 M1 的测试证据 | Q27、Q28、Q30、Q34；04 第 9 节 | 未开始 | B 级、C 级修改按规格修改流程处理 |
| 1.14 | M1 阶段验收：新克隆的干净构建检查（08 第 8 节，由用户执行）；整体代码与文档审查，发现的问题分批修复 | 08 第 8 节 | 未开始 | 全部完成后，按第 1 节完成标准建议切换到 M2 |

状态取值：未开始 / 进行中 / 已完成 / 受阻。

## 4. 阶段一览

| 阶段 | 内容 | 状态 |
| --- | --- | --- |
| M1 | 核心引擎（纯 C++） | 进行中 |
| M2 | ROS2 外壳与虚拟设备 | 未开始 |
| M3 | Gazebo + Nav2 | 未开始 |
| M4 | 持久化与崩溃恢复 | 未开始 |
| M5 | 标准协议与异构设备（VDA 5050、Modbus TCP） | 未开始 |
| M6 | 多车调度与交通管制 | 未开始 |
| M7 | 验证与交付（CI、实验、文档、演示） | 未开始 |

M3 的完成标准除功能外还包括：一份可复现的启动说明、一段短演示视频、正常与失败两种情况的事件时间线、一次真实排障记录。

## 5. 最近一次更新

| 项目 | 内容 |
| --- | --- |
| 日期 | 2026-12-07 |
| 完成内容 | 任务 1.10，内核代码没有改动 |
| 验证 | 按 08 第 7.1 节，退出码 0，编译警告 0 条，C1 48 / 48；769 项全部通过（gtest 616）；覆盖率只做核对，未记入文档，C2 在任务 1.12 统一重测 |
| 下一步 | 任务 1.11 |

## 6. 待决事项与已知问题

| 编号 | 内容 | 处理时间 | 状态 |
| --- | --- | --- | --- |
| Q1 | 建包时保留哪些 `ament_lint` 检查（见 [09 代码规范](09_coding_standards.md) 2.4） | 任务 1.1 | 已决定（2026-11-11）：保留除 copyright 以外的全部检查，处理方式见 09 第 2.4 节 |
| Q2 | 重启恢复：按订单状态逐一规定恢复动作（包括等待重试、取消中、人工核验中、车辆隔离），以及哪些计时信息需要持久化；补充（Q18 审查）：T24、T27 之后遗留 `ISSUED` 的导航操作如何恢复：现有转移表没有规定这两条将导航操作移出 `ISSUED`，不能仅凭 `ISSUED` 就重发已结束订单的导航；需明确隔离车辆关联的旧操作及必要订单记录如何加载、如何处理迟到结果、如何清理遗留状态 | M4 开始前 | 待处理 |
| Q3 | 仿真设备自身崩溃时，“执行动作”与“记录结果”之间的空窗：设备侧恢复协议、`sim_world` 货物位置与去重记录的原子更新、无法确认时返回 FAULT | M2 开始前 | 待处理 |
| Q4 | 依赖按阶段记录实际验证过的包名、版本、源码提交和安装方式；Ubuntu 22.04 的 apt 中已有 `libpaho-mqttpp-dev`，优先验证 apt 路径 | M2 开始前，并在每个阶段更新 | 待处理 |
| Q5 | 测试矩阵：按“转移 + 条件分支 + 竞争时序”列出用例；增加订单与货物层面的重复动作检查；明确发送日志能证明的范围 | M4 开始前 | 待处理 |
| Q6 | 不变量的证明范围：区分数据库结构约束、跨表业务约束、设备行为约束；增加订单状态与所需资源集合的一致性检查（内核检查器部分已在任务 1.7 实现，测试中每次 handle 后自动执行；SQL 部分仍待处理） | M4 开始前 | 待处理 |
| Q7 | 单实例锁的保证范围：固定控制域锁，测试实例隔离设备命名空间与 MQTT 主题 | M4 开始前 | 待处理 |
| Q8 | Modbus：执行中记录的持久化与重启处理、历史记录保留范围、旧连接失效、序号回绕的前提条件；必要时收窄设备契约；另：工作站如何识别当前装卸的 AMR（Modbus 寄存器表没有 amr_id，见 05 的 StationOperation） | M5 开始前 | 待处理 |
| Q9 | VDA 5050：操作号与 orderId / orderUpdateId 的对应关系；区分已发送、已接受、执行中、成功、拒绝、取消完成；状态新鲜度判断；重连与旧状态的测试 | M5 开始前 | 待处理 |
| Q10 | 交通资源：反向边与交叉边的互斥、占用释放条件、独立于订单的车辆占位、掉线车辆的处理；补充（Q26 审查）：M6 有界跳过的“越过次数”以实际越过该订单并成功分配后续订单为依据，空轮询不消耗次数；计数口径与持久化在 M6 前确定 | M6 开始前 | 待处理 |
| Q11 | Gazebo 多车集成：命名空间、TF、话题、定位初值、仿真时间与业务时钟 | M6 开始前 | 待处理 |
| Q12 | 多车实验场景：增加取放站数量和不同路线，分别测工作站瓶颈、交通瓶颈和调度策略 | M6 开始前 | 待处理 |
| Q13 | M2、M3 阶段（判定表 M4 才生效）遇到无法确认是否送达的命令时如何处理，需要在 04 中明确；补充：取消命令发送失败时，不得伪造原导航的终结结果；同一操作重发失败，不能证明之前没有送达；查询发送失败的处理 | M2 开始前 | 待处理 |
| Q14 | M4 起崩溃注入矩阵（07 第 1 节 L4）重启后校验 I1–I7、I9，不含 I8；M6 起是否需要在重启后校验路段预约（I8） | M6 开始前 | 待处理 |
| Q15 | 运行时发现不变量违反后的处理策略：影响范围（只停该订单，还是涉及它持有的车辆和工作站）、还能继续处理哪些事件、如何恢复。R9 中在 03、09 的相应说法后注明“运行时策略见 Q15”；运行时若对 program_error 的结果也运行不变量检查器，程序错误记录关联订单却没有状态字段，I3 会重复报出，须一并决定处理方式（见任务 1.7 B7 的变异检查记录） | M2 开始前 | 待处理 |
| Q16 | `OrderEvent` 是否带触发源类型（I4 要求事件记录写明触发源类型）；`DeviceStatus` 是否显示车辆隔离 | M2 开始前 | 待处理 |
| Q17 | R10（1）B 级方案：04 第 3.2 节受理检查顺序改为 A6 → A3 → A5 → A1 → A2 → A4，订单执行中原样重发的请求才能到达 T02。审查：批准，追加 T01、T02 均受前置检查约束的文字。方案见第 6.1 节 | R10 | 已完成（2026-11-11） |
| Q18 | R10（2）B 级方案：04 第 3.1 节写明设备结果事件按 E4 → E5 → E2 → E1 的顺序判断；E5 的例外限定为“当前仍处于隔离”；第 5 节查询答复的说法同步。审查：修改后批准，补充未被拦截的查询答复按第 5 节处理、E2 以“是否已接受首个终结结果”为准、E5 须核对本次隔离的操作号，以及 `terminal_result` 字段。方案见第 6.1 节 | R10 | 已完成（2026-11-11） |
| Q19 | R10（3）B 级方案：04 第 5 节、01、03、05 中“M1–M4 直连 Nav2”的说法改为“M2–M4 按 Nav2 接口接入，M1 只在测试中模拟导航事件”。审查：修改后批准，01 第 70 行的实现列和阶段列同时补齐。方案见第 6.1 节 | R10 | 已完成（2026-11-11） |
| Q20 | 转人工后迟到结果及相互矛盾结果的提示策略：因 FAULT 或超时进入 `UNDETERMINED` 后，后续结果除按 E2 / E1 记录外，是否额外通知操作员、何种情况报警、如何避免重复报警。倾向：保留结果供核验参考；不凭迟到结果自动退出人工核验、释放资源或重启操作；已有 E4 报警继续保留。FAULT 分支从 M1 涉及，超时分支从 M4 涉及（来自 Q18 审查） | M2 开始前 | 待处理 |
| Q21 | M4 导航查询中的取消确认，与业务操作终结、重发之间的关系：04 第 5 节要求某些情况下取消旧目标后重发，NOT_FOUND 还要求使用同一个操作号；第 1 节和 E2 又把“已取消”视为终结结果。取消结果若直接终结业务操作，同号重发后的结果可能被 E2 当作重复；若不终结，需明确取消确认如何表示和消费。普通软超时查询触发的取消不能直接套用 T09（订单未必处于 `CANCELING`）。需明确：取消确认对应哪次导航目标、是否终结当前业务操作、重发是否换操作号、何时增加尝试次数。同时涉及运行期和恢复期，可由 Q2 引用（来自 Q18 审查） | M4 开始前 | 待处理 |
| Q22 | 选定许可证：选定后在文件中加上版权声明，在 `wcs_core` 的 CMakeLists.txt 中打开 copyright 检查（去掉 `set(ament_cmake_copyright_FOUND TRUE)`）并去掉 `ament_cpplint` 的 `-legal/copyright` 过滤项，补全 package.xml 的 license 字段；其他包同理（见 09 第 2.4 节） | M7 开始前 | 待处理 |
| Q23 | 人工核验时操作员陈述货物位置为 `UNKNOWN` 如何处理（04 第 3.5 节和 T20–T22 未覆盖）：`ResolveRequested.cargo_location` 的类型允许取 `UNKNOWN`，但 T20–T22 只对应 SOURCE、AMR、DEST；补充（任务 1.3）：货在 AMR 或放货站时带 `abort` 应拒绝还是忽略。目前 `decide_transition` 对 `UNKNOWN` 返回 `ILLEGAL`，T21、T22 忽略 `abort`，决定后再改。方案见第 6.3 节 | 任务 1.6 开始前 | 已批准并落地（2026-11-15） |
| Q24 | **B 级**：04 第 2.1 节 V05 只写“只更新标志”，没规定设备离线时 `ready` 是否清零。任务 1.4 按字面实现：离线只改 `online`，不改 `ready`。风险：设备重新上线、还没报告就绪时，`ready` 仍是离线前的旧值，调度会把它当成“AMR 可用”或“工作站空闲”（04 第 6 节）。备选方案：离线时同时把 `ready` 清零，重新上线后必须收到就绪事件才算可用。方案见第 6.2 节 | M2 开始前 | 待处理 |
| Q25 | 工作站的在线、就绪标志是否持久化：06 的 `vehicles` 表存了车辆的 `online`、`ready`，没有工作站的表；任务 1.4 的 `Station` 只在内存中。M4 重启后这两个标志从哪里来，需要决定：不存，重启后等设备重新上报，上报前视为离线、未就绪；或新增 `stations` 表（改表结构，B 级）。车辆的这两个标志是否也不存，一并决定 | M4 开始前 | 待处理 |
| Q26 | **B 级**：04 第 6 节规定的调度轮询触发时机（新订单受理、任何资源被释放、车辆解除隔离、设备上线或变为就绪）里，没有"队头订单被取消（T04）"。队头被取消后，后面的订单要等到下一个触发事件才会被分配，即使资源一直空着。方案见第 6.3 节 | 任务 1.6 开始前 | 已批准并落地（2026-11-15） |
| Q27 | 04 第 3.5 节和 T26 中“陈述与记录矛盾”只举了一个例子（订单已释放取货站，操作员却说货在取货站且不带 abort），其他矛盾情形没有规定。例如：装货返回 FAULT（T13）后订单从未到过放货站，操作员却称货在放货站，按现有规则会按 T22 完成订单。任务 1.3 只实现了 04 举的那一种。需决定是否列举更多矛盾情形，以及依据哪些记录判断（来自 Q23 方案） | M1 结束前 | 待处理 |
| Q28 | 人工核验时货物位置无法如实表达：货物丢失、处于临时存放区，或既不能继续运输也无法搬回取货站时，现有三种位置（取货站、AMR、放货站）无法如实表达，需规定事实登记、资源保护和最终处置办法（来自 Q23 审查） | M1 结束前 | 待处理 |
| Q29 | **B 级**：（1）04 T29 只写“返回‘正在取消’”，没有规定重复取消的应答是否为接受（05 `CancelOrder.srv` 只有 `accepted` 和 `reason`）；（2）04 E3“订单状态或当前操作每变化一次，代次加一”没有规定一次处理中状态和当前操作同时变化时加几次，也没有规定操作离开 `ISSUED` 但当前操作号不变（T06、T11、T15、T18）时是否加一。方案见第 6.4 节；审查：修改后批准 | 任务 1.6 B1 开始前 | 已批准并落地（2026-11-17） |
| Q30 | 02 FR-03“只允许在装货下发之前取消”，与 T20 核验后回到 TO_SOURCE（新一轮）再按 T08、T25 取消的路径存在解释冲突（来自 Q29 审查） | M1 结束前 | 待处理 |
| Q31 | M2 订单查询缺少等待原因。按 04 第 6 节，M1–M5 严格先进先出；队头拿不齐资源时，这次未分配本身没有 T03 记录。`GetOrder` 返回 `found`、`state`、`active_op_id`、`cargo_location`、`last_error`。现有设备状态可报告离线，但没有直接说明某单前面还有几单、是哪项资源阻塞；等待重试时也没有直接给出本轮该操作类型的尝试次数和预计重试时间。需决定哪些信息可查询，以及仅阻塞原因变化时是否扩展 FR-05 发布事件、如何去重。设备在线与就绪按 04 解释；离线后是否清除就绪标志待 Q24 决定，定案后同步查询说明 | M2 开始前 | 待处理 |
| Q32 | 编排节点收到正常关闭请求时，何时停止受理，如何处置在途设备操作、未结束的 action 目标、定时器及迟到结果？03 第 6 节定义了持久化失败时退出，04 第 7 节有 M4 重启恢复草案；正常停机步骤待定。M2–M3 的编排器无法从持久化数据恢复内存中的订单，需写明单独停止编排节点时设备状态的边界和重新启动的前提。M4 还需决定退出前留下哪些信息；重启后的恢复动作和计时恢复统一由 Q2 规定 | M2 开始前明确 M2–M3 规则；M4 部分与 Q2 在 M4 开始前处理 | 待处理 |
| Q33 | `orchestrator.cpp` 已有约 1500 行，任务 1.6 完成后预计超过 2500 行，查找、审查和讲解都不方便。是否按事件类型把 `Orchestrator` 的实现拆到多个 `.cpp` 文件（类和接口不变）；拆分需要修改 09 第 2.1 节“每个类对应一对文件” | M1 结束前（任务 1.6 完成后） | 已落地（2026-11-23）：拆分。Orchestrator 的类和公开接口不变，实现按事件类型拆到多个 .cpp，只搬移、不改逻辑，在提交 63fe065 中单独完成；09 第 2.1 节已增加“一个类可以拆成多个 .cpp”的例外 |
| Q34 | 09 第 2.5 节“设备返回无法识别的结果码时，按 `FAULT` 处理（04 第 5 节）”只对装卸结果成立。导航结果没有 `FAULT` 可以对应，生产代码（`orchestrator_device_result.cpp` 入口校验）对无法识别的导航结果只记录并报警，不查操作、不关联订单、不当作终结结果、不解除车辆隔离。需要把 09 第 89 行改为区分装卸结果（无法识别时按 `FAULT` 处理）和导航结果（无法识别时只记录并报警，不当作终结结果），并说明生产代码已是这样处理（来自任务 1.7 审查） | M1 结束前 | 待处理 |

### 6.1 B 级方案（R10）

以下三份方案对应 R10 的三条，按规格修改流程书写。审查已完成（2026-11-11）：Q17 批准，Q18、Q19 修改后批准，各方案的“改后”文字已按审查意见形成最终版。作者已批准，已按最终文字修改 04、01、03、05（2026-11-11）。

#### Q17：受理检查顺序（04 第 3.2 节）

1. **问题**：
   - 第 3.2 节说“按顺序检查”，表格按编号排列，实际顺序是 A1 → A2 → A3 → A4 → A5 → A6。A4（同一货物最多一个活动订单）排在 A5（请求号已存在时的幂等判断）前面。
   - 订单还在执行时，同一个请求原样重发，货物的活动订单正是原订单，A4 会先拒绝，走不到 A5 和 T02。提交幂等因此只对已结束的订单有效。
   - A6（恢复中）排在最后，恢复期间会先拿尚未恢复完的状态做判断，与第 7 节第 3 步“恢复完成前，所有新请求一律返回恢复中”不一致。
2. **不改会怎样**：客户端提交 `req-1`，订单进入 `TO_SOURCE`，应答在网络上丢了。客户端原样重发 `req-1`，被 A4 拒绝，提示“货物已有活动订单”。客户端以为提交失败，实际订单正在执行。
3. **改成什么**：
   - 改哪一节：04 第 3.2 节第一段（第 95 行）。表格和编号不变。
   - 原文：提交订单时，按顺序检查。任何一条不满足，就拒绝并返回原因，不创建订单：
   - 改后：提交订单时，按 A6 → A3 → A5 → A1 → A2 → A4 的顺序检查（下表按编号排列，不代表检查顺序；M1–M3 没有 A6，从 A3 开始）。任何一条不满足，就拒绝并返回原因，不创建订单；A5 中参数完全相同的情况，按 T02 返回原订单号，不再做后面的检查：
   - 第 3.2 节表格之后追加（采用审查意见的文字）：A5 命中已有请求号且参数完全相同时，仅按 T02 返回原订单号，不创建订单、不重新入队、不重新执行原订单。请求号不存在时，继续检查 A1、A2、A4，全部通过后按 T01 创建订单。T01、T02 均受本节前置检查约束；M4 起，恢复未完成时均由 A6 拒绝。
   - 理由：先判断系统能否受理（A6），再判断请求本身是否合法（A3），然后做幂等判断（A5），最后才检查站点和货物（A1、A2、A4）。幂等判断必须先于“货物是否已有活动订单”，否则原样重发永远到不了 T02。
4. **改了之后会怎样**：同一场景中，重发的 `req-1` 通过 A3，在 A5 命中且参数完全相同，按 T02 返回 `ORD-000001`。用新请求号提交同一件货，仍被 A4 拒绝。
   - 任务 1.5 的验证用例（审查建议）：活动订单原样重发；旧订单已结束且同一货物已有新活动订单时重发旧请求（只返回旧订单号）；同号不同参数（拒绝）；新号重复货物（A4 拒绝）；恢复期间原样重发（M4 起，A6 拒绝）。
5. **影响范围**：
   - T01 的条件“满足 A1–A4，且请求号未出现过”是条件的合取，与检查顺序无关，仍然成立，不用改。
   - T02 的条件仍然成立。唯一变化是 M4 恢复期间的原样重发先被 A6 拦截，返回“恢复中”，不再走 T02，这与第 7 节一致。
   - A5 先于 A1：原请求受理后，即使站点配置改了，原样重发仍返回原订单号，这是幂等的预期行为。
   - A5 遇到已结束的订单：仍返回原订单号，所以重新运同一件货必须用新请求号。现规则就是如此，这里只是写明。
   - 拒绝原因可能变化：例如请求号为空且站点不存在时，现在返回 A3 的原因（以前是 A1）。是否受理不变。
   - 其他文档：04 第 9 节、02 的 FR-01 与 F8 不用改。任务 1.5 的测试要增加“订单执行中原样重发，按 T02 返回”的用例。已完成的任务不受影响。
   - 审查结论：T01、T02 都受 A6 前置检查约束，不只在 T01 单独加条件，已写入上面追加的文字。
6. **审查意见**：批准。新顺序 A6 → A3 → A5 → A1 → A2 → A4 合理：新请求号仍须通过 A1–A4；已有请求号但参数不同仍被拒绝；参数相同只返回原订单号，不创建新单，不违反 A4、I9。原订单结束后，即使同一货物已有新活动订单，重发旧请求也只返回旧订单号。活动订单原样重发、原请求受理后站点配置变化时原样重发，可能从被拒改为返回原订单号，符合 A5、T02 的幂等语义；恢复期间原样重发先被 A6 拦截，符合 04 第 7 节。依据：04 第 3.2 节 A1–A6、T01、T02 和 I9。

#### Q18：设备结果事件的判断顺序（04 第 3.1 节、第 5 节）

1. **问题**：
   - 一个设备结果可能同时满足多条规则，规格没有规定先看哪一条。已放弃的操作同时满足 E4 和 E1；T22 之后订单已是终态，旧操作的结果同时满足 E4 和 E5。
   - 实现时顺序不同，是否报警、记录的标签就不同。
   - E5 的例外写的是“隔离 AMR”，没写明是“当前仍处于隔离”。同一个操作的第二个终结结果可能把已经解除隔离、已分配给新订单的车再“解除”一次。
2. **不改会怎样**：卸货返回 FAULT，订单转人工核验；操作员确认货已在放货站，订单按 T22 完成，旧的卸货操作记为已放弃。之后设备恢复，上报卸货成功，说明旧操作存在迟到结果，需要核查它是否仍在执行（仅凭迟到消息无法确定物理动作发生的时间）。若先判断 E5，只记录不报警；若先判断 E1，只记为“过期”，都与 3.5 节“之后旧操作如果仍然上报结果，按 E4 报警”不符。
3. **改成什么**：
   - 改哪一节：04 第 3.1 节，E 规则表之后新增一段；E5 的例外措辞；第 5 节第 220 行。
   - 新增（第 3.1 节，表格之后，采用审查意见的文字）：
     设备结果事件按 E4 → E5 → E2 → E1 的拦截条件依次判断，命中后执行对应处理，不再继续后续有效性判断。未被拦截的导航结果、装卸结果按第 3.3 节处理；未被拦截的查询答复按第 5 节处理，第 5 节从 M4 起生效。缺失操作号或找不到对应操作的结果按 E1 记录为“过期”。E3 用于定时器事件，E6 用于设备状态事件。各条的处理：
     - 操作已放弃（`ABANDONED`）：记录并报警（E4）。
     - 订单已是终态：只记录，不改变订单状态。例外见下面的 E5 改后文字（E5）。
     - 操作已经有终结结果：之后到达的任何结果（包括 `RUNNING` 答复）记为“重复”（E2）。
     - 不是订单的当前操作，或不处于 `ISSUED`，或找不到对应操作：记为“过期”（E1）。
   - E2 补充说明（采用审查意见的文字）：E2 的判断依据是此前是否已接受该操作的首个有效终结结果，不能仅根据操作状态是否为 `UNDETERMINED` 判断。FAULT 属于终结结果；`RUNNING`、`NOT_FOUND` 和设备不可达不属于终结结果。因此订单未终结且操作未放弃时：此前已接受 FAULT，再收到结果记“重复”（E2）；因硬超时等原因转为 `UNDETERMINED`、此前没有接受过终结结果时，迟到结果记“过期”（E1）；人工核验后操作变为 `ABANDONED`，则按 E4 报警。为此，操作需要记录“第一个被接受的终结结果”（`terminal_result`，未收到时为空），见影响范围。
   - E5 原文：终态订单收到的事件只记录，不改变订单状态。例外：属于某台隔离 AMR 的旧导航操作的终结结果，按 V04 处理车辆状态
   - E5 改后（采用审查意见的文字）：终态订单收到的事件只记录，不改变订单状态。对于导航终结结果，只有当车辆当前为 `QUARANTINED`，且结果的操作号与该车辆本次隔离记录的导航操作号一致时，才按 V04 解除隔离；原订单保持终态。
   - 第 5 节第 220 行原文：查询答复同样受 E1 约束：只有当它对应订单的当前操作、且该操作仍处于 `ISSUED` 时才处理。
   - 第 5 节第 220 行改后：查询答复同样按第 3.1 节的判断顺序处理；未被 E4、E5、E2、E1 拦截的答复，按上面的判定表处理。
   - 理由：已放弃的操作需要报警，必须排在最前。E5 排在 E2、E1 之前，是为了保证隔离车辆的 V04 例外一定能执行，并明确这类事件的记录口径；E2、E1 本来就不改变订单状态，“重复”与“过期”只影响记录的标签。
4. **改了之后会怎样**：同一场景中，旧卸货操作的结果先命中 E4，报警。车辆解除隔离后，同一个导航操作的第二个结果不再改动车辆状态，只记为终态订单的事件；车辆后来因另一个操作再次隔离时，旧结果的操作号与本次隔离记录的操作号不一致，也不会解除隔离。
5. **影响范围**：
   - 与 3.5 节第 5 条（旧操作再上报，按 E4 报警）：E4 排在最前，无论订单是否已是终态（T20 带 abort、T22 都会让订单进入终态）都会报警，一致。若 E5 排在 E4 前面，就会与这一条冲突。
   - 与 V04：自动解除隔离只能经过 E5 的例外。隔离只发生在 T24、T27，两者都让订单进入终态，所以隔离车辆的旧导航结果一定走到 E5。终态订单不能人工核验，这个操作不可能是已放弃状态，E4 不会抢先命中。不冲突。审查核对：T20、T21、T22 接受人工核验后旧操作为 `ABANDONED`，迟到结果先走 E4；T23、T26 是请求拒绝；T25 后订单终结，旧结果只记录；V01–V03 不受影响，V05 仍由 E6 更新设备标志。
   - 与 07 的 E2 示例：订单非终态、操作没有被放弃，命中 E2，与示例一致。
   - 任务 1.6 的测试要覆盖：T22 之后旧操作的结果会报警；车辆解除隔离后，重复的结果不再改变车辆状态。已完成的任务不受影响。
   - 数据结构（A 级，随本方案一起做）：06 的 `operations` 表增加 `terminal_result`，M1 的操作结构（任务 1.2）同样记录“第一个被接受的终结结果”，未收到时为空。否则 E2 无法区分“FAULT 后转人工”和“硬超时后转人工”。数据库到 M4 才实现，没有已存在的库；06 的修改已完成（2026-11-11）。
   - 审查结论一（并入 Q2）：T24、T27 之后那个导航操作仍是 `ISSUED`，现有转移表没有规定这两条将导航操作移出 `ISSUED`，M4 恢复时不能仅凭 `ISSUED` 就重发已结束订单的导航。已在 Q2 补充：隔离车辆关联的旧操作及必要订单记录如何加载、如何处理迟到结果、如何清理遗留状态。
   - 审查结论二（另立 Q20）：转人工后迟到结果及相互矛盾结果是否额外报警，另立 Q20；先按本方案明确 E2 / E1 的分类，再决定提示策略。
6. **审查意见**：修改后批准。E4 → E5 → E2 → E1 的方向正确，E5 限定车辆当前仍处于隔离也合理。要求补齐的两点已写入上面的最终文字：（一）原方案“四条都不命中，才按转移表处理”不完整，当前 `ISSUED` 的装货操作首次收到 `RUNNING`、`NOT_FOUND` 或设备不可达时应按第 5 节判定表处理，第 3.3 节没有对应转移行，所以未被拦截的查询答复改为按第 5 节处理；（二）不能把 `UNDETERMINED` 之后的结果一律记为过期，FAULT 属于终结结果，E2 以“此前是否已接受首个有效终结结果”为准。车辆已经解除隔离后，旧结果不能再次触发 V04；车辆后来因另一个操作再次隔离时，还须核对本次隔离关联的操作号。举例中“说明旧动作在核验后又执行了”改为“说明旧操作存在迟到结果，需要核查是否仍在执行”，因为仅凭迟到消息无法确定物理动作发生的时间。

#### Q19：导航接入的阶段表述（04 第 5 节，01、03、05）

1. **问题**：M1 是纯内核阶段，不连接任何设备；M2 的导航设备是 `mock_nav_server`（03、05 已经这样写）。04、01、03、05 中的“M1–M4 直连 Nav2”与此矛盾，可能让人以为 M1 要写导航驱动，越出 M1 的范围。
2. **不改会怎样**：实现 M1 的人读到“M1–M4 直连 Nav2”，可能提前写导航驱动，或在 M1 的场景测试之外引入对 Nav2 的假设。
3. **改成什么**（理由：与 03、05 已有的“M2 为虚拟设备、M3 起为 Nav2”一致）：
   - 04 第 5 节第 224 行原文：**导航的“查询”**：M1–M4 直连 Nav2，Nav2 没有按操作号查询的接口，所以导航的查询是……
   - 04 改后（采用审查意见的文字，放在“导航的‘查询’”这一段之前或开头）：M1 内核产生导航命令，由测试模拟导航结果，不接入 ROS 或设备。M2–M4 通过 Nav2 的 NavigateToPose 接口接入导航设备：M2 为 mock_nav_server，M3–M4 为 Nav2。本节所述导航“查询”、取消确认后重发的处理从 M4 起生效。随后保留原有导航查询方式的说明：**导航的“查询”**：Nav2 没有按操作号查询的接口，所以导航的查询是……（其后文字不变）
   - 01 第 70 行原文：`M1–M4 直连 Nav2；M5 起 VDA 5050 / MQTT`
   - 01 改后：`M2–M4 按 Nav2 接口接入（M2 为虚拟设备，M3 起为 Nav2）；M5 起 VDA 5050 / MQTT`
   - 01 第 70 行的实现列和阶段列同一次补齐（采用审查意见）：实现列改为“M2 为 mock_nav_server；M3 起为 Gazebo 中的 TurtleBot3 Waffle + Nav2；压测时用轻量运动学后端”，阶段列由“M3 / M5 / M6”改为“M2 / M3 / M5 / M6”。这是同步已有的阶段安排（03、05 已写 M2 为虚拟设备），无须另立 B 级事项。
   - 03 第 23 行系统图原文：`Nav2（M1–M4 直连）`
   - 03 改后：`Nav2 接口（M2–M4）`（显示宽度与原文相同，图不会错位）
   - 05 第 3 行原文：`对设备是 ROS2 Action（取货站、M1–M4 的导航）`
   - 05 改后：`对设备是 ROS2 Action（取货站、M2–M4 的导航）`
4. **改了之后会怎样**：同一场景中，M1 的实现者读到的是“M1 只在测试中模拟导航事件”，不会提前做导航驱动。
5. **影响范围**：
   - 不改变内核行为，严格说属于措辞修正；因为它写在 04 里，与另两条一起走 B 级流程。已完成的任务不受影响。
   - 05 第 3 行不在 R10 原清单中，经用户批准加入。
   - 审查结论：01 第 70 行的实现列和阶段列在同一次补齐，已写入上面的改后文字。
6. **审查意见**：修改后批准。M2–M4 按 Nav2 接口接入、M2 使用虚拟设备、M3 起使用 Nav2，与 03 的包职责及 Nav2Driver 阶段、05 的导航接口、04 第 9 节的阶段划分一致，没有发现对订单状态机行为的改变。需要补齐：01 第 70 行若只改协议列，阶段列仍只有 M3 / M5 / M6，实现列也未列 M2 的 mock_nav_server，容易造成误解，应同一次补齐；04 第 5 节的文字采用上面的最终版。

### 6.2 B 级方案（任务 1.4）

#### Q24：设备离线时 ready 是否清零（04 第 2.1 节 V05）

1. **问题**：V05 写“设备上线、离线、就绪状态变化 → 状态不变，只更新标志”，没有规定设备离线时就绪标志要不要清零。
2. **不改会怎样**：一台 AMR 在线且就绪，随后掉线；重新上线时，它还没有上报就绪，但 `ready` 仍是离线前的 `true`。调度判断“AMR 可用”（状态 AVAILABLE、在线、就绪）成立，把订单分配给一台还没有确认能接任务的车，T03 一次性锁定三项资源并发出导航命令。
3. **改成什么**：二选一。方案 A：保持现状，在 04 第 2.1 节写明“离线不改变就绪标志”（A 级，不改行为）。方案 B：设备离线时同时把 `ready` 置为 false，重新上线后必须收到就绪事件才算可用（改变 V05，B 级）。
4. **改了之后会怎样**：方案 B 下同一场景，重新上线后 `ready` 为 false，不会被分配，直到收到 `DeviceReadyChanged(true)`。代价：驱动每次上线后必须上报一次就绪状态，否则设备一直不可用。
5. **影响范围**：任务 1.4 的 `set_device_online` 和测试 `V05_Offline_ReadyFlagUntouched`（方案 B 时修改）；04 第 2.1 节；03、05 中设备上线的说明（方案 B 时补充“上线后要上报就绪”）；M2 的驱动实现。另：05 的 `DeviceStatus.state` 把 READY 和 OFFLINE 作为同一字段的不同取值，接口层面不存在“离线且就绪”，这与方案 B 一致；采用方案 A 时需说明两者的关系。
6. **审查意见**：

### 6.3 B 级方案（Q23、Q26）

以下两份方案按规格修改流程书写。审查已完成（2026-11-15）：Q23、Q26 均为修改后批准，各方案的正文已按审查意见形成最终文字，第 6 条“审查意见”保持审查原文。作者已于 2026-11-15 批准两份方案，均已落地：Q23 修改了 04、05、02、08 与任务 1.3 的代码和测试；Q26 修改了 04、03 与任务 1.5 的代码和测试。

#### Q23：人工核验时货物位置未说明、货不在取货站却带 abort（04 第 3.3 节 T21、T22、T26，第 3.5 节）

**状态**：作者已于 2026-11-15 批准本方案的最终文字；04、05、02、08 的文档修改与任务 1.3 的代码、测试已于 2026-11-15 落地（见第 7 节变更记录）。

1. **问题**：
   - T20–T22 只规定了货在取货站、AMR、放货站三种情况。操作员没说清货在哪时（内核中为 `UNKNOWN`；05 的 `ResolveOrder.srv` 只定义了 1–3，默认值 0 和其他取值的含义没有写），规格没有规定如何处理。任务 1.3 暂时返回 `ILLEGAL`。
   - 05 写着 abort“仅对 CARGO_AT_SOURCE 有效”，但货在 AMR 或放货站时带了 abort 怎么办，04 和 05 都没有写。任务 1.3 按转移表忽略 abort。
2. **不改会怎样**：
   - 货物位置：客户端漏填 `cargo_location`，传来 0，内核收到 `UNKNOWN`，返回 `ILLEGAL`。按任务 1.6 的约定，记录并报警，操作员收到“内部错误”。系统其实没有出错，误报会让真正的程序错误不显眼；操作员也不知道自己少填了一项。
   - abort：卸货返回 FAULT，订单转人工核验。操作员到现场看到货在车上，想放弃这单，提交“货在 AMR、带 abort”。系统忽略 abort，按 T21 进入新一轮 `TO_DEST`，发出去放货站的导航，车开走了。操作员以为订单已经放弃，可能已经准备把货卸下（推测场景）。系统记录“货在 AMR”，实际货可能已被拿走，订单却在继续执行。
3. **改成什么**：
   - 04 第 3.3 节 T21 原文：`| T21 | NEEDS_RECONCILIATION | 人工核验：货在 AMR，且确认设备已停止 | — | TO_DEST（新一轮） | 当前操作记为 ABANDONED；释放取货站（若仍持有）；下发 NAV_DEST | M1 |`
   - T21 改后：`| T21 | NEEDS_RECONCILIATION | 人工核验：货在 AMR，且确认设备已停止 | 不带 abort | TO_DEST（新一轮） | 当前操作记为 ABANDONED；释放取货站（若仍持有）；下发 NAV_DEST | M1 |`
   - T22 原文：`| T22 | NEEDS_RECONCILIATION | 人工核验：货在放货站，且确认设备已停止 | — | COMPLETED | 当前操作记为 ABANDONED；释放全部资源 | M1 |`
   - T22 改后：`| T22 | NEEDS_RECONCILIATION | 人工核验：货在放货站，且确认设备已停止 | 不带 abort | COMPLETED | 当前操作记为 ABANDONED；释放全部资源 | M1 |`
   - T26 原文：`| T26 | NEEDS_RECONCILIATION | 人工核验 | 未确认设备已停止；或陈述与记录矛盾 | 不变 | 拒绝并说明原因 | M1 |`
   - T26 改后：`| T26 | NEEDS_RECONCILIATION | 人工核验 | 未确认设备已停止；或未说明货物位置；或货不在取货站却带 abort；或陈述与记录矛盾 | 不变 | 拒绝并说明原因 | M1 |`
   - 04 第 3.5 节原文：`- 陈述与记录矛盾时拒绝（T26）。例如订单已释放取货站（说明装货曾被确认成功），操作员却说货在取货站且不带 abort。`
   - 改后（原句不变，其后追加三条；第三条采用审查意见的文字）：
     - `- 操作员必须说明货物在取货站、AMR、放货站中的哪一处。未说明（包括接口传来的取值不属于这三处）时拒绝（T26）：说不清货在哪，就无法决定订单下一步，订单保持人工核验，资源保持锁定，查清后再核验。`
     - `- abort（放弃订单）只在货在取货站时有效（T20，订单已不再持有取货站时同样有效）。货在 AMR 或放货站时带 abort，拒绝（T26）：忽略 abort 会让系统继续导航或完成订单，动作与操作员的意图不一致；让订单失败则 FAILED 记录的货物位置是取货站，与实际不符，货仍在车上时车辆还会被释放。`
     - `- 检查顺序：先确认订单存在且处于 NEEDS_RECONCILIATION；终态订单返回“订单已结束”，其他非人工核验状态拒绝核验。在 NEEDS_RECONCILIATION 内，依次检查是否确认相关设备已停止、是否说明了有效货物位置，最后按货物位置、abort 和取货站持有情况判断。多项条件同时不满足时，返回上述顺序中第一个拒绝原因。`
   - 05 `ResolveOrder.srv` 原文：`uint8 cargo_location        # 操作员陈述的货物位置`
     改后：`uint8 cargo_location        # 操作员陈述的货物位置，只能取上面三个值；其他值（包括默认值 0）视为未说明，拒绝（T26）`
   - 05 原文：`bool abort                  # 仅对 CARGO_AT_SOURCE 有效：放弃订单（T20）`
     改后：`bool abort                  # 仅对 CARGO_AT_SOURCE 有效：放弃订单（T20）；货物位置为其他值时带 abort，拒绝（T26）`
   - 05 原文：`string reason               # 拒绝原因，例如未确认设备已停止、陈述与记录矛盾（T26）`
     改后：`string reason               # 拒绝原因，例如未确认设备已停止、未说明货物位置、货不在取货站却带 abort、陈述与记录矛盾（T26）`
   - 05 `ResolveOrder.srv` 定义块之后新增一段（采用审查意见的文字）：`M2 外壳显式映射 ResolveOrder 的位置值：1 → SOURCE，2 → AMR，3 → DEST，0 及其他 uint8 值 → UNKNOWN；禁止直接按数值强转。`（原因：接口常量从 1 开始，内核 `CargoLocation` 从 `SOURCE=0` 开始，两者数值不对应。）
   - 02 FR-04 中的原文：`未确认设备已停止，或陈述与记录矛盾时拒绝（T26）`
     改后：`未确认设备已停止、未说明货物位置、货不在取货站却带 abort，或陈述与记录矛盾时拒绝（T26）`
   - 08 第 93 行原文：`` 必须加 `--device-stopped` 确认相关设备已停止（否则被拒绝，T26），可加 `--abort` ``
     改后：`` 必须加 `--device-stopped` 确认相关设备已停止（否则被拒绝，T26）；仅 `--cargo-at source` 时可加 `--abort`（其他位置带 `--abort` 被拒绝，T26） ``
   - 不采用的备选方案：货物位置未说明时保持 `ILLEGAL` 并报警（把操作员填错和程序出错混在一起，误报会掩盖真正的程序错误）；未说明位置但带 abort 时让订单失败（FAILED 记录的货物位置是 SOURCE，与实际不符；货若在车上，车会带着货被派给新订单）；abort 在货在 AMR 或放货站时照常忽略（系统动作与操作员意图不一致）或让订单失败（FAILED 记录的货物位置与实际不符，货仍在车上时车辆被释放）。
   - 理由：信息不全或互相矛盾时，系统一律不动，与“未确认设备已停止一律拒绝”一致。被拒后订单和资源原样保持；操作员确认货物实际位置和设备已停止后重新提交，各种已知位置的处理路径见第 4 条。
4. **改了之后会怎样**：
   - 货物位置：漏填 `cargo_location` 的请求被拒，原因为“未说明货物位置”，不报警，订单留在人工核验，资源继续锁定。操作员补上实际位置再提交，按 T20–T22 处理。
   - abort：“货在 AMR、带 abort”被拒，原因为“货不在取货站，不能放弃订单”，车不动。
   - 拒绝后的处理路径（采用审查意见的文字）：货在 AMR 且带 abort 时，可去掉 abort 按 T21 继续；确实搬回取货站后，也可如实提交 SOURCE＋abort 按 T20 结束。货在放货站且误带 abort 时，去掉 abort 后按 T22 完成。位置不明时须先查清，不能仅为结束订单而改填位置。现场搬货不由 ResolveOrder 自动完成；确认实际位置和设备停止后才能重新提交。
   - 三种已知位置都有合法路径，但现场可能出现三种位置都无法如实表达的情况（货物丢失、处于临时存放区，或既不能继续运输也无法搬回取货站），另立 Q28，不在本方案内扩大状态机。
5. **影响范围**：
   - 批准后，04、05、02、08 的文档修改与任务 1.3 的代码、测试在同一次提交中一起完成（批准后同时修改文档和代码），作为开始任务 1.6 之前的单独一步。
   - 任务 1.3 的代码：`order_transition.hpp` 的 `RejectReason` 增加两个值（名称推测为 `CARGO_LOCATION_UNSPECIFIED`、`ABORT_NOT_AT_SOURCE`，实现时确定）；`order_transition.cpp` 的 `decide_resolve` 中，`UNKNOWN` 分支由返回 `ILLEGAL` 改为 T26 拒绝，AMR、DEST 分支先检查 `abort`，带 abort 时 T26 拒绝；删去指向 Q23 的注释。合法内核枚举 `UNKNOWN` 按本方案返回 T26；直接传入未定义的内核枚举值仍按防御性错误处理（返回 `ILLEGAL`）（采用审查意见的文字）。`decide_ended` 和非人工核验状态的处理不变，新增的位置检查不得覆盖“订单已结束”“不在人工核验状态”这两个已有的拒绝原因。
   - 任务 1.3 的测试（`test_order_transition`）：
     - `T21_ResolveCargoOnAmrWithAbort_AbortIgnored` 改为 `T26_ResolveCargoOnAmrWithAbort_Rejected`；`T22_ResolveCargoAtDestWithAbort_AbortIgnored` 改为 `T26_ResolveCargoAtDestWithAbort_Rejected`。
     - `OrderTransitionBoundary.ResolveUnknownCargoLocation_IllegalUntilQ23Decided` 改为 `T26_ResolveUnknownCargoLocation_Rejected`，覆盖带与不带 abort 两种情况；设备已停止、`UNKNOWN`＋abort 时，原因为“未说明货物位置”。
     - `T26_ResolveDeviceNotStopped_RejectedForAnyCargoLocation` 在现有 abort=false 之外增加 abort=true：四种位置下原因都是“设备未停止”。
     - `InvalidEnumValues_Illegal` 中直接传入未定义 `CargoLocation` 的断言保留，仍为 `ILLEGAL`。
     - 以下测试的原预期保留：T20 的合法恢复和放弃，T21、T22 不带 abort，非人工核验状态和终态订单的拒绝。
   - 任务 1.5：`ResolveRequested` 仍是“尚未实现”的桩，Q23 本身不需要回改核验的实现。
   - 任务 1.6：为两个新增拒绝原因加上对应的 `ReplyReason`，补齐 `handle_result.hpp/.cpp` 中 `reply_reason_text` 的原因文字及测试。要验证：核验被拒时，本订单的状态、货物位置、轮次、操作、定时器代次和资源都不变，不发出本订单的设备动作命令，这两类业务拒绝也不产生程序错误报警。核验被接受后，才按 3.5 节放弃旧操作、作废定时器，旧结果继续按 E4 处理。
   - M2：外壳按 05 的显式映射，把 `cargo_location` 的取值转换为内核的 `CargoLocation`（0 及其他值转为 `UNKNOWN`，禁止直接强转），在 M2 实现时落实；M2 增加位置转换和拒绝优先级的测试。
   - 04 第 9 节不用改（T21、T22、T26 本来就在 M1 列）。
   - 不会出现“货物位置不明却继续执行”：两种新情况都是拒绝，订单状态、资源、操作都不变。
   - 另：T26 的“陈述与记录矛盾”只举了一个例子，其他矛盾情形已另立 Q27，不在本方案内处理；三种位置无法如实表达的现场情况另立 Q28。
   - 审查结论：修改一（检查顺序的适用范围）写入 04 第 3.5 节追加的第三条；修改二（输入转换和非法枚举边界）写入 05 新增段落和任务 1.3 代码一条；修改三（测试和应答）写入任务 1.3 测试、任务 1.5、任务 1.6 和 M2 各条；修改四（拒绝后的处理路径）写入第 4 条。审查的依据段指出第 2 节原则不能解释为“货物曾上车后永远不得经人工核验以失败结束”，abort 条目的理由和“不采用的备选方案”中的相应说法已同步。范围外问题另立 Q28。
6. **审查意见**：修改后批准。同意将未说明货物位置，以及货在 AMR 或放货站却带 abort，改为 T26 业务拒绝。以下修改要求落实后方可据此实施。
   - **依据与原文核对**：方案引用的 04 第 3.3 节 T21、T22、T26，第 3.5 节矛盾判断条目，05 `ResolveOrder.srv` 的三个字段，02 FR-04 及 08 第 93 行，共九处原文均与仓库逐字一致；02、08 为对应条目的原文片段。位置不明时无法选择 T20–T22，保持人工核验和资源锁定符合 04 第 2、3.5 节。AMR／DEST 带 abort 时拒绝，避免忽略操作员意图后继续导航或完成订单，也避免货仍在车上却失败释放车辆。T20 已有的 SOURCE＋abort 路径保留，包括订单不再持有取货站的情况；不能把第 2 节原则解释为货物曾上车后永远不得经人工核验失败结束。
   - **修改一：限定检查顺序的适用范围。** 建议文字：“先确认订单存在且处于 NEEDS_RECONCILIATION；终态订单返回‘订单已结束’，其他非人工核验状态拒绝核验。在 NEEDS_RECONCILIATION 内，依次检查是否确认相关设备已停止、是否说明了有效货物位置，最后按货物位置、abort 和取货站持有情况判断。多项条件同时不满足时，返回上述顺序中第一个拒绝原因。”依据：04 第 3.3 节表后说明、第 3.5 节，`order_transition.cpp` 的 `decide_transition`、`decide_ended` 和 `decide_resolve`。不得让新增的位置检查覆盖终态或非人工核验状态的既有拒绝原因。
   - **修改二：补全输入转换和非法枚举边界。** 建议文字：“M2 外壳显式映射 ResolveOrder 的位置值：1 → SOURCE，2 → AMR，3 → DEST，0 及其他 uint8 值 → UNKNOWN；禁止直接按数值强转。合法内核枚举 UNKNOWN 按本方案返回 T26；直接传入未定义的内核枚举值仍按防御性错误处理，保留 InvalidEnumValues_Illegal 的相应断言。”依据：05 中接口常量为 1、2、3，`enums.hpp` 中 CargoLocation 从 SOURCE=0 开始，两者数值不对应；`test_order_transition.cpp` 的 `InvalidEnumValues_Illegal` 另有直接传入非法枚举的测试。接口非法数字不能直接流入状态转移函数。
   - **修改三：补足测试和应答影响范围。** 两个忽略 abort 的测试改为 T26 拒绝，UNKNOWN 测试由 ILLEGAL 改为 T26，并覆盖带与不带 abort。设备未停止的优先级测试除现有 abort=false 外，还须覆盖 abort=true；设备已停止、UNKNOWN＋abort 应返回“未说明货物位置”。保留 T20 合法恢复／放弃、T21／T22 不带 abort、非人工核验状态及终态拒绝的原预期。1.6 除增加 ReplyReason，还须补齐 `handle_result.hpp/.cpp` 的原因文字及测试，并验证核验拒绝不改变本订单状态、货物位置、轮次、操作、定时器代次和资源，不发出本订单的设备动作命令，不因这两类业务拒绝产生程序错误报警。核验接受后才按 3.5 节放弃旧操作、作废定时器，旧结果继续按 E4 处理。M2 增加位置转换及拒绝优先级测试。1.5 的 ResolveRequested 仍为桩，Q23 本身无需回改其核验实现。
   - **修改四：补清拒绝后的处理路径。** 建议文字：“货在 AMR 且带 abort 时，可去掉 abort 按 T21 继续；确实搬回取货站后，也可如实提交 SOURCE＋abort 按 T20 结束。货在放货站且误带 abort 时，去掉 abort 后按 T22 完成。位置不明时须先查清，不能仅为结束订单而改填位置。现场搬货不由 ResolveOrder 自动完成；确认实际位置和设备停止后才能重新提交。”三种已知位置均有合法路径，但“操作员改正后再提交即可”不能覆盖所有现场异常。
   - **范围外问题**：陈述与记录矛盾的其他判断由现有 Q27 处理，不重复另立。推测场景：货物丢失、处于临时存放区，或既不能继续运输也无法搬回取货站。现有三种位置不能如实表达这些情况，建议另立待决事项，规定事实登记、资源保护和最终处置办法，不在 Q23 中扩大状态机。
   - **验证范围**：本次为只读审查，已核对文档、代码和测试源码，未编译、未运行测试；对修改后测试结果的判断为静态分析，不能作为已通过记录。

#### Q26：调度轮询的触发时机（04 第 6 节）

**状态**：作者已于 2026-11-15 批准本方案的最终文字；04 第 6 节、03 第 4.1 节的文档修改与任务 1.5 的代码、测试已于 2026-11-15 落地（见第 7 节变更记录）。

1. **问题**：04 第 6 节列出的触发时机是“新订单受理、任何资源被释放、车辆解除隔离、设备上线或变为就绪”。逐条检查 T01–T29、V01–V05 后，有两种情况会让排队订单可以被分配，却不在列表里：排队订单被取消（T04），如果它是队头，下一单成为新队头；M4 的恢复完成。另外，T10 只释放取货站，T21 仅在仍持有取货站时释放该站，V04 还会经由 E5 的例外和操作员解除这两条不经过转移表的路径发生，按“逐个触发点调用”的写法，这几处实现时很容易漏掉。M6 的节点、边预约与释放不在这次检查之内。
2. **不改会怎样**：只有一台车 robot1，空闲可用。ORD-000001（A→B）排在队头，但 A 站未就绪，分配不出去；ORD-000002（C→D）排第二，C、D 都空闲就绪。操作员取消 ORD-000001（T04），它变成 CANCELED，这一步没有释放资源，不触发轮询。ORD-000002 成了队头，车和站都空着，却一直排队，直到下一个不相关的事件碰巧触发轮询；系统空闲时可能一直等下去。
3. **改成什么**：
   - 04 第 6 节原文：`调度轮询在以下时机触发：新订单受理、任何资源被释放、车辆解除隔离、设备上线或变为就绪。`
   - 改后（采用审查意见修改一的文字）：`每次通过 handle 处理一个输入事件后，在该事件自身的全部状态修改完成后，统一执行一次调度轮询；正常的业务拒绝、过期或重复事件仍执行这一收尾步骤。M4 起，恢复完成前不执行订单分配轮询，恢复完成事件处理结束后执行。程序自身错误按错误出口处理，不追加本次轮询，也不因下一事件到达而自动解除错误限制。轮询遵守本节对应阶段的排队规则；一次轮询可连续分配多个符合条件的订单。调度产生的 T03 记录以 SchedulePoll 为触发源，不递归触发新的事件处理。`
   - 其后追加说明（采用审查意见修改二的文字）：`新订单入队、排队订单退出、资源释放、车辆解除隔离、设备变为可用和恢复完成，是可能改变可分配性的例子；这些例子不用于决定是否调用轮询，调用轮询也不保证一定分配订单。`
   - 原方案中“只有以下情况可能让轮询分配出订单……其他事件之后的轮询不会分配订单”的穷举说明已删除。逐条编号的核对结果见第 6 条审查意见，只作为方案的核对依据，不写进规格。
   - 不采用的备选方案：只在原文中补上“排队订单被取消（T04）”和“M4 起，恢复完成后”，仍由每个触发点各自调用。需要在约 13 处调用，漏一处订单就会无声卡住，而且“调用了但没效果”和“没调用”在测试中分不出来。
   - 理由：每次都检查“队头现在能不能分配”，不再依赖“记得在每个触发点调用”。在正常轮询完成的前提下，每次处理结束时队头要么已经分配，要么分配不出去，所以不改变可分配性的事件之后多出来的轮询不会分配订单。这个解释不适用于恢复期间、程序自身错误，以及 M6 尚未补全的调度规则。代价是每个事件都扫一遍订单表，M1 规模下可以忽略；长期运行、终态订单积累很多以后可能变慢（推测），届时可给排队订单建索引，规格不用改。
4. **改了之后会怎样**：同一场景中，取消 ORD-000001 的那次处理结束后立即轮询，ORD-000002 在同一次处理中按 T03 分配给 robot1，发出 NAV_SOURCE。之后 M4 加入的转移不用再补触发点；M6 的节点、边预约与释放仍须在 M6 前补全调度规则（Q10）。
5. **影响范围**：
   - 批准后，04 的修改与任务 1.5 的代码、测试在同一次提交中一起完成，作为开始任务 1.6 之前的单独一步（与 Q23 相同）。
   - 任务 1.5 的代码：`orchestrator.cpp` 的 `Orchestrator::handle` 在分派事件之后，本次处理没有发现程序自身错误时，统一调用一次 `schedule_poll`；去掉受理新订单之后的调用，以及 `finish_device_event` 的 `run_schedule_poll` 参数；更新拒绝提交、T02、未知设备和设备事件等处“不触发轮询”的过时注释。`orchestrator.hpp` 中 `finish_device_event`、`schedule_poll` 的注释和签名同步。补齐程序错误的传递，方式见下一条。
   - 程序错误的传递：统一收尾须知道本次处理是否发现了程序自身错误。不得检查 `reply` 中的 `INTERNAL_ERROR`（覆盖不到没有应答的事件），不得检查 `RaiseAlarm`（会误伤 E4、T24 等业务报警），不得匹配原因字符串。采用的做法是在公开的 `HandleResult` 中增加 `bool program_error`（默认 false）：产生 `INTERNAL_ERROR` 的处理和轮询自身出错时置为 true；`handle` 在分派之后检查它，为 true 时不轮询。字段只表示“本次处理发现了程序自身错误”，外壳拿到后如何处理由 Q15 决定。设备结果经 E 规则过滤后在转移表中仍无对应行（ILLEGAL）属于外部输入异常，记录并报警，program_error 为 false，照常执行收尾轮询；内核内部传入未定义枚举值等内核自身不一致才属于程序自身错误。
   - 任务 1.5 的测试：`Schedule.T03_NonTriggerEvents_NoCommandNoOrderChange` 改名为 `T03_HeadStillBlocked_ExtraEventsDoNotDispatch`，注释同步，断言不变（采用审查意见修改五）。不改成“不释放资源的事件不会分配订单”，因为 T01、T04、设备变为就绪和恢复完成都是反例。静态检查：这个测试中的车辆始终未就绪；受理测试中的设备默认离线、未就绪；Skeleton 桩测试只登记设备，没有创建订单。因此推测这些既有断言仍然成立，但须实施后实测，不能当作新增边界已经覆盖。新增验证：业务报警和业务拒绝（未知设备、“尚未实现”的桩、A 规则拒绝、T02）的 `program_error` 为 false，并且仍执行收尾；T01 受理后同次调度时，原应答保持 accepted，T01 记录在前、T03 记录在后。
   - 文档：04 第 6 节；03 第 4.1 节的 `HandleResult` 定义同步增加 `program_error` 字段及注释。05、06、02 不用改。第 3 节任务 1.6 说明栏第（3）条“每处释放资源、解除隔离之后，都要触发调度轮询”须在获准实施时同步为“由 handle 统一收尾”，避免重复调用。
   - 顺序、事务和排队语义保持不变（采用审查意见修改四）：M1–M5 仍是只看队头、资源不足即停止、成功分配后继续检查下一单；统一收尾仍在单一写入线程内完成（ADR-02）。T24（M4 起还有 T27）须完成隔离和资源处理后才轮询，轮询看到的车已是 `QUARANTINED`。同一次处理中，原事件产生的记录在前，T03 记录在后；原服务应答和变更集的最终状态保留。M4 起，全部变更仍按 03 第 6 节、06 第 3 节在同一事务提交后才发令（ADR-03）。
   - 任务 1.6 实现时补测试：`Schedule, T04_QueuedHeadCanceled_NextOrderDispatched`（取消队头后同次调度）；取消非队头订单时仍遵守先进先出（队头不变）；部分释放（T10，以及 T21 仍持有取货站时）；V04 的两条路径（E5 的例外、操作员解除）；T24 隔离先于调度；说明栏已列的 `Schedule, T03_ResourceReleased_NextQueuedOrderDispatched`；设备事件得到 ILLEGAL 时记录并报警，program_error 为 false。取消处理目前仍是桩，T04 的集成验证须随任务 1.6 完成，不能用本次的统一入口或旧测试通过来代替。
   - M4：恢复完成前不执行订单分配轮询，恢复完成事件处理结束后执行，不另设触发点。恢复期间仍允许恢复流程所需的查询、取消旧目标等操作，不能把“不调度新订单”扩大为“不执行恢复操作”。补恢复门禁和恢复完成的测试。
   - M6：越过次数以实际越过该订单并成功分配后续订单为依据，空轮询不得消耗次数，不得因轮询频率增加而改变 K 的含义；计数口径和持久化见 Q10。补“空轮询不消耗越过次数”的测试。
   - 程序自身错误（采用审查意见修改三的文字）：事件处理中发现程序自身错误时，不追加本次调度轮询，记录错误并按 03 第 6 节、09 第 2.5 节的错误出口处理。后续允许处理的订单、资源和事件，以及恢复条件，由 Q15 明确；不得仅因下一个事件到达就认为错误已经解除。轮询自身出错时停止当前轮询并报警，本方案不据此授权后续自动恢复。正常业务拒绝、过期或重复事件、外部输入异常及业务报警，不等同于程序自身错误。
   - M1 的过渡做法：M1 中程序自身错误按测试失败处理（本方案的决定，参照 09 第 2.5 节对违反不变量的规定），出错后的后续行为不在 M1 规定，也不为它编写恢复逻辑；Q15 须在 M2 开始前决定。
   - 另：Q24（重新上线时 `ready` 仍为旧值）会让“设备上线”分配出尚未就绪的车，由 Q24 处理，不在本方案内。
   - 审查结论：修改一写入 04 第 6 节改后文字；修改二删除了穷举说明，追加例子说明，理由限定了适用前提，T21 保留“若仍持有取货站”的限定；修改三写入“程序自身错误”一条，删去原方案“等下一个事件再轮询”，“03 不用改”的说法按程序错误的传递方式修正；修改四写入“顺序、事务和排队语义”一条和 M6 一条；修改五写入任务 1.5 的代码和测试、任务 1.6 的测试、M4 各条。范围外问题：错误后的处理并入 Q15，M6 越过计数并入 Q10，ready 问题仍由 Q24 处理。
6. **审查意见**：修改后批准。同意将调度轮询统一放在输入事件处理末尾，修复 T04 取消队头后不能及时分配后续订单的问题。程序错误后自动恢复、说明列表的穷举表述及验证范围必须按以下意见修改。
   - **逐项核对结果**：T01 新增排队订单；T02 不重新入队；T03 分配后须在同一轮询内继续检查下一单；T04 移除排队订单，取消队头可能解除阻塞，原触发列表确有遗漏。T05、T06、T08、T11、T13、T14、T15、T16、T18、T19、T23、T26、T28、T29 本身不新增可分配资源或解除排队阻塞。T07、T09、T12、T17、T22、T25 释放资源；T10 只释放取货站；T20 仅带 abort 时释放全部资源；T21 仅在仍持有取货站时释放该站；T24、T27 释放站点并隔离车辆，不能把该车辆重新分配。V01 是 T03 的结果；V02 已由相关释放路径覆盖；V03 不增加可用车辆；V04 的 E5 例外和操作员解除两条路径均须覆盖；V05 上线或变为就绪可能开放资源，离线或变为未就绪本身不增加可用资源。E1–E4 仍按原规则拦截、记录或报警，不能因后置调度使旧结果重新有效；E5 保持原订单终态，仅符合条件时经 V04 解除隔离；E6 只直接修改设备标志，后续订单变化由独立 T03 产生。A1、A2、A3、A4 的拒绝不创建订单；A5 同号同参数只返回原订单号，同号不同参数仍拒绝；A6 之外还须在公共调度路径禁止恢复期间的新订单分配。M4 查询和超时按相应转移处理，RecoveryFinished 是独立的开放调度条件；M6 还涉及节点／边预约与释放，不能声称现有 T 行列表已经穷举。
   - **修改一：改写 04 第 6 节的核心文字。** 建议文字：“每次通过 handle 处理一个输入事件后，在该事件自身的全部状态修改完成后，统一执行一次调度轮询；正常的业务拒绝、过期或重复事件仍执行这一收尾步骤。M4 起，恢复完成前不执行订单分配轮询，恢复完成事件处理结束后执行。程序自身错误按错误出口处理，不追加本次轮询，也不因下一事件到达而自动解除错误限制。轮询遵守本节对应阶段的排队规则；一次轮询可连续分配多个符合条件的订单。调度产生的 T03 记录以 SchedulePoll 为触发源，不递归触发新的事件处理。”依据：04 第 6 节、A6、I4，`orchestrator.cpp` 的 `handle`、`schedule_poll`。恢复期间仍允许恢复流程所需的查询、取消旧目标等操作，不能把“不调度新订单”扩大为“不执行恢复操作”。
   - **修改二：删除说明列表的排他保证。** 删除“只有以下情况可能……”及“其他事件之后的轮询不会分配订单”。长编号清单保留为方案核对依据；规格中如需说明，建议文字：“新订单入队、排队订单退出、资源释放、车辆解除隔离、设备变为可用和恢复完成，是可能改变可分配性的例子；这些例子不用于决定是否调用轮询，调用轮询也不保证一定分配订单。”T21 须保留“若仍持有取货站”的限定。原方案“每次处理后队头总是分配不出去”的解释仅能在正常轮询完成等前提下使用，不能覆盖恢复、程序错误和尚未补全的 M6 规则。
   - **修改三：不得用下一事件代替错误恢复。** 建议文字：“事件处理中发现程序自身错误时，不追加本次调度轮询，记录错误并按 03 第 6 节、09 第 2.5 节的错误出口处理。后续允许处理的订单、资源和事件，以及恢复条件，由 Q15 明确；不得仅因下一个事件到达就认为错误已经解除。轮询自身出错时停止当前轮询并报警，本方案不据此授权后续自动恢复。正常业务拒绝、过期或重复事件及业务报警，不等同于程序自身错误。”现有 HandleResult 没有通用程序错误标记；仅检查可选 reply 中的 INTERNAL_ERROR 不能覆盖无应答事件，仅检查 RaiseAlarm 又会误伤 E4、T24 等正常报警路径。实施时须明确内部错误状态如何传递给统一收尾逻辑；不得依赖匹配原因字符串。若修改公开 HandleResult，03 第 4.1 节和相关测试须同步，因此“03 不用改”只能在公开接口不变时成立。Q15 的运行期停止范围及恢复策略须在运行期实现前决定。
   - **修改四：保留顺序、事务和排队语义。** M1–M5 保留只看队头、资源不足即停止、成功分配后继续检查下一单的规则；统一收尾仍在单一写入线程内完成，符合 ADR-02。T24／T27 须完成隔离及资源处理后才轮询；同一次处理中，原事件产生的记录在前，T03 记录在后，保留原服务应答及变更集最终状态。M4 起全部变更仍按 03 第 6 节、06 第 3 节在同一事务提交后才发令。M6 的越过次数以实际越过该订单并成功分配后续订单为依据，空轮询不得消耗次数；不得因增加轮询频率改变 K 的含义。
   - **修改五：补全 1.5 影响范围与验证要求。** 除移动 schedule_poll 调用、删除 finish_device_event 的 run_schedule_poll 参数并同步头文件外，还须更新拒绝提交、T02、未知设备和设备事件等“不触发轮询”的过时注释，补齐程序错误传递及测试。`T03_NonTriggerEvents_NoCommandNoOrderChange` 建议改名为 `T03_HeadStillBlocked_ExtraEventsDoNotDispatch`，不能改成“不释放资源的事件不会分配订单”，因为 T01、T04、设备就绪和恢复完成均可构成反例。静态检查表明，该测试的车辆始终未就绪，受理测试的设备默认离线、未就绪，Skeleton 桩测试仅登记设备而没有创建订单；推测这些既有断言可继续成立，仍须实施后实测，不能当作新增边界已经覆盖。补充程序错误阻止本次轮询、业务报警不误判为程序错误、原应答与记录顺序保持的验证；1.6 补 T04 取消队头后同次调度、取消非队头仍遵守 FIFO、部分释放、V04 两条路径、T24 隔离先于调度等测试；M4 补恢复门禁与恢复完成测试，M6 补空轮询不消耗越过次数的测试。取消处理目前仍是桩，T04 集成验证须随 1.6 完成，不能以本次统一入口或旧测试通过代替。任务 1.6 中“每处释放资源、解除隔离后触发轮询”的说明应在后续获准实施时同步为“由 handle 统一收尾”，避免重复调用。
   - **范围外问题**：错误后的持续停用、允许处理的事件和恢复办法并入 Q15，不重复另立；M6 越过计数的具体口径、持久化及交通资源调度规则建议另立待决事项或纳入 M6 前的规格补全；设备重新上线后的 ready 问题仍由 Q24 处理。
   - **验证范围**：本次为只读审查，已逐项核对规格及代码、测试源码，未编译、未运行测试。“其他测试推测仍然通过”只作为对既有测试前置条件的静态判断，不构成通过记录，也不证明本方案新增行为完整。

### 6.4 B 级方案（Q29）

#### Q29：重复取消的应答与代次的递增规则（04 第 3.1 节 E3、第 3.3 节 T29）

**状态**：作者已于 2026-11-17 批准本方案的最终文字；04、05、06、07、10 的文档修改与 `models.hpp` 的注释已于 2026-11-17 落地（见第 7 节变更记录）。

1. **问题**：
   - T29 的动作是“返回‘正在取消’（重复的取消请求不产生新动作）”，没有规定应答是接受还是拒绝。05 的 `CancelOrder.srv` 只有 `accepted` 和 `reason` 两个字段，`reason` 的注释只举了拒绝的例子（T23）。
   - E3 规定“订单状态或当前操作每变化一次，代次加一”，没有规定：一次处理中订单状态和当前操作号同时变化（例如 T05：状态由 TO_SOURCE 变为 LOADING，当前操作由导航变为装货）时，代次加一还是加二；当前操作只是离开 `ISSUED`、订单状态和当前操作号都不变时（T06、T11、T15、T18 进入等待重试），是否算“当前操作变化”。
2. **不改会怎样**：
   - 重复取消：客户端提交取消，订单进入 `CANCELING`（T08），应答在网络上丢失。客户端原样重发，若得到 `accepted = false`，会以为取消失败，可能报警或转人工处理，而订单实际正在取消。外壳和客户端对同一应答可能有不同解释。
   - 代次：装货被拒（T11），订单进入等待重试并启动退避定时器。若一种实现认为这一步要加一，而退避定时器带的是加一之前的代次，定时器到期时会被 E3 记为“过期”，装货不再重发。装货退避到期事件若被误判为过期，订单可能一直停在 LOADING 的等待重试阶段；现有取消规则会按 T23 拒绝，人工核验接口也只接受 NEEDS_RECONCILIATION，不能假定这些请求能直接解除停滞。另外，一次处理加一还是加二各实现不同，07 第 3 节场景文件中 `StartTimer` 的代次就无法与实现对应，场景测试不可复现。
3. **改成什么**：
   - 04 第 3.3 节 T29 原文：`| T29 | CANCELING | 取消 | — | 不变 | 返回“正在取消”（重复的取消请求不产生新动作） | M1 |`
   - T29 改后：`| T29 | CANCELING | 取消 | — | 不变 | 接受请求（accepted 为 true），原因“正在取消”；重复的取消请求不产生新动作 | M1 |`
   - 04 第 3.1 节 E3 原文：`| E3 | 定时器（退避、取消超时，以及 M4 起的软超时、硬超时）带“代次”。订单状态或当前操作每变化一次，代次加一。定时器到期事件的代次与订单当前代次不同时，记录为“过期”，不处理 |`
   - E3 改后：`| E3 | 定时器（退避、取消超时，以及 M4 起的软超时、硬超时）带“代次”。订单状态或当前操作号发生变化时，代次加一（按一次处理计算，见表后说明）。定时器到期事件的代次与订单当前代次不同时，记录为“过期”，不处理 |`
   - 04 第 3.1 节，在“E2 的判断依据是……”一段之后、“举例说明 E2 和 E3 防的是什么”一段之前，新增一段：`E3 的代次按一次处理（一次 handle）计算：订单创建时（T01）代次为 0；一次处理中，订单状态或当前操作号发生变化时代次加一，同一次处理中同一订单至多加一（例如 T05 同时改变状态和当前操作号，只加一；核验被接受时，第 3.5 节的“作废全部定时器（代次加一）”与 T20–T22 的状态变化合计也只加一）。当前操作只是离开 ISSUED、订单状态和当前操作号都不变时（T06、T11、T15、T18 进入等待重试），代次不变，此时启动的退避定时器带当前代次。需要递增代次的处理中，先确定本次的新代次，再以该代次启动定时器（例如 T08 的取消超时带加一后的代次）。“作废定时器”即代次加一（第 3.5 节）。`
   - 05 `CancelOrder.srv` 原文：`string reason               # 例如“装货已下发”（T23）`
   - 改后：`string reason               # 拒绝原因或接受时的说明，例如“装货已下发”（T23）、“正在取消”（T29）`
   - 05 `CancelOrder.srv` 定义块之后新增一段：`订单处于 CANCELING 时，重复取消按 T29 返回 accepted=true、reason=“正在取消”。该应答表示取消请求已受理且仍在进行，不表示订单已取消完成；不重复发送 CancelNav，不重新启动或延长取消超时。订单已经结束时仍按 04 第 3.3 节返回“订单已结束”。`
   - 06 第 43 行原文：`  timer_generation  INTEGER NOT NULL,        -- 代次：订单状态或当前操作每变化一次加一（E3）`
   - 改后：`  timer_generation  INTEGER NOT NULL,        -- 代次：同一次 handle 中，同一订单状态或当前操作号变化时合计加一（E3）`
   - 10 第 35 行原文：`| 代次 | 订单状态或当前操作每变化一次加一。定时器到期时，代次与订单当前代次不同就视为过期，不处理（E3） |`
   - 改后：`| 代次 | 一次 handle 中，同一订单的状态或当前操作号发生变化时，代次合计加一；T01 创建时初始化为 0。仅操作状态离开 ISSUED，而订单状态和当前操作号均不变时，代次不变。核验接受后的作废定时器与状态、当前操作号变化合计只加一。定时器到期时，代次与订单当前代次不同就视为过期，不处理（E3） |`
   - 07 第 3 节示例（A 级，随本方案一起修改），代次按本规则写成具体数值：
     - 第 88 行原文：`      - {type: StartTimer, timer_id: backoff-ORD-000001, generation: 4}  # 代次数值只是示例`
     - 改后：`      - {type: StartTimer, timer_id: backoff-ORD-000001, generation: 2}`
     - 第 96 行原文：`    args: {timer_id: backoff-ORD-000001, generation: 4}`
     - 改后：`    args: {timer_id: backoff-ORD-000001, generation: 2}`
     - 第 102 行原文：`    args: {timer_id: backoff-ORD-000001, generation: 4}`
     - 改后：`    args: {timer_id: backoff-ORD-000001, generation: 2}`
     - 算法：T01 创建订单时为 0，T03 后为 1，T05 后为 2；T11 只让装货操作离开 `ISSUED`，状态和当前操作号都不变，代次仍为 2，所以 `StartTimer` 带 2；第二次到达的装货结果按 E2 记为“重复”，代次不变；定时器第一次到达时代次 2 等于当前代次，用新操作号重发 LOAD，当前操作号改变，代次变为 3；同一个定时器事件第二次到达时代次 2 不等于 3，记为“过期”。
   - 不采用的备选方案：
     - T29 返回 `accepted = false`：重复取消是幂等请求，与 T02 重复提交返回 `accepted = true` 的处理不一致，客户端会把正在进行的取消误判为失败。
     - T06 这一类也加一，退避定时器带加一后的代次：同样能保证 E3 正确。失败结果会改变操作状态及终结结果记录，但不改变订单状态或当前操作号。本方案选择按后两者的变化划分代次，以保持进入退避时代次不变；这是对原 E3 歧义的明确选择。
     - 每处变化分别加一（一次处理可能加二）：E3 只比较是否相等，加几次不影响正确性，但会让代次数值依赖实现细节，场景文件难以书写。
   - 理由：在 M1 中，按本规则同一订单至多有一个已启动的逻辑定时器实例携带当前代次，核对和适用范围见第 5 条。
4. **改了之后会怎样**：
   - 重复取消：同一场景中，重发的取消得到 `accepted = true`、原因“正在取消”。客户端知道取消在进行中，不产生新命令。
   - 代次：同一场景中，T11 不改代次，退避定时器带当前代次；到期时通过 E3，用新操作号重发 LOAD，代次加一；同一个定时器事件再到一次时，代次已经不同，记为“过期”。07 第 3 节示例中的每个代次都能按本规则逐步算出。
5. **影响范围**：
   - 文档：04 第 3.1 节（E3 一行和新增一段）、第 3.3 节 T29；04 第 3.5 节不用改，由新增段落统一解释；05 `CancelOrder.srv`；06 第 43 行注释；10 第 35 行；07 第 3 节示例第 88、96、102 行（A 级），任务 1.8 定稿场景格式时沿用本规则。02 FR-03 不用改：T29 只确认已经受理、目前处于 CANCELING 的取消，不扩大 T23 所列状态的可取消范围，因此本次不修改 FR-03。03 第 4.3 节的 `StartTimer`、`TimerFired` 只写“带代次”，不用改。
   - 已完成任务的运行逻辑不变，只改注释：任务 1.3 的 `decide_transition` 对 T29 返回 NO_CHANGE，与“接受、不产生新动作”一致；任务 1.5 的 T03（同一次处理中 T01 创建为 0，T03 加一）已符合本规则。`src/wcs_core/include/wcs_core/models.hpp` 第 34 行 `timer_generation` 的注释与本方案的文档修改一起改（新注释超过 100 列行宽，所以移到成员上方单独一行，文字不变）：
     - 原文：`  int timer_generation = 0;                 // 代次，状态或当前操作每变化一次加一（E3）`
     - 改后（两行）：

       ```cpp
         // 定时器代次；初值为 0，按 E3 在同一次 handle 中对同一订单合计至多加一
         int timer_generation = 0;
       ```
   - 任务 1.6：任务 1.6 增加 T29 对应的 ReplyReason 及 reply_reason_text 映射，同步 ReplyReason、NONE 和 reply_reason_text 中仅把 reason 解释为拒绝原因的注释。这些注释在任务 1.6 的 B1 中修改，原文（`src/wcs_core/include/wcs_core/handle_result.hpp`）：
     - 第 59 行（`ReplyReason` 总注释）：`/// 服务请求被拒绝的原因。测试比较枚举值，面向用户的文字由 reply_reason_text 给出。`
     - 第 62 行（`NONE`）：`  NONE,                       // 没有原因（请求被接受）`
     - 第 76 行（`reply_reason_text`）：`/// 返回拒绝原因的中文文字，写进应答和事件记录。`
   - 任务 1.6 的 B1 至 B5b 按本规则断言代次。按代次过滤即可使旧定时器事件失效，M1 实现可采用不发送 CancelTimer 的方式；第 3.5 节规定的是逻辑作废，不以外壳成功停止定时器为前提。
   - 任务 1.6 的验证要求：任务 1.6 验证 T29 返回 accepted=true 和“正在取消”，本订单状态、操作号、代次和资源不变，不新增 CancelNav 或 StartTimer；重复取消不延长原超时，原超时仍能按 T24 生效。T06、T11、T15、T18 分别覆盖失败时不加一、退避携带当前代次、重复结果不另启定时器、有效到期换号并加一、重复到期事件过期。T05、T10、T14 覆盖状态和操作号同时变化只加一；T20 两分支、T21、T22、T25 覆盖作废与状态变化合计一次。T23、T26、E1–E5 拦截分支及 V04 验证原订单代次不变。涉及收尾调度时分别断言每个订单的代次。保留 T01 为 0、同次 T01/T03 后为 1 的断言。M2 增加 accepted=true 且 reason 非空的接口映射验证。
   - M2：M2 外壳分别填入内核 Reply 的 accepted 和 reason，accepted=true 时也保留说明。客户端根据 accepted 判断是否受理，通过订单查询或事件判断是否取消完成，不得把非空 reason 当作拒绝。
   - 代次不会重复的核对：在 M1 中，退避定时器只在 T06、T11、T15、T18 启动，带当前代次；此后当前操作不处于 `ISSUED`，要再次启动退避定时器，必须先经过一次重发（加一）。取消超时只在 T08 加一之后启动；T08 要求有处于 `ISSUED` 的导航，即上一次退避之后已经重发过，所以此前的退避定时器代次都更小。`CANCELING` 中只有 T09、T24 改变状态，两者都加一；T29 不加一，也不启动定时器。在 M1 仅有退避定时器和取消超时、遵守 E1/E2 及转移表的前提下，同一订单至多有一个已启动的逻辑定时器实例携带当前代次；同一实例的事件仍可能重复到达。需要递增代次时，先确定本次新代次，再以该代次生成 StartTimer。T06、T11、T15、T18 进入退避时不递增，退避定时器携带当前代次。本结论不覆盖 M4 的软超时、硬超时、重设和恢复流程；相关有效性与失效规则在 Q2、Q21 中补全。
   - 另：02 FR-03 与 T20 之后取消路径的解释冲突另立 Q30，不在本方案内处理。
6. **审查意见**：**结论：修改后批准。** 同意 T29 返回 `accepted=true`、原因“正在取消”；同意 M1 按“同一次 handle 中，同一订单状态或当前操作号变化时合计加一”处理，T06、T11、T15、T18 进入等待重试时不加一。八处原文引用准确，07 示例改为 `generation: 2` 正确。以下修改要求落实后方可据此实施。
   - **依据与原文核对**

     对方案标为“原文”的八处内容进行了完整行字符串比较，包括空格、标点和注释。

     | 对象 | 仓库位置 | 结果 |
     | --- | --- | --- |
     | E3 | 04_spec.md 第 86 行 | 逐字一致 |
     | T29 | 04_spec.md 第 148 行 | 逐字一致 |
     | CancelOrder.srv 的 reason 行 | 05_interfaces.md 第 59 行 | 逐字一致；引用的是字段行，不是完整定义块 |
     | timer_generation 行 | 06_data_model.md 第 43 行 | 逐字一致 |
     | “代次”条目 | 10_glossary.md 第 35 行 | 逐字一致 |
     | StartTimer 示例 | 07_testing.md 第 88 行 | 逐字一致 |
     | 第一次 TimerFired | 07_testing.md 第 96 行 | 逐字一致 |
     | 第二次 TimerFired | 07_testing.md 第 102 行 | 逐字一致 |

     04、06、07 的拟议代次口径可以一致，04、05 的 T29 应答也一致。10 改后文字“操作只是离开 ISSUED 时不变”缺少“订单状态和当前操作号均不变”的条件。搜索“代次”“generation”“正在取消”还发现 models.hpp 第 34 行保留旧代次注释，方案影响范围没有列入。

     03 第 4.2、4.3 节以及 events.hpp、commands.hpp 只要求外壳原样传回代次，与新规则相容。orchestrator.cpp 的 T03 加一注释不冲突。status.md 中历史记录不应作为过时规格批量改写。
   - **逐条代次核对**

     下表针对该规则对本订单自身的处理。`+1` 表示本次处理合计增加一次，不按字段数累加。失败结果到达与退避到期属于两个不同的 handle。

     | 编号 | 变化 | 依据 |
     | --- | --- | --- |
     | T01 | 初始化为 0 | 同次收尾若执行 T03，再变为 1 |
     | T02 | 不变 | 重复提交本身不改变原订单；收尾调度另按 T03 |
     | T03 | +1 | 状态变为 TO_SOURCE，同时设置操作号，合计一次 |
     | T04 | +1 | QUEUED → CANCELED |
     | T05 | +1 | TO_SOURCE → LOADING，同时换 LOAD 操作号 |
     | T06 | 进入等待不变；到期重发 +1 | 旧操作终结不换号；重发使用新操作号 |
     | T07 | +1 | TO_SOURCE → FAILED |
     | T08 | +1 | TO_SOURCE → CANCELING；取消超时携带新代次 |
     | T09 | +1 | CANCELING → CANCELED，原取消超时失效 |
     | T10 | +1 | LOADING → TO_DEST，同时换 NAV_DEST 操作号 |
     | T11 | 进入等待不变；到期重发 +1 | 状态和操作号暂时不变；重发换号 |
     | T12 | +1 | LOADING → FAILED |
     | T13 | +1 | LOADING → NEEDS_RECONCILIATION |
     | T14 | +1 | TO_DEST → UNLOADING，同时换 UNLOAD 操作号 |
     | T15 | 进入等待不变；到期重发 +1 | 同 T06 |
     | T16 | +1 | TO_DEST → NEEDS_RECONCILIATION |
     | T17 | +1 | UNLOADING → COMPLETED |
     | T18 | 进入等待不变；到期重发 +1 | 同 T11 |
     | T19 | +1 | 各分支均转为 NEEDS_RECONCILIATION |
     | T20 | 两分支均 +1 | 恢复 TO_SOURCE 或 abort 转 FAILED；作废定时器不另加 |
     | T21 | +1 | 转 TO_DEST 并创建新操作；作废定时器不另加 |
     | T22 | +1 | 转 COMPLETED；作废定时器不另加 |
     | T23 | 不变 | 取消被拒绝 |
     | T24 | +1 | CANCELING → CANCELED；车辆隔离不另加 |
     | T25 | +1 | 转 CANCELED；作废退避与状态变化合计一次 |
     | T26 | 不变 | 核验被拒绝，不执行核验接受后的动作 |
     | T29 | 不变 | 接受重复取消，不改变状态、操作号，不重设超时 |

     | 规则 | 代次结论 |
     | --- | --- |
     | V04：隔离导航结果到达 | 原终态订单不变，只解除符合条件的车辆隔离 |
     | V04：操作员解除隔离 | 原订单不变，车辆变化不是订单代次递增条件 |
     | E1 | 过期事件不变；通过后按对应 T 行 |
     | E2 | 重复结果不变；首个有效结果按对应 T 行，不能一律加一 |
     | E3 | 过期定时器不变；有效退避重发 +1，有效取消超时按 T24 |
     | E4 | 记录并报警，原订单不变 |
     | E5 | 原终态订单不变；满足例外时按 V04 解除隔离 |

     04 第 6 节要求事件处理后统一调度。若另一个排队订单被分配，该订单按 T03 加一；不能据此说原订单代次变化，也不能将“同一订单至多加一”实现成“整个 handle 只能加一次”。
   - **定时器唯一性论证与反例**

     **M1 正常合法事件序列内未找到反例。** 首个失败结果启动一个退避定时器，重复结果被 E2 拦截；有效退避到期换号并加一，旧到期事件随即过期。等待重试中取消走 T25，不启动取消超时；执行中导航取消走 T08，先加一再启动取消超时。T29 不重设定时器，T09、T24 离开 CANCELING 时使取消超时失效。T20–T22 接受核验时使此前定时器失效。

     “一个定时器”应指一次启动的逻辑实例，不是最多收到一个到期事件。07 正在检验同一实例的重复投递。

     **不能推广到 M4。** 04 第 4.4 节规定同一操作同时有软、硬超时。如果均通过 StartTimer 实现，两者可以同时携带当前代次 g。进一步，旧软、硬超时尚未结束时，失败结果按 T11 进入退避，新规则不递增代次，新退避也携带 g；仅靠 E3 相等比较无法排除旧超时。方案末尾将 M4 留给 Q2、Q21 合理，但前文不能保留无阶段限定的保证。
   - **第 3.5 节及已完成代码**

     第 3.5 节“作废全部定时器（代次加一）”与新规则没有实质矛盾：T20–T22 必然改变状态，一次加一同时完成作废旧定时器和状态变化的递增要求。新增段落已规定合计一次，因此原条目可以保留。实现不能先在作废函数加一，再在状态转移函数重复加一。

     任务 1.3 的 order_transition.cpp 第 239–241 行对 T29 返回 NO_CHANGE，符合新规则；order_transition.hpp 第 67 行明确其含义为“被接受但状态不变”。该函数只做判断，不生成服务应答；取消事件目前仍是编排器中的桩，不能声称完整应答已经实现。

     任务 1.5 的 T01 使用 Order 初值 0；orchestrator.cpp 第 519–524 行同时修改状态、操作号后只加一，符合新规则。已提交测试源码有创建后为 0、调度后为 1 的断言。本次未运行。
   - **07 示例计算**

     | 步骤 | 当前代次 | 处理 |
     | --- | --- | --- |
     | T01 创建 | 0 | — |
     | 同次 T03 | 1 | 下发导航 |
     | T05 | 2 | 下发 LOAD |
     | T11 | 2 | StartTimer 携带 2 |
     | 重复装货结果 | 2 | E2 记录重复，不另启定时器 |
     | 首次退避到期 | 2 → 3 | 携带 2，有效；新操作号重发 LOAD |
     | 同一到期事件重复到达 | 3 | 仍携带 2，按 E3 过期 |

     第 88、96、102 行均改为 2 正确；第二次 TimerFired 不能改为 3，否则不再是旧事件的重复投递。
   - **修改一：补全定义条件并同步遗漏注释**

     **建议文字（10）：**

     > 一次 handle 中，同一订单的状态或当前操作号发生变化时，代次合计加一；T01 创建时初始化为 0。仅操作状态离开 ISSUED，而订单状态和当前操作号均不变时，代次不变。核验接受后的作废定时器与状态、当前操作号变化合计只加一。定时器到期时，代次与订单当前代次不同就视为过期，不处理（E3）。

     **建议文字（06 注释）：**“代次：同一次 handle 中，同一订单状态或当前操作号变化时合计加一（E3）”。

     **建议文字（models.hpp 注释）：**“定时器代次；初值为 0，按 E3 在同一次 handle 中对同一订单合计至多加一”。将该文件加入影响范围。

     **依据：**T07、T09、T12、T17 等也会使操作离开 ISSUED，但订单状态同时变化，应当加一。已完成任务的运行逻辑无需回改，不代表所有代码注释都不受影响。
   - **修改二：限定唯一性保证及定时器取值时机**

     **建议文字：**

     > 在 M1 仅有退避定时器和取消超时、遵守 E1/E2 及转移表的前提下，同一订单至多有一个已启动的逻辑定时器实例携带当前代次；同一实例的事件仍可能重复到达。需要递增代次时，先确定本次新代次，再以该代次生成 StartTimer。T06、T11、T15、T18 进入退避时不递增，退避定时器携带当前代次。本结论不覆盖 M4 的软超时、硬超时、重设和恢复流程；相关有效性与失效规则在 Q2、Q21 中补全。

     **依据：**上述 M1 路径核对及 M4 反例。M4 是尚待解决的规则边界，不能默认继承 M1 的唯一性保证。
   - **修改三：补齐 T29 应答及 M2 影响范围**

     **建议文字（05 reason 注释）：**“拒绝原因或接受时的说明，例如‘装货已下发’（T23）、‘正在取消’（T29）”。

     **建议文字（定义块后）：**

     > 订单处于 CANCELING 时，重复取消按 T29 返回 accepted=true、reason=“正在取消”。该应答表示取消请求已受理且仍在进行，不表示订单已取消完成；不重复发送 CancelNav，不重新启动或延长取消超时。订单已经结束时仍按 04 第 3.3 节返回“订单已结束”。

     **建议文字（影响范围）：**

     > 任务 1.6 增加 T29 对应的 ReplyReason 及 reply_reason_text 映射，同步 ReplyReason、NONE 和 reply_reason_text 中仅把 reason 解释为拒绝原因的注释。M2 外壳分别填入内核 Reply 的 accepted 和 reason，accepted=true 时也保留说明。客户端根据 accepted 判断是否受理，通过订单查询或事件判断是否取消完成，不得把非空 reason 当作拒绝。

     **依据：**05 的 T02 已明确 accepted=true 不要求新动作。handle_result.hpp 第 59、62、76 行的注释均需检查，不能只改枚举总注释。

     **FR-03 的建议说明：**“T29 只确认已经受理、目前处于 CANCELING 的取消，不扩大 T23 所列状态的可取消范围，因此本次不修改 FR-03。”这比笼统说“T29 发生在装货下发之前”准确。终态后的重复取消仍返回“订单已结束”，并非所有后续重发都接受。
   - **修改四：补足实施验证要求**

     **建议文字：**

     > 任务 1.6 验证 T29 返回 accepted=true 和“正在取消”，本订单状态、操作号、代次和资源不变，不新增 CancelNav 或 StartTimer；重复取消不延长原超时，原超时仍能按 T24 生效。T06、T11、T15、T18 分别覆盖失败时不加一、退避携带当前代次、重复结果不另启定时器、有效到期换号并加一、重复到期事件过期。T05、T10、T14 覆盖状态和操作号同时变化只加一；T20 两分支、T21、T22、T25 覆盖作废与状态变化合计一次。T23、T26、E1–E5 拦截分支及 V04 验证原订单代次不变。涉及收尾调度时分别断言每个订单的代次。保留 T01 为 0、同次 T01/T03 后为 1 的断言。M2 增加 accepted=true 且 reason 非空的接口映射验证。

     **依据：**NO_CHANGE 不能替代服务应答验证；最终订单状态不能单独证明重复取消没有重设超时。这些是获准实施后的验证要求，本次没有执行。
   - **修改五：修正理由及“既有定义”的表述**

     **建议文字（不采用另一种递增规则的理由）：**

     > 失败结果会改变操作状态及终结结果记录，但不改变订单状态或当前操作号。本方案选择按后两者的变化划分代次，以保持进入退避时代次不变；这是对原 E3 歧义的明确选择。

     **依据：**操作从 ISSUED 变为失败状态本身就是变化，不能称为“没有任何可见变化”，也不能借尚待消除歧义的“当前操作”证明另一种解释必然违背原文。

     **建议文字（“不改会怎样”）：**

     > 装货退避到期事件若被误判为过期，订单可能一直停在 LOADING 的等待重试阶段；现有取消规则会按 T23 拒绝，人工核验接口也只接受 NEEDS_RECONCILIATION，不能假定这些请求能直接解除停滞。

     **依据：**04 T23 和第 3.5 节限制了直接取消、核验的可用状态。

     **建议文字（CancelTimer）：**

     > 按代次过滤即可使旧定时器事件失效，M1 实现可采用不发送 CancelTimer 的方式；第 3.5 节规定的是逻辑作废，不以外壳成功停止定时器为前提。

     **依据：**04 没有明文规定“M1 禁止发 CancelTimer”，03 命令表仍列有该命令，不应将实现选择表述为已有禁止规则。
   - **范围外问题**
     - M4 软硬超时共存、RUNNING 重设、同操作号重发及恢复后的旧事件识别，继续由 Q2、Q21 补全，本次不设计具体实现。
     - FR-03 若解释成“整个订单历史上曾下发过装货，以后永远不得取消”，与既有 T20 恢复 TO_SOURCE 后允许 T08/T25 的路径存在解释张力。这不是 Q29 新引入的问题，本次不自行改变取消状态机。
     - 07 初始设备在线、就绪语义尚待任务 1.8 定稿。上述推演以示例确实能执行 T03 为前提，不代表场景已可运行。
     - 另一项任务中的测试文件和 CMakeLists.txt 未提交改动不在本次审查范围内。
   - **验证范围**：本次只做静态核对：读取相关文档和生产代码、逐字比较八处引用、搜索相关措辞、逐条推演代次与定时器路径，并查阅 HEAD 中已提交的相关测试断言。没有修改任何仓库文件，包括 docs/status.md；没有编译，没有运行测试。本文“符合”“成立”及示例数值均是静态结论，不是实施后测试通过记录；本次没有产生可报告的编译警告数量。

## 7. 变更记录

只追加，不修改旧记录。

| 日期 | 任务 | 变更 | 验证 |
| --- | --- | --- | --- |
| 2026-10-12 | — | 项目文档初版 | — |
| 2026-11-03 | — | 进入 M1；状态文件改为只记录项目进度 | — |
| 2026-11-10 | — | 规格审查后修订 04 规格；新增规格修订任务 R1–R8 与待决事项 Q2–Q12；M1 任务清单按修订后的规格更新 | — |
| 2026-11-10 | R1 | 05 接口文档与修订后的 04 规格同步：`ResolveOrder` 增加 `device_stopped`，新增 `ReleaseAmr.srv`，`StationOperation` 增加 `amr_id`，`QueryOperation` 补 E1 说明 | grep 检查无旧编号范围 |
| 2026-11-10 | R2 | 06 数据模型与修订后的 04 规格同步：`orders` 增加轮次、操作序号、代次；`operations` 改新操作号格式并增加 `round`、`first_issued_at`、`ABANDONED`；新增 `vehicles` 表；增加 I9 部分唯一索引；修正 `resources` 保证范围的表述 | 文档中的 SQL 在 SQLite 3.37.2 中执行通过；grep 检查无旧编号范围 |
| 2026-11-10 | R3 | 03 系统架构与修订后的 04 规格、05 接口同步：事件表增加 `ReleaseAmrRequested`、`DeviceReadyChanged`，补全 `ResolveRequested`、定时器的代次字段；`SendStationOp` 增加 `amr_id`；新增“错误出口”；锁的规则改为“业务内核不使用锁”；新增“回调中禁止同步等待”；修正对 04 恢复流程章节的引用（A 级）；新增待决事项 Q13 | grep 检查无旧编号范围 |
| 2026-11-10 | R4 | 09 代码规范同步：业务内核不使用锁、回调中禁止同步等待、捕获异常按 03 错误出口处理、违反不变量时报警；提交信息例子去掉旧编号范围 | 锁规则与 03 逐字比对一致；09 中无旧编号范围 |
| 2026-11-10 | R5 | 02 需求与修订后的 04 规格同步：NFR-01 改为 I1–I9，NFR-03 改写，F2/F3/F5/FR-08 对齐重试、尝试次数、硬超时的规则，FR-01/03/04 补充受理规则、车辆隔离、设备已停止确认，新增 FR-16 | 02 中无旧编号范围；T、V、A 编号逐项对照 04 |
| 2026-11-10 | — | 经用户批准调整清单：R7 增加 10_glossary.md 第 33 行（不变量 I1–I9）和第 30 行（硬超时区分导航与装卸）的修改 | — |
| 2026-11-10 | R6 | 07、08 与修订后的 04 规格同步：C1 改为 04 第 9 节 M1 列，补 V、E、A、I 命名规则；场景示例改新操作号并新增 E2、E3 示例；L4 校验 I1–I7、I9；`check_invariants.py` 的不变量范围按检查方式分阶段；`wcsctl` 增加 `--device-stopped` 和 `release-amr` | YAML 示例解析通过；无旧操作号格式与旧编号范围 |
| 2026-11-10 | R7 | 术语表与文档索引同步：编号约定改为 T01–T29、I1–I9，新增 V、E、A、Q 前缀；术语表新增终结结果、轮次、尝试次数、代次、车辆隔离、已放弃的操作，修正人工核验、软超时 / 硬超时、不变量的说明 | 全仓库 grep 只剩本文件中对旧范围的描述 |
| 2026-11-10 | R8 | 根目录 README 同步：首段改为在故障模型和设备契约下验证；新增“当前状态”表；“核心设计”表增加“阶段”列；04 的说明补 T01–T29、I1–I9；系统组成图补解除车辆隔离；已知局限补两条。规格修订任务 R1–R8 全部完成 | 按完成标准检查全仓库：无旧编号范围、旧操作号格式、旧锁表述 |
| 2026-11-10 | — | 经用户批准调整清单：R5 增加 02 的 NFR-01 不变量范围；R6 增加 07 第 12 行与 08 第 99 行的不变量范围（08 归入 R6）；R5、R6 注明范围要对照 04 第 9 节确定，不一律替换为 I1–I9；第 2 节完成标准的检查命令改为同时匹配长横线与短横线，并补充人工搜索 I8、T23 | — |
| 2026-11-10 | — | 文档措辞调整（A 级，不改变行为）：adr.md 引言、09 代码规范引言、07 第 5 节改为项目文档的正式表述；新增待决事项 Q14 | 关键词检查命令对 README.md 与 docs 无匹配 |
| 2026-11-11 | — | 登记最终交叉审查发现的修订任务 R9（A 级，含已获批准的 ADR-02 措辞）和 R10（B 级）；第 1 节前置工作改为 R1–R10；Q13、Q8 补充，新增 Q15、Q16；第 2 节完成标准下补充说明 | 关键词检查命令对 README.md 与 docs 无匹配 |
| 2026-11-11 | R9 | 按最终交叉审查的结论同步文字（A 级，其中 ADR-02 的理由已获作者批准）：事件有效性规则只引用 04；硬超时与软超时、F3、F6、F8、设备契约第 4 条与 04 一致；线程表区分 M1 与 M2–M4；变更集与事务补“车辆状态”；说明 `SendStationOp` 与 `order_id` 的关系；测试脚本的编号范围；编号约定改为 `Qxx`；ADR-02 理由；03、09 注明“运行时策略见 Q15” | 12 条逐条核对；全仓库检查无旧编号范围、无关键词匹配 |
| 2026-11-11 | R10 | R10 第一步：B 级方案写入待决事项 Q17–Q19（正文见第 6.1 节），待审查和作者批准；经用户批准，Q18 同步 04 第 5 节第 220 行并限定 E5 的例外，Q19 增加 05 第 3 行；R10 状态改为进行中 | 04、01、03、05 未修改；引用原文逐字核对 |
| 2026-11-11 | R10 | R10 第二步：Q17–Q19 填入审查意见（Q17 批准，Q18、Q19 修改后批准）并形成最终方案：Q17 追加 T01、T02 均受前置检查约束的文字；Q18 的判断顺序补“未被拦截的查询答复按第 5 节处理”、E2 补充说明、E5 须核对本次隔离的操作号；Q19 采用审查的 04 第 5 节文字并补齐 01 第 70 行的实现列和阶段列。06 的 `operations` 表增加 `terminal_result`（A 级，随 R10 一起做，经作者指定）。Q2 补充 T24、T27 遗留 `ISSUED` 导航操作的恢复；新增 Q20、Q21；R10 状态改为审查完成，待作者批准 | 04、01、03、05 未修改；Q1–Q21 编号连续 |
| 2026-11-11 | R10 | R10 第三步：作者批准 Q17–Q19 后修改 04（3.2 节检查顺序；3.1 节事件判断顺序、E2 补充说明、E5、E4 措辞；第 5 节查询答复与导航接入的阶段表述）、01 第 70 行、03 系统图、05 第 3 行；R10 及 Q17–Q19 状态改为已完成；第 1 节前置工作注明 R1–R10 已全部完成（按作者指示） | grep 检查“M1–M4”“旧动作可能”无残留；03 系统图显示宽度不变；Q1–Q21 编号连续；最终文字与第 6.1 节逐段核对 |
| 2026-11-11 | 1.1 | 建立 `wcs_core` 包（ament_cmake，静态库，不链接 ROS，gtest 占位测试）；09 第 2.4 节写明 ament_lint 检查的取舍（关闭 copyright，cpplint 过滤 `legal/copyright`，cppcheck 用环境变量覆盖默认跳过）；Q1 改为已决定；新增 Q22 | 编译警告 0 条；18 项测试 0 失败 0 跳过；ldd 与链接命令中无 ROS 库 |
| 2026-11-11 | — | 03 第 4.2 节 `OrderSubmitted` 的字段名 `source`、`dest` 改为 `source_station`、`dest_station`，与 05 的 `SubmitOrder.srv`、06 的表一致（A 级，不改变行为） | 全仓库 grep 无残留 |
| 2026-11-11 | 1.2 | 领域类型：枚举、`Order`/`Operation`/`Vehicle`、事件与命令（`std::variant`）、订单号与操作号生成（04 第 1.1 节）；删除占位库与占位测试；新增 Q23；1.4 说明补充工作站在线、就绪标志 | 编译警告 0 条；60 项测试 0 失败 0 跳过（gtest 24 项）；内核无 ROS 依赖 |
| 2026-11-11 | 1.3 | 订单状态转移判断：纯函数 `decide_transition`（T01–T26、T29，T13、T19 仅 M1 分支）；Q23 补充 `abort` 的处理；1.6 说明补充 `ILLEGAL` 的处理 | 编译警告 0 条；122 项测试 0 失败 0 跳过（gtest 76 项，其中新增 52 项）；内核无 ROS 依赖 |
| 2026-11-12 | — | 05 的 `DeviceStatus.msg` 注明 `device_id` 全局唯一（A 级，不改变行为）；新增待决事项 Q24（B 级，离线时 `ready` 是否清零，见第 6.2 节）、Q25（工作站标志是否持久化）；任务 1.5、1.6、1.8 的说明栏补充注意事项 | 05 只加行尾注释；Q1–Q25 编号连续 |
| 2026-11-12 | 1.4 | 批次一：Station 结构；ResourceManager 的设备登记、在线与就绪标志、可用与空闲判断、查询 | 编译警告 0 条；149 项测试 0 失败 0 跳过（gtest 93 项，其中新增 17 项）；内核无 ROS 依赖 |
| 2026-11-12 | 1.4 | 批次二：`try_acquire_all`（全有或全无）、`release_station`、`release_amr`、`release_all`、`held_by`；`HeldResources` | 编译警告 0 条；181 项测试 0 失败 0 跳过（gtest 125 项，其中新增 32 项）；内核无 ROS 依赖 |
| 2026-11-13 | 1.4 | 批次三：`quarantine_amr`、`release_quarantine_by_nav_result`、`release_quarantine_by_operator`；任务 1.4 完成 | 编译警告 0 条；200 项测试 0 失败 0 跳过（gtest 144 项，其中新增 19 项）；内核无 ROS 依赖 |
| 2026-11-13 | 1.5 | 批次一：`Orchestrator` 骨架（`StationRole`、登记、查询、`handle` 分派，十种事件先走“尚未实现”处理）；结果类型 `EventRecord`、`ChangeSet`、`ReplyReason`、`Reply`、`HandleResult`；`enums` 追加 `is_terminal`；新增待决事项 Q26（B 级，轮询触发时机缺少 T04）；1.5 标为进行中，1.6 说明栏补充移交的工作 | 编译警告 0 条；247 项测试 0 失败 0 跳过（gtest 175 项，其中新增 31 项）；内核无 ROS 依赖 |
| 2026-11-13 | 1.5 | 批次二：提交订单的受理规则（A3→A5→A1→A2→A4）、T01、T02；`ReplyReason` 追加 `INTERNAL_ERROR` | 编译警告 0 条；270 项测试 0 失败 0 跳过（gtest 198 项，净增 23 项）；内核无 ROS 依赖 |
| 2026-11-13 | 1.5 | 批次 3a：设备上线、离线、就绪事件的真实处理（V05、E6）；未登记或为空的设备编号记录并报警 | 编译警告 0 条；278 项测试 0 失败 0 跳过（gtest 206 项，净增 8 项）；内核无 ROS 依赖 |
| 2026-11-13 | 1.5 | 批次 3b：调度轮询与 T03（严格先进先出）；轮询触发点为 T01 受理后、设备上线后、设备变为就绪后；轮询出错保留原应答并报警 | 编译警告 0 条；295 项测试 0 失败 0 跳过（gtest 223 项，净增 17 项）；内核无 ROS 依赖 |
| 2026-11-13 | 1.5 | 批次 3c（文档收尾）：03 第 4 节按代码定稿（补 D1、D2、D3）；04 第 1.1 节补 S5；05 `SubmitOrder.srv` 补 S6；06 `events.trigger` 补 D5；1.5 标为已完成 | 编译警告 0 条；295 项测试 0 失败 0 跳过（gtest 223 项，与 3b 相同，内核代码未改）；清空构建目录后重新编译和测试；内核无 ROS 依赖 |
| 2026-11-14 | — | 待决事项 Q23、Q26 写出 B 级方案（第 6.3 节），状态改为方案待审查；新增待决事项 Q27；任务 1.5 的状态补上完成日期 | 04、05、02、08 与代码未修改；Q1–Q27 编号连续 |
| 2026-11-15 | — | Q23、Q26 按审查意见形成最终方案（第 6.3 节），状态改为审查完成，待作者批准；新增待决事项 Q28；Q10 补充 M6 越过次数的计数依据；任务 1.6 说明栏补充订单号、车辆编号不存在时的拒绝原因 | 04、05、02、08、03 与代码未修改；Q1–Q28 编号连续 |
| 2026-11-15 | 1.3（Q23） | 作者批准 Q23 最终方案后落地：04 的 T21、T22、T26 与第 3.5 节，05 的 `ResolveOrder.srv` 注释与 M2 位置值映射，02 FR-04，08 的 `resolve` 说明；`RejectReason` 增加 `CARGO_LOCATION_UNSPECIFIED`、`ABORT_NOT_AT_SOURCE`，`decide_resolve` 对未说明货物位置、货不在取货站却带 abort 均按 T26 拒绝；Q23 状态改为已批准并落地；作者同日批准 Q26，状态记为已批准待落地（04、03、代码未改） | 编译警告 0 条；296 项测试 0 失败 0 跳过（gtest 224 项，其中 `test_order_transition` 53 项，新增 1 项）；内核无 ROS 依赖 |
| 2026-11-15 | 1.5（Q26） | 作者批准 Q26 最终方案后落地：04 第 6 节改为每次 handle 处理事件后统一执行一次调度轮询，追加可分配性例子的说明；03 第 4.1 节 `HandleResult` 增加 `program_error`，第 6 节处理流程第 2 步同步补上 `program_error`（A 级，不改变行为）；`handle` 在分派后统一调用 `schedule_poll`，去掉受理后的调用和 `finish_device_event` 的 `run_schedule_poll` 参数；改名 1 个测试，新增 7 个（其中 6 个覆盖程序错误出口）；`handle` 的收尾抽成私有函数 `finish_handle`，`make_internal_error_result` 改为私有静态函数，增加测试专用友元声明 `OrchestratorTestAccess`；Q26 状态改为已批准并落地；任务 1.6 说明栏第（3）（4）条同步 | 编译警告 0 条；303 项测试 0 失败 0 跳过（gtest 231 项，其中 `test_orchestrator` 86 项，新增 7 项）；内核无 ROS 依赖 |
| 2026-11-16 | 1.6（B0-1） | 测试辅助函数和 `OrchestratorTestAccess` 搬到 `test/orchestrator_test_support.hpp/.cpp`，只做搬移，不改行为 | 编译警告 0 条；309 项测试 0 失败 0 跳过（gtest 231 项，与搬移前相同）；内核无 ROS 依赖 |
| 2026-11-16 | — | Q29 按审查意见形成最终方案（第 6.4 节），状态改为审查完成，待作者批准；新增待决事项 Q30 | 04、05、06、07、10 与代码未修改；Q1–Q30 编号连续 |
| 2026-11-17 | —（Q29） | 作者批准 Q29 最终方案后落地：04 的 E3 一行、新增的代次说明段落和 T29 一行，05 `CancelOrder.srv` 的 `reason` 注释和其后新增的一段，06 第 43 行注释，07 第 3 节示例第 88、96、102 行（代次 4 改为 2，删去“代次数值只是示例”），10 的“代次”条目，`models.hpp` 的 `timer_generation` 注释改为上方单独一行；新增段落中“需要递增代次的处理中，先确定本次的新代次，再以该代次启动定时器”一句的完整措辞及 T08 示例由作者在审查后补入方案第 3 条；其取值时机与第 6 条审查意见“修改二”及 T08 代次核对一致 | 修改规格、接口说明、数据模型注释、测试文档示例、术语及代码注释，不改运行逻辑；编译警告 0 条；309 项测试 0 失败 0 跳过（gtest 231 项，与落地前相同）；Q1–Q30 编号连续 |
| 2026-11-18 | 1.6（B0-2） | 新增 `CoreParams`、`Orchestrator::configure`、`params()`；`TestAccess` 增加 `operation()`、`set_next_order_seq()`；补订单序号上限测试；03 第 4.1 节同步 | 编译警告 0 条；317 项测试 0 失败 0 跳过（gtest 239 项，`test_orchestrator` 94 项） |
| 2026-11-18 | 1.6（B1） | 取消请求的真实处理：T04、T08、T29（Q29）、订单已结束、订单不存在；新增 3 个 `ReplyReason`；新建 `test_cancel`，删除 2 个取消桩测试；03 第 4.3 节补充定时器编号格式（A 级） | 编译警告 0 条；335 项测试 0 失败 0 跳过（gtest 253 项，`test_orchestrator` 92 项，`test_cancel` 16 项） |
| 2026-11-18 | 1.6（B2a） | 导航结果的真实处理：入口校验（C4）；E5 → E2 → E1 过滤；T05、T06、T07；ILLEGAL 记录并报警，不写终结结果（C5）；T07 之后保留 `amr_id`、`active_op_id`；新建 `test_device_result`，删除导航结果桩测试 | 编译警告 0 条；357 项测试 0 失败 0 跳过（gtest 271 项，`test_orchestrator` 91 项，`test_device_result` 19 项） |
| 2026-11-18 | 1.6（B2b） | 取消完成与等待重试中取消：T09、T25、T23 的真实处理；新增 `ReplyReason::T23_LOAD_ALREADY_ISSUED`；抽出 `release_all_resources`；新增 9 个测试，`test_device_result` 24 个，`test_cancel` 20 个 | 编译警告 0 条；366 项测试 0 失败 0 跳过（gtest 280 项） |
| 2026-11-19 | 1.6（B3a-1） | 定时器事件的真实处理：编号解析、订单不存在、E3、退避到期后重发；两项计划外一致性检查（当前操作须为 FAILED、类型须与订单状态对应）；新建 `test_timer`，删除定时器桩测试 | 编译警告 0 条；383 项测试 0 失败 0 跳过（gtest 293 项，`test_orchestrator` 90 项，`test_timer` 14 项） |
| 2026-11-19 | — | 新增待决事项 Q31（订单等待原因的可查询性）、Q32（编排节点正常关闭时的处理）；09 新增第 2.6 节对象与线程的生命周期，第 2.5 节补充禁止写死路径；08 依赖表增加 rosdep，新增第 2.1 节新机器安装步骤和第 8 节干净构建检查 | 只改文档；04、05 与代码未修改；Q1–Q32 编号连续 |
| 2026-11-19 | — | 09 第 3 节注释规则增加“只引用仓库内查得到的编号”；任务 1.6 的 B5b 收尾增加注释清理；新增待决事项 Q33（`orchestrator.cpp` 的文件拆分） | 只改文档；代码未修改；Q1–Q33 编号连续 |
| 2026-11-19 | — | 08 第 8 节干净构建检查拆为克隆和构建两步，环境加载失败即停止，M3 外部场景仓库在两步之间准备；08 依赖表说明 rosdep 已装的依赖不重复安装；09 语言约定补接口文件注释的例外，注释编号规则改为“编号及其含义与定义一致”，提交到 main 的条件区分代码改动和纯文档改动；Q31 改正对 Q24 的引用；任务 1.6 的 B5b 注释清理范围增加与 07 同名异义的 C4、C5 | 只改文档；04、05 与代码未修改；Q1–Q33 编号连续 |
| 2026-11-20 | 1.6（B3a-2） | 取消超时的真实处理：T24（先检查，再隔离车辆、释放取货站和放货站，订单 CANCELED，报警）、V03；TO_SOURCE 中的取消超时记录并报警；新增 `apply_cancel_timeout`；`test_timer` 新增 11 个测试 | 编译警告 0 条；394 项测试 0 失败 0 跳过（gtest 304 项，`test_timer` 25 项） |
| 2026-11-20 | 1.6（B3b） | 解除隔离的真实处理：E5 的例外（终态订单的导航终结结果，车辆当前隔离且操作号与本次隔离一致时按 V04 解除）、解除隔离请求（`AMR_NOT_FOUND`、`AMR_NOT_QUARANTINED`、V04）；两条路径只改车辆，订单代次不变；新增 `release_quarantine_after_nav_result`；`test_timer` 新增 11 个测试，删除解除隔离桩测试 | 编译警告 0 条；404 项测试 0 失败 0 跳过（gtest 314 项，`test_timer` 36 项，`test_orchestrator` 89 项） |
| 2026-11-21 | 1.6（B4a-1） | 装卸结果的真实处理：入口（无法识别的结果码按 FAULT 处理）、T13 的 FAULT 分支；T10–T12、T17–T19 暂走“尚未实现”处理；新增 `escalate_after_fault`；新增 8 个测试，删除装卸结果桩测试；经用户确认，1.6 说明栏的分批由十三批改为十五批（B4a 拆为 B4a-1、B4a-2、B4a-3） | 编译警告 0 条；411 项测试 0 失败 0 跳过（gtest 321 项，`test_device_result` 30 项，`test_orchestrator` 88 项） |
| 2026-11-21 | — | 04 第 9 节 T13、T19 一行写明各自在 M1 的分支：T13 只有 FAULT 分支，T19 有尝试用尽和 FAULT 两个分支（A 级，不改变行为） | 只改文档；代码未修改 |
| 2026-11-21 | 1.6（B4a-2） | 装货被拒与失败的真实处理：T11（等待重试，装卸退避时长，代次不变）、T12（尝试用尽，订单失败并释放全部资源，代次加一）；新增 9 个测试 | 编译警告 0 条；420 项测试 0 失败 0 跳过（gtest 330 项，`test_device_result` 36 项，`test_timer` 39 项，`test_cancel` 22 项） |
| 2026-11-21 | 1.6（B4a-3） | 装货成功的真实处理：T10（先检查，再释放取货站、新建去放货站的导航并下发，订单 TO_DEST，代次加一，记录带 `trigger_op_id`）；取货站释放后的收尾调度用两台车验证；新增 `start_nav_to_dest`；新增 5 个测试；B4a 全部完成 | 编译警告 0 条；425 项测试 0 失败 0 跳过（gtest 335 项，`test_device_result` 41 项） |
| 2026-11-21 | 1.6（B4b-1a） | 去放货站的导航成功的真实处理：T14（先检查，再记 03 成功、新建卸货操作并下发，订单 UNLOADING，代次加一，记录带 `trigger_op_id`，不释放任何资源）；新增 `start_unloading`；T15、T16 仍走“尚未实现”处理；TO_DEST 中的导航“已取消”和取消超时用测试确认为 ILLEGAL；新增 7 个测试；经用户确认，1.6 说明栏的分批由十五批改为十六批（B4b-1 拆为 B4b-1a、B4b-1b） | 编译警告 0 条；432 项测试 0 失败 0 跳过（gtest 342 项，`test_device_result` 46 项，`test_cancel` 23 项，`test_timer` 40 项） |
| 2026-11-21 | 1.6（B4b-1b） | 去放货站的导航失败的真实处理：T15（等待重试，导航退避时长，代次不变）、T16（尝试用尽，操作记为 FAILED，货物位置保持 AMR，转人工核验并报警，代次加一）；新增 `escalate_after_exhausted`；新增 5 个测试；B4b-1 全部完成 | 编译警告 0 条；437 项测试 0 失败 0 跳过（gtest 347 项，`test_device_result` 49 项，`test_timer` 42 项） |
| 2026-11-21 | 1.6（B4b-2a） | 卸货成功的真实处理：T17（先检查名下恰好是车和放货站，再释放、记 04 成功，订单 COMPLETED，货物位置 DEST，代次加一，记录带 `trigger_op_id`，不发命令）；新增 `complete_after_unload`、`holds_amr_and_dest_station`；T18、T19 仍走“尚未实现”处理；新增 7 个测试（含 2 个计划外）；1.6 说明栏的分批由十六批改为十七批 | 编译警告 0 条；444 项测试 0 失败 0 跳过（gtest 354 项，`test_device_result` 55 项，`test_cancel` 24 项） |
| 2026-11-22 | 1.6（B4b-2b） | 卸货被拒、失败与 FAULT 的真实处理：T18（等待重试，装卸退避时长，代次不变）、T19（FAULT 调用 `escalate_after_fault`，被拒或失败用尽调用 `escalate_after_exhausted`，另有程序错误兜底）；删除“尚未实现”的过渡分支；`escalate_after_fault`、`escalate_after_exhausted`、`wait_for_retry` 只改注释；新增 7 个测试（含 1 个计划外）；B4b-2 全部完成 | 编译警告 0 条；451 项测试 0 失败 0 跳过（gtest 361 项，`test_device_result` 60 项，`test_timer` 44 项） |
| 2026-11-23 | 1.6（B5a-1） | 核验请求的真实处理（第一部分）：货物位置非法时应答 `INVALID_CARGO_LOCATION` 并报警，订单号为空或不存在返回 `ORDER_NOT_FOUND`，订单已结束、不在人工核验状态为业务拒绝，预期以外的转移判断为程序错误；T26 的拒绝和 T20–T22 仍走“尚未实现”处理；`ReplyReason` 增加 2 个；新增 `is_valid_cargo_location`、`reply_reason_for_resolve_rejection`；新建 `test_resolve`（8 个测试，含 2 个计划外），删除核验桩测试；1.6 说明栏的分批由十七批改为十八批（B5a 拆为 B5a-1、B5a-2） | 编译警告 0 条；462 项测试 0 失败 0 跳过（gtest 368 项，`test_orchestrator` 87 项，`test_resolve` 8 项） |
| 2026-11-23 | 1.6（B5a-2） | T26 的四种拒绝的真实处理：`ReplyReason` 增加 4 个（文字取 Q23 定稿和 05 原文），`reply_reason_for_resolve_rejection` 补齐四个值，删除 T26 的“尚未实现”过渡分支；业务拒绝的记录原因带“T26：”前缀；`decide_resolve` 未改；`test_resolve` 新增 8 个测试；B5a 全部完成 | 编译警告 0 条；470 项测试 0 失败 0 跳过（gtest 376 项，`test_resolve` 16 项） |
| 2026-11-23 | 1.6（B5b-1） | 核验被接受的真实处理：T20（不带 abort 开始新一轮回到取货站，带 abort 订单失败）、T21（释放仍持有的取货站，开始新一轮去放货站）、T22（订单完成）；当前操作记为 ABANDONED、终结结果保留，货物位置按陈述写入，代次只加一；新增 `apply_resolution`、`start_new_round_after_resolution`、`end_order_after_resolution`；删除 `make_unhandled_result`、`ReplyReason::NOT_IMPLEMENTED_YET`、`Skeleton` fixture；`test_resolve` 新增 13 个测试（含 4 个计划外）；1.6 说明栏的分批由十八批改为十九批（B5b 拆为 B5b-1、B5b-2），B5b-2 的收尾范围按确认的文字补全；1.7 豁免清单追加 5 个测试 | 编译警告 0 条；483 项测试 0 失败 0 跳过（gtest 389 项） |
| 2026-11-23 | 1.6（B5b-2） | E4：已放弃的操作再收到结果时记录并报警，排在 E5 之前，订单、操作、代次、资源都不变；按 09 第 3 节清理 `wcs_core` 注释（PE、D 开头的编号、C4、C5、开发批次名、引用仓库外文件的说法，文件头改为现状，只改注释）；`test_resolve` 新增 3 个测试；B5b 全部完成，任务 1.6 状态改为已完成 | 编译警告 0 条；486 项测试 0 失败 0 跳过（gtest 392 项） |
| 2026-11-23 | 1.6（审查修复 B6a） | `describe_state` 补全全部字段（含参数、下一个订单序号、操作的终结结果和类型、持有者和角色，无值写 null）；`OrchestratorTestAccess` 新增只读函数 `next_order_seq`；`test_orchestrator` 新增 5 个自检测试；1.7 说明栏追加检查器核对变更集与内存的要求；1.6 状态保持已完成 | 编译警告 0 条；491 项测试 0 失败 0 跳过（gtest 397 项） |
| 2026-11-23 | 1.6（审查修复 B6b） | 取消等待重试的订单（T25）前核对当前操作是失败的去取货站导航，不满足为程序错误；设备结果入口和定时器入口遇到非法订单状态改为程序错误；三处注释；新增 7 个测试，`Cancel, T08_ActiveOpMissing_ProgramError` 改名为 `T08_ActiveOpNotFound_ProgramError`；1.7 说明栏改名并追加 7 个程序错误测试；1.6 状态保持已完成 | 编译警告 0 条；498 项测试 0 失败 0 跳过（gtest 404 项） |
| 2026-11-23 | 1.6（审查修复 B6c） | 只改测试：经真实重试进入核验后再核验的 2 个测试，T17 名下多出取货站的程序错误测试，T12、T18、T19 的 3 个端到端测试；`test_orchestrator.cpp`、`test_resource_manager.cpp` 改用文件内的 `*_or_fail`，`test_cancel.cpp` 补 1 处 ASSERT；1.7 说明栏追加 B6c 的程序错误测试；审查修复全部完成，1.6 状态保持已完成 | 编译警告 0 条；504 项测试 0 失败 0 跳过（gtest 410 项） |
| 2026-11-23 | 1.6（B7） | 按 Q33 拆分 `orchestrator.cpp`：新增 `orchestrator_cancel.cpp`、`orchestrator_device_result.cpp`、`orchestrator_timer.cpp`、`orchestrator_resolve.cpp` 和内部头文件 `orchestrator_internal.hpp`，只搬移、不改逻辑；两个定时器编号前缀改为 `extern const`；`CMakeLists.txt` 加入 4 个源文件；09 第 2.1 节增加一个类可拆成多个 `.cpp` 的例外；Q33 改为已决定；1.6 状态保持已完成 | 编译警告 0 条；519 项测试 0 失败 0 跳过（gtest 410 项） |
| 2026-11-24 | 1.7（B1） | 新增不变量检查器 `invariant_checker.hpp`、`src/invariant_checker.cpp`（状态副本、逐字段比较、变更集“相同”“完整”核对）；`orchestrator.hpp` 增加 `next_order_seq()`；测试辅助新增判定函数、检查入口和豁免入口（尚未接线）；新增测试目标 `test_invariant_checker`，15 个测试 | 清空后构建成功，警告 0；544 项测试全部通过（gtest 425） |
| 2026-11-24 | 1.7（B2） | 不变量检查器新增 I1（含解除隔离来源核对）、I2、I9、资源集合（04 第 2 节）四项检查；`check_after_handle` 增加输入事件参数；`resource_manager.hpp` 注释改为指向检查器；03 第 4.1 节增加 `next_order_seq()`；`test_invariant_checker` 由 15 个变为 31 个 | 清空后构建成功，警告 0；560 项测试全部通过（gtest 441） |
| 2026-11-24 | 1.7（B3） | 不变量检查器新增 I3（另写的 M1 边表，按事件记录逐条回放）；1.7 说明栏写入经确认的增补（资源集合、解除隔离来源核对）；`test_invariant_checker` 由 31 个变为 38 个 | 清空后构建成功，警告 0；567 项测试全部通过（gtest 448） |
| 2026-11-24 | 1.7（B4） | 不变量检查器新增 I4（与 I3 分工：不在边表中的状态改变只由 I3 报；成功推进按处理前的状态核对），检查项齐全；新增 6 个正向测试；`test_invariant_checker` 由 38 个变为 51 个 | 清空后构建成功，警告 0；580 项测试全部通过（gtest 461） |
| 2026-11-24 | 1.7（B5） | 接线一：`orchestrator_test_support` 的 5 处、`test_orchestrator.cpp`、`test_cancel.cpp` 经检查入口调用 handle，故障注入后的那一次改用豁免入口（`test_cancel.cpp` 8 个测试、`test_orchestrator.cpp` 5 个测试）；新增 `make_ready`；只改调用方式，不改断言、测试名和数量 | 清空后构建成功，警告 0；580 项测试全部通过（gtest 461） |
| 2026-11-24 | 1.7（B6） | 接线二：`test_device_result.cpp`、`test_timer.cpp`、`test_resolve.cpp` 经检查入口调用 handle，故障注入后的那一次改用豁免入口（17、13、6 个测试）；测试目录中除两个入口外不再有 `.handle(`，豁免清单共 50 个核对一致；03 新增第 4.4 节，07 L1 行和 1.9 说明栏补充 | 清空后构建成功，警告 0；580 项测试全部通过（gtest 461） |
| 2026-11-24 | 1.7（B7） | 变异检查：8 项临时改动（第 8 项分 8a、8b），逐项用编辑改回原样；7 项被期望的检查项发现，第 8 项待确认；生产代码的最终内容没有变化 | 全部恢复后清空构建成功，警告 0；580 项测试全部通过（gtest 461）；`git diff HEAD -- src/wcs_core` 为空 |
| 2026-11-25 | 1.7（收尾） | 1.7 标为已完成；第（8）项经用户确认按期望发现；Q6 补注；Q15 追加运行时对 program_error 结果运行检查器时的重复报出问题；第 5 节“下一步”改为只读整体审查，再开始 1.8 | 本次只改 docs/status.md；第 5 节表格换行检查通过 |
| 2026-11-25 | 1.7（审查修复 B8a） | 负向测试加强（具体原因、事件记录序号、违反条数的匹配），补 I4“处理前操作不存在”等子情形；未登记的车的子情形改为只触发一条违反；新增布尔变量命名修正；删除多余的 `next_order_seq` 友元读取函数；新增 4 个正向测试；没有改检查器的行为和生产代码 | 清空后构建成功，警告 0；584 项测试全部通过（gtest 465）；两处变异检查被测试发现，已恢复 |
| 2026-11-26 | 1.7（审查修复 B8b） | 写入 Q34 和 1.7 说明栏的审查修复范围；I4 按 04 第 3.3 节“事件”列核对非成功推进的事件内容（T01、T04、T07–T09、T12、T13、T16、T19–T22、T24、T25）；新增 6 个负向测试（34 个子情形）；没有改生产代码 | 清空后构建成功，警告 0；590 项测试全部通过（gtest 471） |
| 2026-11-26 | 1.7（审查修复 B8c） | I4 核对成功推进的处理后状态和调度记录的顺序；I1 核对隔离操作号的有效性与不变、V03 进入隔离的来源、V04 按导航结果解除隔离的 E4、E5 条件；新增 7 个测试；`I3_RecordsOutOfOrder_Violation` 改为不涉及调度记录的颠倒；没有改生产代码 | 清空后构建成功，警告 0；597 项测试全部通过（gtest 478） |
| 2026-11-26 | 1.7（审查修复 B8d） | 状态副本直接复制两张持有者表（`resource_manager.hpp` 新增只读函数和测试专用友元）；新增检查项“取值合法”，订单状态的非法值由 I3 报告，其他检查项对非法值不重复报；资源集合补充 A2 和 QUEUED 订单字段；新增 5 个测试；审查修复全部完成 | 清空后构建成功，警告 0；602 项测试全部通过（gtest 483） |
| 2026-11-26 | 1.7（审查修复，文档同步） | 03 第 4.4 节同步：补列 `InvariantCheck`、`InvariantViolation`、`describe_violation` 的声明，更新检查项清单和复制说明；`invariant_checker.hpp` 中 `InvariantCheck::I1` 的行尾注释改为与检查范围一致；第 5 节“下一步”改为只读复核 | 清空后构建成功，警告 0；602 项测试全部通过（gtest 483）；第 5 节表格换行检查通过 |
| 2026-11-27 | 1.7（复核后的修复 B9a） | 只补测试：步骤类子情形增加事件记录序号匹配；补 T01 取货站和放货站、V03 来源条件、T08 装货操作的负向子情形，T09 与 V04 已取消结果的正向情形；整理注释；写入进度字段，删去 1.7 说明栏中过时的同步待办；没有改检查器 | 清空后构建成功，警告 0；603 项测试全部通过（gtest 484）；7 项变异演示均被发现 |
| 2026-11-27 | 1.7（复核后的修复 B9b） | 检查器：处理前操作的非法值只在处理后同一操作不存在或同一字段仍非法时跳过，否则按前置条件不成立报（成功推进、设备结果、T08 和 T25、V04）；I4 补旧操作和新建操作的所属订单、新建操作没有终结结果、设备结果操作的所属订单；I1 补进入隔离时隔离操作号与处理前持有者订单当前操作号的绑定；新增 14 个子情形；`invariant_checker.hpp` 注释和 03 第 4.4 节同步 | 清空后构建成功，警告 0；603 项测试全部通过（gtest 484）；11 项变异演示均被发现 |
| 2026-11-27 | 1.8（1a） | 开始任务 1.8；新增场景回放测试目标和场景数据结构、`initial` 与事件参数的解析及 15 个测试；package.xml 增加 yaml-cpp 测试依赖 | `colcon build --packages-up-to wcs_core` 警告 0；`colcon test --packages-select wcs_core` 634 项全部通过，gtest 499 |
| 2026-11-28 | 1.8（1b） | 场景解析器支持各项期望、最终状态、`covers` 校验、顶层结构和读文件；新增 15 个测试 | `colcon build --packages-up-to wcs_core` 警告 0；`colcon test --packages-select wcs_core` 649 项全部通过，gtest 514 |
| 2026-11-28 | 1.8（1c） | 新增场景比对函数及 19 个测试；解析器失败信息去掉 `steps[i]` | `colcon build --packages-up-to wcs_core` 警告 0；`colcon test --packages-select wcs_core` 677 项全部通过，gtest 533 |
| 2026-11-28 | 1.8（1d） | 比对函数补两处检查；新增场景执行器、场景清单与目录核对、2 个场景及相应测试 | `colcon build --packages-up-to wcs_core` 警告 0；`colcon test --packages-select wcs_core` 700 项全部通过，gtest 547 |
| 2026-11-28 | 1.8（1d 文档） | 07 第 1 节 L2 行与第 3 节场景文件格式定稿 | 只改文档；07 第 3 节示例与 scenarios/duplicate_result_and_stale_timer.yaml 逐行一致 |
| 2026-11-28 | 1.8（2a） | 新增 7 个场景，场景共 9 个；清单下限设为 8 | `colcon build --packages-up-to wcs_core` 警告 0；`colcon test --packages-select wcs_core` 708 项全部通过，gtest 555 |
| 2026-11-28 | 1.8（2b） | 新增 6 个场景，场景共 15 个 | `colcon build --packages-up-to wcs_core` 警告 0；`colcon test --packages-select wcs_core` 714 项全部通过，gtest 561 |
| 2026-11-28 | 1.8（收尾） | 03 第 9 节、08 第 4 节、09 第 2.1 节 A 级同步，1.9 说明栏补充；1.8 标为已完成 | 只改文档 |
| 2026-11-28 | 1.8（审查修复 a1） | 检查入口返回本次检查结果并计数；执行器按本次结果判断，不再用累计的 `HasFailure`；`covers` 不计初始化事件；`strict_fifo_two_orders` 去掉 V05；新增 8 个测试，替换 1 个；没有改生产代码 | 清空后构建成功，警告 0；721 项测试全部通过（gtest 568） |
| 2026-11-28 | 1.8（审查修复 a2） | 比对函数：`compare_step` 增加处理前状态；“过期”按事件类型只认一个编号；“只记录”核对所属的订单和状态；E5 的唯一例外按 V04 逐条核对；新增 14 个测试；没有改生产代码 | 清空后构建成功，警告 0；735 项测试全部通过（gtest 582） |
| 2026-11-28 | 1.8（审查修复 b1） | 解析器：拒绝显式 tag、anchor、alias、合并键、BOM 和 NUL 字节，行号更准，检查读取是否完整，报警 `cause` 限于 M1 编号，名称不能全是空白；比对函数补“已结束”却本应解除隔离的检查；新增 9 个测试；没有改生产代码 | 清空后构建成功，警告 0；744 项测试全部通过（gtest 591） |
| 2026-11-28 | 1.8（审查修复 b2） | 名字对照测试逐项写死、两个方向分别核对；名字转换函数补说明；`is_covered` 处理空串和不认识的前缀；整理 include；新增 3 个测试，替换 1 个；没有改生产代码 | 清空后构建成功，警告 0；746 项测试全部通过（gtest 593） |
| 2026-11-29 | 1.8（审查修复 文档） | 07 第 1 节、第 3 节按审查后修复同步 | 只改文档 |
| 2026-11-29 | 1.8（复核修复 c1a） | 比对函数先由输入事件和处理前的状态按 04 第 3.1 节判定应当怎样处理，再核对 `expect_logged` 的两个方向；解除隔离要求首条 E5，调度记录的原因要求 `T03：` 开头；新增 17 个测试，原有手工样本换成前提成立的状态；没有改生产代码和场景；07 第 3.2 节在 c2 同步 | 清空后构建成功，警告 0；763 项测试全部通过（gtest 610） |
| 2026-11-29 | 1.8（复核修复 c1b） | 解除隔离的车和同一次调度分配的车，在线、就绪标志必须与处理前一致；子进程测试守住检查结果只看本次；`ResultReflectsThisCallOnly` 匹配到具体字段；新增 5 个测试；没有改生产代码和场景；07 第 3.2 节在 c2 同步 | 清空后构建成功，警告 0；768 项测试全部通过（gtest 615） |
| 2026-11-29 | 1.8（复核修复 c2 代码） | `read_all` 和本任务新增的测试辅助接口补全说明；`ResultReflectsThisCallOnly` 处理事件之后重新取订单；没有行为变化，没有改生产代码和场景；07 的文字待确认 | 清空后构建成功，警告 0；768 项测试全部通过（gtest 615） |
| 2026-11-29 | 1.8（复核修复 c2 文档） | 07 第 3.1 节整数写法、第 3.2 节只记录与解除隔离的判定和核对与实现同步；补全两个测试辅助接口的参数说明（只改注释） | 清空后构建成功，警告 0；768 项测试全部通过（gtest 615） |
| 2026-11-30 | 1.9（批次 1） | 开始任务 1.9；新增 `tools/check_transition_coverage.py`（`parse_spec`、`ids_in_cell`、`leading_ids`、`looks_like_id`、`InputError`）和 `tools/test_check_transition_coverage.py`（30 项）；核对流程尚未实现 | flake8、pep257 没有问题，unittest 30 项全部通过；清空后构建成功，警告 0；768 项测试全部通过（gtest 615） |
| 2026-11-30 | 1.9（批次 2） | `tools/check_transition_coverage.py` 新增读取测试结果与源码、新旧与一致性核对、统计、输出和退出码；测试补充 57 项，共 87 项；审查后修正：测试改为不依赖文件写入顺序和时间戳粒度，脚本没有改动 | flake8、pep257 没有问题，unittest 87 项全部通过（连续 20 次）；清空后构建成功，警告 0；768 项测试全部通过（gtest 615）；脚本真实运行退出码 0，48 / 48；17 项变异演示符合预期 |
| 2026-11-30 | 1.9（批次 3） | 07 第 2、3、5 节写明 C1 的取编号规则和范围，08 新增 7.1 节，02 NFR-04 的验收列、09 第 4 节、1.9 说明栏同步 | 只改文档；脚本运行退出码 0，48 / 48 |
| 2026-11-30 | 1.9（批次 4） | 用 lcov 测量内核库覆盖率并写入 07 第 5、7 节，08 新增 7.2 节，07 第 2 节补充取编号规则；任务 1.9 完成 | 警告 0；gtest 615，覆盖率构建汇总 626 项、正常构建 768 项全部通过；行覆盖率 97.0%（3066 / 3160）；脚本运行退出码 0，48 / 48 |
| 2026-12-05 | 1.9（审查修复：规格解析） | 定义编号只读五个定义小节；表格行允许空白和列对齐，分隔线每格三个以上的 -；第 9 节表格遇到标题停止；M1 为空、编号之间的连接写法不认识时报错；规格的反例改用独立样本；unittest 新增 10 项 | flake8、pep257 没有问题，unittest 97 项全部通过（连续 20 次）；清空后构建成功，编译警告 0 条；768 项测试全部通过（gtest 615）；脚本退出码 0，48 / 48 |
| 2026-12-05 | 1.9（审查修复：CTest 记录与过期检查） | 核对 CTest 最近一次运行的记录：gtest 目标全部通过并与结果文件一一对应；`--results-dir` 改为 `--build-dir`；过期检查用纳秒，并比较各层源码目录和 `--tests-dir`；输出新增 CTest 记录一行；unittest 新增 13 项 | flake8、pep257 没有问题，unittest 110 项全部通过（连续 20 次）；清空后构建成功，编译警告 0 条；768 项测试全部通过（gtest 615）；脚本退出码 0，48 / 48，覆盖率构建同样 0，48 / 48 |
| 2026-12-05 | 1.9（审查修复：结果文件） | 结果文件只接受“testsuites → testsuite → testcase”的层次；根和套件的 failures、errors、skipped 必须为 0；classname 必须是“wcs_core.所在套件名”；测试状态只接受白名单组合；unittest 新增 7 项 | flake8、pep257 没有问题，unittest 117 项全部通过（连续 20 次）；清空后构建成功，编译警告 0 条；768 项测试全部通过（gtest 615）；脚本退出码 0，48 / 48，覆盖率构建同样 0，48 / 48 |
| 2026-12-05 | 1.9（审查修复：测试源码与编号） | 测试源码中出现 `AddGlobalTestEnvironment` 时报错；同一个测试在源码中出现两次时报错并写出文件名；名字开头是编号的测试不能用 `TEST_P`；文件头的退出码说明改为“有通过的测试”；unittest 新增 8 项 | flake8、pep257 没有问题，unittest 125 项全部通过（连续 20 次）；清空后构建成功，编译警告 0 条；768 项测试全部通过（gtest 615）；脚本退出码 0，601 个测试宏，48 / 48，覆盖率构建同样 0，48 / 48 |
| 2026-12-05 | 1.9（审查修复：文档与覆盖率重测） | 07 第 2、5、7 节，08 第 7.1、7.2 节，09 第 5 节按审查后的修复同步；按新的 08 第 7.2 节重测覆盖率并记入 07 第 7 节；1.9 审查后的修复全部完成 | 被测代码和脚本没有变化；清空后按 08 第 7.1 节构建、测试：编译警告 0 条，768 项全部通过（gtest 615），脚本退出码 0，48 / 48；覆盖率构建：626 项全部通过，行覆盖率 97.0%（3066 / 3160），函数覆盖率 100.0%（241 / 241），脚本退出码 0，48 / 48；unittest 125 项全部通过 |
| 2026-12-07 | M1 收尾登记 | 第 3 节新增 M1 收尾任务 1.10–1.14；Q33 状态改为已落地 | 只改文档；重装系统后重建，结果与 2026-12-05 一致 |
| 2026-12-07 | 1.10 | 不变量检查器测试：17 个 I4 子情形补上违反条数；新增变更集“完整”核对中新增车辆的测试；README“当前状态”“快速开始”按 M1 现状更新 | 按 08 第 7.1 节：769 项全部通过（gtest 616），编译警告 0 条，C1 48 / 48 |
