"""
check_log_format.py 的测试.

正常样本照写入方单元测试中断言的整行写出（src 下 wcs_server、wcs_sim、wcs_sim_py 的测试），
不从检查器的字段表推导，两边一起写错时才查得出。除 06 第 7.2 节的示例从规格文件读取外，
不读其他文件，也不读真实日志。
"""

import copy
import json
from pathlib import Path
import re
import unittest

import check_log_format
from check_log_format import parse_record
from check_log_format import Record
from check_log_format import RecordError

DATA_MODEL_PATH = Path(__file__).resolve().parent.parent / 'docs' / '06_data_model.md'

RUN_ID = '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b'


def server_line(kind, fields, seq=1, mono_ns=2):
    """按 wcs_server 写入方测试的 make_line 拼出一行."""
    return (
        f'{{"seq":{seq},"mono_ns":{mono_ns},"run_id":"{RUN_ID}",'
        f'"kind":"{kind}","replaced":[],{fields}}}')


def station_line(kind, fields):
    """按 station_sim 写入方测试的 make_line 拼出一行：没有绑定，run_id 为 null."""
    return f'{{"seq":1,"mono_ns":2,"run_id":null,"kind":"{kind}","replaced":[],{fields}}}'


def sim_line(seq, kind, fields, run_id=RUN_ID):
    """按 sim_world 写入方测试的 make_line 拼出一行."""
    run_id_text = 'null' if run_id is None else f'"{run_id}"'
    return (
        f'{{"seq":{seq},"mono_ns":{999 + seq},"run_id":{run_id_text},'
        f'"kind":"{kind}","replaced":[]{fields}}}')


def item_line(fields):
    return server_line('VERIFY_ITEM', fields)


def fact_line(category, name, unavailable='', **values):
    """核实清单中带事实内容的条目；没有给出的字段是 null."""
    names = (
        'op_id', 'order_id', 'device_id', 'cargo_id', 'online', 'ready', 'timer_id',
        'generation', 'accepted', 'nav_result', 'status', 'has_result', 'code', 'return_code',
        'detail')
    assert set(values) <= set(names)
    content = ','.join(f'"{key}":{values.get(key, "null")}' for key in names)
    return item_line(
        f'"category":"{category}","name":"{name}",{content},"unavailable":[{unavailable}]')


SIM_TRANSFER = (
    ',"op_id":"OP-1","cargo_id":"CARGO-01","from_location":"STATION_A","to_location":"robot1"')

STATION_GOAL = '"order_id":"ORDER-1","op_type":"LOAD","cargo_id":"CARGO-1","amr_id":"AMR-1"'

