// 内核入口 Orchestrator（03 第 4.1 节）：接收事件，返回变更集、命令和应答。
//
// 内核是函数式的（ADR-01）：不做任何 I/O，不读时钟，不依赖 ROS；
// 同样的状态加同样的事件，输出必然相同。状态只在 handle 里修改（ADR-02）。
// 业务错误用返回值表示，不抛异常（09 第 2.3 节）。
//
// 处理的事件：提交订单（受理规则 A3、A5、A1、A2、A4 与 T01、T02）、取消、核验、
// 解除车辆隔离、导航结果、装卸结果、定时器，以及设备上线、离线、就绪（E6）；
// 事件处理完后统一执行调度（T03）。
// Snapshot 与 restore 属于 M4，这里不定义。

#ifndef WCS_CORE__ORCHESTRATOR_HPP_
#define WCS_CORE__ORCHESTRATOR_HPP_

#include <map>
#include <optional>
#include <string>

#include "wcs_core/commands.hpp"
#include "wcs_core/enums.hpp"
#include "wcs_core/events.hpp"
#include "wcs_core/handle_result.hpp"
#include "wcs_core/models.hpp"
#include "wcs_core/order_transition.hpp"
#include "wcs_core/resource_manager.hpp"

namespace wcs
{
namespace core
{

/// 工作站的角色，受理规则 A1 用它判断“取货站能装货、放货站能卸货”。
/// 一个站点可以两者都能；两个都不能的站点没有意义，登记时拒绝。
/// 角色来自配置（03 第 9 节 config/stations.yaml），不是运行时状态，所以不放进 Station，
/// 也不持久化：重启后由外壳重新读取配置并登记。
struct StationRole
{
  bool can_load = false;    // 能装货，可以作取货站
  bool can_unload = false;  // 能卸货，可以作放货站
};

/// 内核参数（04 第 4.3 节）。默认值就是该节表中的初值，参数的正式来源是
/// config/wcs_params.yaml（03 第 9 节），由外壳读取后经 Orchestrator::configure 传入；
/// 内核自己不读文件。M1 只用到下面五项，软超时和硬超时属于 M4。
struct CoreParams
{
  int nav_max_attempts = 3;       // 导航：每一轮中同一操作类型最多尝试次数（被拒和失败都计入）
  int nav_backoff_sec = 2;        // 导航：失败后等待多久重试
  int station_max_attempts = 3;   // 装卸：同上
  int station_backoff_sec = 2;    // 装卸：同上
  int cancel_timeout_sec = 10;    // 取消导航的最长等待
};

class OrchestratorTestAccess;  // 只在测试代码中定义，见 Orchestrator 里的友元声明

class Orchestrator
{
public:
  /// 登记一台车辆（离线、未就绪，见 ResourceManager::add_vehicle）。
  /// @return OK；编号为空返回 INVALID_ARGUMENT；编号已被车辆或工作站使用返回 DUPLICATE_DEVICE。
  ///         失败时不改任何状态
  ResourceResult add_vehicle(const std::string & amr_id);

  /// 登记一个工作站（离线、未就绪）和它的角色。
  /// 先检查参数，再登记，最后才记录角色，所以任何一步失败都不会出现
  /// “资源管理器里有这个站点、角色表里没有”的情况。
  /// @return OK；编号为空、或角色两项都为 false 返回 INVALID_ARGUMENT；
  ///         编号已被车辆或工作站使用返回 DUPLICATE_DEVICE（已有的角色保持不变）
  ResourceResult add_station(const std::string & station_id, StationRole role);

  /// 设置内核参数（04 第 4.3 节）。只能在处理第一个事件之前调用：
  /// 参数中途改变，同一个订单前后会按不同规则重试，重放时无法得到同样的结果（ADR-01）。
  /// 登记设备（add_vehicle、add_station）不算事件，可以在它之前或之后调用。
  /// @return true 表示已采用；取值非法（任一 max_attempts 小于 1，或任一时长为负），
  ///         或已经处理过任何事件（包括被拒绝、被忽略的事件）时返回 false。
  ///         返回 false 时不改任何状态
  bool configure(const CoreParams & params);

