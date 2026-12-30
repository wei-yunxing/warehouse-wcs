"""
检查核对日志的单条记录（06 第 7 节）.

输入是一行的字节内容（不含结尾换行）和写日志的进程名，通过检查时返回一条记录，
否则抛出 RecordError，说明中写出是哪个字段、为什么不对。

只回答“这一行单独看，是不是这个进程合法的一条记录”。要对照别的记录或文件名才能判断的
规则不在这里。

各种记录的字段写在下面的几张表里，与 06 第 7.4 节的表逐行对应，检查代码只有一份。
本模块不读写文件。
"""

from dataclasses import dataclass
import json
import re

PROCESSES = ('wcs_server', 'station_sim', 'sim_world')

_RUN_ID = re.compile('[0-9a-f]{32}')
# JSON 的 \u 转义能写出单独的代理码位，它不是合法字符，写入方会换成 U+FFFD（06 第 7.2 节）
_SURROGATE = re.compile(r'[\ud800-\udfff]')


class RecordError(Exception):
    """这一行不是该进程合法的一条记录."""


@dataclass(frozen=True)
class Record:
    """通过检查的一条记录；fields 是种类自己的字段，值保持 JSON 解码后的类型."""

    seq: int
    mono_ns: int
    run_id: str | None
    kind: str
    replaced: list
    fields: dict


@dataclass(frozen=True)
class Field:
    """
    一个字段的规则.

    check(value, path) 检查不是 null 的值。nullable 表示 06 写明“为 null”或“可为 null”。
    required_if 是 {表中靠前的字段名: 取值}，全部相符时必须有值；
    null_unless_required 表示条件不相符时必须为 null。
    """

    check: object
    nullable: bool = False
    required_if: dict | None = None
    null_unless_required: bool = False


def is_run_id(text):
    """一段文字是不是格式正确的运行编号：32 位小写十六进制（04 第 1.1 节）."""
    return _RUN_ID.fullmatch(text) is not None


def _fail(path, reason):
    raise RecordError(f'{path}: {reason}')


# ---------- 各种取值的检查 ----------

def _text(value, path):
    if not isinstance(value, str):
        _fail(path, '应是字符串')
    if _SURROGATE.search(value):
        _fail(path, '含单独的代理码位')


def _boolean(value, path):
    if not isinstance(value, bool):
        _fail(path, '应是布尔值')


def _integer(low, high=None):
    def check(value, path):
        # bool 是 int 的子类，要单独排除；小数和 NaN 解码后是 float
        if isinstance(value, bool) or not isinstance(value, int):
            _fail(path, '应是整数')
        if value < low or (high is not None and value > high):
            _fail(path, f'超出取值范围: {value}')
    return check


def _one_of(names):
    def check(value, path):
        if value not in names:
            _fail(path, f'不是允许的取值，应是 {"、".join(names[:12])} 之一')
    return check


def _names(value, path):
    """字符串数组，没有重复项."""
    if not isinstance(value, list):
        _fail(path, '应是数组')
    for index, item in enumerate(value):
        _text(item, f'{path}[{index}]')
    if len(set(value)) != len(value):
        _fail(path, '有重复项')


def _field_names(value, table, path):
    """检查 replaced 和 unavailable：只能列出所在记录或对象自己的字段名."""
    _names(value, path)
    for name in value:
        if name not in table:
            _fail(path, f'{name!r} 不是这里的字段名')