# 样本名 → (进程, 整行)。样本名以“进程 种类”开头，核实清单以类别开头。
SAMPLES = {
    # wcs_server/test/test_check_log.cpp
    'wcs_server START': ('wcs_server', (
        f'{{"seq":1,"mono_ns":1000,"run_id":"{RUN_ID}",'
        '"kind":"START","replaced":[],"process":"wcs_server","station_id":null}')),
    'wcs_server END': ('wcs_server', (
        f'{{"seq":3,"mono_ns":1002,"run_id":"{RUN_ID}",'
        '"kind":"END","replaced":[],"total":3}')),
    # wcs_server/test/test_check_log_records.cpp
    'DEVICES': ('wcs_server', server_line(
        'DEVICES',
        '"stations":["STATION_A","STATION_B","STATION_C"],"amrs":["robot1","robot2"]')),
    'SEND_BEGIN': ('wcs_server', server_line(
        'SEND_BEGIN',
        '"op_id":"OP-1","command":"SEND_STATION_OP","cancel_source":null,'
        '"order_id":"ORDER-1","amr_id":"AMR-1","station_id":"STATION-1","op_type":"LOAD",'
        '"cargo_id":"CARGO-1","from_location":"STATION-1","to_location":"AMR-1"')),
    'SEND_STAGE': ('wcs_server', server_line(
        'SEND_STAGE', '"op_id":"OP-1","command":"SEND_NAV","stage":"CALLED"')),
    'GOAL_RESPONSE': ('wcs_server', server_line(
        'GOAL_RESPONSE', '"op_id":"OP-1","accepted":true')),
    'CANCEL_REPLY': ('wcs_server', server_line(
        'CANCEL_REPLY', '"op_id":"OP-1","return_code":0,"detail":"返回的目标列表不含该目标"')),
    'RAW_RESULT STATION': ('wcs_server', server_line(
        'RAW_RESULT',
        '"op_id":"OP-1","action":"STATION","status":4,"has_result":true,"code":3,'
        '"detail":"DETAIL-1"')),
    'RAW_RESULT 没有结果体': ('wcs_server', server_line(
        'RAW_RESULT',
        '"op_id":"OP-1","action":"STATION","status":6,"has_result":false,"code":null,'
        '"detail":null')),
    'RAW_RESULT NAVIGATE': ('wcs_server', server_line(
        'RAW_RESULT',
        '"op_id":"OP-1","action":"NAVIGATE","status":4,"has_result":null,"code":null,'
        '"detail":null')),
    # wcs_server/test/test_check_log_snapshot.cpp
    'SNAPSHOT 事件带操作号': ('wcs_server', server_line(
        'SNAPSHOT',
        '"event":"NavFinished","event_op_id":"ORD-000001-01-NAV_SOURCE","orders":['
        '{"replaced":[],"order_id":"ORD-000001","state":"LOADING","cargo_id":"cargo_1",'
        '"cargo_location":"SOURCE","source_station":"station_1","dest_station":"station_2",'
        '"amr_id":"robot1","active_op_id":"ORD-000001-02-LOAD","active_op_type":"LOAD",'
        '"active_op_status":"ISSUED"}],"quarantined":[]')),
    'SNAPSHOT 带隔离车辆': ('wcs_server', server_line(
        'SNAPSHOT',
        '"event":"DeviceReadyChanged","event_op_id":null,"orders":[{"replaced":["cargo_id"],'
        '"order_id":"ORDER-1","state":"TO_DEST","cargo_id":"C\ufffd",'
        '"cargo_location":"AMR","source_station":"SOURCE-1","dest_station":"DEST-1",'
        '"amr_id":"AMR-1","active_op_id":"OP-1","active_op_type":"NAV_DEST",'
        '"active_op_status":"ISSUED"}],"quarantined":[{"replaced":["quarantine_op_id"],'
        '"amr_id":"AMR-2","quarantine_op_id":"OP-\ufffd"}]')),
    # wcs_server/test/test_check_log_verify.cpp
    'VERIFY_BEGIN 停止受理': ('wcs_server', server_line(
        'VERIFY_BEGIN',
        '"shutdown_mono_ns":123456789,"stopped":true,'
        '"first_reason":"内核报告程序自身错误：首个原因"')),
    'VERIFY_BEGIN 正常': ('wcs_server', server_line(
        'VERIFY_BEGIN', '"shutdown_mono_ns":null,"stopped":false,"first_reason":null')),
    'VERIFY_END': ('wcs_server', server_line('VERIFY_END', '"items":12')),
    'KERNEL_OP': ('wcs_server', item_line(
        '"category":"KERNEL_OP","op_id":"op-1","order_id":"order-1","op_type":"NAV_SOURCE",'
        '"status":"ISSUED","device_id":"device-1","unavailable":[]')),
    'SHELL_OP': ('wcs_server', item_line(
        '"category":"SHELL_OP","op_id":"op-a","order_id":"order-1","device_id":"device-1",'
        '"command":"SEND_NAV","send_state":"WAITING_ACCEPTANCE","unavailable":[]')),
    'LATE_RESULT STATION': ('wcs_server', item_line(
        '"category":"LATE_RESULT","op_id":"op-load","order_id":"order-1",'
        '"device_id":"device-1","after":"SHUTDOWN","action":"STATION","status":6,'
        '"has_result":true,"code":3,"detail":"故障","unavailable":[]')),
    'LATE_RESULT NAVIGATE': ('wcs_server', item_line(
        '"category":"LATE_RESULT","op_id":"op-nav","order_id":"order-1",'
        '"device_id":"device-1","after":"STOP","action":"NAVIGATE","status":4,'
        '"has_result":null,"code":null,"detail":null,"unavailable":[]')),
    'CANCEL 有回包': ('wcs_server', item_line(
        '"category":"CANCEL","op_id":"op-a","order_id":"order-1","amr_id":"device-1",'
        '"intent":true,"attempt":"REPLIED","return_code":2,"unavailable":[]')),
    'CANCEL 调用报错': ('wcs_server', item_line(
        '"category":"CANCEL","op_id":"op-b","order_id":"order-1","amr_id":"device-1",'
        '"intent":true,"attempt":"CALL_FAILED","return_code":null,"unavailable":[]')),
    'EVENT_NOT_HANDED': ('wcs_server', fact_line(
        'EVENT_NOT_HANDED', 'DeviceOnline', device_id='"device-9"', online='true')),
    'QUEUED_FACT': ('wcs_server', fact_line(
        'QUEUED_FACT', 'GoalAccepted', op_id='"op-1"', accepted='true')),
    'ORDER': ('wcs_server', item_line(
        '"category":"ORDER","order_id":"order-5","state":"CANCELING","cargo_id":"cargo-1",'
        '"cargo_location":"SOURCE","source_station":"station-a","dest_station":"station-b",'
        '"amr_id":"","waiting_retry":false,"active_op_id":"op-5","unavailable":[]')),
    'QUARANTINE': ('wcs_server', item_line(
        '"category":"QUARANTINE","amr_id":"amr-1","quarantine_op_id":"op-1","send_state":5,'
        '"unavailable":[]')),
    'DEVICE_AFTER_STOP': ('wcs_server', item_line(
        '"category":"DEVICE_AFTER_STOP","device_id":"amr-1","kernel_online":true,'
        '"kernel_ready":false,"online":false,"ready":true,"unavailable":[]')),
    'BLOCKED_RECORD': ('wcs_server', item_line(
        '"category":"BLOCKED_RECORD","order_id":"order-1","from_state":"TO_SOURCE",'
        '"to_state":"INVALID_99","trigger":"NavFinished","trigger_op_id":"op-1",'
        '"reason":"原因一","unavailable":[]')),
    'BLOCKED_ALARM': ('wcs_server', item_line(
        '"category":"BLOCKED_ALARM","order_id":"order-2","reason":"报警一","unavailable":[]')),
    # wcs_sim/test/test_station_sim_records.cpp
    'station_sim START': ('station_sim', station_line(
        'START', '"process":"station_sim","station_id":"STATION_A"')),
    'GOAL_RECEIVED': ('station_sim', station_line(
        'GOAL_RECEIVED', '"op_id":"OP-1","request_run_id":"RUN-1",' + STATION_GOAL)),
    'REJECT_RUN_ID': ('station_sim', station_line(
        'REJECT_RUN_ID', '"op_id":"OP-1","request_run_id":"RUN-1","detail":"DETAIL-1"')),
    'EXEC_START': ('station_sim', station_line('EXEC_START', '"op_id":"OP-1",' + STATION_GOAL)),
    'TRANSFER_CALL': ('station_sim', station_line(
        'TRANSFER_CALL',
        '"op_id":"OP-1","call_no":3,"cargo_id":"CARGO-1","from_location":"FROM-1",'
        '"to_location":"TO-1"')),
    'TRANSFER_REPLY': ('station_sim', station_line(
        'TRANSFER_REPLY', '"op_id":"OP-1","call_no":3,"result":4,"detail":"DETAIL-1"')),
    'TRANSFER_ERROR': ('station_sim', station_line(
        'TRANSFER_ERROR', '"op_id":"OP-1","call_no":3,"detail":"DETAIL-1"')),
    'RESULT': ('station_sim', station_line(
        'RESULT', '"op_id":"OP-1","code":"SUCCEEDED","detail":"DETAIL-1"')),
    'OLD_RESULT': ('station_sim', station_line(
        'OLD_RESULT', '"op_id":"OP-1","code":"FAILED","detail":"DETAIL-1"')),
    'CONFLICT': ('station_sim', station_line(
        'CONFLICT',
        '"op_id":"OP-1",' + STATION_GOAL + ',"code":"REJECTED","detail":"DETAIL-1"')),
    # wcs_sim/test/test_check_log.cpp
    'station_sim BIND': ('station_sim', (
        f'{{"seq":2,"mono_ns":1001,"run_id":"{RUN_ID}",'
        '"kind":"BIND","replaced":[]}')),
    'station_sim END': ('station_sim', (
        f'{{"seq":4,"mono_ns":1003,"run_id":"{RUN_ID}",'
        '"kind":"END","replaced":[],"total":4}')),
    # wcs_sim_py/test/test_sim_world_startup.py
    'sim_world START': ('sim_world', sim_line(
        1, 'START', ',"process":"sim_world","station_id":null', run_id=None)),
    'WORLD_INIT': ('sim_world', sim_line(
        2, 'WORLD_INIT',
        ',"locations":["STATION_A","STATION_B","robot1"],"cargo":['
        '{"replaced":[],"cargo_id":"CARGO-01","location":"STATION_A"},'
        '{"replaced":[],"cargo_id":"CARGO-02","location":"STATION_B"}]', run_id=None)),
    # wcs_sim_py/test/test_sim_world_core.py
    'sim_world BIND': ('sim_world', sim_line(3, 'BIND', '')),
    'TRANSFER_FIRST': ('sim_world', sim_line(
        4, 'TRANSFER_FIRST', SIM_TRANSFER + ',"result":"MOVED","detail":""')),
    'TRANSFER_REPLAY': ('sim_world', sim_line(
        6, 'TRANSFER_REPLAY', SIM_TRANSFER + ',"result":"MOVED","first_seq":4')),
    'TRANSFER_REJECT': ('sim_world', sim_line(
        8, 'TRANSFER_REJECT',
        f',"op_id":"OP-1","request_run_id":"{RUN_ID}","cargo_id":"CARGO-01",'
        '"from_location":"STATION_A","to_location":"robot2",'
        '"result":"REJECTED_CONFLICT","detail":"操作号已用于不同内容，本次没有移动"')),
    # wcs_sim_py/test/test_check_log.py
    'sim_world END': ('sim_world', sim_line(4, 'END', ',"total":4')),
}

