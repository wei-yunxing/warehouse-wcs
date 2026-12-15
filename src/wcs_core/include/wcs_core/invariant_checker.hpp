// 不变量检查器（04 第 8 节）：核对一次 handle 前后的内核状态与处理结果。
//
// 只读：只复制和比较，不修改内核状态（ADR-02）。不依赖 gtest，也不依赖 ROS（NFR-03）：
// 每项检查返回违反列表，为空表示满足，如何处理由调用方决定。
// 测试中由检查入口在每次 handle 后调用，违反即测试失败（03 第 6 节的错误出口）；
// 运行时用法见 04 第 4.6 节。
//
// 目前的检查项：I1（含隔离操作号、进入和解除隔离的来源，V03、V04）、I2、I3、
// I4（含非成功推进的事件内容、成功推进的处理后状态、调度记录的顺序）、I9、
// 资源集合（04 第 2 节“持有的资源”，含 A2 和 QUEUED 订单的字段）、货物位置（04 第 2 节
// “货物位置”）、取值合法、变更集与内存是否相同、变更集是否完整，以及命令与状态是否一致。
// 同一个非法枚举值只由一个检查项报告：订单状态归 I3，其他枚举字段归“取值合法”（只查处理后）。
// 核对处理前某个操作的某个字段时，处理后同一操作不存在（由变更集“完整”报）或同一字段仍是
// 非法值，才跳过；处理后已经合法时，没有别的检查项会报，按前置条件不成立报告。

#ifndef WCS_CORE__INVARIANT_CHECKER_HPP_
#define WCS_CORE__INVARIANT_CHECKER_HPP_

#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/orchestrator.hpp"
#include "wcs_core/resource_manager.hpp"