def _objects(table, key, together=()):
    """
    对象数组，按 key 字段判断重复（06 第 7.4 节）.

    每个对象先是自己的 replaced，再是 table 中的字段；together 中的字段须同时有值或同时为 null。
    """
    def check(value, path):
        if not isinstance(value, list):
            _fail(path, '应是数组')
        seen = set()
        for index, item in enumerate(value):
            where = f'{path}[{index}]'
            if not isinstance(item, dict):
                _fail(where, '应是对象')
            if 'replaced' not in item:
                _fail(f'{where}.replaced', '缺字段')
            body = {name: item[name] for name in item if name != 'replaced'}
            _field_names(item['replaced'], table, f'{where}.replaced')
            _check_fields(body, table, f'{where}.')
            if len({body[name] is None for name in together}) > 1:
                _fail(f'{where}.{together[0]}', f'{"、".join(together)} 须同时有值或同时为 null')
            if body[key] in seen:
                _fail(f'{where}.{key}', f'与数组中前面的项重复: {body[key]!r}')
            seen.add(body[key])
    return check


# ---------- 取值表 ----------

_COMMANDS = ('SEND_NAV', 'SEND_STATION_OP', 'CANCEL_NAV')
_CANCEL_ONLY_STAGES = ('INTENT_ONLY', 'NO_TARGET')
_STAGES = (
    'NOT_SENT_UNAVAILABLE', 'CALLED', 'CALL_FAILED', 'CALL_EXCEPTION', 'CONTEXT_CLOSED',
    'NOT_SENT_STOPPED', 'NOT_SENT_SHUTDOWN') + _CANCEL_ONLY_STAGES
_OP_TYPES = ('NAV_SOURCE', 'NAV_DEST', 'LOAD', 'UNLOAD')
# 工作站收到的 op_type 原值 1、2 就是 LOAD、UNLOAD，只有其他值写成 INVALID_<原值>
_STATION_OP_TYPES = ('LOAD', 'UNLOAD') + tuple(
    f'INVALID_{value}' for value in range(256) if value not in (1, 2))
_STATION_CODES = ('SUCCEEDED', 'REJECTED', 'FAILED', 'FAULT')
# 04 第 2 节、第 4.2 节
_ORDER_STATES = (
    'QUEUED', 'TO_SOURCE', 'LOADING', 'TO_DEST', 'UNLOADING', 'CANCELING',
    'NEEDS_RECONCILIATION', 'COMPLETED', 'FAILED', 'CANCELED')
_OP_STATUSES = (
    'ISSUED', 'SUCCEEDED', 'FAILED', 'CANCELED', 'UNDETERMINED', 'ABANDONED')
_CARGO_LOCATIONS = ('SOURCE', 'AMR', 'DEST', 'UNKNOWN')
# 内核事件名（03 第 4.2 节），不含标注“M4 起”的
_EVENTS_WITH_OP_ID = (
    'NavFinished', 'StationFinished', 'ResolveRequested', 'ReleaseAmrRequested')
_DEVICE_EVENTS = ('TimerFired', 'DeviceOnline', 'DeviceOffline', 'DeviceReadyChanged')
_EVENTS = ('OrderSubmitted', 'CancelRequested') + _EVENTS_WITH_OP_ID + _DEVICE_EVENTS
# 队列中的事实：外壳事实，加上会进队列的内核事件
_FACTS = (
    'GoalAccepted', 'GoalRejected', 'CancelReplied', 'NavResultReceived',
    'StationResultReceived', 'SubstituteFailure', 'PollRoundEnded') + _DEVICE_EVENTS

# ---------- 常用的字段规则 ----------

_TEXT = Field(_text)
_TEXT_OR_NULL = Field(_text, nullable=True)
_BOOL = Field(_boolean)
_BOOL_OR_NULL = Field(_boolean, nullable=True)
_NAMES = Field(_names)
_POSITIVE = Field(_integer(1))
_INT8 = Field(_integer(-128, 127))
_INT8_OR_NULL = Field(_integer(-128, 127), nullable=True)

# ---------- 记录种类（06 第 7.4 节） ----------

_COMMON_KINDS = {
    'START': {
        'process': Field(_one_of(PROCESSES)),
        'station_id': Field(_text, nullable=True, required_if={'process': ('station_sim',)}),
    },
    'END': {'total': _POSITIVE},
}