# 把一个字段换成 null 后仍应接受的（样本, 字段）。样本中原本就是 null 的字段也在内。
_DEVICE_SAMPLES_WITHOUT_BINDING = (
    'station_sim START', 'station_sim END', 'GOAL_RECEIVED', 'REJECT_RUN_ID', 'EXEC_START',
    'TRANSFER_CALL', 'TRANSFER_REPLY', 'TRANSFER_ERROR', 'RESULT', 'OLD_RESULT', 'CONFLICT',
    'sim_world START', 'WORLD_INIT', 'TRANSFER_FIRST', 'TRANSFER_REPLAY', 'TRANSFER_REJECT',
    'sim_world END')
_FACT_FIELDS = (
    'op_id', 'order_id', 'device_id', 'cargo_id', 'online', 'ready', 'timer_id', 'generation',
    'accepted', 'nav_result', 'status', 'has_result', 'code', 'return_code', 'detail')
ACCEPTED_WHEN_NULL = {(name, 'run_id') for name in _DEVICE_SAMPLES_WITHOUT_BINDING} | {
    (name, field) for name in ('EVENT_NOT_HANDED', 'QUEUED_FACT') for field in _FACT_FIELDS
} | {
    ('wcs_server START', 'station_id'),
    ('sim_world START', 'station_id'),
    ('SEND_BEGIN', 'cancel_source'),
    ('SEND_BEGIN', 'order_id'),
    ('SEND_BEGIN', 'amr_id'),
    ('SEND_BEGIN', 'station_id'),
    ('SEND_BEGIN', 'op_type'),
    ('SEND_BEGIN', 'cargo_id'),
    ('SEND_BEGIN', 'from_location'),
    ('SEND_BEGIN', 'to_location'),
    ('CANCEL_REPLY', 'detail'),
    ('RAW_RESULT 没有结果体', 'code'),
    ('RAW_RESULT 没有结果体', 'detail'),
    ('RAW_RESULT NAVIGATE', 'has_result'),
    ('RAW_RESULT NAVIGATE', 'code'),
    ('RAW_RESULT NAVIGATE', 'detail'),
    ('SNAPSHOT 带隔离车辆', 'event_op_id'),
    ('VERIFY_BEGIN 停止受理', 'shutdown_mono_ns'),
    ('VERIFY_BEGIN 正常', 'shutdown_mono_ns'),
    ('VERIFY_BEGIN 正常', 'first_reason'),
    ('LATE_RESULT NAVIGATE', 'has_result'),
    ('LATE_RESULT NAVIGATE', 'code'),
    ('LATE_RESULT NAVIGATE', 'detail'),
    ('CANCEL 调用报错', 'return_code'),
    ('ORDER', 'active_op_id'),
    ('DEVICE_AFTER_STOP', 'online'),
    ('DEVICE_AFTER_STOP', 'ready'),
}


def encode(record):
    return json.dumps(record, ensure_ascii=False, separators=(',', ':')).encode('utf-8')


def load(sample):
    """读出样本，返回 (进程, 可以修改的字典)."""
    process, line = SAMPLES[sample]
    return process, json.loads(line)


def field_places(record):
    """列出记录中每个字段的 (路径, 所在字典, 键)，包括对象数组中每一项的字段."""
    places = []
    for name, value in record.items():
        places.append((name, record, name))
        if isinstance(value, list):
            for index, item in enumerate(value):
                if isinstance(item, dict):
                    places.extend((f'{name}[{index}].{key}', item, key) for key in item)
    return places


def wrong_values(value):
    """与原值类型不符的几个取值；没有字段接受小数或对象."""
    if isinstance(value, bool):
        return (1, 'true', 1.5)
    if isinstance(value, int):
        return (True, str(value), 1.5)
    if isinstance(value, str):
        return (7, True, ['x'])
    if isinstance(value, list):
        return ('x', {}, 7)
    return (1.5, {})


class FormatTestCase(unittest.TestCase):

    def accept(self, sample, **changes):
        """改掉样本中的顶层字段后应当通过，返回记录."""
        process, record = load(sample)
        self.assertLessEqual(set(changes), set(record))
        record.update(changes)
        return parse_record(encode(record), process)

    def reject(self, sample, path, **changes):
        """改掉样本中的顶层字段后应当被拒绝，说明指向 path."""
        process, record = load(sample)
        self.assertLessEqual(set(changes), set(record))
        record.update(changes)
        return self.reject_line(encode(record), process, path)

    def reject_line(self, line, process, path):
        with self.assertRaises(RecordError) as caught:
            parse_record(line, process)
        message = str(caught.exception)
        self.assertTrue(message.startswith(f'{path}: '), message)
        return message

    def changed_line(self, sample, old, new):
        """把样本行中唯一的一段文字换掉."""
        line = SAMPLES[sample][1]
        self.assertEqual(line.count(old), 1, old)
        return line.replace(old, new).encode('utf-8')

    def changed_item(self, sample, array, **changes):
        """修改样本中对象数组第一项的字段，返回 (行, 进程)."""
        process, record = load(sample)
        record[array][0].update(changes)
        return encode(record), process


