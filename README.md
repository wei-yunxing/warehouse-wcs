# 仓储多 AMR 调度与异构设备协同系统（WCS）

基于 C++17 / ROS2 Humble 的仓库控制系统（WCS）原型：统一调度多台 AMR 和不同协议的工作站。目标是在明确的故障模型（[docs/02_requirements.md](docs/02_requirements.md) 第 3 节）和设备契约（第 5 节）下，验证系统在进程崩溃、消息丢失、设备故障时**不重复装卸、不丢货、状态可核验**。运行在 Gazebo 仿真环境中。

## 当前状态

| 已实现 | 开发中 | 计划 |
| --- | --- | --- |
| M1 核心引擎的代码与测试：`wcs_core` 内核库（纯 C++，不依赖 ROS）中的订单状态机、车辆状态、资源管理与调度，测试中每次处理后自动执行的不变量检查器，以及场景回放测试。[04 规格](docs/04_spec.md)第 9 节 M1 列的每个编号都有通过的测试（[07](docs/07_testing.md) 第 5 节 C1） | M1 收尾：持续集成、Sanitizer 构建、M1 范围内待决规格事项的定案、阶段验收 | M2 ROS2 外壳与虚拟设备；M3 Gazebo + Nav2；M4 持久化与崩溃恢复；M5 VDA 5050 与 Modbus TCP；M6 多车调度与交通管制；M7 验证与交付 |

详细进度见 [docs/status.md](docs/status.md)。本 README 中标注“计划”的内容尚未实现。

---

## 这个项目解决什么问题

让一台机器人从 A 点走到 B 点不难。难的是：一个跨设备的运输订单（AMR 去取货站 → 装货 → 去放货站 → 卸货），在下面这些情况下仍然能被正确、可追踪地处理：

- 编排进程在任意时刻崩溃后重启
- 设备做完了动作，但结果消息丢了
- 设备卡死、掉线、重启
- 多台车争用同一个工作站、同一段路

本项目的设计重点就是这些情况。完整的故障模型见 [docs/02_requirements.md](docs/02_requirements.md)。

## 系统组成

```
 wcsctl / 上游系统（模拟 WMS）
            │  ROS2 服务：提交、取消、查询、人工核验、解除车辆隔离
            ▼
 ┌──────────────── wcs_server（编排进程，ROS2 节点）────────────────┐
 │  wcs_core（纯 C++ 内核，不依赖 ROS）     SQLite（先落库后发令）  │
 │    订单状态机 · 资源与调度 · 操作结果判定 · 交通与死锁           │
 │  ───────────────────── 事件队列（单一写入者）──────────────────── │
 │  Nav2Driver    Vda5050Driver    RosStationDriver    ModbusDriver │
 └───────┬──────────────┬────────────────┬───────────────────┬──────┘
   NavigateToPose      MQTT          ROS2 Action          Modbus TCP
         ▼              ▼                ▼                   ▼
   车端 AMR × N（Nav2 + Gazebo，     取货站仿真           放货站 PLC 仿真
   或轻量运动学后端）                      └──── sim_world（货物真值）────┘
```

详细架构见 [docs/03_architecture.md](docs/03_architecture.md)。

## 核心设计

| 设计 | 作用 | 阶段 | 记录 |
| --- | --- | --- | --- |
| 函数式内核、命令式外壳 | 业务逻辑不依赖 ROS，可用事件序列做确定性测试 | M1 | [ADR-01](docs/adr.md#adr-01) |
| 单一写入者 | 所有状态修改在一个线程完成，业务代码无锁 | M1 | [ADR-02](docs/adr.md#adr-02) |
| 先落库后发令 | 崩溃后数据库里一定有“可能已发出”的操作，可以去核验 | M4 | [ADR-03](docs/adr.md#adr-03) |
| 操作按是否幂等分类 | 导航可以重发；装卸必须先查询，查不清就交给人工 | M1（判定表 M4） | [ADR-04](docs/adr.md#adr-04) |
| 工作站资源全有或全无 | 工作站层面不可能死锁 | M1 | [ADR-05](docs/adr.md#adr-05) |
| 交通预约 + 死锁检测与解除 | 多车共享路网时不冲突、卡死能解开 | M6 | [ADR-06](docs/adr.md#adr-06) |
| 三种协议接入三类设备 | VDA 5050 / MQTT、ROS2 Action、Modbus TCP | M2（ROS2 Action）/ M5（VDA 5050、Modbus） | [ADR-07](docs/adr.md#adr-07) |

## 技术栈

C++17 · ROS2 Humble · Nav2 · Gazebo Classic 11 · TurtleBot3 · SQLite3 · MQTT（Mosquitto、Eclipse Paho）· VDA 5050 2.0 · Modbus TCP（libmodbus、pymodbus）· GoogleTest · Python 3 · GitHub Actions

## 文档

| 文档 | 内容 |
| --- | --- |
| [docs/01_overview.md](docs/01_overview.md) | 项目概述：背景、目标、范围 |
| [docs/02_requirements.md](docs/02_requirements.md) | 需求与故障模型 |
| [docs/03_architecture.md](docs/03_architecture.md) | 架构、模块职责、依赖规则、线程模型 |
| [docs/04_spec.md](docs/04_spec.md) | 正确性规格：状态转移表（T01–T29）、车辆状态、事件有效性与受理规则、操作结果判定表、不变量（I1–I9） |
| [docs/05_interfaces.md](docs/05_interfaces.md) | ROS2 接口、VDA 5050 子集、Modbus 寄存器表 |
| [docs/06_data_model.md](docs/06_data_model.md) | 数据库表结构 |
| [docs/07_testing.md](docs/07_testing.md) | 验证体系与测试结果 |
| [docs/08_build_and_run.md](docs/08_build_and_run.md) | 环境、构建、运行 |
| [docs/09_coding_standards.md](docs/09_coding_standards.md) | 代码规范与提交规范 |
| [docs/10_glossary.md](docs/10_glossary.md) | 术语表 |
| [docs/adr.md](docs/adr.md) | 架构决策记录 ADR-01 ~ ADR-11 |
| [docs/status.md](docs/status.md) | 当前进度 |

## 快速开始

目前可以构建和测试 `wcs_core` 内核库。环境与依赖见 [docs/08_build_and_run.md](docs/08_build_and_run.md) 第 1、2 节。

```bash
source /opt/ros/humble/setup.bash
cd ~/robot-workspace    # 换成你的工作区根目录
colcon build --packages-select wcs_core
colcon test --packages-select wcs_core
colcon test-result --verbose
```

命令说明，以及规格编号比对（C1）和覆盖率（C2）的步骤，见 [08](docs/08_build_and_run.md) 第 3、4、7 节。ROS2 节点从 M2 起提供，Gazebo 仿真从 M3 起提供，启动命令见 08 第 5 节。

## 已知局限

- 仅在仿真环境中验证，没有实体硬件与真实 PLC。
- Nav2 不保证严格沿拓扑路网行驶；交通管制的正确性在轻量后端上验证，Gazebo 只证明在真实导航下也能工作。
- 只处理进程崩溃，不处理断电与磁盘故障。
- 只支持单个编排器实例，不支持高可用。
- 不检查货物此刻是否真的在取货站，这属于库存管理（WMS）的职责。
- 设备的答复被视为可信，不处理“设备说做完了其实没做”的情况。