_SIM_WORLD_TRANSFER = {
    'op_id': _TEXT, 'cargo_id': _TEXT, 'from_location': _TEXT, 'to_location': _TEXT}
_DECISION = Field(_one_of(('MOVED', 'NOT_MOVED')))

_SIM_WORLD_KINDS = {
    'WORLD_INIT': {
        'locations': _NAMES,
        'cargo': Field(_objects({'cargo_id': _TEXT, 'location': _TEXT}, 'cargo_id')),
    },
    'BIND': {},
    'TRANSFER_FIRST': {**_SIM_WORLD_TRANSFER, 'result': _DECISION, 'detail': _TEXT},
    'TRANSFER_REPLAY': {**_SIM_WORLD_TRANSFER, 'result': _DECISION, 'first_seq': _POSITIVE},
    'TRANSFER_REJECT': {
        'op_id': _TEXT, 'request_run_id': _TEXT, 'cargo_id': _TEXT,
        'from_location': _TEXT, 'to_location': _TEXT,
        'result': Field(_one_of(('REJECTED_RUN_ID', 'REJECTED_CONFLICT'))), 'detail': _TEXT,
    },
}

_STATION_OP_TYPE = Field(_one_of(_STATION_OP_TYPES))
_STATION_GOAL = {
    'order_id': _TEXT, 'op_type': _STATION_OP_TYPE, 'cargo_id': _TEXT, 'amr_id': _TEXT}
_STATION_ANSWER = {'code': Field(_one_of(_STATION_CODES)), 'detail': _TEXT}

_STATION_KINDS = {
    'BIND': {},
    'GOAL_RECEIVED': {'op_id': _TEXT, 'request_run_id': _TEXT, **_STATION_GOAL},
    'REJECT_RUN_ID': {'op_id': _TEXT, 'request_run_id': _TEXT, 'detail': _TEXT},
    'EXEC_START': {'op_id': _TEXT, **_STATION_GOAL},
    'TRANSFER_CALL': {
        'op_id': _TEXT, 'call_no': _POSITIVE, 'cargo_id': _TEXT,
        'from_location': _TEXT, 'to_location': _TEXT,
    },
    'TRANSFER_REPLY': {
        'op_id': _TEXT, 'call_no': _POSITIVE, 'result': Field(_integer(0, 255)), 'detail': _TEXT},
    'TRANSFER_ERROR': {'op_id': _TEXT, 'call_no': _POSITIVE, 'detail': _TEXT},
    'RESULT': {'op_id': _TEXT, **_STATION_ANSWER},
    'OLD_RESULT': {'op_id': _TEXT, **_STATION_ANSWER},
    'CONFLICT': {'op_id': _TEXT, **_STATION_GOAL, **_STATION_ANSWER},
}

# RAW_RESULT 和核实清单的 LATE_RESULT 共用：只有装卸结果带结果体
_ACTION_RESULT = {
    'action': Field(_one_of(('NAVIGATE', 'STATION'))),
    'status': _INT8,
    'has_result': Field(_boolean, nullable=True, required_if={'action': ('STATION',)}),
    'code': Field(
        _integer(0, 255), nullable=True,
        required_if={'action': ('STATION',), 'has_result': (True,)}),
    'detail': Field(
        _text, nullable=True, required_if={'action': ('STATION',), 'has_result': (True,)}),
}

_SNAPSHOT_ORDER = {
    'order_id': _TEXT,
    'state': Field(_one_of(_ORDER_STATES)),
    'cargo_id': _TEXT,
    'cargo_location': Field(_one_of(_CARGO_LOCATIONS)),
    'source_station': _TEXT,
    'dest_station': _TEXT,
    'amr_id': _TEXT,
    'active_op_id': _TEXT_OR_NULL,
    'active_op_type': Field(_one_of(_OP_TYPES), nullable=True),
    'active_op_status': Field(_one_of(_OP_STATUSES), nullable=True),
}