class SampleTest(FormatTestCase):

    def test_every_sample_returns_all_parts(self):
        for name, (process, line) in SAMPLES.items():
            with self.subTest(sample=name):
                expected = json.loads(line)
                self.assertEqual(
                    parse_record(line.encode('utf-8'), process),
                    Record(
                        expected.pop('seq'), expected.pop('mono_ns'), expected.pop('run_id'),
                        expected.pop('kind'), expected.pop('replaced'), expected))

    def test_every_kind_and_category_has_a_sample(self):
        records = [(process, json.loads(line)) for process, line in SAMPLES.values()]
        kinds = {(process, record['kind']) for process, record in records}
        categories = {record['category'] for _, record in records if 'category' in record}
        self.assertEqual(kinds, {
            (process, kind)
            for process, table in check_log_format._KINDS.items() for kind in table})
        self.assertEqual(categories, set(check_log_format._ITEMS))

    def test_spec_examples(self):
        text = DATA_MODEL_PATH.read_text(encoding='utf-8')
        block = re.search(r'### 7\.2 编码.*?```text\n(.*?)```', text, re.DOTALL).group(1)
        lines = [line.encode('utf-8') for line in block.split('\n') if line]
        run_id = '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b'
        expected = [
            ('station_sim', Record(
                1, 5000000000, None, 'START', [],
                {'process': 'station_sim', 'station_id': 'STATION_A'})),
            ('station_sim', Record(
                2, 5000000100, None, 'GOAL_RECEIVED', ['request_run_id'],
                {
                    'op_id': 'ORD-000001-02-LOAD', 'request_run_id': 'ab\t\x01\ufffd',
                    'order_id': 'ORD-000001', 'op_type': 'LOAD', 'cargo_id': 'CARGO-01',
                    'amr_id': 'robot1'})),
            ('sim_world', Record(
                7, 9000000000, run_id, 'TRANSFER_FIRST', [],
                {
                    'op_id': 'ORD-000001-02-LOAD', 'cargo_id': 'CARGO-01',
                    'from_location': 'STATION_A', 'to_location': 'robot1',
                    'result': 'NOT_MOVED',
                    'detail': '货物不在来源位置，实际在 "STATION_B"\n'})),
            ('wcs_server', Record(
                12, 9000000500, run_id, 'RAW_RESULT', [],
                {
                    'op_id': 'ORD-000002-02-LOAD', 'action': 'STATION', 'status': -1,
                    'has_result': False, 'code': None, 'detail': None})),
            ('wcs_server', Record(
                20, 9000000900, run_id, 'SNAPSHOT', [],
                {
                    'event': 'StationFinished', 'event_op_id': 'ORD-000001-02-LOAD',
                    'orders': [{
                        'replaced': [], 'order_id': 'ORD-000001', 'state': 'TO_DEST',
                        'cargo_id': 'CARGO-01', 'cargo_location': 'AMR',
                        'source_station': 'STATION_A', 'dest_station': 'STATION_B',
                        'amr_id': 'robot1', 'active_op_id': 'ORD-000001-03-NAV_DEST',
                        'active_op_type': 'NAV_DEST', 'active_op_status': 'ISSUED'}],
                    'quarantined': []})),
        ]
        self.assertEqual(len(lines), len(expected))
        for line, (process, record) in zip(lines, expected):
            with self.subTest(seq=record.seq):
                self.assertEqual(parse_record(line, process), record)


class GeneratedRejectionTest(FormatTestCase):
    """逐个样本、逐个字段改坏，包括对象数组中的字段."""

    def variants(self):
        """对每个样本的每个字段给出 (样本名, 进程, 记录副本, 路径, 所在字典, 键)."""
        for name in SAMPLES:
            process, record = load(name)
            for index in range(len(field_places(record))):
                duplicate = copy.deepcopy(record)
                path, holder, key = field_places(duplicate)[index]
                yield name, process, duplicate, path, holder, key

    def test_missing_field(self):
        for name, process, record, path, holder, key in self.variants():
            with self.subTest(sample=name, field=path):
                del holder[key]
                self.reject_line(encode(record), process, path)

    def test_extra_field(self):
        for name in SAMPLES:
            process, record = load(name)
            record['extra'] = 1
            with self.subTest(sample=name):
                self.reject_line(encode(record), process, "'extra'")
        for sample, array in (
                ('SNAPSHOT 带隔离车辆', 'orders'), ('SNAPSHOT 带隔离车辆', 'quarantined'),
                ('WORLD_INIT', 'cargo')):
            with self.subTest(sample=sample, array=array):
                line, process = self.changed_item(sample, array, extra=1)
                self.reject_line(line, process, f"{array}[0].'extra'")

    def test_wrong_type(self):
        for name, process, record, path, holder, key in self.variants():
            for value in wrong_values(holder[key]):
                with self.subTest(sample=name, field=path, value=value):
                    holder[key] = value
                    with self.assertRaises(RecordError) as caught:
                        parse_record(encode(record), process)
                    self.assertIn(key, str(caught.exception))

    def test_null(self):
        accepted = set()
        for name, process, record, path, holder, key in self.variants():
            holder[key] = None
            try:
                parse_record(encode(record), process)
            except RecordError as error:
                self.assertIn(key, str(error), f'{name} {path}')
            else:
                accepted.add((name, path))
        self.assertEqual(accepted, ACCEPTED_WHEN_NULL)