namespace wcs
{
namespace core
{

/// 一次 handle 之前或之后的内核状态副本，是检查器的输入。
///
/// 复制而不直接读 Orchestrator，有两个原因：处理前的状态在 handle 之后就没有了，
/// 而“变更集是否完整”等核对必须拿处理前后对比；测试也能直接构造 ResourceManager 的接口
/// 做不出来的状态（例如车辆 ASSIGNED 却没有持有者），用来验证检查器本身。
/// 不叫 Snapshot：这个名字留给 M4 的 restore。
/// 工作站只复制登记了哪些编号：I2 要核对持有者表中的站是否已登记。
/// 工作站的在线、就绪标志不复制：它们不进变更集（Q25），检查器也不核对。
struct CoreStateCopy
{
  std::map<std::string, Order> orders;          // 订单号 -> 订单
  std::map<std::string, Operation> operations;  // 操作号 -> 操作
  std::map<std::string, Vehicle> vehicles;      // 车辆编号 -> 车辆
  // 资源编号 -> 持有它的订单号。没有持有者的资源不在表里（与 ResourceManager 的持有者表相同）
  std::map<std::string, std::string> amr_owners;
  std::map<std::string, std::string> station_owners;
  std::set<std::string> registered_stations;    // 已登记工作站的编号
  int next_order_seq = 1;                       // 下一个订单序号（06 meta 表）
};

/// 复制 Orchestrator 当前的状态：订单、操作、车辆、两张持有者表、已登记工作站的编号和
/// 下一个订单序号。只读，不改任何东西。
/// 两张持有者表原样复制（ResourceManager::amr_owners()、station_owners()），不按登记表过滤：
/// 表里有、登记表里没有的条目也要交给 I1、I2 核对；为此工作站登记表的键另复制一份。
CoreStateCopy copy_core_state(const Orchestrator & orchestrator);

/// 按持有者表汇总一个订单持有的资源，口径与 ResourceManager::held_by 相同：
/// 车辆取编号排在最后的那一台（正常最多一台），工作站按编号排序。
/// @return 订单号为空或什么都不持有时返回空结构
HeldResources held_resources_of(const CoreStateCopy & state, const std::string & order_id);

/// 检查项。I 编号对应 04 第 8 节；资源集合、货物位置分别对应 04 第 2 节“持有的资源”
/// “货物位置”两列，没有 I 编号；取值合法也没有 I 编号；
/// 变更集的两项对应 06 第 3 节“一次 handle 一个事务”：外壳只按变更集写库，
/// 变更集与内存不一致或有遗漏，重启后恢复出来的状态就和内存不同。
/// 命令一项对应 04 第 3.3 节“动作”一列：多出或写错的命令会让设备做事件记录里没有的事。
enum class InvariantCheck
{
  I1,                       // 持有者、状态、隔离操作号一致，进出隔离有来源（V03、V04）
  I2,                       // 工作站的持有者是存在的活动订单，且是它的取货站或放货站
  I3,                       // 订单状态只沿 M1 转移表中的边变化，事件记录能回放出处理后的状态
  I4,                       // 事件记录的触发源与输入事件相符，成功推进由当前操作的有效成功结果触发
  I9,                       // 每件货物最多属于一个活动订单
  HELD_RESOURCES_BY_STATE,  // 活动订单持有的自己的资源与订单状态相符（04 第 2 节）
  CARGO_LOCATION_BY_STATE,  // 订单的货物位置与订单状态相符（04 第 2 节）
  VALUES_VALID,             // 处理后状态中的枚举字段是合法取值（订单状态除外，由 I3 报）
  CHANGES_MATCH_MEMORY,     // 变更集中的每一项与处理后的内存相同
  CHANGES_COMPLETE,         // 处理前后有变化的内容都出现在变更集中
  COMMANDS_MATCH_STATE      // 每条设备和定时器命令都有本次处理中产生它的记录，内容与状态一致
};

/// 检查项的名字，写进失败信息。
/// @return 名字；枚举值不是合法取值时返回“未知检查项”
std::string_view invariant_check_name(InvariantCheck check);

/// 一条违反记录。字段的用途是让人能直接定位问题，不用再去猜。
struct InvariantViolation
{
  InvariantCheck check = InvariantCheck::CHANGES_MATCH_MEMORY;
  // 涉及的对象，例如“changes.orders[ORD-000001] 的字段 state”“订单 ORD-000001”
  std::string subject;
  // 第几条事件记录（从 1 起，即 changes.events 的下标加一）；与事件记录无关时为空
  std::optional<std::size_t> record_number;
  std::string expected;  // 期望的情况
  std::string actual;    // 实际的情况
};

/// 把违反记录写成一行文字：检查项、对象、第几条事件记录、期望与实际。
std::string describe_violation(const InvariantViolation & violation);

/// 两个对象的一处不同：字段名，以及两边的值（写成文字，字符串带引号，无值写 null）。
struct FieldDifference
{
  std::string field;
  std::string left;
  std::string right;
};

/// 逐字段比较两个订单，返回全部不同的字段（按结构体中的声明顺序）；完全相同时返回空。
/// 不给 Order 加比较运算符（09 第 2.3 节禁止运算符重载），所以单独写比较函数。
/// Order 增加字段时，这里必须同步增加，否则新字段的差异发现不了。
std::vector<FieldDifference> differing_order_fields(const Order & left, const Order & right);

/// 逐字段比较两个操作，规则同 differing_order_fields。
std::vector<FieldDifference> differing_operation_fields(
  const Operation & left, const Operation & right);

/// 逐字段比较两辆车，规则同 differing_order_fields。
std::vector<FieldDifference> differing_vehicle_fields(const Vehicle & left, const Vehicle & right);

/// 逐字段比较两份持有资源，规则同 differing_order_fields。
std::vector<FieldDifference> differing_held_resources_fields(
  const HeldResources & left, const HeldResources & right);

/// 事件的类型名，与事件记录 trigger 的写法相同（例如 "NavFinished"）。
/// 检查器自己写这张对照表，不取生产代码里的字符串。
std::string event_type_name(const Event & event);

/// 事件的类型名和关键字段，写进失败信息，例如 "NavFinished op_id=\"ORD-000001-01-NAV_SOURCE\""。
std::string describe_event(const Event & event);

/// I1：每台 AMR 同一时刻最多属于 1 个活动订单；隔离中的 AMR 不属于任何订单，也不会被分配。
/// 处理后的状态逐项核对（直接遍历持有者表，不按订单汇总，一个订单持有两台车也能发现）：
/// - 持有者表中的每台车：已登记、状态为 ASSIGNED；持有它的订单存在、是活动订单，
///   且订单的 amr_id 就是这台车；
/// - 每台 ASSIGNED 的车都在持有者表中（I1 与 ResourceManager 的一致性规则）；
/// - QUARANTINED 的车有隔离操作号，其他状态的车没有（resource_manager.hpp 的一致性规则）；
///   隔离操作号指向处理后存在的、这台车的导航操作（V04 靠它的终结结果解除隔离）。
/// 处理前后对比：
/// - 进入隔离（V03）：处理前不是 QUARANTINED、处理后是的车，本次输入必须是 TimerFired，
///   且处理前持有这台车的订单本次有一条状态改变的记录（记录是否合法由 I3、I4 判断）；
///   这两项成立、隔离操作号本身合法时，隔离操作号还必须等于处理前持有者订单的当前操作号
///   （持有者订单处理前不存在时跳过，由上一次处理之后的 I1 报）；
/// - 处理前后都隔离：隔离操作号不变；
/// - 解除隔离（V04）：处理前隔离、处理后不再隔离的车，本次输入必须是对这台车被接受的
///   ReleaseAmrRequested（应答存在且 accepted 为 true、amr_id 是这台车），且请求中的
///   quarantine_op_id 等于处理前这台车记录的隔离操作号、两者都非空（04 第 2.1 节 V04、
///   第 3.4 节；处理后车辆是 AVAILABLE，或已在同一次处理中被分配，都按处理前的记录核对），
///   或操作号等于这台车处理前隔离操作号的 NavFinished，且结果是合法的导航终结结果，
///   隔离操作处理前存在、是这台车的导航操作、不是 ABANDONED（E4）、所属订单处理前已是终态（E5）。
///   只看处理后的状态发现不了“被不合法地解除隔离、随即又被分配”：那时车辆是 ASSIGNED、
///   持有者是活动订单，状态完全自洽。
/// 终态订单保留的 amr_id 不算占用，不参与核对。
/// 处理后车辆状态、隔离操作的类型是非法值，或订单状态是非法值时，依赖它们的那几项跳过
/// （由“取值合法”、I3 报）；隔离操作处理前的非法值按文件头的规则处理。
std::vector<InvariantViolation> check_i1(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after);

/// I2：每个工作站同一时刻最多属于 1 个活动订单。持有者表的键唯一，“最多一个持有者”天然成立，
/// 所以核对的是持有者表中的每个站：已登记；持有它的订单存在、是活动订单，
/// 且这个站是订单的取货站或放货站。“未登记”与持有者订单的几项相互独立，报完照常往下核对。
std::vector<InvariantViolation> check_i2(const CoreStateCopy & after);

/// I3：订单状态只沿转移表中的边变化。按 changes.events 的顺序逐条回放，不只比较前后两个状态
/// （例如同一次处理中先受理 T01、再调度 T03，有两条边，而 changes.orders 只留最终内容）：
/// - 每个订单的回放起点是处理前的状态（新订单为空）；每条关联订单的记录，from_state 必须等于
///   回放到的状态，并且必须有 to_state；回放状态随后更新为 to_state；
/// - from_state 与 to_state 不同的记录，（原状态, 新状态, 触发源）必须在 M1 边表中（04 第 3.3 节
///   “阶段”为 M1 的行，检查器另写一份，不调用 decide_transition）；T27、T28 以及 T13、T19 的
///   M4 分支不在表中，出现即违反；
/// - from_state 与 to_state 相同的记录（自环、拒绝、过期、重复、重发等）只要求与回放一致；
/// - 回放终点必须等于处理后的状态；处理前后状态不同、新增的订单却没有记录，同样违反；
/// - 不关联订单的记录不得带订单状态；记录指向的订单在处理前后都不存在，违反。
/// 处理前存在、处理后消失的订单由变更集“完整”核对报告，这里不重复报。
/// 订单状态的合法性归 I3 报告：状态改变的记录带非法值时照常查边（不按它查表下标），查不到即报；
/// 自环记录带非法值、没有记录的订单前后都是同一个非法值时，单独报一条。
std::vector<InvariantViolation> check_i3(
  const CoreStateCopy & before, const HandleResult & result, const CoreStateCopy & after);

/// I4：成功推进（T05、T10、T14、T17）必须由当前操作的有效成功结果触发（满足 E1、E2）；
/// 其他转移只能由转移表“事件”列规定的触发源触发。逐条核对 changes.events，
/// 不调用 decide_transition，原则上不解析 reason 文字（T16、T30、T31 例外，只读开头的编号）：
/// - 状态改变、但（原状态, 新状态, 触发源）不在 M1 边表中的记录：只由 I3 报，这里跳过；
///   关联订单却没有 to_state 的记录同样由 I3 报，这里跳过；
/// - 状态不变的记录和不关联订单的记录：trigger 必须等于本次输入事件的类型名，不能是 SchedulePoll；
/// - 在边表中的记录：T03 的 trigger 是 SchedulePoll（表中已规定）；其余的 trigger 必须等于
///   本次输入事件的类型名；
/// - 第一条 SchedulePoll 记录之后不得再有其他记录：轮询在输入事件自身的处理之后统一执行
///   （04 第 6 节）；
/// - 成功推进：trigger_op_id 有值，等于输入事件（NavFinished 或 StationFinished）的操作号，
///   也等于处理前订单的当前操作号；该操作处理前为 ISSUED、没有终结结果、类型与边对应，
///   属于记录的订单；输入的结果为成功。这些都用处理前的状态判断：处理后旧操作已是 SUCCEEDED，
///   用处理后会误报。处理后再核对：该操作为 SUCCEEDED、终结结果为 SUCCEEDED、仍属于记录的订单；
///   T05、T10、T14 之后订单的当前操作是新建的（处理前不存在）、处理后存在、为 ISSUED、
///   类型依次为 LOAD、NAV_DEST、UNLOAD，属于记录的订单，没有终结结果；
///   T17 之后的当前操作号 04 没有规定，不核对；
/// - 其他记录的 trigger_op_id 必须为空；
/// - 非成功推进的边，trigger 等于输入事件的类型名时，再按 04 第 3.3 节“事件”列核对内容：
///   T01：处理后订单的请求号、取货站、放货站、货物号与输入相同；
///   T04、T08、T25：取消请求的订单号是记录的订单；T08 处理前当前操作是 ISSUED 的导航，T25 不是；
///   T07、T09、T12、T13、T16、T19、T30、T31：结果类别与边相符（T07、T16 为导航失败；
///   T09 为成功、失败、已取消之一；T30、T31 为已取消；T12 为被拒或失败；T13 为 FAULT；
///   T19 为被拒、失败或 FAULT；无法识别的装卸结果码按 FAULT 处理），
///   输入的操作号是处理前订单的当前操作号，该操作处理前存在、为 ISSUED、
///   没有终结结果，类型与边对应，属于记录的订单；
///   T16 与 T31 的状态、触发源和操作类型都相同，所以从输入结果推导应执行的编号（失败为 T16，
///   已取消为 T31），再核对记录的原因以这个编号开头、处理后操作的状态和终结结果与它相符
///   （T16 为 FAILED，T31 为 CANCELED）；T30 同样核对这三项（CANCELED）；
///   T24：定时器是该订单的取消超时定时器（03 第 4.3 节），代次等于处理前订单的代次（E3）；
///   T20–T22：核验请求的订单号是记录的订单，确认设备已停止，货物位置和 abort 与边相符；
///   请求中的 active_op_id 等于处理前订单的当前操作号，且该操作号非空（04 第 3.3 节、第 3.5 节；
///   不看应答是否 accepted，只要记录中出现这四条边之一就核对）；
///   T20 回到取货站时处理前订单持有取货站。
///   “条件”列中依赖计数和调度的部分（尝试是否用尽、先进先出、资源是否空闲）不核对。
/// - 处理前操作的非法值按文件头的规则处理：T08、T25 处理前当前操作的状态或类型是非法值、
///   处理后已经合法时，有没有进行中的导航无从证明，按本边不成立报。
/// 另有一项与逐条记录并列的核对（04 第 3.3 节、第 3.5 节）：处理后状态为 NEEDS_RECONCILIATION、
/// 且处理前存在的每个订单，当前操作号必须与处理前完全相同。这覆盖进入核验的边
/// （T13、T16、T19、T30、T31）和停留期间的任何处理（T26 自环、T23、被拦截的结果、
/// 设备状态事件、其他订单的处理等），不论本次有没有该订单的事件记录；
/// 处理前订单的状态是非法值时跳过（由 I3 报）。
/// @param after 处理后的状态（成功推进的结果、T01 的订单字段用）
std::vector<InvariantViolation> check_i4(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after);

/// I9：每件货物同一时刻最多属于 1 个活动订单。全部非终态订单（含 CANCELING、
/// NEEDS_RECONCILIATION）的 cargo_id 两两不同。
std::vector<InvariantViolation> check_i9(const CoreStateCopy & after);

/// 资源集合（04 第 2 节“持有的资源”）：活动订单的取货站不等于放货站（A2，否则两项持有会查到
/// 同一个站）；QUEUED 订单没有 amr_id 和当前操作号；每个活动订单对自己的车（amr_id）、
/// 取货站、放货站的持有情况与订单状态相符：
/// - QUEUED：都不持有；
/// - TO_SOURCE、LOADING、CANCELING：三项都持有；
/// - TO_DEST、UNLOADING：持有车和放货站，不持有取货站；
/// - NEEDS_RECONCILIATION：持有车和放货站，取货站可有可无（由 T13、T30 进入时还持有，
///   由 T16、T19、T31 进入时已在 T10 或 T21 释放；只看状态分不出是哪一种）。
/// 只核对订单自己的三项资源：持有别人的车或站由 I1、I2 发现，终态订单仍持有资源也由 I1、I2
/// 发现，这里不重复报。订单状态不是合法枚举值时无从判断，跳过。
std::vector<InvariantViolation> check_held_resources_by_state(const CoreStateCopy & after);

/// 货物位置（04 第 2 节“货物位置”）：处理后的每张订单（包括终态订单），货物位置与订单状态相符：
/// - QUEUED、TO_SOURCE、LOADING、CANCELING、FAILED、CANCELED：SOURCE；
/// - TO_DEST、UNLOADING：AMR；
/// - COMPLETED：DEST；
/// - NEEDS_RECONCILIATION：按处理后的当前操作区分，不看记录的原因，不能是 DEST：
///   当前操作是去取货站的导航、终结结果为已取消（由 T30 进入）时，只能是 SOURCE；
///   其他情况（由 T13、T16、T19、T31 进入）只能是 AMR 或 UNKNOWN；
///   找不到当前操作，或它的类型、终结结果是非法枚举值时，退回只按状态检查：SOURCE、AMR 或
///   UNKNOWN（非法值由“取值合法”报）。
///   这是 M1 的规则：M4 新增进入核验的路径（如重启恢复、硬超时）时需要复查。
/// 订单状态不是合法枚举值时跳过（由 I3 报），货物位置不是合法枚举值时跳过（由“取值合法”报）。
std::vector<InvariantViolation> check_cargo_location_by_state(const CoreStateCopy & after);

/// 取值合法：处理后状态中的枚举字段是合法取值（例如不是从整数强转而来的值）：订单的货物位置、
/// 车辆的状态、操作的类型、状态和终结结果（终结结果为空是合法的）。
/// 订单状态的合法性由 I3 报告。其他检查项读到非法值时跳过，同一个非法值只由一个检查项报告。
std::vector<InvariantViolation> check_values_valid(const CoreStateCopy & after);

/// 变更集与内存相同：changes.orders、operations、vehicles 的每一项，与处理后内存中同一键的对象
/// 逐字段相同；changes.holdings 的每一项与处理后该订单持有的资源相同；
/// changes.next_order_seq 有值时与内存相同。变更集中的键在内存中找不到也算违反。
/// @param after 处理后的状态
std::vector<InvariantViolation> check_changes_match_memory(
  const HandleResult & result, const CoreStateCopy & after);

/// 变更集完整：处理前后有变化（包括新增）的订单、操作、车辆、各订单持有的资源和
/// next_order_seq，都必须出现在变更集中；处理后消失的订单、操作、车辆无法写进变更集，也算违反。
/// 没有变化却出现在变更集中不算错误（例如设备状态事件写入的车辆）。
std::vector<InvariantViolation> check_changes_complete(
  const CoreStateCopy & before, const HandleResult & result, const CoreStateCopy & after);

/// 命令与状态一致：结果中的每条设备命令和定时器命令，都对应本次处理中同一订单的一条
/// 会产生这种命令的事件记录（04 第 3.3 节“动作”列和退避重发），一条记录不产生多余的命令；
/// 内容与处理前后的订单和操作一致。RaiseAlarm 不核对。
/// 应有的命令按记录推导，不解析原因文字：
/// - 状态改变的记录按边：T03、T20（回到取货站）下发 NAV_SOURCE，T05 下发 LOAD，
///   T10、T21 下发 NAV_DEST，T14 下发 UNLOAD，T08 下发 CancelNav 并启动取消超时定时器；
///   其余的边没有；
/// - 自环记录：进入等待重试（T06、T11、T15、T18：输入是处理前当前操作的设备结果，
///   该操作处理前为 ISSUED、处理后为 FAILED）启动退避定时器；退避有效到期（编号是这个订单的
///   退避定时器，代次等于处理前订单的代次，状态是四种等待重试状态之一，处理前当前操作不为
///   ISSUED）按状态重发同类型的新操作；重复或过期的到期（E3）和其他自环都没有。
/// 对应：设备命令先按“操作号等于记录的订单处理后的当前操作号”，再按操作表查到的所属订单；
/// StartTimer 先按编号，再按编号中的订单号。每条记录每种命令只对应一条，多出的报违反。
/// 内容：
/// - SendNav、SendStationOp：操作是订单处理后的当前操作，处理前不存在、处理后存在、为 ISSUED、
///   类型是记录应下发的类型、属于这个订单；车辆是订单的车，SendNav 的车也是操作的执行设备，
///   目标或站点是操作类型对应的取货站或放货站，SendStationOp 的站点也是操作的执行设备，
///   操作类型和货物与记录、订单一致；
/// - CancelNav：订单处理后为 CANCELING，操作是订单处理后的当前操作，处理后存在、为 ISSUED、
///   是导航、属于这个订单；处理前订单没有进行中的导航时由 I4 报，这里不核对内容；
/// - StartTimer：编号是记录应启动的定时器，代次等于订单处理后的代次；时长不核对；
/// - CancelTimer：M1 没有产生它的边，出现即违反。
/// 无从判断的订单，本次的命令全部不再核对（包括对应），同一个错误只由一个检查项报告：
/// 记录按 I3 的方式回放不通过的订单（由 I3 报），以及成功推进（T05、T10、T14）的后置条件
/// 不成立、或处理后当前操作含非法值的订单（由 I4、“取值合法”报）。属于这些订单的命令，
/// 以及所属订单查不到、但这些订单还有同种记录没有对应的命令，都按这一条跳过。
/// 处理后的非法枚举值由“取值合法”报，这里跳过；不核对缺少的命令。
std::vector<InvariantViolation> check_commands_match_state(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after);

/// 依次执行全部检查项，返回全部违反记录（按检查项的顺序）。
/// @param before 处理前的状态
/// @param event  本次处理的输入事件
/// @param result 本次处理的结果
/// @param after  处理后的状态
std::vector<InvariantViolation> check_after_handle(
  const CoreStateCopy & before, const Event & event, const HandleResult & result,
  const CoreStateCopy & after);

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__INVARIANT_CHECKER_HPP_
