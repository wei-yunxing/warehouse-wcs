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
- 每个进程有一个名字：`wcs_server`、`sim_world`、`station_sim.<station_id>`。工作站编号为 1–64 个字符，只由 ASCII 字母、数字和下划线组成，不以数字开头（同时满足 ROS 2 名称片段和文件名的要求，05 第 1.1 节的服务名由它拼成；长度上限使拼出的文件名远低于常见文件系统 255 字节的限制），否则 `station_sim` 启动失败。`station_sim` 用命令行参数 `--wcs-station-id` 取得自己的编号；设备配置文件中的编号按同一规则校验，并且互不相同（第 8.2 节）。
- 运行目录中，每个名字对应三个文件：`<名字>.jsonl` 是核对日志（主文件）；`<名字>.committed` 是提交标记；`<名字>.errors.jsonl` 是错误文件，第一次写入或刷新失败时才建立，至多一条 `LOG_FAILURE` 记录（7.4 节）。
- 主文件以只写、追加、不存在才创建、执行新程序时关闭的方式新建（`O_WRONLY | O_APPEND | O_CREAT | O_EXCL | O_CLOEXEC`），权限 `0600`；新建之后用 `lstat` 确认同名的提交标记和错误文件都不存在（结果不是“不存在”的，一律算存在）。提交标记以 `O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC`、权限 `0600` 建立，建立成功即为已提交，随后关闭。错误文件以追加方式打开，不存在才建立，权限 `0600`。C++ 用 POSIX 的 `open`、`lstat`、`write`、`fsync`、`close`，Python 用 `os.open`、`os.lstat`、`os.write`、`os.fsync`、`os.close`，都不经过带缓冲的文件对象。
- 失败的具体情形：写入失败——写出出错（被信号打断、一个字节也没写时重写同一段，不算失败），写不完一整行时接着写剩下的部分出错，或一次写入返回 0；刷新失败——`fsync` 出错，结束时关闭主文件出错，建立提交标记出错（包括标记已经存在）。建立提交标记成功之后关闭它出错，不算失败。新建主文件失败和启动时发现同名文件，按 04 第 8 节“运行目录”处理，不写错误文件。