class LineTest(FormatTestCase):
    """整行的编码、重复键、数值和字符（06 第 7.2 节）."""

    def test_accepts_other_layouts(self):
        process, record = load('GOAL_RECEIVED')
        expected = parse_record(encode(record), process)
        spaced = json.dumps(record, ensure_ascii=False).encode('utf-8')
        reordered = encode(dict(reversed(list(record.items()))))
        for line in (spaced, reordered, b' ' + encode(record) + b'\t'):
            with self.subTest(line=line):
                self.assertEqual(parse_record(line, process), expected)

    def test_accepts_unicode_escapes(self):
        line = self.changed_line('REJECT_RUN_ID', '"DETAIL-1"', r'"\u4e2d\ud83d\ude00"')
        self.assertEqual(parse_record(line, 'station_sim').fields['detail'], '中\U0001f600')

    def test_rejects_bad_line(self):
        good = SAMPLES['wcs_server END'][1].encode('utf-8')
        cases = {
            '整行: 记录内部出现换行': good.replace(b',', b',\n', 1),
            '整行: 以 BOM 开头': b'\xef\xbb\xbf' + good,
            '整行: 不是合法 UTF-8': good.replace(b'END', b'EN\xff'),
            '整行: 嵌套过深': b'[' * 100000,
            '整行: 不是 JSON 对象': b'[]',
        }
        for message, line in cases.items():
            with self.subTest(message=message):
                self.assertEqual(self.reject_line(line, 'wcs_server', '整行'), message)

    def test_rejects_non_json(self):
        good = SAMPLES['wcs_server END'][1].encode('utf-8')
        # UTF-8 编码的代理码位（ED A0 80）也不是合法 UTF-8
        lines = (
            b'', good + b'{}', good + b'x', good[:-1], good.replace(b'END', b'\xed\xa0\x80'),
            good.replace(b'END', b'E\x01D'))
        for line in lines:
            with self.subTest(line=line):
                self.reject_line(line, 'wcs_server', '整行')

    def test_rejects_number_and_null_as_line(self):
        for line in (b'1', b'null', b'"text"'):
            with self.subTest(line=line):
                self.reject_line(line, 'wcs_server', '整行')

    def test_deeply_nested_value_is_record_error(self):
        line = self.changed_line(
            'wcs_server END', '"END"', '[' * 500 + ']' * 500)
        self.reject_line(line, 'wcs_server', 'kind')

    def test_rejects_duplicate_key(self):
        self.assertEqual(
            self.reject_line(b'{"a":1,"a":1}', 'wcs_server', "'a'"),
            "'a': 同一对象中键重复")

    def test_rejects_duplicate_key_in_nested_object(self):
        line = self.changed_line(
            'SNAPSHOT 带隔离车辆', '"order_id":"ORDER-1",',
            '"order_id":"ORDER-1","order_id":"ORDER-1",')
        self.reject_line(line, 'wcs_server', "'order_id'")

    def test_integer_forms(self):
        line = self.changed_line('wcs_server END', '"mono_ns":1002', '"mono_ns":-0')
        record = parse_record(line, 'wcs_server')
        self.assertIs(type(record.mono_ns), int)
        self.assertEqual(record.mono_ns, 0)
        for text in ('1.0', '1e0', 'true', 'NaN', 'Infinity', '-Infinity'):
            with self.subTest(text=text):
                line = self.changed_line('wcs_server END', '"total":3', f'"total":{text}')
                self.assertEqual(
                    self.reject_line(line, 'wcs_server', 'total'), 'total: 应是整数')

    def test_rejects_huge_integer(self):
        line = self.changed_line('wcs_server END', '"total":3', '"total":' + '9' * 5000)
        self.reject_line(line, 'wcs_server', '整行')

    def test_accepts_original_replacement_character(self):
        record = self.accept('RESULT', detail='\ufffd')
        self.assertEqual(record.fields['detail'], '\ufffd')

    def test_rejects_lone_surrogate(self):
        cases = (
            ('RESULT', '"DETAIL-1"', r'"\ud800"', 'detail'),
            ('DEVICES', '"robot2"', r'"\udfff"', 'amrs[1]'),
            ('SNAPSHOT 带隔离车辆', '"SOURCE-1"', r'"\ud800"', 'orders[0].source_station'),
            ('RESULT', '"replaced":[]', r'"replaced":["\ud800"]', 'replaced[0]'),
        )
        for sample, old, new, path in cases:
            with self.subTest(path=path):
                line = self.changed_line(sample, old, new)
                self.assertEqual(
                    self.reject_line(line, SAMPLES[sample][0], path), f'{path}: 含单独的代理码位')


class CommonFieldTest(FormatTestCase):

    def test_kind_belongs_to_process(self):
        cases = (('sim_world', 'RESULT'), ('station_sim', 'SNAPSHOT'),
                 ('wcs_server', 'BIND'), ('wcs_server', 'LOG_FAILURE'))
        for process, kind in cases:
            with self.subTest(process=process, kind=kind):
                record = json.loads(SAMPLES['RESULT'][1])
                record.update(kind=kind, run_id=RUN_ID)
                self.assertEqual(
                    self.reject_line(encode(record), process, 'kind'),
                    f'kind: {process} 没有这种记录')

    def test_unknown_process(self):
        line = SAMPLES['RESULT'][1].encode('utf-8')
        self.reject_line(line, 'station_sim.STATION_A', 'process')

    def test_seq_and_mono_ns_ranges(self):
        self.assertEqual(self.accept('wcs_server END', seq=1, mono_ns=0).seq, 1)
        self.assertEqual(
            self.reject('wcs_server END', 'seq', seq=0), 'seq: 超出取值范围: 0')
        self.reject('wcs_server END', 'mono_ns', mono_ns=-1)

    def test_run_id_format(self):
        self.assertIsNone(self.accept('RESULT', run_id=None).run_id)
        self.assertEqual(self.accept('RESULT', run_id=RUN_ID).run_id, RUN_ID)
        for text in (RUN_ID.upper(), RUN_ID[:31], RUN_ID + '0', 'g' + RUN_ID[1:], ''):
            with self.subTest(text=text):
                self.assertEqual(
                    self.reject('RESULT', 'run_id', run_id=text),
                    'run_id: 应是 32 位小写十六进制')

    def test_run_id_required(self):
        for sample in ('wcs_server END', 'station_sim BIND', 'sim_world BIND'):
            with self.subTest(sample=sample):
                self.assertEqual(
                    self.reject(sample, 'run_id', run_id=None), 'run_id: 不能为 null')

    def test_replaced_names(self):
        self.assertEqual(self.accept('RESULT', replaced=['op_id']).replaced, ['op_id'])
        for names in (['不存在的字段'], ['op_id', 'op_id'], ['seq'], ['replaced'], ['cargo_id']):
            with self.subTest(names=names):
                self.reject('RESULT', 'replaced', replaced=names)

    def test_replaced_names_in_nested_object(self):
        line, process = self.changed_item(
            'SNAPSHOT 带隔离车辆', 'orders', replaced=['order_id'])
        parse_record(line, process)
        line, process = self.changed_item('SNAPSHOT 带隔离车辆', 'orders', replaced=['event'])
        self.reject_line(line, process, 'orders[0].replaced')


