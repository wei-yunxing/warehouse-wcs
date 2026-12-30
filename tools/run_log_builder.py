"""
只供测试使用：构造一次正常运行的核对日志.

一张订单把 CARGO-01 从 STATION_A 运到 STATION_B 并完成，没有取消和重试。四份日志
（wcs_server、sim_world、两个工作站）都完整，彼此也对得上。

记录是普通的字典，测试取出某份日志的列表，改一处，再用 encode_log 或 write_run 写出。
"""

import copy
import json
import os

RUN_ID = '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b'
ORDER_ID = 'ORD-000001'
CARGO_ID = 'CARGO-01'
AMR_ID = 'robot1'
SOURCE = 'STATION_A'
DEST = 'STATION_B'

_START_NS = 5_000_000_000
_STEP_NS = 1_000_000


def make_record(kind, mono_ns, run_id=RUN_ID, **fields):
    """一条记录，键的次序与 06 第 7 节相同；序号由 fill_counts 填."""
    return {
        'seq': 0, 'mono_ns': mono_ns, 'run_id': run_id, 'kind': kind, 'replaced': [], **fields}


def fill_counts(records):
    """
    返回副本，其中的序号、END.total、VERIFY_END.items 按实际的位置和条数填好.

    END.total 等于 END 自己的序号（04 第 8 节），所以 END 之后再加记录时它不变。
    """
    filled = copy.deepcopy(records)
    items = 0
    for seq, record in enumerate(filled, 1):
        record['seq'] = seq
        if record['kind'] == 'VERIFY_BEGIN':
            items = 0
        elif record['kind'] == 'VERIFY_ITEM':
            items += 1
        elif record['kind'] == 'VERIFY_END':
            record['items'] = items
        elif record['kind'] == 'END':
            record['total'] = seq
    return filled


def encode_log(records, auto_counts=True):
    """编码成主文件的内容；auto_counts 为 False 时序号和条数照原样写."""
    if auto_counts:
        records = fill_counts(records)
    return b''.join(
        json.dumps(record, ensure_ascii=False, separators=(',', ':')).encode('utf-8') + b'\n'
        for record in records)


def write_run(directory, logs, auto_counts=True):
    """把各份日志写进已有的目录，每份都带提交标记；logs 是 {进程名: 记录列表}."""
    for name, records in logs.items():
        with open(os.path.join(directory, f'{name}.jsonl'), 'wb') as file:
            file.write(encode_log(records, auto_counts))
        with open(os.path.join(directory, f'{name}.committed'), 'wb'):
            pass


class _Recorder:
    """按发生的先后追加记录，各进程共用一个时钟."""

    def __init__(self):
        self.logs = {}
        self.now = _START_NS
        # 编排节点一开始就有运行编号，设备绑定之后才有
        self._bound = {'wcs_server'}

    def write(self, name, kind, **fields):
        self.now += _STEP_NS
        if kind == 'BIND':
            self._bound.add(name)
        run_id = RUN_ID if name in self._bound else None
        self.logs.setdefault(name, []).append(make_record(kind, self.now, run_id, **fields))

    def bind_once(self, name):
        if name not in self._bound:
            self.write(name, 'BIND')


def build_normal_run():
    """返回 {进程名: 记录列表}，序号和条数已经填好."""
    recorder = _Recorder()
    _write_startup(recorder)

    nav_source = f'{ORDER_ID}-01-NAV_SOURCE'
    load = f'{ORDER_ID}-02-LOAD'
    nav_dest = f'{ORDER_ID}-03-NAV_DEST'
    unload = f'{ORDER_ID}-04-UNLOAD'

    # 每处理完一个事件，先写这一批命令，再写快照（04 第 8 节“取样时点”）
    _send_nav(recorder, nav_source, 'NAV_SOURCE', SOURCE)
    _snapshot(
        recorder, 'OrderSubmitted', None,
        _order('TO_SOURCE', 'SOURCE', nav_source, 'NAV_SOURCE'))
    _finish_nav(recorder, nav_source)

    _send_transfer(recorder, load, 'LOAD', SOURCE, SOURCE, AMR_ID)
    _snapshot(recorder, 'NavFinished', nav_source, _order('LOADING', 'SOURCE', load, 'LOAD'))
    _finish_transfer(recorder, load, 'LOAD', SOURCE, SOURCE, AMR_ID)

    _send_nav(recorder, nav_dest, 'NAV_DEST', DEST)
    _snapshot(
        recorder, 'StationFinished', load, _order('TO_DEST', 'AMR', nav_dest, 'NAV_DEST'))
    _finish_nav(recorder, nav_dest)

    _send_transfer(recorder, unload, 'UNLOAD', DEST, AMR_ID, DEST)
    _snapshot(recorder, 'NavFinished', nav_dest, _order('UNLOADING', 'AMR', unload, 'UNLOAD'))
    _finish_transfer(recorder, unload, 'UNLOAD', DEST, AMR_ID, DEST)

    # 刚完成的订单也在快照中，这时已经不持有车辆（06 第 7.4 节）
    _snapshot(
        recorder, 'StationFinished', unload,
        _order('COMPLETED', 'DEST', unload, 'UNLOAD', amr_id='', active_op_status='SUCCEEDED'))

    _write_shutdown(recorder)
    return {name: fill_counts(records) for name, records in recorder.logs.items()}