_SERVER_KINDS = {
    'DEVICES': {'stations': _NAMES, 'amrs': _NAMES},
    # 目标字段能否为 null 要看下一条记录，这里只查有值时的类型和取值
    'SEND_BEGIN': {
        'op_id': _TEXT,
        'command': Field(_one_of(_COMMANDS)),
        'cancel_source': Field(_one_of(('COMMAND', 'DEFERRED')), nullable=True),
        'order_id': _TEXT_OR_NULL,
        'amr_id': _TEXT_OR_NULL,
        'station_id': _TEXT_OR_NULL,
        'op_type': Field(_one_of(_OP_TYPES), nullable=True),
        'cargo_id': _TEXT_OR_NULL,
        'from_location': _TEXT_OR_NULL,
        'to_location': _TEXT_OR_NULL,
    },
    'SEND_STAGE': {
        'op_id': _TEXT, 'command': Field(_one_of(_COMMANDS)), 'stage': Field(_one_of(_STAGES))},
    'GOAL_RESPONSE': {'op_id': _TEXT, 'accepted': _BOOL},
    'CANCEL_REPLY': {'op_id': _TEXT, 'return_code': _INT8, 'detail': _TEXT_OR_NULL},
    'RAW_RESULT': {'op_id': _TEXT, **_ACTION_RESULT},
    'SNAPSHOT': {
        'event': Field(_one_of(_EVENTS)),
        'event_op_id': Field(
            _text, nullable=True, required_if={'event': _EVENTS_WITH_OP_ID},
            null_unless_required=True),
        'orders': Field(_objects(
            _SNAPSHOT_ORDER, 'order_id',
            together=('active_op_id', 'active_op_type', 'active_op_status'))),
        'quarantined': Field(_objects(
            {'amr_id': _TEXT, 'quarantine_op_id': _TEXT}, 'amr_id')),
    },
    'VERIFY_BEGIN': {
        'shutdown_mono_ns': Field(_integer(0), nullable=True),
        'stopped': _BOOL,
        'first_reason': Field(_text, nullable=True, required_if={'stopped': (True,)}),
    },
    # 字段随 category 不同，见下面的 _ITEMS
    'VERIFY_ITEM': None,
    'VERIFY_END': {'items': Field(_integer(0))},
}

_KINDS = {
    'wcs_server': {**_COMMON_KINDS, **_SERVER_KINDS},
    'station_sim': {**_COMMON_KINDS, **_STATION_KINDS},
    'sim_world': {**_COMMON_KINDS, **_SIM_WORLD_KINDS},
}

# ---------- 核实清单各类别（06 第 7.4 节） ----------

# 事实内容：按事件或事实实际带有的内容填写，这里只查类型和范围
_FACT_CONTENT = {
    'op_id': _TEXT_OR_NULL,
    'order_id': _TEXT_OR_NULL,
    'device_id': _TEXT_OR_NULL,
    'cargo_id': _TEXT_OR_NULL,
    'online': _BOOL_OR_NULL,
    'ready': _BOOL_OR_NULL,
    'timer_id': _TEXT_OR_NULL,
    'generation': Field(_integer(0), nullable=True),
    'accepted': _BOOL_OR_NULL,
    'nav_result': Field(_one_of(('SUCCEEDED', 'FAILED', 'CANCELED')), nullable=True),
    'status': _INT8_OR_NULL,
    'has_result': _BOOL_OR_NULL,
    'code': Field(_integer(0, 255), nullable=True),
    'return_code': _INT8_OR_NULL,
    'detail': _TEXT_OR_NULL,
}