class ArrayTest(FormatTestCase):

    def test_order_of_items_is_not_checked(self):
        self.accept('DEVICES', stations=['B', 'A'], amrs=[])
        _, record = load('WORLD_INIT')
        self.accept('WORLD_INIT', cargo=record['cargo'][::-1])

    def test_rejects_duplicate_strings(self):
        for sample, field in (('DEVICES', 'stations'), ('DEVICES', 'amrs'),
                              ('WORLD_INIT', 'locations'), ('KERNEL_OP', 'unavailable')):
            with self.subTest(field=field):
                value = ['op_id'] if field == 'unavailable' else ['STATION_A', 'STATION_B']
                self.assertEqual(
                    self.reject(sample, field, **{field: value + value[:1]}),
                    f'{field}: 有重复项')

    def test_rejects_objects_with_same_id(self):
        cases = (
            ('WORLD_INIT', 'cargo', 'cargo_id', {'location': 'robot1'}),
            ('SNAPSHOT 带隔离车辆', 'orders', 'order_id', {'state': 'QUEUED'}),
            ('SNAPSHOT 带隔离车辆', 'quarantined', 'amr_id', {'quarantine_op_id': 'OP-9'}),
        )
        for sample, array, key, difference in cases:
            with self.subTest(array=array):
                process, record = load(sample)
                second = {**record[array][0], **difference}
                record[array] = [record[array][0], second]
                self.reject_line(encode(record), process, f'{array}[1].{key}')
                second[key] = 'OTHER'
                parse_record(encode(record), process)

    def test_rejects_non_object_item(self):
        self.reject('WORLD_INIT', 'cargo[0]', cargo=['CARGO-01'])

    def test_world_init_location_must_be_known(self):
        line, process = self.changed_item('WORLD_INIT', 'cargo', location='robot1')
        parse_record(line, process)
        line, process = self.changed_item('WORLD_INIT', 'cargo', location='robot2')
        self.assertEqual(
            self.reject_line(line, process, 'cargo[0].location'),
            'cargo[0].location: 不在 locations 中')


class StationTest(FormatTestCase):

    def test_start_process_must_match(self):
        self.accept('wcs_server START', station_id='STATION_A')
        self.assertEqual(
            self.reject('wcs_server START', 'process', process='sim_world'),
            'process: 与写日志的进程不符: sim_world')

    def test_start_station_id_required_for_station_sim(self):
        self.accept('sim_world START', station_id=None)
        self.assertEqual(
            self.reject('station_sim START', 'station_id', station_id=None),
            'station_id: 不能为 null')

    def test_op_type(self):
        for sample in ('GOAL_RECEIVED', 'EXEC_START', 'CONFLICT'):
            for value in ('LOAD', 'UNLOAD', 'INVALID_0', 'INVALID_3', 'INVALID_255'):
                with self.subTest(sample=sample, value=value):
                    self.accept(sample, op_type=value)
            for value in ('INVALID_1', 'INVALID_2', 'INVALID_256', 'INVALID_03', 'INVALID_',
                          'load', 'NAV_SOURCE'):
                with self.subTest(sample=sample, value=value):
                    self.reject(sample, 'op_type', op_type=value)

    def test_result_code(self):
        for value in ('SUCCEEDED', 'REJECTED', 'FAILED', 'FAULT'):
            self.accept('RESULT', code=value)
        for sample in ('RESULT', 'OLD_RESULT', 'CONFLICT'):
            with self.subTest(sample=sample):
                self.reject(sample, 'code', code='succeeded')

    def test_counts_and_reply_value(self):
        self.accept('TRANSFER_CALL', call_no=1)
        self.reject('TRANSFER_CALL', 'call_no', call_no=0)
        self.accept('TRANSFER_REPLY', result=0)
        self.accept('TRANSFER_REPLY', result=255)
        self.reject('TRANSFER_REPLY', 'result', result=256)
        self.reject('TRANSFER_REPLY', 'result', result=-1)
        self.accept('TRANSFER_REPLAY', first_seq=1)
        self.reject('TRANSFER_REPLAY', 'first_seq', first_seq=0)

    def test_sim_world_results(self):
        self.accept('TRANSFER_FIRST', result='NOT_MOVED')
        self.reject('TRANSFER_FIRST', 'result', result='REJECTED_CONFLICT')
        self.reject('TRANSFER_REPLAY', 'result', result='moved')
        self.accept('TRANSFER_REJECT', result='REJECTED_RUN_ID')
        self.reject('TRANSFER_REJECT', 'result', result='MOVED')