def _write_startup(recorder):
    recorder.write('wcs_server', 'START', process='wcs_server', station_id=None)
    recorder.write('wcs_server', 'DEVICES', stations=[SOURCE, DEST], amrs=[AMR_ID])
    recorder.write('sim_world', 'START', process='sim_world', station_id=None)
    recorder.write(
        'sim_world', 'WORLD_INIT', locations=[SOURCE, DEST, AMR_ID],
        cargo=[{'replaced': [], 'cargo_id': CARGO_ID, 'location': SOURCE}])
    for station_id in (SOURCE, DEST):
        recorder.write(
            f'station_sim.{station_id}', 'START', process='station_sim', station_id=station_id)
    # 第一轮轮询看到三台设备上线，每台两个事件，每个事件处理完取一次样
    for _ in (AMR_ID, SOURCE, DEST):
        for event in ('DeviceOnline', 'DeviceReadyChanged'):
            _snapshot(recorder, event, None)


def _write_shutdown(recorder):
    shutdown_ns = recorder.now
    recorder.write(
        'wcs_server', 'VERIFY_BEGIN', shutdown_mono_ns=shutdown_ns, stopped=False,
        first_reason=None)
    recorder.write('wcs_server', 'VERIFY_END', items=0)
    for name in list(recorder.logs):
        recorder.write(name, 'END', total=0)


def _order(state, cargo_location, op_id, op_type, amr_id=AMR_ID, active_op_status='ISSUED'):
    return {
        'replaced': [], 'order_id': ORDER_ID, 'state': state, 'cargo_id': CARGO_ID,
        'cargo_location': cargo_location, 'source_station': SOURCE, 'dest_station': DEST,
        'amr_id': amr_id, 'active_op_id': op_id, 'active_op_type': op_type,
        'active_op_status': active_op_status}


def _snapshot(recorder, event, event_op_id, *orders):
    recorder.write(
        'wcs_server', 'SNAPSHOT', event=event, event_op_id=event_op_id, orders=list(orders),
        quarantined=[])


def _send(recorder, op_id, command, **target):
    recorder.write(
        'wcs_server', 'SEND_BEGIN', op_id=op_id, command=command, cancel_source=None,
        order_id=ORDER_ID, amr_id=AMR_ID, **target)
    recorder.write('wcs_server', 'SEND_STAGE', op_id=op_id, command=command, stage='CALLED')


def _send_nav(recorder, op_id, op_type, to_location):
    _send(
        recorder, op_id, 'SEND_NAV', station_id=None, op_type=op_type, cargo_id=None,
        from_location=None, to_location=to_location)


def _finish_nav(recorder, op_id):
    recorder.write('wcs_server', 'GOAL_RESPONSE', op_id=op_id, accepted=True)
    recorder.write(
        'wcs_server', 'RAW_RESULT', op_id=op_id, action='NAVIGATE', status=4, has_result=None,
        code=None, detail=None)


def _send_transfer(recorder, op_id, op_type, station_id, from_location, to_location):
    _send(
        recorder, op_id, 'SEND_STATION_OP', station_id=station_id, op_type=op_type,
        cargo_id=CARGO_ID, from_location=from_location, to_location=to_location)


def _finish_transfer(recorder, op_id, op_type, station_id, from_location, to_location):
    """工作站收到目标、请求移货、答复结果，到编排节点收到结果为止."""
    station = f'station_sim.{station_id}'
    goal = {
        'order_id': ORDER_ID, 'op_type': op_type, 'cargo_id': CARGO_ID, 'amr_id': AMR_ID}
    move = {
        'cargo_id': CARGO_ID, 'from_location': from_location, 'to_location': to_location}
    recorder.write('wcs_server', 'GOAL_RESPONSE', op_id=op_id, accepted=True)
    # 收到目标的记录在绑定之前写（06 第 7.4 节）
    recorder.write(station, 'GOAL_RECEIVED', op_id=op_id, request_run_id=RUN_ID, **goal)
    recorder.bind_once(station)
    recorder.write(station, 'EXEC_START', op_id=op_id, **goal)
    recorder.write(station, 'TRANSFER_CALL', op_id=op_id, call_no=1, **move)
    recorder.bind_once('sim_world')
    recorder.write(
        'sim_world', 'TRANSFER_FIRST', op_id=op_id, **move, result='MOVED', detail='')
    # 1 是 MOVED，按 TransferCargo 的取值（06 第 7.4 节）
    recorder.write(station, 'TRANSFER_REPLY', op_id=op_id, call_no=1, result=1, detail='')
    recorder.write(station, 'RESULT', op_id=op_id, code='SUCCEEDED', detail='')
    recorder.write(
        'wcs_server', 'RAW_RESULT', op_id=op_id, action='STATION', status=4, has_result=True,
        code=0, detail='')