  /// 当前生效的参数。没调用过 configure 时是 CoreParams 的默认值。
  const CoreParams & params() const {return params_;}

  /// 处理一个事件。不做 I/O，不读时钟，不抛异常。
  /// 无法处理的事件（转移表中没有对应行、外部输入取值非法等）不会被静默丢弃：
  /// 一定会在 changes.events 里留下一条记录，并发出 RaiseAlarm 命令。
  /// 服务请求中的订单号或车辆编号为空或不存在时，只在应答里给出明确的拒绝原因（09 第 2.5 节）。
  /// 处理完事件后，program_error 为 false 时统一执行一次调度轮询（04 第 6 节）。
  HandleResult handle(const Event & event);

  /// 查询订单。没有则返回空。
  std::optional<Order> find_order(const std::string & order_id) const;

  /// 查询操作。没有则返回空。
  std::optional<Operation> find_operation(const std::string & op_id) const;

  /// 查询工作站的角色。没登记过则返回空。
  std::optional<StationRole> find_station_role(const std::string & station_id) const;

  /// 全部订单，按订单号排序（订单号的序号是补零的，字符串顺序就是提交顺序）。
  /// 给不变量检查器和测试用，只读。
  const std::map<std::string, Order> & orders() const {return orders_;}

  /// 全部操作，按操作号排序。只读。
  const std::map<std::string, Operation> & operations() const {return operations_;}

  /// 资源管理器，只读：车辆、工作站、持有者的查询。修改只能经过 handle（ADR-02）。
  const ResourceManager & resources() const {return resources_;}

  /// 下一个订单序号（04 第 1.1 节；06 meta 表的 next_order_seq）。只读，
  /// 给不变量检查器核对变更集用：受理新订单时它要出现在 changes.next_order_seq 中。
  int next_order_seq() const {return next_order_seq_;}

private:
  // 测试专用：测试需要构造正常输入到不了的内部不一致（例如排队订单的操作序号为 0），
  // 才能触发程序自身错误的出口（Q26）。生产代码不定义也不使用这个类。
  friend class OrchestratorTestAccess;

  // 每种事件一个处理函数。handle 用 std::visit 分派，Event 里新增一种事件后，
  // 没有对应的函数，编译器就会报错，不会漏处理（09 第 2.3 节）。
  HandleResult handle_event(const OrderSubmitted & event);
  HandleResult handle_event(const CancelRequested & event);
  HandleResult handle_event(const ResolveRequested & event);
  HandleResult handle_event(const ReleaseAmrRequested & event);
  HandleResult handle_event(const NavFinished & event);
  HandleResult handle_event(const StationFinished & event);
  HandleResult handle_event(const TimerFired & event);
  HandleResult handle_event(const DeviceOnline & event);
  HandleResult handle_event(const DeviceOffline & event);
  HandleResult handle_event(const DeviceReadyChanged & event);

  /// handle 的统一收尾（04 第 6 节，Q26）：result.program_error 为 false 时执行一次调度轮询，
  /// 为 true 时不轮询。单独成函数，测试才能对“已发现程序错误”的结果直接检查这一步。
  void finish_handle(HandleResult & result);

  /// 程序自身出错（正常情况下走不到）：不改任何状态，留下一条事件记录和一条报警，
  /// 应答为 INTERNAL_ERROR，并置 program_error（09 第 2.5 节）。
  /// 放在类里而不放在匿名命名空间，是为了测试用的友元能直接调用它。
  static HandleResult make_internal_error_result(
    const std::string & trigger, const std::string & detail);

  /// 找出用过这个请求号的订单（A5）。被拒绝的请求没有建订单，所以不算“用过”。
  /// @return 订单号；没有则返回空
  std::optional<std::string> find_order_id_by_request(const std::string & client_request_id) const;