class ServerTest(FormatTestCase):

    def test_send_begin_targets_may_all_be_null(self):
        names = (
            'cancel_source', 'order_id', 'amr_id', 'station_id', 'op_type', 'cargo_id',
            'from_location', 'to_location')
        record = self.accept('SEND_BEGIN', **dict.fromkeys(names))
        self.assertEqual([record.fields[name] for name in names], [None] * 8)

    def test_send_begin_enums(self):
        self.accept('SEND_BEGIN', command='CANCEL_NAV', cancel_source='DEFERRED')
        self.accept('SEND_BEGIN', cancel_source='COMMAND')
        self.reject('SEND_BEGIN', 'cancel_source', cancel_source='OTHER')
        self.reject('SEND_BEGIN', 'op_type', op_type='INVALID_3')
        self.reject('SEND_BEGIN', 'command', command='send_nav')

    def test_stage_names(self):
        for stage in (
                'NOT_SENT_UNAVAILABLE', 'CALLED', 'CALL_FAILED', 'CALL_EXCEPTION',
                'CONTEXT_CLOSED', 'NOT_SENT_STOPPED', 'NOT_SENT_SHUTDOWN'):
            with self.subTest(stage=stage):
                self.accept('SEND_STAGE', stage=stage)
                self.accept('SEND_STAGE', command='CANCEL_NAV', stage=stage)
        self.reject('SEND_STAGE', 'stage', stage='called')

    def test_cancel_only_stages(self):
        for stage in ('INTENT_ONLY', 'NO_TARGET'):
            self.accept('SEND_STAGE', command='CANCEL_NAV', stage=stage)
            for command in ('SEND_NAV', 'SEND_STATION_OP'):
                with self.subTest(stage=stage, command=command):
                    self.assertEqual(
                        self.reject('SEND_STAGE', 'stage', command=command, stage=stage),
                        f'stage: {stage} 只用于 CANCEL_NAV')

    def test_integer_ranges(self):
        for value in (-128, 127):
            self.accept('CANCEL_REPLY', return_code=value)
            self.accept('RAW_RESULT NAVIGATE', status=value)
        for value in (-129, 128):
            with self.subTest(value=value):
                self.reject('CANCEL_REPLY', 'return_code', return_code=value)
                self.reject('RAW_RESULT NAVIGATE', 'status', status=value)
        self.accept('RAW_RESULT STATION', code=255)
        self.reject('RAW_RESULT STATION', 'code', code=256)
        self.reject('RAW_RESULT STATION', 'code', code=-1)

    def test_result_code_bounds(self):
        for sample in ('RAW_RESULT STATION', 'LATE_RESULT STATION'):
            with self.subTest(sample=sample):
                # 0 是 SUCCEEDED（06 第 7.4 节），不能当成“没有值”
                self.assertEqual(self.accept(sample, code=0).fields['code'], 0)
                self.assertEqual(
                    self.reject(sample, 'code', code=-1), 'code: 超出取值范围: -1')

    def test_result_body_required_for_station(self):
        for sample in ('RAW_RESULT', 'LATE_RESULT'):
            with self.subTest(sample=sample):
                station = f'{sample} STATION'
                navigate = f'{sample} NAVIGATE'
                # 只差 action
                self.accept(navigate, has_result=None)
                self.reject(navigate, 'has_result', action='STATION')
                # 只差 has_result
                self.accept(station, has_result=False, code=None, detail=None)
                self.reject(station, 'code', code=None)
                self.reject(station, 'detail', detail=None)
                # 可为 null 的情形也接受合法的值
                self.accept(station, has_result=False)
                self.accept(navigate, has_result=True, code=5, detail='x')
                self.accept(navigate, has_result=True)

    def test_event_names_and_op_id(self):
        for event in ('NavFinished', 'StationFinished', 'ResolveRequested',
                      'ReleaseAmrRequested'):
            with self.subTest(event=event):
                self.accept('SNAPSHOT 事件带操作号', event=event, event_op_id='')
                self.assertEqual(
                    self.reject(
                        'SNAPSHOT 事件带操作号', 'event_op_id', event=event, event_op_id=None),
                    'event_op_id: 不能为 null')
        for event in ('OrderSubmitted', 'CancelRequested', 'TimerFired', 'DeviceOnline',
                      'DeviceOffline', 'DeviceReadyChanged'):
            with self.subTest(event=event):
                self.accept('SNAPSHOT 带隔离车辆', event=event)
                self.assertEqual(
                    self.reject(
                        'SNAPSHOT 带隔离车辆', 'event_op_id', event=event, event_op_id=''),
                    'event_op_id: 这种情形下必须为 null')
        for event in ('RecoveryStarted', 'QueryAnswered', 'GoalAccepted'):
            with self.subTest(event=event):
                self.reject('SNAPSHOT 带隔离车辆', 'event', event=event)

    def test_snapshot_order_values(self):
        allowed = {
            'state': (
                'QUEUED', 'TO_SOURCE', 'LOADING', 'TO_DEST', 'UNLOADING', 'CANCELING',
                'NEEDS_RECONCILIATION', 'COMPLETED', 'FAILED', 'CANCELED'),
            'cargo_location': ('SOURCE', 'AMR', 'DEST', 'UNKNOWN'),
            'active_op_type': ('NAV_SOURCE', 'NAV_DEST', 'LOAD', 'UNLOAD'),
            'active_op_status': (
                'ISSUED', 'SUCCEEDED', 'FAILED', 'CANCELED', 'UNDETERMINED', 'ABANDONED'),
            'amr_id': ('',),
        }
        for field, values in allowed.items():
            for value in values:
                with self.subTest(field=field, value=value):
                    line, process = self.changed_item(
                        'SNAPSHOT 带隔离车辆', 'orders', **{field: value})
                    parse_record(line, process)
        for field in ('state', 'cargo_location', 'active_op_type', 'active_op_status'):
            with self.subTest(field=field):
                line, process = self.changed_item(
                    'SNAPSHOT 带隔离车辆', 'orders', **{field: 'INVALID_99'})
                self.reject_line(line, process, f'orders[0].{field}')

    def test_active_op_fields_go_together(self):
        names = ('active_op_id', 'active_op_type', 'active_op_status')
        line, process = self.changed_item(
            'SNAPSHOT 带隔离车辆', 'orders', **dict.fromkeys(names))
        parse_record(line, process)
        for name in names:
            with self.subTest(only_null=name):
                line, process = self.changed_item(
                    'SNAPSHOT 带隔离车辆', 'orders', **{name: None})
                self.assertEqual(
                    self.reject_line(line, process, 'orders[0].active_op_id'),
                    'orders[0].active_op_id: active_op_id、active_op_type、active_op_status '
                    '须同时有值或同时为 null')
            with self.subTest(only_value=name):
                changes = dict.fromkeys(names)
                changes[name] = 'LOAD' if name == 'active_op_type' else 'ISSUED'
                line, process = self.changed_item('SNAPSHOT 带隔离车辆', 'orders', **changes)
                self.reject_line(line, process, 'orders[0].active_op_id')

    def test_first_reason_required_when_stopped(self):
        self.accept('VERIFY_BEGIN 正常', first_reason='原因')
        self.accept('VERIFY_BEGIN 正常', first_reason=None)
        self.assertEqual(
            self.reject('VERIFY_BEGIN 正常', 'first_reason', stopped=True),
            'first_reason: 不能为 null')

    def test_non_negative_counts(self):
        self.accept('VERIFY_END', items=0)
        self.reject('VERIFY_END', 'items', items=-1)
        self.accept('VERIFY_BEGIN 正常', shutdown_mono_ns=0)
        self.reject('VERIFY_BEGIN 正常', 'shutdown_mono_ns', shutdown_mono_ns=-1)
        self.accept('wcs_server END', total=1)
        self.reject('wcs_server END', 'total', total=0)


