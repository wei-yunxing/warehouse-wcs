"""
sim_world 对 TransferCargo 请求的判断（04 第 4.7 节“运行编号”和“仿真设备的执行证据”）.

货物位置和“某个操作号是否移动过货物”只在这里保存。只做判断，不写日志、不应答，
调用方按返回的 Decision 去做。
"""

from dataclasses import dataclass
import re

# 判断的类别，对应三种日志记录。
FIRST = 'FIRST'
REPLAY = 'REPLAY'
REJECT = 'REJECT'

# 结论的名字与 05 第 1.3 节 TransferCargo 的常量相同。
MOVED = 'MOVED'
NOT_MOVED = 'NOT_MOVED'
REJECTED_RUN_ID = 'REJECTED_RUN_ID'
REJECTED_CONFLICT = 'REJECTED_CONFLICT'

# 运行编号的格式见 04 第 1.1 节。
_RUN_ID_PATTERN = re.compile(r'[0-9a-f]{32}')


@dataclass(frozen=True)
class TransferRequest:
    """一次 TransferCargo 请求的内容."""

    op_id: str
    run_id: str
    cargo_id: str
    from_location: str
    to_location: str


@dataclass(frozen=True)
class Decision:
    """对一次请求的判断结果."""

    category: str
    result: str
    detail: str
    # 第一次绑定运行编号；调用方据此写绑定记录。
    newly_bound: bool = False
    # 第一次收到与绑定值不同的有效编号；调用方据此只报警一次。
    newly_mismatched: bool = False


@dataclass(frozen=True)
class _OperationRecord:
    """一个操作号首次判定时的内容和结论，记下之后不再改变."""

    content: tuple
    result: str
    detail: str


class TransferJudge:
    """保存货物位置和操作记录，逐个判断请求."""

    def __init__(self, locations, cargo):
        """
        从世界初值开始.

        locations 是全部已知位置，cargo 是 device_config.Cargo 的序列；都只读取，不修改。
        """
        self._locations = set(locations)
        self._cargo_locations = {item.cargo_id: item.location for item in cargo}
        self._operations = {}
        self._run_id = None
        self._has_mismatch = False

    def run_id(self):
        """已绑定的运行编号，还没有绑定时为 None."""
        return self._run_id

    def find_cargo(self, cargo_id):
        """货物的当前位置，没有这件货物时为 None."""
        return self._cargo_locations.get(cargo_id)

    def decide(self, request):
        """判断一次请求，需要时移动货物，返回 Decision."""
        # 先核对运行编号再查操作号：不同运行中的同号是不同的操作，不能拿旧结论答复。
        # match 加 "$" 会放过末尾的换行，所以用 fullmatch。
        if _RUN_ID_PATTERN.fullmatch(request.run_id) is None:
            return Decision(REJECT, REJECTED_RUN_ID, '运行编号无效')
        newly_bound = self._run_id is None
        if newly_bound:
            self._run_id = request.run_id
        if request.run_id != self._run_id:
            # 只记下见过不同的编号，不影响之后带原编号的请求：原运行已在执行的目标要能做完。
            newly_mismatched = not self._has_mismatch
            self._has_mismatch = True
            return Decision(
                REJECT, REJECTED_RUN_ID, '运行编号不符，须整体重启',
                newly_mismatched=newly_mismatched)

        # 04 第 4.7 节判断表：同号同内容返回原来的结论，同号异内容拒绝，都不移动货物。
        content = (request.cargo_id, request.from_location, request.to_location)
        known = self._operations.get(request.op_id)
        if known is not None:
            if known.content == content:
                return Decision(REPLAY, known.result, known.detail)
            return Decision(REJECT, REJECTED_CONFLICT, '操作号已用于不同内容，本次没有移动')

        # 新操作号：没有移动的结论也要记住，条件后来满足了，重发仍得到原来的结论。
        obstacle = self._find_obstacle(request)
        result = NOT_MOVED
        if obstacle == '':
            self._cargo_locations[request.cargo_id] = request.to_location
            result = MOVED
        self._operations[request.op_id] = _OperationRecord(content, result, obstacle)
        return Decision(FIRST, result, obstacle, newly_bound=newly_bound)

    def _find_obstacle(self, request):
        """返回不能移动的第一个原因，可以移动时返回空字符串."""
        # 不认识的编号可能含任意字符，用 !r 写出，看得见空格和控制字符。
        actual = self.find_cargo(request.cargo_id)
        if actual is None:
            return f'货物不认识: {request.cargo_id!r}'
        if request.from_location not in self._locations:
            return f'来源位置不认识: {request.from_location!r}'
        if request.to_location not in self._locations:
            return f'目标位置不认识: {request.to_location!r}'
        if request.from_location == request.to_location:
            return f'来源与目标相同: {request.from_location}'
        if actual != request.from_location:
            return f'货物不在来源位置，实际在 {actual}'
        return ''