  /// 检查取货站和放货站：先 A1（已配置且角色正确），再 A2（两站不同）。
  /// @return 第一个不满足的原因；全部满足返回 ReplyReason::NONE
  ReplyReason check_stations(const std::string & source_station, const std::string & dest_station)
  const;

  /// 这件货物是否已有活动订单（A4、I9）。
  bool has_active_order_for_cargo(const std::string & cargo_id) const;

  /// T01：受理新请求，建订单，订单停在 QUEUED。调用前 A3、A5、A1、A2、A4 必须已全部通过。
  HandleResult accept_new_request(const OrderSubmitted & event);

  /// T02：请求号已存在且参数完全相同，只返回原订单号。
  HandleResult accept_repeated_request(const Order & original);

  /// T04：取消排队中的订单。
  /// @param order      订单的副本（处理前的内容）
  /// @param next_state 转移表给出的下一状态（CANCELED）
  /// @return 订单名下有资源时为程序错误（INTERNAL_ERROR），什么都不写
  HandleResult cancel_queued_order(const Order & order, OrderState next_state);

  /// T08：取消有进行中导航的订单，进入 CANCELING，下发 CancelNav 并启动取消超时。
  /// 调用前已确认 nav_op_id 是订单的当前操作、处于 ISSUED、类型是导航。
  /// @param order      订单的副本（处理前的内容）
  /// @param nav_op_id  进行中的导航操作号
  /// @param next_state 转移表给出的下一状态（CANCELING）
  HandleResult cancel_order_with_active_nav(
    const Order & order, const std::string & nav_op_id, OrderState next_state);

  /// T25：取消等待重试中的订单（TO_SOURCE，当前导航已失败、没有进行中的导航）：
  /// 释放全部资源，订单 CANCELED，代次加一。不发任何命令：退避定时器靠代次加一作废（E3），
  /// 不发 CancelTimer（M1），也不发 CancelNav。失败的操作不改。
  /// @param order      订单的副本（处理前的内容）
  /// @param next_state 转移表给出的下一状态（CANCELED）
  /// @return 订单名下不是恰好三项资源、释放结果与检查不一致时为程序错误（INTERNAL_ERROR），
  ///         前一种情形什么都不写
  HandleResult cancel_waiting_order(const Order & order, OrderState next_state);

  /// 没有应答的事件（设备结果、定时器）发现程序自身错误：不改任何状态，
  /// 留下一条事件记录和一条报警，置 program_error（09 第 2.5 节，Q26）。
  /// 与 make_internal_error_result 的区别只是不带应答：设备事件没有调用方在等应答。
  /// @param order_id 能确定关联订单时填写，否则为空
  static HandleResult make_program_error_result(
    const std::string & trigger, const std::optional<std::string> & order_id,
    const std::string & detail);

  /// 导航结果和装卸结果共用的过滤与分派（04 第 3.1 节）。依次判断：
  /// 操作号为空或找不到（E1 过期）、操作关联的订单不存在（程序错误）、
  /// E4（操作已放弃，记录并报警）、E5（满足条件的导航结果按 V04 解除隔离）、E2、E1，
  /// 都没拦下才按转移表判断并执行。
  /// @param trigger         事件类型名，写进事件记录
  /// @param op_id           结果里带的操作号
  /// @param event           结果对应的转移事件种类
  /// @param terminal_result 结果被接受时要记下的终结结果（E2）
  /// @param failure_note    异常转移原因的附加说明，可为空：导航结果或装卸结果的设备说明
  ///                        （“；设备说明：”加原文）；装卸结果码不是合法取值时，
  ///                        先是结果码的注明，再是设备说明。
  ///                        原样交给 apply_device_transition；结果被拦截时不用它
  HandleResult handle_device_result(
    const std::string & trigger, const std::string & op_id, TransitionEvent event,
    TerminalResult terminal_result, const std::string & failure_note);

