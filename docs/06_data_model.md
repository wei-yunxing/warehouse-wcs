# 06 数据模型

M4 起，编排器的全部状态持久化在 SQLite 中。代码位于 `wcs_core` 包的 `wcs_storage` 库，内核库本身不碰数据库（[03 架构](03_architecture.md)第 3 节）。

## 1. 连接设置

```sql
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
PRAGMA foreign_keys = ON;
```

| 设置 | 理由 |
| --- | --- |
| `journal_mode = WAL` | 写入时不阻塞读取，适合编排器边写边供查询 |
| `synchronous = NORMAL` | 故障模型只包含进程崩溃，不包含断电（[02 需求](02_requirements.md)第 4 节）。SQLite 官方文档说明：WAL 模式下事务在应用崩溃时保持持久，NORMAL 只在断电或系统崩溃时可能回滚已提交的事务。要防断电才需要 `FULL` |
| `foreign_keys = ON` | SQLite 默认不检查外键，需要每个连接显式打开 |

参考：[SQLite PRAGMA synchronous](https://www.sqlite.org/pragma.html#pragma_synchronous)

## 2. 表结构（schema_version = 1）

```sql
-- 元数据：版本号与订单序号
CREATE TABLE meta (
  key   TEXT PRIMARY KEY,           -- 'schema_version'、'next_order_seq'
  value TEXT NOT NULL
);

-- 订单：每个订单当前状态的快照
CREATE TABLE orders (
  order_id          TEXT PRIMARY KEY,        -- ORD-000001
  client_request_id TEXT NOT NULL UNIQUE,    -- 提交幂等（T02）
  source_station    TEXT NOT NULL,
  dest_station      TEXT NOT NULL,
  cargo_id          TEXT NOT NULL,
  state             TEXT NOT NULL,           -- 04 规格第 2 节的状态名
  cargo_location    TEXT NOT NULL,           -- SOURCE / AMR / DEST / UNKNOWN
  amr_id            TEXT,                    -- 分配到的 AMR，未分配为空
  active_op_id      TEXT,                    -- 当前操作号
  current_round     INTEGER NOT NULL,        -- 轮次，从 1 开始；人工核验回到主线时加一（04 规格 1.2 节）
  next_op_seq       INTEGER NOT NULL,        -- 订单内下一个操作序号，从 1 开始，永不回退（04 规格 1.1 节）
  timer_generation  INTEGER NOT NULL,        -- 代次：同一次 handle 中，同一订单状态或当前操作号变化时合计加一（E3）
  last_error        TEXT,                    -- 最近一次异常转移的原因（04 规格第 2 节），从未发生时为 NULL
  created_at        TEXT NOT NULL,           -- ISO 8601，由外壳写入
  updated_at        TEXT NOT NULL
);

-- 操作：发给设备的每一个动作
CREATE TABLE operations (
  op_id            TEXT PRIMARY KEY,         -- ORD-000001-03-LOAD（04 规格 1.1 节）
  order_id         TEXT NOT NULL REFERENCES orders(order_id),
  device_id        TEXT NOT NULL,            -- AMR 或工作站 id
  op_type          TEXT NOT NULL,            -- NAV_SOURCE / LOAD / NAV_DEST / UNLOAD
  idempotent       INTEGER NOT NULL,         -- 1 导航，0 装卸（04 规格 4.1）
  round            INTEGER NOT NULL,         -- 所属轮次（04 规格 1.2 节）
  attempt          INTEGER NOT NULL,         -- 本轮内同一操作类型的第几次尝试
  status           TEXT NOT NULL,            -- ISSUED / SUCCEEDED / FAILED / CANCELED / UNDETERMINED / ABANDONED
  terminal_result  TEXT,                     -- 第一个被接受的终结结果（成功、失败、被拒、FAULT、已取消；04 规格第 1 节）；未收到时为空。E2 据此区分“FAULT 后转人工”和“硬超时后转人工”（04 规格 3.1 节）
  device_seq       INTEGER,                  -- Modbus 命令序号（M5），其他设备为空
  issued_event_seq INTEGER NOT NULL,         -- 该操作落库时对应的事件序号（I5）
  first_issued_at  TEXT NOT NULL,            -- 第一次下发的时间，硬超时的起点；同一操作号重发时不变（04 规格 4.4 节）
  updated_at       TEXT NOT NULL
);

-- 事件：只追加，不修改，不删除
CREATE TABLE events (
  seq           INTEGER PRIMARY KEY AUTOINCREMENT,
  order_id      TEXT,                        -- 与订单无关的事件（如设备上线）为空
  from_state    TEXT,
  to_state      TEXT,
  trigger       TEXT NOT NULL,               -- 触发事件的类型名，如 StationFinished；调度轮询写 SchedulePoll，对应 04 I4 的触发源“调度”
  trigger_op_id TEXT,                        -- I4
  reason        TEXT,
  created_at    TEXT NOT NULL
);

-- 资源占用：没有持有者的资源不写入
CREATE TABLE resources (
  resource_id    TEXT PRIMARY KEY,           -- 例如 amr:robot1、station:STATION_A、node:N12（M6）
  owner_order_id TEXT NOT NULL REFERENCES orders(order_id)
);

-- 车辆：每台 AMR 一行，记录可用性（04 规格 2.1 节）
CREATE TABLE vehicles (
  amr_id           TEXT PRIMARY KEY,
  state            TEXT NOT NULL,            -- AVAILABLE / ASSIGNED / QUARANTINED
  online           INTEGER NOT NULL,         -- 1 在线，0 离线
  ready            INTEGER NOT NULL,         -- 1 设备报告可以接受新任务，0 不可以
  quarantine_op_id TEXT REFERENCES operations(op_id)  -- 隔离前那个导航操作；仅 QUARANTINED 时有值（V04）
);

-- 同一件货物同一时刻最多一个活动订单（I9、A4）
CREATE UNIQUE INDEX idx_orders_active_cargo ON orders(cargo_id)
  WHERE state NOT IN ('COMPLETED', 'FAILED', 'CANCELED');

CREATE INDEX idx_orders_state     ON orders(state);
CREATE INDEX idx_operations_order ON operations(order_id);
CREATE INDEX idx_operations_status ON operations(status);
CREATE INDEX idx_events_order     ON events(order_id);
```

**数据库能保证的和不能保证的**：

- `resources` 表的主键只保证一个资源最多有一行占用。
- `idx_orders_active_cargo` 保证同一 `cargo_id` 最多一个活动订单（I9）。
- 跨表一致性数据库本身不保证，由不变量检查器验证。例如：订单状态与它应持有的资源是否对得上；`vehicles.state` 为 `ASSIGNED` 的车辆是否恰好在 `resources` 中有持有者；`QUARANTINED` 的车辆没有出现在 `resources` 中（I1）。

**隔离车辆记录在 `vehicles`，不在 `resources`**：隔离的 AMR 不属于任何订单（I1），而 `resources.owner_order_id` 必须指向一个订单；订单结束后车辆仍然隔离（T24），所以隔离状态只能记在 `vehicles.state`，隔离前的导航操作记在 `quarantine_op_id`，用于判断 V04 的恢复条件。

## 3. 事务规则

1. **一次 handle 一个事务**：内核处理一个事件产生的全部变更（订单、操作、事件、资源、车辆状态）在同一个事务里提交。
2. **先提交，后发令**：事务提交成功后，外壳才执行命令（[ADR-03](adr.md#adr-03)）。
3. **提交失败就退出**：事务失败时不执行任何命令，编排器记录错误并退出，由重启恢复流程处理。不在出错的状态下继续运行。
4. `events` 表只追加。状态的历史以 `events` 为准，`orders` 只是当前快照。

## 4. 发送日志（I5 的证据）

外壳每执行一条带操作号的命令，就向 `runtime/send_log.txt` 追加一行：

```
<发送时间> SENT <op_id> committed_seq=<发送时已提交的最大 events.seq>
```

`check_invariants.py` 检查每一行都满足：该操作的 `issued_event_seq ≤ committed_seq`。这就是“先落库后发令”的可验证证据。发送日志不放进数据库，是因为它记录的是数据库事务之外发生的事。

## 5. 版本与迁移

- 启动时读取 `meta.schema_version`，与代码期望的版本不一致时**拒绝启动**，不自动迁移。
- 表结构变更时：版本号加一，在本文记录变更内容，并提供迁移脚本或说明“需要删库重建”（开发阶段允许）。

## 6. 文件位置

数据库文件默认放在 `runtime/wcs.db`（已在 `.gitignore` 中排除），路径通过参数配置。文件锁放在同目录的 `runtime/wcs.lock`（[ADR-10](adr.md#adr-10)）。M2–M3 没有数据库，锁文件的位置按 [04 规格](04_spec.md)第 4.7 节；M4 起是否仍放在数据库旁，由 [status.md](status.md) Q7 决定。

## 7. 核对日志（M2–M3）
M2–M3 中 `wcs_server`、`station_sim`、`sim_world` 把离线核对的证据写进运行目录。写什么、何时算完整，见 04 第 8 节；本节只定文件、编码、字段和写出时点。三方分别实现，不共享代码（03 第 3 节），以本节为准逐字节一致。
### 7.1 文件
- 每个进程有一个名字：`wcs_server`、`sim_world`、`station_sim.<station_id>`。工作站编号非空，只由 ASCII 字母、数字和下划线组成，不以数字开头（同时满足 ROS 2 名称片段和文件名的要求，05 第 1.1 节的服务名由它拼成），否则 `station_sim` 启动失败。`station_sim` 用命令行参数 `--wcs-station-id` 取得自己的编号；设备配置文件中的编号按同一规则校验，并且互不相同（第 8.2 节）。
- 运行目录中，每个名字对应三个文件：`<名字>.jsonl` 是核对日志（主文件）；`<名字>.committed` 是提交标记；`<名字>.errors.jsonl` 是错误文件，第一次写入或刷新失败时才建立，至多一条 `LOG_FAILURE` 记录（7.4 节）。
- 主文件以只写、追加、不存在才创建、执行新程序时关闭的方式新建（`O_WRONLY | O_APPEND | O_CREAT | O_EXCL | O_CLOEXEC`），权限 `0600`；新建之后用 `lstat` 确认同名的提交标记和错误文件都不存在（结果不是“不存在”的，一律算存在）。提交标记以 `O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC`、权限 `0600` 建立，建立成功即为已提交，随后关闭。错误文件以追加方式打开，不存在才建立，权限 `0600`。C++ 用 POSIX 的 `open`、`lstat`、`write`、`fsync`、`close`，Python 用 `os.open`、`os.lstat`、`os.write`、`os.fsync`、`os.close`，都不经过带缓冲的文件对象。
- 失败的具体情形：写入失败——写出出错（被信号打断、一个字节也没写时重写同一段，不算失败），写不完一整行时接着写剩下的部分出错，或一次写入返回 0；刷新失败——`fsync` 出错，结束时关闭主文件出错，建立提交标记出错（包括标记已经存在）。建立提交标记成功之后关闭它出错，不算失败。新建主文件失败和启动时发现同名文件，按 04 第 8 节“运行目录”处理，不写错误文件。

### 7.2 编码
- 一行一条记录：一个 JSON 对象，UTF-8 编码，不带 BOM，以换行（0x0A）结尾，记录内部不出现换行。每条记录先在内存中构造好完整的一行再写出；一次写入只写出一部分时，只接着写剩下的字节，整行写完才算写出，不重写已经写出的部分。
- 标记之间不加空格；键按本节表格的顺序写出，读取方不依赖键的顺序。同一对象中的键不得重复，也不得有表中没有的键。
- 取值只有：字符串；十进制整数（可带负号，0 以外没有前导零，不写 `-0`）；`true`、`false`；`null`；字符串数组；对象数组（只用于表中注明的字段）。表中每个字段都必须写出；只有表中写明“为 `null`”或“可为 `null`”的字段，在写明的情形下写 `null`，其他情形必须有值；核实清单中列入 `unavailable` 的字段也写 `null`。整数字段的取值范围见各表。
- 字符串转义：`"` 写成 `\"`，`\` 写成 `\\`；退格、换页、换行、回车、制表符写成 `\b`、`\f`、`\n`、`\r`、`\t`；其他 0x00–0x1F 写成 `\u00` 加两位小写十六进制；其余字符（包括 0x7F 和非 ASCII 字符）按 UTF-8 原样写出。这与 Python `json.dumps(记录, ensure_ascii=False, separators=(',', ':'))` 的输出逐字节相同，`sim_world` 直接用它。
- 不合法字符：C++ 收到的字符串不是合法 UTF-8 时，每个不合法字节换成 U+FFFD；Python 字符串中单独的代理码位同样换成 U+FFFD。发生过替换的字段，把字段名按表中顺序列进所在记录或嵌套对象的 `replaced`（字符串数组中任一项发生替换时，列这个数组的名字）；没有替换时为空数组。原文中本来就有的 U+FFFD 不算替换。
- 共用编码测试：输入字节 `5C 22 08 0C 0A 0D 09 00 1F 7F E4 B8 AD EF BF BD FF 41`（Python 一侧用 `bytes.decode('utf-8', 'surrogateescape')` 得到同一输入），三方的字符串编码都逐字节输出 `22 5C 5C 5C 22 5C 62 5C 66 5C 6E 5C 72 5C 74 5C 75 30 30 30 30 5C 75 30 30 31 66 7F E4 B8 AD EF BF BD EF BF BD 41 22`，并报告发生了替换；只有 `FF` 算替换，原有的 `EF BF BD` 不算。
- 示例：以下各行是片段，取自不同的文件，每行末尾都有一个换行（下面没有画出）。第 1、2 行取自 `station_sim.STATION_A.jsonl`，第 2 行 `request_run_id` 的输入是字节 `61 62 09 01 FF`；第 3 行取自 `sim_world.jsonl`；第 4、5 行取自 `wcs_server.jsonl`，第 4 行的动作外层状态原样记为 -1，没有结果体时 `code`、`detail` 为 `null`。三方的单元测试用同样的输入逐字节比对各自适用的行。

```text
{"seq":1,"mono_ns":5000000000,"run_id":null,"kind":"START","replaced":[],"process":"station_sim","station_id":"STATION_A"}
{"seq":2,"mono_ns":5000000100,"run_id":null,"kind":"GOAL_RECEIVED","replaced":["request_run_id"],"op_id":"ORD-000001-02-LOAD","request_run_id":"ab\t\u0001�","order_id":"ORD-000001","op_type":"LOAD","cargo_id":"CARGO-01","amr_id":"robot1"}
{"seq":7,"mono_ns":9000000000,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b","kind":"TRANSFER_FIRST","replaced":[],"op_id":"ORD-000001-02-LOAD","cargo_id":"CARGO-01","from_location":"STATION_A","to_location":"robot1","result":"NOT_MOVED","detail":"货物不在来源位置，实际在 \"STATION_B\"\n"}
{"seq":12,"mono_ns":9000000500,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b","kind":"RAW_RESULT","replaced":[],"op_id":"ORD-000002-02-LOAD","action":"STATION","status":-1,"has_result":false,"code":null,"detail":null}
{"seq":20,"mono_ns":9000000900,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b","kind":"SNAPSHOT","replaced":[],"event":"StationFinished","event_op_id":"ORD-000001-02-LOAD","orders":[{"replaced":[],"order_id":"ORD-000001","state":"TO_DEST","cargo_id":"CARGO-01","cargo_location":"AMR","source_station":"STATION_A","dest_station":"STATION_B","amr_id":"robot1","active_op_id":"ORD-000001-03-NAV_DEST","active_op_type":"NAV_DEST","active_op_status":"ISSUED"}],"quarantined":[]}
```

### 7.3 公共字段

公共字段（每条记录都有，按此顺序写在最前）：

| 字段 | 取值 |
| --- | --- |
| `seq` | 本文件内从 1 起连续的整数 |
| `mono_ns` | `CLOCK_MONOTONIC` 的整数纳秒。C++：`clock_gettime(CLOCK_MONOTONIC, &ts)` 后取 `ts.tv_sec * 1000000000 + ts.tv_nsec`（64 位整数）。Python：`time.clock_gettime_ns(time.CLOCK_MONOTONIC)` |
| `run_id` | 32 位运行编号；设备还没有绑定时为 `null`，表示“尚未收到”。`wcs_server` 先生成运行编号再打开日志，所以它的记录都有值 |
| `kind` | 记录种类，见下表 |
| `replaced` | 字符串数组：本条记录中写出前发生过替换的字段名（7.2 节），没有为空数组。嵌套对象各自带 `replaced`，排在该对象最前 |

### 7.4 记录种类

记录种类（字段写在公共字段之后，按此顺序）。表中每个字段都必须写出，只在写明“为 null”“可为 null”的情形下写 `null`，其他情形必须有值；字符串数组、对象数组按表中写明的顺序排列、不重复。三方共用：

| 种类 | 字段 | 何时写出 | 对应 04 原文 |
| --- | --- | --- | --- |
| `START` | `process`（`wcs_server` / `station_sim` / `sim_world`）；`station_id`（`station_sim` 为工作站编号，其他可为 null） | 新建主文件、确认没有同名的提交标记和错误文件之后的第一条；开头的记录写完后刷新一次，之后才创建对外端点（`wcs_server` 之后才构造 ROS 节点对象） | 新增：让每份文件能自证来历，启动时就发现写不进 |
| `END` | `total`（记录总数，包括结束记录自身，04 第 8 节） | 正常退出时最后一条 | 正常退出时的结束记录 |

`sim_world`：

| 种类 | 字段 | 何时写出 | 对应 04 原文（第 8 节表、第 4.7 节） |
| --- | --- | --- | --- |
| `WORLD_INIT` | `locations`（全部已知位置，排序）；`cargo`（对象数组，每项 `replaced`、`cargo_id`、`location`，按 `cargo_id` 排序；`location` 属于 `locations`） | 紧接 `START`，刷新之后才创建服务 | 世界初值 |
| `BIND` | 无；这条记录的 `run_id` 就是绑定的值 | 绑定时，在这个请求的处理记录之前 | 绑定的运行编号 |
| `TRANSFER_FIRST` | `op_id`、`cargo_id`、`from_location`、`to_location`、`result`（`MOVED` / `NOT_MOVED`）、`detail` | 应答之前，写出并刷新 | 首次判定写结论“已移动”或“未移动”及原因 |
| `TRANSFER_REPLAY` | `op_id`、`cargo_id`、`from_location`、`to_location`、`result`、`first_seq`（所引用首次判定的 `seq`） | 同上 | 重放写所引用的首次判定的记录序号 |
| `TRANSFER_REJECT` | `op_id`、`request_run_id`（请求带的原值）、`cargo_id`、`from_location`、`to_location`、`result`（`REJECTED_RUN_ID` / `REJECTED_CONFLICT`）、`detail` | 同上 | 拒绝写原因（运行编号不符、同号异内容） |

`station_sim`（`op_type` 写 `LOAD`、`UNLOAD`，其他值写成 `INVALID_<原值>`）：

| 种类 | 字段 | 何时写出 | 对应 04 原文 |
| --- | --- | --- | --- |
| `BIND` | 无；这条记录的 `run_id` 就是绑定的值 | 绑定时，继续处理这个目标之前 | 第 4.7 节“绑定” |
| `GOAL_RECEIVED` | `op_id`、`request_run_id`、`order_id`、`op_type`、`cargo_id`、`amr_id` | 收到目标、做任何判断之前 | 收到目标 |
| `REJECT_RUN_ID` | `op_id`、`request_run_id`、`detail` | 答复之前 | 拒绝（因运行编号被拒，不进操作表） |
| `EXEC_START` | `op_id`、`order_id`、`op_type`、`cargo_id`、`amr_id` | 执行动作、第一次调用 TransferCargo 之前 | 开始执行 |
| `TRANSFER_CALL` | `op_id`、`call_no`（本操作第几次调用，从 1 起）、`cargo_id`、`from_location`、`to_location` | 每次调用之前 | 每次调用 TransferCargo |
| `TRANSFER_REPLY` | `op_id`、`call_no`、`result`（收到的原始整数，0–255）、`detail` | 收到应答时，包括给出结果之后迟到的应答 | 及其应答 |
| `TRANSFER_ERROR` | `op_id`、`call_no`、`detail` | 调用报错时 | 调用报错（算已发出，第 4.7 节） |
| `RESULT` | `op_id`、`code`（`SUCCEEDED` / `REJECTED` / `FAILED` / `FAULT`）、`detail` | 发出动作结果之前；每个操作号至多一条 | 给出结果（包括“已拒绝，未执行”） |
| `OLD_RESULT` | `op_id`、`code`、`detail` | 每次返回旧结果、发出动作结果之前 | 返回旧结果 |
| `CONFLICT` | `op_id`、`order_id`、`op_type`、`cargo_id`、`amr_id`、`code`、`detail` | 每次答复冲突、发出动作结果之前 | 同号异内容，附记一条冲突 |

`TRANSFER_REPLY.result` 按 TransferCargo 的取值解释（1 `MOVED`、2 `NOT_MOVED`、3 `REJECTED_RUN_ID`、4 `REJECTED_CONFLICT`，其他不对应结论）；`wcs_server` 的 `RAW_RESULT.code` 按 StationOperation 的取值解释（0 `SUCCEEDED`、1 `REJECTED`、2 `FAILED`、3 `FAULT`）。两者数值含义不同，不得混用。

`wcs_server`：

| 种类 | 字段 | 何时写出 | 对应 04 原文 |
| --- | --- | --- | --- |
| `DEVICES` | `stations`、`amrs`（字符串数组，按编号排序） | 紧接 `START`，刷新之后才构造 ROS 节点对象 | 启动时配置的全部设备 |
| `SEND_BEGIN` | `op_id`；`command`（`SEND_NAV` / `SEND_STATION_OP` / `CANCEL_NAV`）；`cancel_source`（`CANCEL_NAV` 为 `COMMAND`（内核命令）或 `DEFERRED`（迟到受理后的定向取消），其他可为 null）；`order_id`；`amr_id`；`station_id`（装卸为工作站编号，其他可为 null）；`op_type`（`NAV_SOURCE` / `NAV_DEST` / `LOAD` / `UNLOAD`，取消为被取消的导航的类型）；`cargo_id`（装卸为货物号，其他可为 null）；`from_location`、`to_location`（装卸为 TransferCargo 将用的来源和目标：装货为工作站到车辆，卸货为车辆到工作站；导航的 `from_location` 可为 null、`to_location` 为导航目标；取消两者都可为 null） | 目标资料确定之后（正常为整批预检之后）、执行器对这条命令做可用性检查或调用之前；整批被停止受理或关闭拦截、一条也不执行时，每条命令同样写一条（取不到的目标字段见表下说明） | 发送（目标资料，03 第 5 节） |
| `SEND_STAGE` | `op_id`、`command`、`stage`（见下） | 调用返回或抛出异常之后、执行下一条命令之前；不调用的，在确定不调用时 | 发送阶段（03 第 6 节第 4 步） |
| `GOAL_RESPONSE` | `op_id`、`accepted`（布尔） | 驱动回调收到受理或拒绝时，放进队列之前 | 受理应答 |
| `CANCEL_REPLY` | `op_id`（被取消的导航操作号）、`return_code`（取消返回码原值，-128–127）、`detail`（可为 null） | 驱动回调收到取消回包时，放进队列之前 | 取消回包 |
| `RAW_RESULT` | `op_id`；`action`（`NAVIGATE` / `STATION`）；`status`（动作外层状态原值，-128–127）；`has_result`（`STATION` 为是否有结果体，`NAVIGATE` 可为 null）；`code`（`STATION` 且有结果体时为结果码原值，0–255，否则可为 null）；`detail`（`STATION` 且有结果体时为结果体的说明，否则可为 null） | 驱动回调收到结果，放进队列之前 | 原始结果（03 第 7 节） |
| `SNAPSHOT` | `event`（本次处理的内核事件名，03 第 4.2 节）、`event_op_id`（事件带的操作号，可为 null）、`orders`、`quarantined` | 04 第 8 节“I7 的比对方式”中的取样时点 | 订单快照（含刚经 T17 完成的订单） |
| `VERIFY_BEGIN` | `shutdown_mono_ns`（执行器第一次看到关闭请求的时间；执行器没有看到时可为 null）、`stopped`、`first_reason`（没有停止受理时可为 null） | 执行循环返回之后、销毁执行器和驱动对象之前，在主线程 | 核实清单 |
| `VERIFY_ITEM` | `category` 和下表的字段，最后是 `unavailable`（字符串数组） | 同上 | 核实清单各项 |
| `VERIFY_END` | `items`（`VERIFY_ITEM` 的条数） | 同上，之后写结束记录 | 核实清单 |

- `SEND_STAGE.stage`：`NOT_SENT_UNAVAILABLE`（检查到动作服务器不可用或检查报错，确认没有调用）、`CALLED`（调用正常返回）、`CALL_FAILED`（调用报错，不能证明没有发出）、`CALL_EXCEPTION`（调用中抛出内部异常：按已调用、结果未知，之后按 04 第 4.6 节停止受理）、`CONTEXT_CLOSED`（通信上下文已关闭，04 第 4.7 节）、`NOT_SENT_STOPPED`（停止受理拦截）、`NOT_SENT_SHUTDOWN`（关闭拦截）；`CANCEL_NAV` 另有 `INTENT_ONLY`（原目标还在等待受理，只登记取消意图）、`NO_TARGET`（原目标已有结果或从未发出，只记警告）。
- 每条 `SEND_BEGIN` 的下一条记录，必须是同一 `op_id`、同一 `command` 的 `SEND_STAGE`：发送调用中不运行回调，两条之间不会插进别的记录。只有 `SEND_BEGIN`、没有 `SEND_STAGE` 的（进程在调用中崩溃），核对时按“已调用、结果未知”还原。
- 整批在执行之前被停止受理拦截（04 第 4.6 节），整批预检没有完成或取不到某条命令的目标资料时（例如按操作号取不到本应存在的操作或订单），这条命令的 `SEND_BEGIN` 照常写出 `op_id`、`command`，取不到的目标字段（`cancel_source`、`order_id`、`amr_id`、`station_id`、`op_type`、`cargo_id`、`from_location`、`to_location`）写 `null`，不推测、不补跑失败的步骤；这时下一条 `SEND_STAGE` 必须是 `NOT_SENT_STOPPED`。其他情形按上表，目标字段必须齐全。
- `SNAPSHOT.orders`：对象数组，全部活动订单加上本次处理中刚经 T17 完成的订单，按 `order_id` 排序；每项 `replaced`、`order_id`、`state`、`cargo_id`、`cargo_location`（`SOURCE` / `AMR` / `DEST` / `UNKNOWN`）、`source_station`、`dest_station`、`amr_id`（资源表中这张订单持有的车辆，没有为空串，取法同 05 `GetOrder`）、`active_op_id`、`active_op_type`、`active_op_status`（没有当前操作时这三项为 null）。这些就是 I7 逐单比对要用的：位置换成具体站点和车辆、豁免人工核验、处于 `ISSUED` 的装卸计为未核实。刚经 T17 完成的订单 `amr_id` 为空串，按放货站比对；当前操作号非空不等于在途，只有 `active_op_status` 为 `ISSUED` 且类型是装货或卸货时才计为未核实，等待重试的订单照常比对。
- `SNAPSHOT.quarantined`：对象数组，每项 `replaced`、`amr_id`、`quarantine_op_id`，按 `amr_id` 排序。
- `SNAPSHOT.event`、`event_op_id` 只供人读：快照中的操作号与某个结果相同，不能证明这个结果已经处理完，核实范围不据此删项（04 第 8 节）。
- 核实清单的类别（`VERIFY_ITEM.category`，与 04 第 4.7 节核实清单逐项对应）。读不到或已损坏的字段写 `null`，并把字段名列入 `unavailable`；不适用的字段写 `null`、不列入；不编造操作号。“事实内容”指这一组字段：`name`（事件或事实的种类名），以及可为 null 的 `op_id`、`order_id`、`device_id`、`cargo_id`、`online`、`ready`、`timer_id`、`generation`（0 及以上的整数）、`accepted`、`nav_result`、`status`（-128–127）、`has_result`、`code`（0–255）、`return_code`（-128–127）、`detail`，按事件或事实实际带有的内容填写，不带的为 null，服务请求的其余内容写进 `detail`。

| `category` | 必填字段 | 可为 null 的字段 | 对应 04 第 4.7 节核实清单 |
| --- | --- | --- | --- |
| `KERNEL_OP` | `op_id`、`order_id`、`op_type`、`status`、`device_id` | — | 内核中处于 `ISSUED`、`UNDETERMINED`、`ABANDONED` 的操作 |
| `SHELL_OP` | `op_id`、`order_id`、`device_id`、`command`、`send_state`（`WAITING_ACCEPTANCE` / `ACCEPTED_NO_RESULT` / `CALLED_UNKNOWN` / `PENDING_SUBSTITUTE` / `NOT_SENT_SHUTDOWN` / `NOT_SENT_STOPPED`） | — | 等待受理的；已受理、没有结果的；已调用发送、结果未知的；确认未发出或被拒绝受理、待代投的；被关闭拦截的；被停止受理拦截的 |
| `LATE_RESULT` | `op_id`、`order_id`、`device_id`、`after`（`STOP` / `SHUTDOWN` / `STOP_AND_SHUTDOWN`）、`action`、`status` | `has_result`、`code`、`detail`（规则同 `RAW_RESULT`） | 停止受理或关闭请求之后才收到的结果，一个结果一条 |
| `CANCEL` | `op_id`（导航操作号）、`order_id`、`amr_id`、`intent`（布尔）、`attempt`（`NONE` / `CALLED_NO_REPLY` / `REPLIED` / `CALL_FAILED` / `NOT_SENT_STOPPED` / `NOT_SENT_SHUTDOWN`） | `return_code`（`REPLIED` 时为原值，-128–127） | 取消意图、取消尝试（包括未发出的）和回包 |
| `EVENT_NOT_HANDED` | `name`（内核事件名，03 第 4.2 节） | 事实内容的其余字段 | 已出队、还没交给内核的事件 |
| `QUEUED_FACT` | `name`（外壳事实的种类名） | 事实内容的其余字段 | 队列中还没处理的事实 |
| `ORDER` | `order_id`、`state`、`cargo_id`、`cargo_location`、`source_station`、`dest_station`、`amr_id`（取法同快照）、`waiting_retry`（布尔） | `active_op_id` | 每张非终态订单 |
| `QUARANTINE` | `amr_id`、`quarantine_op_id`、`send_state`（取值同 05 `GetAmr.quarantine_op_send_state` 的 1–5） | — | 隔离中的车辆、隔离操作号和它的受理状态 |
| `DEVICE_AFTER_STOP` | `device_id`、`online`、`ready`、`kernel_online`、`kernel_ready` | — | 停止受理之后外壳看到的设备变化 |
| `BLOCKED_RECORD` | `order_id`、`from_state`、`to_state`、`trigger`、`trigger_op_id`、`reason`（逐字段复制，取值规则同 05 `OrderEvent`，没有的为空串） | — | 被正常关闭拦截、且没有进入停止受理的那一次处理中的内核记录，按原顺序（03 第 6 节第 5 步，05 第 1.3 节） |
| `BLOCKED_ALARM` | `order_id`、`reason`（同上） | — | 同一次处理中的 `RaiseAlarm`，按原顺序 |

- 被关闭拦截的那一次处理，内核原来的服务应答（包括订单号）写进运行日志（04 第 4.7 节应答表第 2 行），不进核对日志。
- `VERIFY_BEGIN`、全部 `VERIFY_ITEM`、`VERIFY_END` 连续写出，之后紧接结束记录；没有条目时也写开头和结尾。

错误文件（7.1 节）中的记录只有一种 `LOG_FAILURE`：带 `mono_ns`、`run_id`、`kind`（不带 `seq`、`replaced`，它不属于核对日志），字段 `call`（`write` / `fsync` / `close` / `commit`）、`errno`（整数）、`error`（系统给出的说明）、`failed_seq`（正在写的记录序号，可为 null）、`verify_list`（`wcs_server` 为 `WRITTEN` 或 `NOT_WRITTEN`，其他进程可为 null）。每个进程至多写一条，写出后刷新一次。

## 8. 配置文件（M2–M3）
M2–M3 的设备资料放在 `config/` 下的两个文件中：`devices.yaml` 列出工作站和车辆，由编排节点、`sim_world` 和启动文件读取；`sim_world.yaml` 是仿真世界中货物的初值，只由 `sim_world` 读取。各读取方分别实现，不共享代码（03 第 3 节），按本节校验，对同一份文件得出相同的结论。`wcsctl` 不读配置文件，站点是否存在由编排节点按 04 的 A1 判断。启动参数文件 `config/wcs_params.yaml` 的格式见 03 第 7 节“启动参数”。

### 8.1 内容

```yaml
# config/devices.yaml
stations:
  - id: STATION_A
    role: LOAD                         # LOAD / UNLOAD / BOTH
    pose: {x: 1.0, y: 2.0, yaw: 0.0}   # map 坐标系，单位米、弧度
  - id: STATION_B
    role: UNLOAD
    pose: {x: 5.0, y: 2.0, yaw: 3.14}
amrs:
  - id: robot1
```

```yaml
# config/sim_world.yaml
cargo:
  - {id: CARGO-01, location: STATION_A}
```

| 字段 | 含义 | 使用方 |
| --- | --- | --- |
| `stations[].id` | 工作站编号。`station_sim` 的进程名、05 第 1.1 节的服务名和核对日志的文件名由它拼成 | 全部读取方 |
| `stations[].role` | `LOAD` 能装货，可作取货站；`UNLOAD` 能卸货，可作放货站；`BOTH` 两者都能。对应内核的 `StationRole`，供 04 的 A1 使用 | 编排节点 |
| `stations[].pose` | 车辆去这个工作站时的导航目标，`map` 坐标系，`x`、`y` 单位米，`yaw` 单位弧度。`Nav2Driver` 据此填写 NavigateToPose 的目标位姿。M2 的 `mock_nav_server` 不检查位姿，取值在 M3 首次接入 Nav2 时核实 | 编排节点 |
| `amrs[].id` | 车辆编号，同时是车辆的命名空间：导航动作名为 `/<id>/navigate_to_pose`（05 第 1.1 节） | 全部读取方 |
| `cargo[].id`、`cargo[].location` | 每件货物的编号和初始位置（工作站编号），`sim_world` 据此写出世界初值（第 7.4 节 `WORLD_INIT`） | `sim_world` |

- `sim_world` 的已知位置（`WORLD_INIT.locations`）是全部工作站编号和全部车辆编号。
- 编排节点按 `devices.yaml` 向内核登记车辆和工作站（`add_vehicle`、`add_station`），并写进 `DEVICES` 记录（第 7.4 节）。校验通过后登记不应返回错误；返回错误时按程序自身的错误处理：报告编号和原因，启动失败。
- 启动文件按 `devices.yaml` 为每个工作站拉起一个 `station_sim`，在每辆车的命名空间下拉起一个 `mock_nav_server`（M3 起为 Nav2）。

### 8.2 读取与校验

全部读取方按同一规则校验整份文件，包括自己不用的字段。任何一条不满足就启动失败：报告文件路径、出错的位置（能得到时）和原因，以非零状态退出，不用默认值代替，也不跳过出错的项。

1. 文件只能有一个 YAML 文档，顶层是映射。`devices.yaml` 的顶层键恰好是 `stations`、`amrs`，`sim_world.yaml` 的恰好是 `cargo`；每一项都是映射，键恰好是第 8.1 节表中列出的那些，`pose` 的键恰好是 `x`、`y`、`yaw`。缺少的键、多出的键（包括合并键 `<<`，不展开）和同一映射中重复的键都拒绝。
2. 标量一律先取原文字符串，再按下面各条转换，不依赖 YAML 库的类型推断：PyYAML 按默认方式会把 `NO`、`on` 读成布尔值，yaml-cpp 则读成字符串。字符串可以带引号，也可以不带。显式标签只接受与节点种类相符的默认标签（`!!str`、`!!seq`、`!!map`，与不带标签相同），其他标签（如 `!!int`、`!foo`）拒绝。Python 读取方用 `yaml.compose(…, Loader=yaml.BaseLoader)` 取得节点树后自己转换，并自己检查重复的键（PyYAML 默认让后写的值覆盖先写的，不报错）。
3. `stations`、`amrs` 是非空列表；`cargo` 是列表，可以为空。
4. 工作站编号和车辆编号按第 7.1 节的规则：非空，只由 ASCII 字母、数字和下划线组成，不以数字开头。全部工作站和车辆的编号互不相同，工作站与车辆之间也不能同号（它们在 `sim_world` 中同属一份位置名单）。
5. `role` 只能是 `LOAD`、`UNLOAD`、`BOTH`，区分大小写。
6. `pose` 的三项都是十进制数：可带负号，整数部分至少一位数字，可带小数点和至少一位小数（`-?[0-9]+(\.[0-9]+)?`），不接受指数、`inf`、`nan`；换算成双精度浮点数后必须是有限值。
7. 货物编号非空，互不相同；`location` 必须是 `devices.yaml` 中的工作站编号，不能是车辆编号（M2–M3 每次从初值启动，车上没有货）。同一个工作站可以放多件货物。
8. 先读取并校验配置，再建立核对日志的主文件（第 7.1 节），所以配置有错时不留下核对日志。编排节点在加锁之后、构造 ROS 节点对象之前读取（03 第 7 节）；`sim_world` 在创建任何服务之前读取；启动文件在拉起任何节点之前读取。

文件路径用命令行参数传入，规则同 03 第 7 节的 `--wcs-params`：缺失、重复、缺值、空值时启动失败，相对路径按进程的当前目录解析。编排节点和 `sim_world` 用 `--wcs-devices <路径>`，`sim_world` 另用 `--wcs-sim-world <路径>`；启动文件传绝对路径，并提供启动参数改用其他路径的文件（测试用）。`station_sim` 不读配置文件，用 `--wcs-station-id <编号>` 取得自己的编号，按第 7.1 节检查。

已知局限：启动期间改动配置文件，各读取方可能读到不同的版本，所以启动期间不得改动。离线核对以编排节点日志中的 `DEVICES` 记录为准（04 第 8 节）：名单上缺日志的工作站按不完整处理，名单以外的日志单独列出。

### 8.3 共用校验用例

各读取方的 L1 用同一组输入，逐条断言接受或拒绝（[07 验证](07_testing.md)第 1 节）。除第一行外，每行只在第 8.1 节的合法样例上改动一处。

| 输入 | 结论 |
| --- | --- |
| 第 8.1 节的两个样例 | 接受 |
| `cargo: []` | 接受 |
| 编号带引号（`id: "STATION_A"`）；值带 `!!str` 标签 | 接受 |
| 工作站编号为 `NO` 或 `on` | 接受，按字符串 |
| `pose` 取整数（`x: 1`）或负数（`yaw: -1.57`） | 接受 |
| 文件为空；有两个 YAML 文档；顶层是列表 | 拒绝 |
| 缺少 `amrs`；多出顶层键；某一项多出键；`pose` 缺少 `yaw`；某一项用合并键 `<<` | 拒绝 |
| 顶层或某一项中重复的键 | 拒绝 |
| 值带 `!!int` 或 `!foo` 标签 | 拒绝 |
| `stations: []`；`amrs: []` | 拒绝 |
| 编号为空、含 `-`、以数字开头、含非 ASCII 字符 | 拒绝 |
| 工作站之间同号；车辆之间同号；工作站与车辆同号 | 拒绝 |
| `role` 为 `load`、空串或 `LOAD_UNLOAD` | 拒绝 |
| `pose` 的一项为 `1e3`、`.5`、`1.`、`inf`、`nan`、`abc`、空值，或位数多到换算后不是有限值 | 拒绝 |
| 货物编号为空；货物同号；`location` 不在工作站名单中；`location` 是车辆编号 | 拒绝 |
