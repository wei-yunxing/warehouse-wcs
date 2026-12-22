"""
sim_world 处理一次 TransferCargo 请求的全过程：判断、写日志、刷新、应答（04 第 4.7 节）.

不依赖 ROS，各方法须在同一个线程中调用。
"""

from dataclasses import dataclass

from wcs_sim_py import sim_world_records
from wcs_sim_py.transfer_judge import FIRST, REJECT, REPLAY, TransferJudge


@dataclass(frozen=True)
class TransferReply:
    """对一次请求的应答."""

    result: str
    detail: str


class SimWorld:
    """货物真值和它的核对日志."""

    def __init__(self, check_log, device_config, cargo, log_error, log_info):
        """
        准备世界初值，还不写日志.

        log_error、log_info 各接收一个字符串，写进运行日志。
        """
        # 车辆也是货物可以在的位置（06 第 8.1 节）。
        locations = [station.station_id for station in device_config.stations]
        locations.extend(device_config.amr_ids)
        self._check_log = check_log
        self._locations = locations
        self._initial_cargo = cargo
        self._log_error = log_error
        self._log_info = log_info
        self._judge = TransferJudge(locations, cargo)
        # 操作号 → 首次判定记录的序号，重放的记录要引用它。
        self._first_seqs = {}
        # 日志停写或已经结束之后为真，不再处理任何请求。
        self._is_stopped = False

    def start(self):
        """写开头的记录并刷新，返回是否成功；成功之后才能对外提供服务."""
        if (self._check_log.write(*sim_world_records.make_start())
                and self._check_log.write(*sim_world_records.make_world_init(
                    self._locations, self._initial_cargo))
                and self._check_log.flush()):
            return True
        self._is_stopped = True
        return False

    def handle_transfer(self, request):
        """
        处理一次请求，返回 TransferReply.

        返回 None 表示不应答，调用方不得改用默认值应答：没有证据的结论不能发出去。
        """
        # 必须在判断之前检查，否则停写之后内存里的货物还会继续移动。
        if self._is_stopped:
            self._log_no_reply(request, '核对日志已停写或已结束')
            return None

        decision = self._judge.decide(request)
        if decision.category == REJECT:
            self._report_reject(request, decision)
        if not self._record(request, decision):
            # 已经发生的移动不改回去，也不改答“未移动”；错误级日志由写入器写过一次。
            self._is_stopped = True
            self._log_no_reply(request, '这次处理的记录没有写进核对日志')
            return None
        return TransferReply(decision.result, decision.detail)

    def find_cargo(self, cargo_id):
        """货物的当前位置，没有这件货物时为 None；停写之后仍可查询."""
        return self._judge.find_cargo(cargo_id)

    def finish(self):
        """结束核对日志，返回是否已提交；之后不再处理请求."""
        self._is_stopped = True
        return self._check_log.finish()

    def _record(self, request, decision):
        """写出这次处理的记录并刷新，返回是否全部成功."""
        # BIND 要排在这次请求的记录之前（06 第 7.4 节）。
        if decision.newly_bound and not self._check_log.bind(request.run_id):
            return False
        kind, fields = self._make_record(request, decision)
        if not self._check_log.write(kind, fields):
            return False
        if decision.category == FIRST:
            self._first_seqs[request.op_id] = self._check_log.last_seq()
        return self._check_log.flush()

    def _make_record(self, request, decision):
        """按判断的类别选择记录种类，返回种类名和字段."""
        if decision.category == FIRST:
            return sim_world_records.make_transfer_first(
                request.op_id, request.cargo_id, request.from_location,
                request.to_location, decision.result, decision.detail)
        if decision.category == REPLAY:
            return sim_world_records.make_transfer_replay(
                request.op_id, request.cargo_id, request.from_location,
                request.to_location, decision.result, self._first_seqs[request.op_id])
        return sim_world_records.make_transfer_reject(
            request.op_id, request.run_id, request.cargo_id, request.from_location,
            request.to_location, decision.result, decision.detail)

    def _report_reject(self, request, decision):
        """把拒绝写进运行日志；只有第一次收到不同的有效编号才报警."""
        # 请求中的字符串可能含任意字符，用 !r 写出，看得见空格和控制字符。
        message = (
            f'拒绝 TransferCargo: {decision.detail}；'
            f'操作号 {request.op_id!r}，请求的运行编号 {request.run_id!r}')
        if decision.newly_mismatched:
            self._log_error(message)
        else:
            self._log_info(message)

    def _log_no_reply(self, request, reason):
        """说明一次请求为什么没有应答，供操作员对照调用方的超时."""
        self._log_info(f'不应答 TransferCargo: {reason}；操作号 {request.op_id!r}')