  /// E5 的例外（V04）：终态订单的导航终结结果，正是车辆本次隔离记下的那个操作，解除隔离。
  /// 调用前已确认：事件是导航结果，operation.device_id 是已登记的车辆、当前为 QUARANTINED，
  /// 且 quarantine_op_id 等于 operation.op_id。只改车辆：订单、操作、代次都不变，不报警。
  /// 记录关联原订单，前后状态都是订单的当前状态（终态）。
  /// @return 检查通过后解除隔离仍失败时为程序错误，什么都不写
  HandleResult release_quarantine_after_nav_result(
    const std::string & trigger, const Order & order, const Operation & operation);

  /// 设备结果通过了有效性检查、转移表给出了转移之后，按 T 编号执行动作。
  /// 调用前已确认 operation 是 order 的当前操作、处于 ISSUED、还没有终结结果。
  /// @param failure_note 内容见 handle_device_result。只拼在异常转移（T06、T07、T11、T12、T13、
  ///                     T15、T16、T18、T19、T30、T31）的原因末尾，随原因一并进入事件记录、
  ///                     last_error 和报警；T05、T09、T10、T14、T17 不用它（04 第 2 节“最近错误”）
  HandleResult apply_device_transition(
    const std::string & trigger, const Order & order, const Operation & operation,
    const TransitionResult & decision, TerminalResult terminal_result,
    const std::string & failure_note);

  /// T05：到达取货站，导航操作记为成功，新建装货操作并下发。
  /// @return 订单没有 amr_id、取货站不归本订单、操作号生成失败时为程序错误，什么都不写
  HandleResult start_loading(
    const std::string & trigger, const Order & order, const Operation & nav_op,
    TerminalResult terminal_result, OrderState next_state);

  /// T14：到达放货站，导航操作记为成功，新建卸货操作并下发。
  /// 导航操作记为 SUCCEEDED 并记下终结结果；订单 UNLOADING，代次加一；记录带 trigger_op_id（I4）。
  /// 不释放任何资源，货物位置不变。
  /// @param next_state 转移表给出的下一状态（UNLOADING）
  /// @return 放货站不归本订单、订单没有 amr_id、操作号或命令生成失败时为程序错误，什么都不写
  HandleResult start_unloading(
    const std::string & trigger, const Order & order, const Operation & nav_op,
    TerminalResult terminal_result, OrderState next_state);

  /// T10：装货成功，释放取货站，货物位置记为 AMR，新建去放货站的导航操作并下发。
  /// 装货操作记为 SUCCEEDED 并记下终结结果；订单 TO_DEST，代次加一；记录带 trigger_op_id（I4）。
  /// @param next_state 转移表给出的下一状态（TO_DEST）
  /// @return 取货站不归本订单、订单没有 amr_id、操作号或命令生成失败时为程序错误，什么都不写
  HandleResult start_nav_to_dest(
    const std::string & trigger, const Order & order, const Operation & load_op,
    TerminalResult terminal_result, OrderState next_state);

  /// T13、T19 的 FAULT 分支共用：装货或卸货返回 FAULT（或无法识别的结果码，09 第 2.5 节），
  /// 结果无法判定，转人工核验。
  /// 当前操作记为 UNDETERMINED、终结结果记为 FAULT（E2）；货物位置记为 UNKNOWN；
  /// 订单 NEEDS_RECONCILIATION，代次加一；资源保持；报警，不发任何设备命令。当前操作号不变。
  /// @param next_state 转移表给出的下一状态（NEEDS_RECONCILIATION）
  /// @param reason     事件记录的原因（带 T 编号），同时写入订单的 last_error 和报警
  HandleResult escalate_after_fault(
    const std::string & trigger, const Order & order, const Operation & operation,
    TerminalResult terminal_result, OrderState next_state, const std::string & reason);

