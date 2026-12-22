"""
sim_world 写进核对日志的各种记录（06 第 7.4 节）.

每个函数返回种类名和字段字典，字段按 06 的顺序排列。
BIND 和 END 的内容由写日志的一方自己决定，不在这里。
"""

from wcs_sim_py.check_log_encoding import replace_surrogates

# 首次判定和重放的结论相同：重放只返回原来的结论（04 第 4.7 节）。
_DECISION_RESULTS = ('MOVED', 'NOT_MOVED')
_REJECT_RESULTS = ('REJECTED_RUN_ID', 'REJECTED_CONFLICT')


def make_start():
    """第一条记录：说明这份日志属于哪个进程."""
    return 'START', {'process': 'sim_world', 'station_id': None}


def make_world_init(locations, cargo):
    """
    世界初值：全部已知位置，以及每件货物的初始位置.

    locations 是位置编号，cargo 是带 cargo_id 和 location 的货物（device_config.Cargo）。
    """
    cargo_fields = []
    for item in sorted(cargo, key=_get_cargo_sort_key):
        cargo_fields.append({'cargo_id': item.cargo_id, 'location': item.location})
    return 'WORLD_INIT', {
        'locations': sorted(locations, key=_get_sort_key),
        'cargo': cargo_fields,
    }


def make_transfer_first(op_id, cargo_id, from_location, to_location, result, detail):
    """首次判定；result 不是 MOVED、NOT_MOVED 时抛 ValueError."""
    _check_result('TRANSFER_FIRST', result, _DECISION_RESULTS)
    return 'TRANSFER_FIRST', {
        'op_id': op_id,
        'cargo_id': cargo_id,
        'from_location': from_location,
        'to_location': to_location,
        'result': result,
        'detail': detail,
    }


def make_transfer_replay(op_id, cargo_id, from_location, to_location, result, first_seq):
    """重放；first_seq 是所引用首次判定的序号，result 不合法时抛 ValueError."""
    _check_result('TRANSFER_REPLAY', result, _DECISION_RESULTS)
    return 'TRANSFER_REPLAY', {
        'op_id': op_id,
        'cargo_id': cargo_id,
        'from_location': from_location,
        'to_location': to_location,
        'result': result,
        'first_seq': first_seq,
    }


def make_transfer_reject(
        op_id, request_run_id, cargo_id, from_location, to_location, result, detail):
    """拒绝；request_run_id 是请求带的原值，result 不合法时抛 ValueError."""
    _check_result('TRANSFER_REJECT', result, _REJECT_RESULTS)
    return 'TRANSFER_REJECT', {
        'op_id': op_id,
        'request_run_id': request_run_id,
        'cargo_id': cargo_id,
        'from_location': from_location,
        'to_location': to_location,
        'result': result,
        'detail': detail,
    }


def _check_result(kind, result, allowed):
    """结论写错种类是程序错误，不能写进日志再等核对时发现."""
    if result not in allowed:
        raise ValueError(f'{kind} 的 result 不能是 {result!r}')


def _get_sort_key(text):
    """按写出的值排序：替换代理码位可能改变先后，日志里看到的顺序必须是对的."""
    cleaned, _ = replace_surrogates(text)
    return cleaned


def _get_cargo_sort_key(item):
    """货物按编号排序."""
    return _get_sort_key(item.cargo_id)