# 每类先是必填字段，再是可为 null 的字段；category 和 unavailable 各类都有，不写在表里
_ITEMS = {
    'KERNEL_OP': {
        'op_id': _TEXT, 'order_id': _TEXT, 'op_type': Field(_one_of(_OP_TYPES)),
        'status': Field(_one_of(('ISSUED', 'UNDETERMINED', 'ABANDONED'))), 'device_id': _TEXT,
    },
    'SHELL_OP': {
        'op_id': _TEXT, 'order_id': _TEXT, 'device_id': _TEXT,
        'command': Field(_one_of(_COMMANDS)),
        'send_state': Field(_one_of((
            'WAITING_ACCEPTANCE', 'ACCEPTED_NO_RESULT', 'CALLED_UNKNOWN', 'PENDING_SUBSTITUTE',
            'NOT_SENT_SHUTDOWN', 'NOT_SENT_STOPPED'))),
    },
    'LATE_RESULT': {
        'op_id': _TEXT, 'order_id': _TEXT, 'device_id': _TEXT,
        'after': Field(_one_of(('STOP', 'SHUTDOWN', 'STOP_AND_SHUTDOWN'))),
        **_ACTION_RESULT,
    },
    'CANCEL': {
        'op_id': _TEXT, 'order_id': _TEXT, 'amr_id': _TEXT, 'intent': _BOOL,
        'attempt': Field(_one_of((
            'NONE', 'CALLED_NO_REPLY', 'REPLIED', 'CALL_FAILED', 'NOT_SENT_STOPPED',
            'NOT_SENT_SHUTDOWN'))),
        'return_code': Field(
            _integer(-128, 127), nullable=True, required_if={'attempt': ('REPLIED',)}),
    },
    'EVENT_NOT_HANDED': {'name': Field(_one_of(_EVENTS)), **_FACT_CONTENT},
    'QUEUED_FACT': {'name': Field(_one_of(_FACTS)), **_FACT_CONTENT},
    'ORDER': {
        'order_id': _TEXT, 'state': Field(_one_of(_ORDER_STATES)), 'cargo_id': _TEXT,
        'cargo_location': Field(_one_of(_CARGO_LOCATIONS)), 'source_station': _TEXT,
        'dest_station': _TEXT, 'amr_id': _TEXT, 'waiting_retry': _BOOL,
        'active_op_id': _TEXT_OR_NULL,
    },
    'QUARANTINE': {
        'amr_id': _TEXT, 'quarantine_op_id': _TEXT, 'send_state': Field(_integer(1, 5))},
    'DEVICE_AFTER_STOP': {
        'device_id': _TEXT, 'kernel_online': _BOOL, 'kernel_ready': _BOOL,
        'online': _BOOL_OR_NULL, 'ready': _BOOL_OR_NULL,
    },
    # 状态可能写成 INVALID_<原值>，所以各字段只查是字符串
    'BLOCKED_RECORD': {
        'order_id': _TEXT, 'from_state': _TEXT, 'to_state': _TEXT, 'trigger': _TEXT,
        'trigger_op_id': _TEXT, 'reason': _TEXT,
    },
    'BLOCKED_ALARM': {'order_id': _TEXT, 'reason': _TEXT},
}


# ---------- 检查 ----------

def _unique_object(pairs):
    """解码时逐个对象检查重复键，嵌套对象也会经过这里（06 第 7.2 节）."""
    result = {}
    for key, value in pairs:
        if key in result:
            _fail(repr(key), '同一对象中键重复')
        result[key] = value
    return result


def _decode(line):
    """把一行字节解码成 JSON 对象."""
    if b'\n' in line:
        _fail('整行', '记录内部出现换行')
    if line.startswith(b'\xef\xbb\xbf'):
        _fail('整行', '以 BOM 开头')
    try:
        value = json.loads(line.decode('utf-8'), object_pairs_hook=_unique_object)
    except UnicodeDecodeError:
        _fail('整行', '不是合法 UTF-8')
    except RecursionError:
        _fail('整行', '嵌套过深')
    except ValueError as error:
        # JSON 语法错误，以及整数位数超过解释器的转换上限
        _fail('整行', f'不能按 JSON 解码: {error}')
    if not isinstance(value, dict):
        _fail('整行', '不是 JSON 对象')
    return value