  /// 设备给出了明确的结果，但订单不能自动继续，转人工核验。两种情形共用：
  /// - T16、T19 的尝试用尽分支：失败或被拒，货在车上不能直接失败，操作记为 FAILED；
  /// - T30、T31：导航被取消，而内核没有发起取消，操作记为 CANCELED。
  /// 终结结果按收到的结果记下（E2）；货物位置不改（T30 为 SOURCE，其余为 AMR）；
  /// 订单 NEEDS_RECONCILIATION，代次加一；资源保持；只发一条报警，不发设备命令，不启动定时器。
  /// 当前操作号不变。
  /// 与 escalate_after_fault 的区别：那里结果无法判定（UNDETERMINED、货物位置 UNKNOWN）。
  /// @param operation_status 当前操作要记为的状态，由调用方按上面两种情形给出
  /// @param next_state       转移表给出的下一状态（NEEDS_RECONCILIATION）
  /// @param reason           事件记录的原因（带 T 编号），同时写入订单的 last_error 和报警
  HandleResult escalate_with_known_result(
    const std::string & trigger, const Order & order, const Operation & operation,
    OperationStatus operation_status, TerminalResult terminal_result, OrderState next_state,
    const std::string & reason);

  /// T17：卸货成功，释放车辆和放货站，订单完成。
  /// 卸货操作记为 SUCCEEDED 并记下终结结果；订单 COMPLETED，货物位置 DEST，代次加一；
  /// 记录带 trigger_op_id（I4）；不发任何命令。amr_id 和 active_op_id 保留。
  /// 不复用 fail_and_release_all 等函数：它们要求名下恰好三项资源，这里只剩车和放货站。
  /// @param next_state 转移表给出的下一状态（COMPLETED）
  /// @return 订单名下不是恰好车和放货站、释放结果与检查不一致时为程序错误；前一种情形什么都不写
  HandleResult complete_after_unload(
    const std::string & trigger, const Order & order, const Operation & unload_op,
    TerminalResult terminal_result, OrderState next_state);

  /// 当前操作失败、本轮还有尝试次数（T06、T11、T15、T18 共用）：进入等待重试。
  /// 把操作移出 ISSUED 并记下终结结果；订单只改 last_error（04 第 2 节“最近错误”），
  /// 状态、当前操作号、代次都不变（E3、Q29），退避定时器带当前代次。
  /// 订单每次都放进 changes.orders，即使新原因与原值相同。
  /// @param backoff_sec 退避时长，由调用方按操作类型从参数中取
  /// @param reason      事件记录的原因（带 T 编号），同时写入订单的 last_error
  HandleResult wait_for_retry(
    const std::string & trigger, const Order & order, const Operation & operation,
    TerminalResult terminal_result, int backoff_sec, const std::string & reason);

  /// 本轮尝试用尽，订单失败并释放全部资源（T07、T12 共用）。
  /// @param next_state 转移表给出的下一状态（FAILED）
  /// @param reason     事件记录的原因（带 T 编号），同时写入订单的 last_error
  /// @return 订单名下不是恰好三项资源时为程序错误，什么都不写
  HandleResult fail_and_release_all(
    const std::string & trigger, const Order & order, const Operation & operation,
    TerminalResult terminal_result, OrderState next_state, const std::string & reason);

  /// T09：取消中的订单（CANCELING）收到当前导航的终结结果（成功、失败或已取消）：
  /// 操作状态和终结结果按收到的结果写入，释放全部资源，订单 CANCELED，代次加一。
  /// 不发任何命令（取消超时定时器靠代次加一作废，不发 CancelTimer）；货物位置不变。
  /// @param reason 事件记录的原因（带 T 编号）
  /// @return 订单名下不是恰好三项资源、终结结果无法对应操作状态、释放结果与检查不一致时为程序错误，
  ///         前两种情形什么都不写
  HandleResult cancel_after_nav_result(
    const std::string & trigger, const Order & order, const Operation & operation,
    TerminalResult terminal_result, OrderState next_state, const std::string & reason);

  /// 释放订单名下的全部资源，并把变更写进 result（T07、T09、T12、T25 共用）：
  /// 调用 release_all，核对释放结果（车辆编号有值且与订单一致、恰好两个工作站），
  /// 把空的 HeldResources 写进 changes.holdings，把释放后的车辆写进 changes.vehicles。
  /// “名下恰好三项资源”的检查不在这里，由调用方先用 holds_all_three_resources 做。
  /// @return 释放结果与检查不一致时为 false（资源此时已经释放）；调用方用各自的出错出口处理：
  ///         设备事件用 make_program_error_result，服务请求用 make_internal_error_result
  bool release_all_resources(const Order & order, HandleResult & result);