class VerifyItemTest(FormatTestCase):

    def test_unknown_category(self):
        for value in ('OTHER', 'order', None):
            with self.subTest(value=value):
                self.assertEqual(
                    self.reject('ORDER', 'category', category=value),
                    'category: 不是核实清单的类别')

    def test_required_field_may_be_null_only_when_unavailable(self):
        record = self.accept('KERNEL_OP', op_type=None, unavailable=['op_type'])
        self.assertIsNone(record.fields['op_type'])
        self.assertEqual(record.fields['unavailable'], ['op_type'])
        self.assertEqual(
            self.reject('KERNEL_OP', 'op_type', op_type=None), 'op_type: 不能为 null')

    def test_nullable_field_may_be_listed_or_not(self):
        self.accept('ORDER', active_op_id=None)
        self.accept('ORDER', active_op_id=None, unavailable=['active_op_id'])

    def test_unavailable_field_must_be_null(self):
        self.assertEqual(
            self.reject('KERNEL_OP', 'op_type', unavailable=['op_type']),
            'op_type: 列入了 unavailable，必须为 null')
        self.reject('ORDER', 'active_op_id', unavailable=['active_op_id'])

    def test_unavailable_names_only_own_fields(self):
        for name in ('send_state', 'category', 'unavailable', 'seq', 'kind'):
            with self.subTest(name=name):
                self.reject('KERNEL_OP', 'unavailable', unavailable=[name])

    def test_fact_with_unavailable_field(self):
        # wcs_server/test/test_check_log_verify.cpp：导航结果不是合法取值的事件
        line = fact_line(
            'EVENT_NOT_HANDED', 'NavFinished', '"nav_result"', op_id='"op-1"',
            detail='"reason-1"')
        record = parse_record(line.encode('utf-8'), 'wcs_server')
        self.assertEqual(record.fields['unavailable'], ['nav_result'])
        self.assertIsNone(record.fields['nav_result'])

    def test_cancel_return_code_required_when_replied(self):
        self.accept('CANCEL 调用报错', return_code=None)
        self.accept('CANCEL 调用报错', return_code=-128)
        self.reject('CANCEL 调用报错', 'return_code', attempt='REPLIED')
        # 条件要求有值时，列入 unavailable 也不能为 null
        self.reject(
            'CANCEL 有回包', 'return_code', return_code=None, unavailable=['return_code'])
        for attempt in ('NONE', 'CALLED_NO_REPLY', 'NOT_SENT_STOPPED', 'NOT_SENT_SHUTDOWN'):
            self.accept('CANCEL 调用报错', attempt=attempt)
        self.reject('CANCEL 调用报错', 'attempt', attempt='CALLED')

    def test_cancel_return_code_upper_bound(self):
        self.assertEqual(self.accept('CANCEL 有回包', return_code=127).fields['return_code'], 127)
        self.assertEqual(
            self.reject('CANCEL 有回包', 'return_code', return_code=128),
            'return_code: 超出取值范围: 128')

    def test_fact_content_number_bounds(self):
        for sample in ('EVENT_NOT_HANDED', 'QUEUED_FACT'):
            with self.subTest(sample=sample):
                self.assertEqual(self.accept(sample, code=0).fields['code'], 0)
                self.assertEqual(
                    self.reject(sample, 'code', code=-1), 'code: 超出取值范围: -1')
                self.assertEqual(
                    self.accept(sample, return_code=127).fields['return_code'], 127)
                self.assertEqual(
                    self.reject(sample, 'return_code', return_code=128),
                    'return_code: 超出取值范围: 128')

    def test_fact_content_nav_results(self):
        for sample in ('EVENT_NOT_HANDED', 'QUEUED_FACT'):
            for value in ('SUCCEEDED', 'FAILED', 'CANCELED'):
                with self.subTest(sample=sample, value=value):
                    self.assertEqual(
                        self.accept(sample, nav_result=value).fields['nav_result'], value)

    def test_category_enums(self):
        cases = (
            ('KERNEL_OP', 'status', ('ISSUED', 'UNDETERMINED', 'ABANDONED'), 'SUCCEEDED'),
            ('SHELL_OP', 'send_state', (
                'WAITING_ACCEPTANCE', 'ACCEPTED_NO_RESULT', 'CALLED_UNKNOWN',
                'PENDING_SUBSTITUTE', 'NOT_SENT_SHUTDOWN', 'NOT_SENT_STOPPED'), 'ENDED'),
            ('SHELL_OP', 'command', ('SEND_STATION_OP',), 'LOAD'),
            ('LATE_RESULT STATION', 'after', ('STOP', 'SHUTDOWN', 'STOP_AND_SHUTDOWN'), 'NONE'),
            ('QUARANTINE', 'send_state', (1, 5), 0),
            ('QUARANTINE', 'send_state', (), 6),
            ('QUARANTINE', 'send_state', (), 'WAITING_ACCEPTANCE'),
            ('ORDER', 'state', ('NEEDS_RECONCILIATION',), 'INVALID_99'),
            ('ORDER', 'cargo_location', ('UNKNOWN',), 'ROBOT'),
            ('BLOCKED_RECORD', 'from_state', ('', 'INVALID_99'), 99),
        )
        for sample, field, good, bad in cases:
            for value in good:
                with self.subTest(sample=sample, field=field, value=value):
                    self.accept(sample, **{field: value})
            with self.subTest(sample=sample, field=field, value=bad):
                self.reject(sample, field, **{field: bad})

    def test_event_and_fact_names(self):
        events = (
            'OrderSubmitted', 'CancelRequested', 'ResolveRequested', 'ReleaseAmrRequested',
            'NavFinished', 'StationFinished', 'TimerFired', 'DeviceOnline', 'DeviceOffline',
            'DeviceReadyChanged')
        facts = (
            'GoalAccepted', 'GoalRejected', 'CancelReplied', 'NavResultReceived',
            'StationResultReceived', 'SubstituteFailure', 'PollRoundEnded', 'TimerFired',
            'DeviceOnline', 'DeviceOffline', 'DeviceReadyChanged')
        for name in events:
            self.accept('EVENT_NOT_HANDED', name=name)
        for name in facts:
            self.accept('QUEUED_FACT', name=name)
        self.reject('EVENT_NOT_HANDED', 'name', name='GoalAccepted')
        self.reject('QUEUED_FACT', 'name', name='NavFinished')
        self.reject('QUEUED_FACT', 'name', name='OrderSubmitted')

    def test_fact_content_ranges(self):
        cases = (
            ('generation', 0, -1),
            ('status', -128, 128),
            ('status', 127, -129),
            ('code', 255, 256),
            ('return_code', -128, -129),
            ('nav_result', 'CANCELED', 'ABORTED'),
        )
        for field, good, bad in cases:
            with self.subTest(field=field, good=good, bad=bad):
                self.accept('QUEUED_FACT', **{field: good})
                self.reject('QUEUED_FACT', field, **{field: bad})


if __name__ == '__main__':
    unittest.main()
