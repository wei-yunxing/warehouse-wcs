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