  /// 退避定时器到期、已通过 E3 之后：用新操作号重发当前失败的操作
  /// （T06、T11、T15、T18 的“到期后用新操作号下发”）。
  /// 新操作与失败操作同一轮次、同一类型、同一设备，尝试次数加一；当前操作号更新，代次加一。
  /// 失败的旧操作不改。
  /// @param order 订单的副本（处理前的内容），代次已与定时器相符
  /// @return 订单不在四种等待重试的状态、当前操作仍为 ISSUED 时只记录并报警（不是程序错误）；
  ///         当前操作号为空或找不到、当前操作不是 FAILED 或类型与状态不对应、
  ///         没有 amr_id、操作号生成失败时为程序错误，什么都不写
  HandleResult reissue_after_backoff(const Order & order);

  /// T24：取消中的订单取消超时，订单取消。先把车辆转为隔离（V03），记下当前导航操作号，
  /// 作为之后解除隔离的依据（V04）；再释放取货站和放货站；订单 CANCELED，代次加一，报警；
  /// 订单的 last_error 写为事件记录的原因（04 第 2 节“最近错误”）。
  /// 不追发取消（04 第 3.4 节），不发其他命令；当前导航操作保持 ISSUED，不写终结结果（Q2）。
  /// @param order      订单的副本（处理前的内容），代次已与定时器相符
  /// @param next_state 转移表给出的下一状态（CANCELED）
  /// @return 订单名下不是恰好车、取货站、放货站三项资源，车辆不是 ASSIGNED，
  ///         当前操作号为空或找不到，当前操作不是处于 ISSUED 的导航时为程序错误，什么都不写；
  ///         检查通过后资源写入仍失败时同样为程序错误，此时状态可能已改了一半
  HandleResult apply_cancel_timeout(const Order & order, OrderState next_state);

  /// 核验被接受（T20–T22，04 第 3.5 节）：先做四个分支共用的检查，再按 T 编号和下一状态分派。
  /// 共用的检查依次为：订单有 amr_id、名下恰好是车、取货站、放货站三项
  /// （由 T13、T30 进入人工核验），或车、放货站两项
  /// （由 T16、T19、T31 进入，取货站已在 T10 或 T21 释放）。
  /// 当前操作的存在和归属由调用方在比对操作号之前检查，这里不重复。
  /// @param order     订单的副本（处理前的内容），状态为 NEEDS_RECONCILIATION
  /// @param event     核验请求：操作员陈述的货物位置和备注
  /// @param decision  转移表的判断：T20（下一状态 TO_SOURCE 或 FAILED）、T21、T22
  /// @param active_op 订单当前操作的副本，调用方已确认它存在且属于本订单
  /// @return 任一项检查不满足为程序错误（INTERNAL_ERROR），什么都不写
  HandleResult apply_resolution(
    const Order & order, const ResolveRequested & event, const TransitionResult & decision,
    const Operation & active_op);

  /// T20 不带 abort、T21：放弃当前操作，开始新一轮，下发导航（T20 去取货站，T21 去放货站）。
  /// 当前操作记为 ABANDONED（终结结果保留）；轮次加一，新导航操作是新一轮的第 1 次尝试；
  /// T21 在名下还有取货站时先释放它；货物位置按操作员陈述写入；代次加一。
  /// 记录带操作员备注，不带 trigger_op_id（I4）；应答为接受。
  /// @param abandoned_op 订单的当前操作（调用方已确认存在）
  /// @param holds_source 名下是否是含取货站的三项；调用方已确认名下是三项或两项之一
  /// @return T20 时名下不是三项、操作号或命令生成失败时为程序错误，什么都不写；
  ///         T21 释放取货站在检查后仍失败时同样为程序错误
  HandleResult start_new_round_after_resolution(
    const Order & order, const ResolveRequested & event, const TransitionResult & decision,
    const Operation & abandoned_op, bool holds_source);