def _check_fields(body, table, prefix='', unavailable=()):
    """字段恰好是表中那些，逐个按规则检查；prefix 是嵌套对象在记录中的位置."""
    for name in table:
        if name not in body:
            _fail(prefix + name, '缺字段')
    for name in body:
        if name not in table:
            _fail(prefix + repr(name), '多出的字段')

    for name, rule in table.items():
        value = body[name]
        path = prefix + name
        if name in unavailable and value is not None:
            _fail(path, '列入了 unavailable，必须为 null')
        # 条件引用的字段在表中靠前，这时已经检查过
        is_required = rule.required_if is not None and all(
            body[other] in allowed for other, allowed in rule.required_if.items())
        if value is None:
            # 读不到的字段写 null 并列入 unavailable；条件要求有值的除外
            if is_required or not (rule.nullable or name in unavailable):
                _fail(path, '不能为 null')
        elif rule.null_unless_required and not is_required:
            _fail(path, '这种情形下必须为 null')
        else:
            rule.check(value, path)


def _find_item_table(body):
    """核实清单条目的字段表随类别而定；同时检查 unavailable 列出的字段名."""
    category = body.get('category')
    if not isinstance(category, str) or category not in _ITEMS:
        _fail('category', '不是核实清单的类别')
    if 'unavailable' not in body:
        _fail('unavailable', '缺字段')
    own = _ITEMS[category]
    _field_names(body['unavailable'], own, 'unavailable')
    return {'category': _TEXT, **own, 'unavailable': _NAMES}


def _check_across_fields(kind, fields, process):
    """同一条记录内字段之间的规则，字段表写不出来的几条."""
    if kind == 'START' and fields['process'] != process:
        _fail('process', f'与写日志的进程不符: {fields["process"]}')
    if (kind == 'SEND_STAGE' and fields['stage'] in _CANCEL_ONLY_STAGES
            and fields['command'] != 'CANCEL_NAV'):
        _fail('stage', f'{fields["stage"]} 只用于 CANCEL_NAV')
    if kind == 'WORLD_INIT':
        for index, item in enumerate(fields['cargo']):
            if item['location'] not in fields['locations']:
                _fail(f'cargo[{index}].location', '不在 locations 中')


def parse_record(line, process):
    """
    检查一行（bytes，不含结尾换行）是不是 process 合法的一条记录.

    process 是 PROCESSES 之一，station_sim 不带工作站编号。不合法时抛出 RecordError。
    """
    if process not in PROCESSES:
        _fail('process', f'不认识的进程: {process!r}')
    body = _decode(line)

    # 公共字段（06 第 7.3 节）取出后，剩下的是种类自己的字段
    for name in ('seq', 'mono_ns', 'run_id', 'kind', 'replaced'):
        if name not in body:
            _fail(name, '缺字段')
    seq, mono_ns, run_id, kind, replaced = (
        body.pop(name) for name in ('seq', 'mono_ns', 'run_id', 'kind', 'replaced'))
    _integer(1)(seq, 'seq')
    _integer(0)(mono_ns, 'mono_ns')
    if not isinstance(kind, str) or kind not in _KINDS[process]:
        _fail('kind', f'{process} 没有这种记录')
    if run_id is None:
        # 设备在绑定之前写 null；编排节点的记录和绑定记录必须有值
        if process == 'wcs_server' or kind == 'BIND':
            _fail('run_id', '不能为 null')
    elif not isinstance(run_id, str) or not is_run_id(run_id):
        _fail('run_id', '应是 32 位小写十六进制')

    unavailable = ()
    table = _KINDS[process][kind]
    if kind == 'VERIFY_ITEM':
        table = _find_item_table(body)
        unavailable = body['unavailable']
    _field_names(replaced, table, 'replaced')
    _check_fields(body, table, unavailable=unavailable)
    _check_across_fields(kind, body, process)
    return Record(seq, mono_ns, run_id, kind, replaced, body)