### 7.2 编码
- 一行一条记录：一个 JSON 对象，UTF-8 编码，不带 BOM，以换行（0x0A）结尾，记录内部不出现换行。每条记录先在内存中构造好完整的一行再写出；一次写入只写出一部分时，只接着写剩下的字节，整行写完才算写出，不重写已经写出的部分。
- 标记之间不加空格；键按本节表格的顺序写出，读取方不依赖键的顺序。同一对象中的键不得重复，也不得有表中没有的键。
- 取值只有：字符串；十进制整数（可带负号，0 以外没有前导零，不写 `-0`）；`true`、`false`；`null`；字符串数组；对象数组（只用于表中注明的字段）。表中每个字段都必须写出；只有表中写明“为 `null`”或“可为 `null`”的字段，在写明的情形下写 `null`，其他情形必须有值；核实清单中列入 `unavailable` 的字段也写 `null`。整数字段的取值范围见各表。
- 字符串转义：`"` 写成 `\"`，`\` 写成 `\\`；退格、换页、换行、回车、制表符写成 `\b`、`\f`、`\n`、`\r`、`\t`；其他 0x00–0x1F 写成 `\u00` 加两位小写十六进制；其余字符（包括 0x7F 和非 ASCII 字符）按 UTF-8 原样写出。这与 Python `json.dumps(记录, ensure_ascii=False, separators=(',', ':'))` 的输出逐字节相同，`sim_world` 直接用它。
- 不合法字符：C++ 收到的字符串不是合法 UTF-8 时，每个不合法字节换成 U+FFFD：从左到右，能组成一个合法 UTF-8 字符的几个字节原样保留，否则只把当前这一个字节换成一个 U+FFFD，再从下一个字节继续（`E4 B8 41` 换成两个 U+FFFD 和 `A`，`ED A0 80` 换成三个 U+FFFD）；Python 字符串中单独的代理码位同样换成 U+FFFD。发生过替换的字段，把字段名按表中顺序列进所在记录或嵌套对象的 `replaced`（字符串数组中任一项发生替换时，列这个数组的名字）；没有替换时为空数组。原文中本来就有的 U+FFFD 不算替换。
- ROS 传输的影响（M2–M3，已实测）：`sim_world` 收到的字符串由 rclpy 解码，不合法字节在交给程序之前已经换成 U+FFFD，换成几个也可能与上一条不同，`replaced` 记不到；C++ 一侧收到的仍是原字节。字符串中的 0x00 和它之后的内容在发送时就丢掉，接收方收不到。所以原本不同的两个操作号，只要含不合法字节，`sim_world` 收到的就可能是同一个字符串，从而当成同一个操作。操作号由内核生成，只含 ASCII 字符，正常运行不会遇到；用其他客户端发送不合法字符属于已知局限。工作站的记录仍会列出替换过的字段，离线核对时这次比对的结果为未知（04 第 8 节）。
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
| `TRANSFER_REPLAY` | `op_id`、`cargo_id`、`from_location`、`to_location`、`result`（`MOVED` / `NOT_MOVED`，与所引用的首次判定相同）、`first_seq`（所引用首次判定的 `seq`） | 同上 | 重放写所引用的首次判定的记录序号 |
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
| `RESULT` | `op_id`、`code`（`SUCCEEDED` / `REJECTED` / `FAILED` / `FAULT`）、`detail` | 发出动作结果之前；每个操作号至多一条，同号等待者得到同一结果时不另写 | 给出结果（包括“已拒绝，未执行”） |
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
| `CANCEL_REPLY` | `op_id`（被取消的导航操作号）、`return_code`（取消返回码原值，-128–127）、`detail`（返回的目标列表不含该目标时写明，其他情形为 null） | 驱动回调收到取消回包时，放进队列之前 | 取消回包 |
| `RAW_RESULT` | `op_id`；`action`（`NAVIGATE` / `STATION`）；`status`（动作外层状态原值，-128–127）；`has_result`（`STATION` 为是否有结果体，`NAVIGATE` 可为 null）；`code`（`STATION` 且有结果体时为结果码原值，0–255，否则可为 null）；`detail`（`STATION` 且有结果体时为结果体的说明，否则可为 null） | 驱动回调收到结果，放进队列之前 | 原始结果（03 第 7 节） |
| `SNAPSHOT` | `event`（本次处理的内核事件名，03 第 4.2 节）、`event_op_id`（事件带的操作号，原样写出：`NavFinished`、`StationFinished` 的 `op_id`，`ResolveRequested` 的 `active_op_id`，`ReleaseAmrRequested` 的 `quarantine_op_id`；其他事件为 null）、`orders`、`quarantined` | 04 第 8 节“I7 的比对方式”中的取样时点 | 订单快照（含刚经 T17 完成的订单） |
| `VERIFY_BEGIN` | `shutdown_mono_ns`（执行器第一次看到关闭请求的时间；执行器没有看到时可为 null）、`stopped`、`first_reason`（没有停止受理时可为 null） | 执行循环返回之后、销毁执行器和驱动对象之前，在主线程 | 核实清单 |
| `VERIFY_ITEM` | `category` 和下表的字段，最后是 `unavailable`（字符串数组） | 同上 | 核实清单各项 |
| `VERIFY_END` | `items`（`VERIFY_ITEM` 的条数） | 同上，之后写结束记录 | 核实清单 |

- 工作站的 `RAW_RESULT`、`LATE_RESULT`：`has_result` 按实际收到的结果体填写。只有外层 `status` 为 SUCCEEDED（4）且有结果体时，`code` 才按业务结果解释；外层为其他状态时，`code` 即使为 0 也可能只是默认值，不能据此认定装卸成功（04 第 4.5 节）。按 04 第 8 节确定核实范围时，仍只按该表的条件纳入，不按外层状态排除。
- `SEND_STAGE.stage`：`NOT_SENT_UNAVAILABLE`（检查到动作服务器不可用或检查报错，确认没有调用）、`CALLED`（调用正常返回）、`CALL_FAILED`（调用报错：对目标，不能证明没有发出；对取消，已经尝试过，包括客户端已不认得这个目标、在发出之前就拒绝的情形，不代替取消回包）、`CALL_EXCEPTION`（调用中抛出内部异常：按已调用、结果未知，之后按 04 第 4.6 节停止受理）、`CONTEXT_CLOSED`（调用报错，这时通信上下文已经失效，04 第 4.7 节；调用之前就发现失效的写 `NOT_SENT_STOPPED`）、`NOT_SENT_STOPPED`（停止受理拦截）、`NOT_SENT_SHUTDOWN`（关闭拦截）；`CANCEL_NAV` 另有 `INTENT_ONLY`（原目标还在等待受理，只登记取消意图）、`NO_TARGET`（原目标已有结果、被拒绝受理、从未发出，或此前已经尝试过取消，只记警告）。
- 每条 `SEND_BEGIN` 的下一条记录，必须是同一 `op_id`、同一 `command` 的 `SEND_STAGE`：发送调用中不运行回调，两条之间不会插进别的记录。只有 `SEND_BEGIN`、没有 `SEND_STAGE` 的（进程在调用中崩溃，或阶段记录写不进而停写，04 第 4.6 节第 6 项），核对时按“已调用、结果未知”还原，不推定送达。停写的日志本来就不完整，最后一条 `SEND_BEGIN` 之后可以没有 `SEND_STAGE`；也不能因为没有某条命令的 `SEND_BEGIN`，就断言这条命令没有调用。
- 整批在执行之前被停止受理拦截（04 第 4.6 节），整批预检没有完成或取不到某条命令的目标资料时（例如按操作号取不到本应存在的操作或订单），这条命令的 `SEND_BEGIN` 照常写出 `op_id`、`command`，取不到的目标字段（`cancel_source`、`order_id`、`amr_id`、`station_id`、`op_type`、`cargo_id`、`from_location`、`to_location`）写 `null`（取到的是空串也算取不到），不推测、不补跑失败的步骤；这时下一条 `SEND_STAGE` 必须是 `NOT_SENT_STOPPED`。其他情形按上表，目标字段必须齐全。
- 一批执行到一半被停止受理或关闭拦截时，剩下没有执行的每条设备命令同样写一对 `SEND_BEGIN`、`SEND_STAGE`，阶段为 `NOT_SENT_STOPPED` 或 `NOT_SENT_SHUTDOWN`；被拦截的迟到受理后的定向取消也写一对。核对日志已经停写时都不写。
- `SNAPSHOT.orders`：对象数组，全部活动订单加上本次处理中刚经 T17 完成的订单，按 `order_id` 排序；每项 `replaced`、`order_id`、`state`、`cargo_id`、`cargo_location`（`SOURCE` / `AMR` / `DEST` / `UNKNOWN`）、`source_station`、`dest_station`、`amr_id`（资源表中这张订单持有的车辆，没有为空串，取法同 05 `GetOrder`）、`active_op_id`、`active_op_type`、`active_op_status`（没有当前操作时这三项为 null）。这些就是 I7 逐单比对要用的：位置换成具体站点和车辆、豁免人工核验、处于 `ISSUED` 的装卸计为未核实。刚经 T17 完成的订单 `amr_id` 为空串，按放货站比对；当前操作号非空不等于在途，只有 `active_op_status` 为 `ISSUED` 且类型是装货或卸货时才计为未核实，等待重试的订单照常比对。
- `SNAPSHOT.quarantined`：对象数组，每项 `replaced`、`amr_id`、`quarantine_op_id`，按 `amr_id` 排序。
- `SNAPSHOT.event`、`event_op_id` 只供人读：快照中的操作号与某个结果相同，不能证明这个结果已经处理完，核实范围不据此删项（04 第 8 节）。
- 核实清单的类别（`VERIFY_ITEM.category`，与 04 第 4.7 节核实清单逐项对应）。读不到或已损坏的字段写 `null`，并把字段名列入 `unavailable`；不适用的字段写 `null`、不列入；不编造操作号。“事实内容”指这一组字段：`name`（事件或事实的种类名），以及可为 null 的 `op_id`、`order_id`、`device_id`、`cargo_id`、`online`、`ready`、`timer_id`、`generation`（0 及以上的整数）、`accepted`、`nav_result`、`status`（-128–127）、`has_result`、`code`（0–255）、`return_code`（-128–127）、`detail`，按事件或事实实际带有的内容填写，不带的为 null，服务请求的其余内容写进 `detail`。

| `category` | 必填字段 | 可为 null 的字段 | 对应 04 第 4.7 节核实清单 |
| --- | --- | --- | --- |
| `KERNEL_OP` | `op_id`、`order_id`、`op_type`、`status`、`device_id` | — | 内核中处于 `ISSUED`、`UNDETERMINED`、`ABANDONED` 的操作 |
| `SHELL_OP` | `op_id`、`order_id`、`device_id`、`command`、`send_state`（`WAITING_ACCEPTANCE` / `ACCEPTED_NO_RESULT` / `CALLED_UNKNOWN` / `PENDING_SUBSTITUTE` / `NOT_SENT_SHUTDOWN` / `NOT_SENT_STOPPED`） | — | 等待受理的；已受理、没有结果的；已调用发送、结果未知的；确认未发出或被拒绝受理、待代投的；被关闭拦截的；被停止受理拦截的 |
| `LATE_RESULT` | `op_id`、`order_id`、`device_id`、`after`（`STOP` / `SHUTDOWN` / `STOP_AND_SHUTDOWN`）、`action`、`status` | `has_result`、`code`、`detail`（规则同 `RAW_RESULT`） | 停止受理或关闭请求之后，外壳才处理到的结果，一个结果一条；还没有处理的在 `QUEUED_FACT` 中 |
| `CANCEL` | `op_id`（导航操作号）、`order_id`、`amr_id`、`intent`（布尔）、`attempt`（`NONE` / `CALLED_NO_REPLY` / `REPLIED` / `CALL_FAILED` / `NOT_SENT_STOPPED` / `NOT_SENT_SHUTDOWN`） | `return_code`（`REPLIED` 时为原值，-128–127） | 取消意图、取消尝试（包括未发出的）和回包 |
| `EVENT_NOT_HANDED` | `name`（内核事件名，03 第 4.2 节） | 事实内容的其余字段 | 已出队、还没交给内核的事件 |
| `QUEUED_FACT` | `name`（外壳事实的种类名） | 事实内容的其余字段 | 队列中还没处理的事实 |
| `ORDER` | `order_id`、`state`、`cargo_id`、`cargo_location`、`source_station`、`dest_station`、`amr_id`（取法同快照）、`waiting_retry`（布尔） | `active_op_id` | 每张非终态订单 |
| `QUARANTINE` | `amr_id`、`quarantine_op_id`、`send_state`（取值同 05 `GetAmr.quarantine_op_send_state` 的 1–5） | — | 隔离中的车辆、隔离操作号和它的受理状态 |
| `DEVICE_AFTER_STOP` | `device_id`、`kernel_online`、`kernel_ready` | `online`、`ready`（停止受理之后没有看到过这一项的变化时） | 停止受理之后外壳看到的设备变化 |
| `BLOCKED_RECORD` | `order_id`、`from_state`、`to_state`、`trigger`、`trigger_op_id`、`reason`（逐字段复制，取值规则同 05 `OrderEvent`，没有的为空串） | — | 被正常关闭拦截、且没有进入停止受理的那一次处理中的内核记录，按原顺序（03 第 6 节第 5 步，05 第 1.3 节） |
| `BLOCKED_ALARM` | `order_id`、`reason`（同上） | — | 同一次处理中的 `RaiseAlarm`，按原顺序 |

- 事实内容的填法：内核事件的 `name` 为事件类型名（03 第 4.2 节）；外壳事实的 `name` 为 `GoalAccepted`、`GoalRejected`、`CancelReplied`、`NavResultReceived`、`StationResultReceived`、`SubstituteFailure`、`PollRoundEnded`（一轮设备轮询结束的标记，没有其他内容），队列中的内核事件（`TimerFired`、`DeviceOnline`、`DeviceOffline`、`DeviceReadyChanged`）仍用事件类型名。`accepted`：`GoalAccepted` 为 true，`GoalRejected` 为 false。`online`：`DeviceOnline` 为 true，`DeviceOffline` 为 false。`nav_result` 取 `SUCCEEDED` / `FAILED` / `CANCELED`。`CancelReplied` 的 `detail` 规则同 `CANCEL_REPLY`，`StationResultReceived` 的 `code`、`detail` 规则同 `RAW_RESULT`。`ResolveRequested` 的 `active_op_id` 和 `ReleaseAmrRequested` 的 `quarantine_op_id` 写进 `op_id`，`ReleaseAmrRequested` 的 `amr_id` 写进 `device_id`。
- 清单条目的取舍：`SHELL_OP` 不列已经收到结果的目标；`PENDING_SUBSTITUTE` 只列代投的失败还没有交内核处理过的目标：内核处理过代投，或内核中的状态已是 `SUCCEEDED`、`FAILED`、`CANCELED` 的，不再列（处理过代投的操作，在内核中之后可能改为 `ABANDONED`，也可能仍为 `ISSUED`，不能只看状态）。`CANCEL` 列出全部要求过取消的导航；先后有过实际调用和被拦截的，`attempt` 取实际调用的情况。`LATE_RESULT` 按外壳处理到这个结果的时刻填 `after`：停止受理之前已在队列中、之后才处理的也列入，因为内核同样没有处理它；还在队列中没有处理的结果列为 `QUEUED_FACT`，不另列 `LATE_RESULT`。`ORDER.waiting_retry` 指内核中订单处于 `TO_SOURCE`、`LOADING`、`TO_DEST`、`UNLOADING` 且当前操作为 `FAILED`；当前操作为 `ISSUED` 时为 false，为其他状态或没有当前操作时算取不到；其他合法的订单状态为 false。这一项只说明内核中的状态，不证明退避定时器已经启动或仍在计时。`DEVICE_AFTER_STOP` 每台设备一条，写最后看到的状态，离线同时算作未就绪（V05）。
- 清单的次序：`VERIFY_ITEM` 按上表的类别次序写出。同一类别内，`KERNEL_OP`、`SHELL_OP`、`CANCEL` 按操作号，`ORDER` 按订单号，`QUARANTINE`、`DEVICE_AFTER_STOP` 按设备编号，编号都按字符串升序；其余按发生的先后，同一操作号的多个结果在 `LATE_RESULT`、`QUEUED_FACT` 中逐个列出。每条的字段先写必填的，再写可为 null 的，都按表中的次序。
- 被关闭拦截的那一次处理，内核原来的服务应答（包括订单号）写进运行日志（04 第 4.7 节应答表第 2 行），不进核对日志。
- `VERIFY_BEGIN`、全部 `VERIFY_ITEM`、`VERIFY_END` 连续写出，之后紧接结束记录；没有条目时也写开头和结尾。

错误文件（7.1 节）中的记录只有一种 `LOG_FAILURE`：带 `mono_ns`、`run_id`、`kind`（不带 `seq`、`replaced`，它不属于核对日志），字段 `call`（`write` / `fsync` / `close` / `commit`）、`errno`（整数；`write` 返回 0 时没有错误号，写 0）、`error`（系统给出的说明；`write` 返回 0 时写“write 返回 0”）、`failed_seq`（正在写的记录序号，可为 null）、`verify_list`（`wcs_server` 为 `WRITTEN` 或 `NOT_WRITTEN`，其他进程可为 null）。每个进程至多写一条，写出后刷新一次。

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

每个读取方按同一规则校验自己读取的整份文件，包括自己不用的字段：编排节点和启动文件校验 `devices.yaml`，`sim_world` 校验两个文件。任何一条不满足，这个读取方就启动失败：报告文件路径、出错的位置（能得到时）和原因，以非零状态退出，不用默认值代替，也不跳过出错的项。

1. 结构：文件只能有一个 YAML 文档，顶层是映射。`devices.yaml` 的顶层键恰好是 `stations`、`amrs`，`sim_world.yaml` 的恰好是 `cargo`；这三个键的值是列表，列表的每一项是映射，键恰好是第 8.1 节表中列出的那些；`pose` 是映射，键恰好是 `x`、`y`、`yaw`。除此以外的每个键和值都是标量。缺少的键、多出的键（包括合并键 `<<`，不展开）和同一映射中重复的键都拒绝；比较键时用解码后的值，`x` 与 `"x"` 是同一个键。
2. 写法：
   - 不接受锚点（`&`）和别名（`*`）。在解析事件这一层检查，不靠组合之后的节点树推断，因为组合之后别名已与原节点合并。
   - 标量取 YAML 解码后的值（去掉引号、处理转义），再按下面各条整串匹配和转换，不去掉空白，不改大小写，不依赖 YAML 库的类型推断：PyYAML 按默认方式会把 `NO`、`on` 读成布尔值，yaml-cpp 的标量接口则保留原文。字符串可以带引号，也可以不带。
   - 不带引号、不带任何标签（单独的 `!` 也算带标签）的 `null`、`Null`、`NULL`、`~` 和空值一律拒绝：yaml-cpp 在解析时就把它们当作空值，丢掉了原拼写。要用这样的字符串时加引号（`"NULL"`）或加 `!!str`。
   - 显式标签只接受与节点种类相符的默认标签（标量 `!!str`、列表 `!!seq`、映射 `!!map`）和单独的 `!`，都与不带标签相同；其他标签（如 `!!int`、`!foo`、映射上的 `!!str`）拒绝。键上的标签同样检查。
   - 实现方式：Python 读取方先用 `yaml.parse` 逐个检查事件（锚点、别名、不带引号的空值写法、标签），再用 `yaml.compose(…, Loader=yaml.BaseLoader)` 取得节点树自己转换，并自己检查重复的键（PyYAML 默认让后写的值覆盖先写的，不报错）。C++ 读取方用 yaml-cpp 的 `YAML::Parser` 和事件处理器（`YAML::EventHandler`）做同样的检查，出现第二个文档就拒绝（`YAML::Load` 只取第一个文档，不报错），取值只用标量接口，不用 `as<bool>` 这类类型转换。
3. 列表：`stations`、`amrs` 不能为空；`cargo` 可以为空。
4. 工作站编号和车辆编号按第 7.1 节的规则：1–64 个字符，只由 ASCII 字母、数字和下划线组成，不以数字开头。全部工作站和车辆的编号互不相同，工作站与车辆之间也不能同号（它们在 `sim_world` 中同属一份位置名单）。
5. `role` 只能是 `LOAD`、`UNLOAD`、`BOTH`，区分大小写。
6. `pose` 的三项都整串匹配十进制数 `-?[0-9]+(\.[0-9]+)?`：可带负号，不带正号，整数部分至少一位数字，可带小数点和至少一位小数，不接受指数、`inf`、`nan`。换算成双精度浮点数，结果为无穷大时拒绝；下溢为 0 或极小的数时照常接受（C++ 的 `strtod` 这时也会报范围错误，不得据此拒绝）。
7. 货物编号解码后非空（只含空白也算非空，不另加字符限制），互不相同；`location` 必须是 `devices.yaml` 中的工作站编号，不能是车辆编号（M2–M3 每次从初值启动，车上没有货）。同一个工作站可以放多件货物。
8. 读取方先读取并校验配置，再建立自己的核对日志主文件（第 7.1 节）和对外端点，所以校验失败的读取方不留下自己的主文件。编排节点在加锁之后、构造 ROS 节点对象之前读取（03 第 7 节）；`sim_world` 在创建任何服务之前读取；启动文件在拉起任何节点之前读取，自己校验失败时不拉起任何节点。启动文件校验通过、之后某个进程校验失败时（例如只有 `sim_world.yaml` 有错），其他进程可能已经写了日志；这时运行单元没有全部启动，不开放受理，按 04 第 4.7 节处理。

各进程的命令行参数如下。除 ROS 参数外，参数缺失、重复、缺值、空值，或出现表中没有的参数时启动失败；配置文件的相对路径按进程的当前目录解析，启动文件一律传绝对路径。

| 进程 | 参数 |
| --- | --- |
| `wcs_server` | `--wcs-params <路径>`、`--wcs-devices <路径>`、`--wcs-log-dir <路径>`（03 第 7 节） |
| `sim_world` | `--wcs-devices <路径>`、`--wcs-sim-world <路径>`、`--wcs-log-dir <路径>` |
| `station_sim` | `--wcs-station-id <编号>`（按第 7.1 节检查）、`--wcs-log-dir <路径>`；不读配置文件 |
| `mock_nav_server` | 不带这些参数，命名空间由启动文件设置；ROS 参数 `travel_time_ms` 是行驶时长（整数毫秒，1–3600000，默认 2000，启动后不能修改），不合法时启动失败 |

`station_sim` 的 ROS 参数如下，都是整数毫秒，范围 1–3600000，启动后不能修改，不合法时启动失败。`station_sim` 每 50 ms 检查一次，所以实际时刻最多晚一个检查周期。

| 参数 | 默认值 | 含义 |
| --- | --- | --- |
| `operation_time_ms` | 1000 | 动作时长：从开始执行到第一次调用 TransferCargo |
| `transfer_retry_interval_ms` | 1000 | 重发间隔：距上一次调用多久之后可以重发 |
| `transfer_time_limit_ms` | 5000 | 查明时限：从第一次调用起最多查多久，到时仍查不明就答复 `FAULT`（04 第 4.7 节） |

启动文件把同一个 `devices.yaml` 的绝对路径传给 `wcs_server` 和 `sim_world`，`sim_world.yaml` 只传给 `sim_world`；它提供启动参数，可以改用其他路径的两个文件（测试用）。

已知局限：

- 启动期间改动配置文件，各读取方可能读到不同的版本，所以启动期间不得改动。
- 第 8.3 节没有列出的少数写法，各读取方的 YAML 库结论可能不同：例如行尾注释前用制表符、注释中有不合法的 UTF-8 字节或控制字符时，yaml-cpp 接受，PyYAML 报解析错误。结论不同时至少有一个读取方启动失败，按本节第 8 条处理。
- 离线核对以编排节点日志中的 `DEVICES` 记录为准（04 第 8 节）：名单上缺日志的工作站按不完整处理，名单以外的日志单独列出。离线核对不比对 `WORLD_INIT.locations` 与 `DEVICES`，也不比对角色和位姿，所以发现不了只涉及闲置设备的名单差异，例如两份名单中有一个闲置车号不同。

### 8.3 共用校验用例

各读取方的 L1 跑完适用于自己的全部用例（[07 验证](07_testing.md)第 1 节）。约定：

- 基线是第 8.1 节的两个样例。每个输入只在基线上做“改为”一列写的那一处改动；一格中用顿号分开的多个取值，每个各是一个独立的输入。下标从 0 起，`stations[1]` 是 `STATION_B`。
- 适用方：“三方”指编排节点、`sim_world`、启动文件各自校验改动后的 `devices.yaml`；“世界”指 `sim_world` 在合法的 `devices.yaml` 之上校验改动后的 `sim_world.yaml`，或按 X11 校验两个文件之间的引用。
- 结论为接受的，还要断言取得的值。

| 编号 | 文件 | 位置 | 改为 | 适用方 | 结论 |
| --- | --- | --- | --- | --- | --- |
| J1 | — | — | 不改 | 三方、世界 | 接受：工作站 `STATION_A`（只能装货，位姿 1.0、2.0、0.0）和 `STATION_B`（只能卸货，位姿 5.0、2.0、3.14），车辆 `robot1`，货物 `CARGO-01` 在 `STATION_A` |
| J2 | `sim_world.yaml` | `cargo` | `[]` | 世界 | 接受，没有货物 |
| J3 | `sim_world.yaml` | `cargo` 末尾追加一项 | `{id: CARGO-02, location: STATION_A}`、`{id: CARGO-02, location: STATION_B}` | 世界 | 接受，两件货物 |
| J4 | `sim_world.yaml` | `cargo[0].id` | `" "`（一个空格） | 世界 | 接受，货物编号是一个空格 |
| J5 | `devices.yaml` | `stations[1].role` | `BOTH` | 三方 | 接受，`STATION_B` 能装也能卸 |
| J6 | `devices.yaml` | `stations[1].id` | `"STATION_B"`、`! STATION_B`、`NO`、`on`、`"NULL"`、`!!str NULL`、`station_a`、`_B1`、64 个 `B` | 三方 | 接受，编号依次为 `STATION_B`、`STATION_B`、`NO`、`on`、`NULL`、`NULL`、`station_a`、`_B1`、64 个 `B` |
| J7 | `devices.yaml` | `stations[0].pose.x` | `1`、`01.5`、`-0.0`、`"1.0"`、`!!str 1.0`、`0.` 后接 400 个 `0` 再接 `1` | 三方 | 接受，`x` 依次为 1、1.5、0、1、1、0 |
| J8 | `devices.yaml` | `stations` 的值 | 加 `!!seq` 标签 | 三方 | 接受，与 J1 相同 |
| J9 | `devices.yaml` | `stations[0]` | 键的顺序改为 `pose`、`role`、`id` | 三方 | 接受，与 J1 相同 |
| J10 | `devices.yaml` | `stations[1].id` | `STATION_C` | 三方、世界 | 接受，`STATION_B` 换成 `STATION_C`，货物仍在 `STATION_A` |
| X1 | `devices.yaml` | 整个文件 | 空文件、`[]`、`STATION_A`、原内容之后追加 `---` 和 `{}` | 三方 | 拒绝 |
| X2 | `devices.yaml` | 顶层 | 删除 `stations`、删除 `amrs`、追加 `extra: 1`、再写一次 `amrs: [{id: robot1}]`、追加 `"amrs": [{id: robot1}]` | 三方 | 拒绝 |
| X3 | `devices.yaml` | `stations[0]` | 追加 `extra: 1`、删除 `role`、再写一次 `role: LOAD`、`role: LOAD` 换成 `<<: {role: LOAD}`、键 `role` 加 `!!int` 标签 | 三方 | 拒绝 |
| X4 | `devices.yaml` | `stations[0].pose` | 删除 `yaw`、追加 `z: 0.0`、`[1.0, 2.0, 0.0]`、`1.0`、加 `!!str` 标签 | 三方 | 拒绝 |
| X5 | `devices.yaml` | `stations`、`amrs` | `stations: []`、`amrs: []`、`stations: {}`、`amrs: robot1`、`stations[0]` 换成标量 `STATION_A` | 三方 | 拒绝 |
| X6 | `devices.yaml` | `stations[1].id` | `NULL`、`null`、`Null`、`~`、空值、`""`、`[STATION_B]`、`STATION-B`、`1STATION`、`STATIÓN_B`、`"STATION_B "`、65 个 `B`、`STATION_A`、`!foo STATION_B`、`&s STATION_B` | 三方 | 拒绝 |
| X7 | `devices.yaml` | `amrs` | 末尾追加 `{id: robot1}`、`amrs[0].id` 改为 `STATION_A`、`amrs[0].id` 改为 `robot-1` | 三方 | 拒绝 |
| X8 | `devices.yaml` | `stations[0].role` | `load`、`""`、`LOAD_UNLOAD` | 三方 | 拒绝 |
| X9 | `devices.yaml` | `stations[0].pose.x` | `1e3`、`.5`、`1.`、`+1.0`、`inf`、`nan`、`abc`、空值、`" 1.0"`、`"1.0\n"`、`!!int 1`、400 个 `9` | 三方 | 拒绝 |
| X10 | `devices.yaml` | `stations[0].pose`、`stations[1].pose` | 前者的值前加 `&p`，后者换成 `*p` | 三方 | 拒绝 |
| X11 | `devices.yaml` | `stations[0].id` | `STATION_C`（`devices.yaml` 本身合法，货物位置悬空） | 世界 | 拒绝；三方单独校验 `devices.yaml` 时接受 |
| Y1 | `sim_world.yaml` | 整个文件 | 空文件、`[]`、原内容之后追加 `---` 和 `{}` | 世界 | 拒绝 |
| Y2 | `sim_world.yaml` | 键 | 删除 `cargo`、顶层追加 `extra: 1`、`cargo[0]` 追加 `extra: 1`、`cargo: {}` | 世界 | 拒绝 |
| Y3 | `sim_world.yaml` | `cargo[0].id` | `""`、`NULL`、`[CARGO-01]` | 世界 | 拒绝 |
| Y4 | `sim_world.yaml` | `cargo` 末尾追加一项 | `{id: CARGO-01, location: STATION_B}`、`{id: "\x43ARGO-01", location: STATION_B}` | 世界 | 拒绝（货物同号，后者解码后同号） |
| Y5 | `sim_world.yaml` | `cargo[0].location` | `STATION_C`、`robot1`、`"STATION_A "` | 世界 | 拒绝 |