  /// T20 带 abort、T22：放弃当前操作，释放全部资源，订单结束（FAILED 或 COMPLETED）。
  /// 当前操作记为 ABANDONED（终结结果保留）；货物位置按操作员陈述写入；代次加一；
  /// amr_id、当前操作号、轮次保留。不发任何命令。记录带操作员备注，不带 trigger_op_id（I4）。
  /// 名下可能是三项或两项，所以不用 release_all_resources（它要求恰好两个工作站），
  /// 而是按释放前查到的资源核对释放结果。
  /// @param abandoned_op 订单的当前操作（调用方已确认存在）
  /// @return 释放结果与释放前查到的资源不一致时为程序错误，此时资源已经释放
  HandleResult end_order_after_resolution(
    const Order & order, const ResolveRequested & event, const TransitionResult & decision,
    const Operation & abandoned_op);

  /// 订单名下是否恰好持有自己的车、取货站、放货站三项。释放全部资源之前用它检查。
  bool holds_all_three_resources(const Order & order) const;

  /// 订单名下是否恰好持有自己的车和放货站两项（取货站已在 T10 或 T21 释放）。
  /// T17 释放资源之前用它检查。
  bool holds_amr_and_dest_station(const Order & order) const;

  /// 生成订单的下一个操作（只生成，不写进任何表）：操作号用 order.next_op_seq，
  /// 轮次用 order.current_round，状态为 ISSUED。
  /// @param device_id 执行它的设备：导航是 AMR，装货是取货站，卸货是放货站
  /// @param attempt   本轮内同一操作类型的第几次尝试
  /// @return 操作号生成失败（序号不合法等）时返回空
  static std::optional<Operation> make_next_operation(
    const Order & order, OpType op_type, const std::string & device_id, int attempt);

  /// 生成下发操作的命令：导航为 SendNav，装卸为 SendStationOp。
  /// 调用前须确认 order.amr_id 有值。
  /// @return 操作类型不是合法枚举值时返回空
  static std::optional<Command> make_operation_command(
    const Order & order, const Operation & operation);

  /// 设备上线、离线、就绪事件的共同收尾（V05、E6）。flag_result 是更新标志的结果：
  /// 成功时留一条事件记录，设备是车辆则把最新内容放进 changes.vehicles；
  /// 设备编号为空或没登记过时不改状态，记录并报警。
  HandleResult finish_device_event(
    const std::string & trigger, const std::string & device_id, ResourceResult flag_result,
    const std::string & success_reason);

  /// 调度轮询（04 第 6 节，T03），在 result 上追加本次分配产生的变更、命令和事件记录。
  /// 只由 handle 在分派之后调用（Q26），各事件处理函数不得单独调用。
  /// 严格先进先出：只看队头订单，它拿不到车或站点就结束，后面的订单不看。
  /// 队头能分配就分配，然后继续看新的队头，直到分配不出去或没有排队的订单。
  /// 程序自身出错时，出错那一单不写任何东西，追加事件记录和报警，置 program_error，停止轮询；
  /// 前面已经分配成功的订单保留。
  void schedule_poll(HandleResult & result);

  CoreParams params_;
  // handle 一开始就置为 true，之后 configure 一律失败。只看有没有调用过 handle，
  // 不看事件处理的结果，所以被拒绝、被忽略的事件也算。
  bool has_handled_event_ = false;
  ResourceManager resources_;
  std::map<std::string, StationRole> station_roles_;
  std::map<std::string, Order> orders_;
  std::map<std::string, Operation> operations_;
  // 下一个订单序号，从 1 开始，只增不减（04 第 1.1 节；06 meta 表的 next_order_seq）
  int next_order_seq_ = 1;
};

}  // namespace core
}  // namespace wcs

#endif  // WCS_CORE__ORCHESTRATOR_HPP_
