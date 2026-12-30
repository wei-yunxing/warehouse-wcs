"""
check_log_file.py 的测试.

每个用例从 run_log_builder.py 构造的正常日志出发，只破坏一处。除另有说明外，都把整个不符清单
与预期逐项比较：多报、漏报、行号或原因不对都会失败。
"""

import copy
import json
import unittest

from check_log_file import Defect
from check_log_file import read_log
from run_log_builder import build_normal_run
from run_log_builder import encode_log
from run_log_builder import fill_counts
from run_log_builder import make_record
from run_log_builder import RUN_ID

NORMAL = build_normal_run()
SERVER = 'wcs_server'
STATION = 'station_sim.STATION_A'
SIM_WORLD = 'sim_world'
OTHER_RUN_ID = '0' * 32

# 正常的 wcs_server 日志共 32 行：第 9、10 行是取货导航的 SEND_BEGIN、SEND_STAGE，
# 第 14、15 行是装货的，第 29 行是最后一张快照，第 30–32 行是核实清单和 END
NAV_BEGIN = 9
LOAD_BEGIN = 14
LAST_SNAPSHOT = 29
VERIFY_BEGIN = 30
VERIFY_END = 31
SERVER_END = 32

NO_END = (None, '没有 END')
NO_LIST = (None, '没有核实清单')


def normal(name=SERVER):
    """一份正常日志的记录列表，可以随意修改；第 n 行是下标 n - 1."""
    return copy.deepcopy(NORMAL[name])


def to_lines(records):
    """编码成各行的字节，不含换行."""
    return encode_log(records).split(b'\n')[:-1]


def make_item(mono_ns=5_049_500_000):
    return make_record(
        'VERIFY_ITEM', mono_ns, category='BLOCKED_ALARM', order_id='ORD-000001', reason='报警',
        unavailable=[])


class LogFileTestCase(unittest.TestCase):

    def check_log(self, log, expected):
        """不符清单、第一处缺陷都与预期相同；expected 是 (行号, 原因) 的列表."""
        self.assertEqual([(defect.line, defect.reason) for defect in log.defects], expected)
        lines = [line for line, _ in expected if line is not None]
        self.assertEqual(log.first_defect_line(), min(lines) if lines else None)

    def check(self, records, expected, name=SERVER, auto_counts=True):
        log = read_log(name, encode_log(records, auto_counts))
        self.check_log(log, expected)
        return log

    def check_lines(self, lines, expected, name=SERVER):
        self.check_log(read_log(name, b''.join(line + b'\n' for line in lines)), expected)


class NormalLogTest(LogFileTestCase):

    def test_every_log_of_a_normal_run_is_complete(self):
        self.assertEqual(
            set(NORMAL), {SERVER, SIM_WORLD, STATION, 'station_sim.STATION_B'})
        for name, records in NORMAL.items():
            with self.subTest(name=name):
                log = self.check(records, [], name)
                self.assertEqual(log.name, name)
                self.assertEqual(len(log.records), len(records))

    def test_other_layouts_are_complete(self):
        # 键的次序、空格、转义写法、数组次序不检查（04 第 8 节“结束与完整”第 2 项）
        records = normal(SIM_WORLD)
        records[1]['locations'].reverse()
        lines = [
            json.dumps(dict(reversed(list(record.items())))).encode('ascii')
            for record in records]
        lines[3] = lines[3].replace(b'"MOVED"', b'"\\u004dOVED"')
        self.check_lines(lines, [], SIM_WORLD)

    def test_first_goal_is_recorded_before_bind(self):
        self.assertEqual(
            [record['kind'] for record in normal(STATION)[:3]], ['START', 'GOAL_RECEIVED', 'BIND'])
        self.check(normal(STATION), [], STATION)

    def test_device_without_any_goal(self):
        for name in (STATION, SIM_WORLD):
            with self.subTest(name=name):
                records = normal(name)
                end = {**records[-1], 'run_id': None}
                begin = records[:1] if name == STATION else records[:2]
                self.check(begin + [end], [], name)

    def test_select_keeps_line_numbers(self):
        lines = to_lines(normal())
        lines[2] = b'{'
        log = read_log(SERVER, b''.join(line + b'\n' for line in lines))
        self.assertIsNone(log.records[2])
        self.assertEqual(log.records[3].seq, 4)
        self.assertEqual(
            [line for line, _ in log.select()], [1, 2] + list(range(4, 33)))
        self.assertEqual(
            [(line, record.kind) for line, record in log.select('SEND_BEGIN', 'END')],
            [(9, 'SEND_BEGIN'), (14, 'SEND_BEGIN'), (19, 'SEND_BEGIN'), (24, 'SEND_BEGIN'),
             (32, 'END')])
        self.assertEqual(log.select('CANCEL_REPLY'), [])


class ContrastTest(LogFileTestCase):
    """八个对照例：是否完整、第一处缺陷、整个不符清单."""

    def test_unchanged(self):
        self.check(normal(), [])

    def test_stops_at_snapshot(self):
        self.check(normal()[:LAST_SNAPSHOT], [NO_LIST, NO_END])

    def test_stops_at_send_begin(self):
        self.check(
            normal()[:NAV_BEGIN],
            [(None, '最后一条 SEND_BEGIN 之后没有内容'), NO_LIST, NO_END])

    def test_stage_of_another_operation(self):
        records = normal()
        records[NAV_BEGIN]['op_id'] = 'ORD-000009-01-NAV_SOURCE'
        # 只算在 SEND_BEGIN 上，SEND_STAGE 不再报一次
        self.check(records, [(9, 'SEND_BEGIN 的下一条不是它的 SEND_STAGE，是 SEND_STAGE')])

    def test_stage_after_snapshot(self):
        records = normal()
        records[NAV_BEGIN - 1] = {
            **records[NAV_BEGIN - 2], 'mono_ns': records[NAV_BEGIN - 1]['mono_ns']}
        self.check(records, [(10, 'SEND_STAGE 的上一条不是 SEND_BEGIN')])

    def test_repeated_sequence_number(self):
        records = normal()
        for record in records[9:]:
            record['seq'] -= 1
        self.check(records, [(10, '序号是 9，应是 10')], auto_counts=False)

    def test_last_line_without_newline(self):
        log = read_log(SERVER, encode_log(normal())[:-1])
        self.check_log(log, [(SERVER_END, '没有以换行结尾'), NO_END])
        # 能解析也不作为记录保留
        self.assertIsNone(log.records[-1])

    def test_record_after_end(self):
        records = normal()
        # 收到装货的受理应答之后正常关闭，共 20 行
        records = records[:17] + records[VERIFY_BEGIN - 1:]
        self.check(records, [])
        self.assertEqual(len(records), 20)
        records.append({**normal()[LAST_SNAPSHOT - 1], 'mono_ns': records[-1]['mono_ns']})
        self.check(records, [
            (20, 'END 之后还有内容'), (20, 'total 是 20，实际有 21 行')])


class LineTest(LogFileTestCase):

    def test_bad_line_is_reported_and_reading_continues(self):
        """每类破坏取一个代表，都改第 4 行（一张快照），后面的行照常检查."""
        good = to_lines(normal())[3]

        def changed(old, new):
            self.assertEqual(good.count(old), 1, old)
            return good.replace(old, new)

        cases = {
            '残行': (good[:-5], None),
            '空行': (b'', None),
            '非法 UTF-8': (changed(b'"DeviceReadyChanged"', b'"\xff"'), '整行: 不是合法 UTF-8'),
            '不是对象': (b'[]', '整行: 不是 JSON 对象'),
            '重复的键': (changed(b'"seq":4', b'"seq":4,"seq":4'), "'seq': 同一对象中键重复"),
            '多出字段': (changed(b'"seq":4', b'"seq":4,"extra":1'), "'extra': 多出的字段"),
            '缺少字段': (changed(b',"quarantined":[]', b''), 'quarantined: 缺字段'),
            '类型': (changed(b'"orders":[]', b'"orders":{}'), 'orders: 应是数组'),
            '范围': (changed(b'"seq":4', b'"seq":0'), 'seq: 超出取值范围: 0'),
            '枚举': (changed(b'"DeviceReadyChanged"', b'"Other"'), None),
            '小数': (changed(b'"seq":4', b'"seq":4.0'), 'seq: 应是整数'),
            '布尔值': (changed(b'"seq":4', b'"seq":true'), 'seq: 应是整数'),
            'NaN': (changed(b'"seq":4', b'"seq":NaN'), 'seq: 应是整数'),
            '代理码位': (
                changed(b'"replaced":[]', b'"replaced":["\\ud800"]'),
                'replaced[0]: 含单独的代理码位'),
            '别的进程的种类': (
                changed(b'"SNAPSHOT"', b'"EXEC_START"'), 'kind: wcs_server 没有这种记录'),
        }
        for name, (line, reason) in cases.items():
            with self.subTest(case=name):
                lines = to_lines(normal())
                lines[3] = line
                log = read_log(SERVER, b''.join(item + b'\n' for item in lines))
                # 残行、空行的说明来自 json 模块，枚举的说明很长，只核对开头
                self.assertTrue(log.defects[0].reason.startswith('读不出：'))
                expected = log.defects[0].reason if reason is None else f'读不出：{reason}'
                self.check_log(log, [(4, expected)])
                self.assertIsNone(log.records[3])
                self.assertEqual(log.records[4].seq, 5)

    def test_bad_nested_items(self):
        for change, reason in (
                ({'location': 7}, 'cargo[0].location: 应是字符串'),
                ({'extra': 1}, "cargo[0].'extra': 多出的字段")):
            with self.subTest(reason=reason):
                records = normal(SIM_WORLD)
                records[1]['cargo'][0].update(change)
                self.check(records, [(2, f'读不出：{reason}')], SIM_WORLD)

    def test_repeated_array_item(self):
        records = normal()
        records[1]['stations'] = ['STATION_A', 'STATION_A']
        self.check(records, [(2, '读不出：stations: 有重复项')])

    def test_only_newline_ends_a_line(self):
        # splitlines 会在这些字符处断开；JSON 中 U+0085、U+2028 可以原样出现在字符串里
        records = normal(STATION)
        records[6]['detail'] = '一\u0085二\u2028三'
        self.check(records, [], STATION)
        lines = to_lines(normal(STATION))
        lines[3] += b'\r'
        self.check_lines(lines, [], STATION)
        joined = lines[:3] + [lines[3] + lines[4]] + lines[5:]
        log = read_log(STATION, b''.join(line + b'\n' for line in joined))
        self.assertEqual(len(log.records), 7)
        self.assertEqual(log.first_defect_line(), 4)

    def test_partial_last_line(self):
        content = encode_log(normal()[:LAST_SNAPSHOT]) + b'{"seq":30,'
        self.check_log(
            read_log(SERVER, content), [(30, '没有以换行结尾'), NO_LIST, NO_END])


class OrderTest(LogFileTestCase):
    """序号从 1 起连续，时间不倒退."""

    def shift(self, first_line, difference):
        """从某一行起，序号都加上 difference."""
        records = normal()
        for record in records[first_line - 1:]:
            record['seq'] += difference
        return records

    def test_gap_is_reported_once(self):
        self.check(self.shift(12, 1), [(12, '序号是 13，应是 12')], auto_counts=False)

    def test_two_gaps_are_reported_twice(self):
        records = self.shift(12, 1)
        for record in records[19:]:
            record['seq'] += 5
        self.check(
            records, [(12, '序号是 13，应是 12'), (20, '序号是 26，应是 20')], auto_counts=False)

    def test_start_from_zero(self):
        # 序号 0 本身就不合法，读不出；其余各行也都差 1
        self.check(
            self.shift(1, -1), [(1, '读不出：seq: 超出取值范围: 0'), (2, '序号是 1，应是 2')],
            auto_counts=False)

    def test_start_from_two(self):
        self.check(self.shift(1, 1), [(1, '序号是 2，应是 1')], auto_counts=False)

    def test_back_to_line_number(self):
        records = normal()
        records[11]['seq'] = 20
        self.check(records, [(12, '序号是 20，应是 12')], auto_counts=False)

    def test_unreadable_line_does_not_hide_a_gap(self):
        lines = to_lines(normal())
        lines[11] = b'{'
        log = read_log(SERVER, b''.join(line + b'\n' for line in lines))
        self.assertEqual([defect.line for defect in log.defects], [12])
        # 第 12 行读不出，从第 13 行起又跳了一号
        records = self.shift(13, 1)
        lines = encode_log(records, auto_counts=False).split(b'\n')[:-1]
        lines[11] = b'{'
        log = read_log(SERVER, b''.join(line + b'\n' for line in lines))
        self.assertEqual([defect.line for defect in log.defects], [12, 13])
        self.assertEqual(log.defects[1], Defect(13, '序号是 14，应是 13'))

    def test_time_goes_back(self):
        records = normal()
        before = records[10]['mono_ns']
        records[11]['mono_ns'] = before - 1
        self.check(records, [(12, f'时间倒退：{before - 1}，前一条是 {before}')])

    def test_same_time_is_allowed(self):
        records = normal()
        records[11]['mono_ns'] = records[10]['mono_ns']
        self.check(records, [])


class OpeningTest(LogFileTestCase):

    def test_missing_start(self):
        self.check(normal()[1:], [
            (1, '第 1 条应是 START，实际是 DEVICES'),
            (2, '第 2 条应是 DEVICES，实际是 SNAPSHOT')])
        self.check(normal(STATION)[1:], [(1, '第 1 条应是 START，实际是 GOAL_RECEIVED')], STATION)

    def test_missing_second_record(self):
        records = normal()
        del records[1]
        self.check(records, [(2, '第 2 条应是 DEVICES，实际是 SNAPSHOT')])
        records = normal(SIM_WORLD)
        del records[1]
        self.check(records, [(2, '第 2 条应是 WORLD_INIT，实际是 BIND')], SIM_WORLD)

    def test_second_record_comes_late(self):
        records = normal()
        records[1], records[2] = records[2], records[1]
        records[1]['mono_ns'], records[2]['mono_ns'] = (
            records[2]['mono_ns'], records[1]['mono_ns'])
        self.check(records, [(2, '第 2 条应是 DEVICES，实际是 SNAPSHOT')])

    def test_repeated_opening_records(self):
        for name, line in ((SERVER, 1), (SERVER, 2), (SIM_WORLD, 1), (SIM_WORLD, 2), (STATION, 1)):
            with self.subTest(name=name, line=line):
                records = normal(name)
                # 放在第 3 行：设备这时还没有绑定，不牵涉运行编号
                records.insert(2, {**records[line - 1], 'mono_ns': records[1]['mono_ns']})
                self.check(records, [(3, f'{records[2]["kind"]} 重复出现')], name)

    def test_station_id_differs_from_file_name(self):
        self.check(
            normal(STATION), [(1, "station_id 是 'STATION_A'，与文件名不符")],
            'station_sim.STATION_B')

    def test_process_differs_from_file_name(self):
        records = normal(SIM_WORLD)
        records[0]['process'] = 'station_sim'
        records[0]['station_id'] = 'STATION_A'
        self.check(
            records, [(1, '读不出：process: 与写日志的进程不符: station_sim')], SIM_WORLD)

    def test_empty_file(self):
        self.check([], [(None, '文件为空'), NO_LIST, NO_END])
        self.check([], [(None, '文件为空'), NO_END], STATION)

    def test_only_one_record(self):
        self.check(normal()[:1], [(None, '没有第 2 条 DEVICES'), NO_LIST, NO_END])
        self.check(
            normal(SIM_WORLD)[:1], [(None, '没有第 2 条 WORLD_INIT'), NO_END], SIM_WORLD)
        self.check(normal(STATION)[:1], [NO_END], STATION)

    def test_unreadable_opening_lines_are_reported_once(self):
        lines = to_lines(normal())
        lines[0] = lines[1] = b'[]'
        self.check_lines(
            lines, [(1, '读不出：整行: 不是 JSON 对象'), (2, '读不出：整行: 不是 JSON 对象')])


class RunIdTest(LogFileTestCase):

    def test_server_record_with_another_run_id(self):
        records = normal()
        records[11]['run_id'] = OTHER_RUN_ID
        self.check(
            records, [(12, f'运行编号是 {OTHER_RUN_ID}，第一条读得出的记录是 {RUN_ID}')])

    def test_run_id_before_bind(self):
        records = normal(STATION)
        records[1]['run_id'] = RUN_ID
        self.check(
            records,
            [(2, f'运行编号是 {RUN_ID}，应是 null（前面没有读得出的 BIND）')], STATION)

    def test_run_id_after_bind(self):
        for run_id in (None, OTHER_RUN_ID):
            with self.subTest(run_id=run_id):
                records = normal(STATION)
                records[4]['run_id'] = run_id
                self.check(records, [(5, f'运行编号是 {run_id}，应是 {RUN_ID}')], STATION)

    def test_bind_twice(self):
        records = normal(SIM_WORLD)
        records.insert(4, {**records[2], 'mono_ns': records[3]['mono_ns']})
        self.check(records, [(5, 'BIND 重复出现')], SIM_WORLD)
        records[4]['run_id'] = OTHER_RUN_ID
        self.check(
            records,
            [(5, 'BIND 重复出现'), (5, f'运行编号是 {OTHER_RUN_ID}，应是 {RUN_ID}')], SIM_WORLD)

    def test_first_decision_without_bind(self):
        records = normal(SIM_WORLD)
        del records[2]
        del records[3]
        for record in records:
            record['run_id'] = None
        self.check(records, [(3, '前面没有读得出的 BIND，不能有 TRANSFER_FIRST')], SIM_WORLD)

    def test_kinds_before_bind(self):
        move = {
            'op_id': 'OP-1', 'cargo_id': 'CARGO-01', 'from_location': 'STATION_A',
            'to_location': 'robot1'}
        goal = {
            'op_id': 'OP-1', 'order_id': 'ORD-000001', 'op_type': 'LOAD', 'cargo_id': 'CARGO-01',
            'amr_id': 'robot1'}
        answer = {'op_id': 'OP-1', 'code': 'REJECTED', 'detail': ''}
        reject = {'request_run_id': '', 'detail': ''}
        cases = (
            (STATION, 'GOAL_RECEIVED', {**goal, 'request_run_id': ''}, True),
            (STATION, 'REJECT_RUN_ID', {'op_id': 'OP-1', **reject}, True),
            (STATION, 'EXEC_START', goal, False),
            (STATION, 'TRANSFER_CALL', {**move, 'call_no': 1}, False),
            (STATION, 'TRANSFER_REPLY', {'op_id': 'OP-1', 'call_no': 1, 'result': 1,
                                         'detail': ''}, False),
            (STATION, 'TRANSFER_ERROR', {'op_id': 'OP-1', 'call_no': 1, 'detail': ''}, False),
            (STATION, 'RESULT', answer, False),
            (STATION, 'OLD_RESULT', answer, False),
            (STATION, 'CONFLICT', {**goal, **answer}, False),
            (SIM_WORLD, 'TRANSFER_REJECT', {**move, **reject, 'result': 'REJECTED_RUN_ID'}, True),
            (SIM_WORLD, 'TRANSFER_REJECT',
             {**move, **reject, 'result': 'REJECTED_CONFLICT'}, False),
            (SIM_WORLD, 'TRANSFER_REPLAY', {**move, 'result': 'MOVED', 'first_seq': 4}, False),
        )
        for name, kind, fields, is_allowed in cases:
            with self.subTest(kind=kind, fields=fields):
                records = normal(name)
                bind = next(
                    index for index, record in enumerate(records) if record['kind'] == 'BIND')
                time = records[bind]['mono_ns']
                records.insert(bind, make_record(kind, time, None, **fields))
                expected = [] if is_allowed else [
                    (bind + 1, f'前面没有读得出的 BIND，不能有 {kind}')]
                self.check(records, expected, name)
                # 同一条记录在绑定之后总是可以有
                records[bind], records[bind + 1] = records[bind + 1], records[bind]
                records[bind + 1]['run_id'] = RUN_ID
                self.check(records, [], name)


class SendTest(LogFileTestCase):

    # 导航、装卸、取消三种命令；取消插在取货导航的结果之前
    def with_command(self, command, stage):
        """返回 (记录, SEND_BEGIN 的行号)，这条命令的目标字段齐全."""
        records = normal()
        if command == 'CANCEL_NAV':
            line = 12
            begin = {
                **records[NAV_BEGIN - 1], 'command': command, 'cancel_source': 'COMMAND',
                'mono_ns': records[11]['mono_ns']}
            pair = [begin, {**records[NAV_BEGIN], 'command': command, 'mono_ns': begin['mono_ns']}]
            records[11:11] = pair
        else:
            line = NAV_BEGIN if command == 'SEND_NAV' else LOAD_BEGIN
        records[line]['stage'] = stage
        return records, line

    def test_required_targets_of_each_command(self):
        names = (
            'cancel_source', 'order_id', 'amr_id', 'station_id', 'op_type', 'cargo_id',
            'from_location', 'to_location')
        rejected = {}
        for command in ('SEND_NAV', 'SEND_STATION_OP', 'CANCEL_NAV'):
            self.check(self.with_command(command, 'CALLED')[0], [])
            rejected[command] = []
            for name in names:
                records, line = self.with_command(command, 'CALLED')
                records[line - 1][name] = None
                log = read_log(SERVER, encode_log(records))
                if log.defects:
                    self.check_log(
                        log, [(line, f'SEND_BEGIN 缺目标字段 {name}，阶段却是 CALLED')])
                    rejected[command].append(name)
        self.assertEqual(rejected, {
            'SEND_NAV': ['order_id', 'amr_id', 'op_type', 'to_location'],
            'SEND_STATION_OP': [
                'order_id', 'amr_id', 'station_id', 'op_type', 'cargo_id', 'from_location',
                'to_location'],
            'CANCEL_NAV': ['cancel_source', 'order_id', 'amr_id', 'op_type'],
        })

    def test_targets_may_be_null_only_when_stopped(self):
        targets = (
            'cancel_source', 'order_id', 'amr_id', 'station_id', 'op_type', 'cargo_id',
            'from_location', 'to_location')
        for command in ('SEND_NAV', 'SEND_STATION_OP', 'CANCEL_NAV'):
            for stage in (
                    'NOT_SENT_STOPPED', 'NOT_SENT_SHUTDOWN', 'NOT_SENT_UNAVAILABLE',
                    'CALL_FAILED', 'CALL_EXCEPTION', 'CONTEXT_CLOSED'):
                with self.subTest(command=command, stage=stage):
                    records, line = self.with_command(command, stage)
                    records[line - 1].update(dict.fromkeys(targets))
                    log = read_log(SERVER, encode_log(records))
                    self.assertEqual(
                        [defect.line for defect in log.defects],
                        [] if stage == 'NOT_SENT_STOPPED' else [line])

    def test_empty_target_counts_as_missing(self):
        records, line = self.with_command('SEND_STATION_OP', 'CALLED')
        records[line - 1].update(cargo_id='', to_location=None)
        self.check(
            records, [(14, 'SEND_BEGIN 缺目标字段 cargo_id、to_location，阶段却是 CALLED')])

    def test_begin_followed_by_another_record(self):
        records = normal()
        del records[NAV_BEGIN]
        self.check(records, [(9, 'SEND_BEGIN 的下一条不是它的 SEND_STAGE，是 SNAPSHOT')])

    def test_begin_followed_by_begin(self):
        records = normal()
        records.insert(NAV_BEGIN, copy.deepcopy(records[NAV_BEGIN - 1]))
        self.check(records, [(9, 'SEND_BEGIN 的下一条不是它的 SEND_STAGE，是 SEND_BEGIN')])

    def test_stage_of_another_command(self):
        records = normal()
        records[NAV_BEGIN]['command'] = 'CANCEL_NAV'
        self.check(records, [(9, 'SEND_BEGIN 的下一条不是它的 SEND_STAGE，是 SEND_STAGE')])

    def test_second_stage(self):
        records = normal()
        records.insert(NAV_BEGIN + 1, copy.deepcopy(records[NAV_BEGIN]))
        self.check(records, [(11, 'SEND_STAGE 的上一条不是 SEND_BEGIN')])

    def test_stage_on_first_line(self):
        records = normal()
        records[0] = {**records[NAV_BEGIN], 'mono_ns': records[0]['mono_ns']}
        self.check(records, [
            (1, '第 1 条应是 START，实际是 SEND_STAGE'), (1, 'SEND_STAGE 的上一条不是 SEND_BEGIN')])

    def test_unreadable_neighbour_is_not_judged(self):
        bad = '读不出：整行: 不是 JSON 对象'
        for line in (NAV_BEGIN, NAV_BEGIN + 1):
            with self.subTest(line=line):
                lines = to_lines(normal())
                lines[line - 1] = b'[]'
                self.check_lines(lines, [(line, bad)])
        # 是否被拦截也无从知道
        records = normal()
        records[NAV_BEGIN - 1]['order_id'] = None
        lines = to_lines(records)
        lines[NAV_BEGIN] = b'[]'
        self.check_lines(lines, [(10, bad)])

    def test_stops_at_begin_without_targets(self):
        # 停在这里时不知道它是否被拦截，不能当成一处缺陷
        records = normal()[:NAV_BEGIN]
        records[-1]['order_id'] = None
        self.check(
            records, [(None, '最后一条 SEND_BEGIN 之后没有内容'), NO_LIST, NO_END])


class VerifyListTest(LogFileTestCase):

    def with_items(self, count):
        records = normal()
        records[VERIFY_BEGIN:VERIFY_BEGIN] = [make_item() for _ in range(count)]
        return records

    def test_list_with_items(self):
        self.check(self.with_items(2), [])

    def test_wrong_count(self):
        for count, written in ((2, 1), (2, 3), (0, 1)):
            with self.subTest(count=count, written=written):
                records = self.with_items(count)
                # 序号和总数照样填好，只有条数不对
                for seq, record in enumerate(records, 1):
                    record['seq'] = seq
                records[-1]['total'] = len(records)
                records[-2]['items'] = written
                self.check(
                    records, [(31 + count, f'items 是 {written}，实际有 {count} 条')],
                    auto_counts=False)

    def test_missing_list(self):
        records = normal()
        del records[VERIFY_BEGIN - 1:VERIFY_END]
        self.check(records, [NO_LIST])

    def test_missing_begin(self):
        records = self.with_items(1)
        del records[VERIFY_BEGIN - 1]
        self.check(records, [
            (30, '核实清单之外出现 VERIFY_ITEM'), (31, '核实清单之外出现 VERIFY_END'), NO_LIST])

    def test_missing_list_end(self):
        records = normal()
        del records[VERIFY_END - 1]
        self.check(records, [(31, '核实清单中间出现 END'), (None, '核实清单没有写完')])

    def test_stops_inside_list(self):
        for count in (0, 2):
            with self.subTest(count=count):
                self.check(
                    self.with_items(count)[:VERIFY_BEGIN + count],
                    [(None, '核实清单没有写完'), NO_END])

    def test_stops_after_list(self):
        self.check(normal()[:VERIFY_END], [NO_END])

    def test_other_record_inside_list(self):
        records = self.with_items(2)
        records.insert(
            VERIFY_BEGIN + 1,
            {**normal()[LAST_SNAPSHOT - 1], 'mono_ns': records[VERIFY_BEGIN]['mono_ns']})
        self.check(records, [(32, '核实清单中间出现 SNAPSHOT')])

    def test_other_record_between_list_and_end(self):
        records = normal()
        records.insert(
            VERIFY_END,
            {**normal()[LAST_SNAPSHOT - 1], 'mono_ns': records[VERIFY_END - 1]['mono_ns']})
        self.check(records, [(32, '核实清单之后应紧接 END，实际是 SNAPSHOT')])

    def test_item_outside_list(self):
        records = normal()
        records.insert(LAST_SNAPSHOT - 1, make_item(records[LAST_SNAPSHOT - 2]['mono_ns']))
        self.check(records, [(29, '核实清单之外出现 VERIFY_ITEM')])

    def test_list_end_outside_list(self):
        records = normal()
        records.insert(
            LAST_SNAPSHOT - 1,
            {**records[VERIFY_END - 1], 'mono_ns': records[LAST_SNAPSHOT - 2]['mono_ns']})
        self.check(records, [(29, '核实清单之外出现 VERIFY_END')])

    def test_second_list(self):
        records = normal()
        records[VERIFY_BEGIN - 1:VERIFY_BEGIN - 1] = [
            {**record, 'mono_ns': records[LAST_SNAPSHOT - 1]['mono_ns']}
            for record in normal()[VERIFY_BEGIN - 1:VERIFY_END]]
        self.check(records, [
            (32, '核实清单之后应紧接 END，实际是 VERIFY_BEGIN'), (32, 'VERIFY_BEGIN 重复出现')])

    def test_begin_twice(self):
        records = normal()
        records.insert(VERIFY_BEGIN - 1, copy.deepcopy(records[VERIFY_BEGIN - 1]))
        self.check(records, [(31, 'VERIFY_BEGIN 重复出现')])

    def test_unreadable_line_in_list_hides_the_count(self):
        lines = to_lines(self.with_items(2))
        lines[VERIFY_BEGIN] = b'[]'
        self.check_lines(lines, [(31, '读不出：整行: 不是 JSON 对象')])

    def test_unreadable_line_before_list_keeps_the_count_check(self):
        records = fill_counts(self.with_items(2))
        records[-2]['items'] = 3
        lines = encode_log(records, auto_counts=False).split(b'\n')[:-1]
        lines[LAST_SNAPSHOT - 1] = b'[]'
        self.check_lines(
            lines, [(29, '读不出：整行: 不是 JSON 对象'), (33, 'items 是 3，实际有 2 条')])

    def test_unreadable_line_after_list(self):
        lines = to_lines(normal())
        lines[SERVER_END - 1] = b'[]'
        self.check_lines(lines, [(32, '读不出：整行: 不是 JSON 对象'), NO_END])


class EndTest(LogFileTestCase):

    def test_wrong_total(self):
        for name, count in ((SERVER, 32), (SIM_WORLD, 6), (STATION, 8)):
            for total in (count - 1, count + 1):
                with self.subTest(name=name, total=total):
                    records = normal(name)
                    records[-1]['total'] = total
                    self.check(
                        records, [(count, f'total 是 {total}，实际有 {count} 行')], name,
                        auto_counts=False)

    def test_missing_end(self):
        self.check(normal(STATION)[:-1], [NO_END], STATION)

    def test_two_ends(self):
        records = normal(STATION)
        records.append(copy.deepcopy(records[-1]))
        self.check(
            records, [(8, 'END 之后还有内容'), (8, 'total 是 8，实际有 9 行')], STATION)

    def test_partial_line_after_end(self):
        content = encode_log(normal(STATION)) + b'{'
        self.check_log(read_log(STATION, content), [
            (8, 'END 之后还有内容'), (8, 'total 是 8，实际有 9 行'), (9, '没有以换行结尾')])


class DefectOrderTest(LogFileTestCase):

    def test_all_defects_are_listed_by_line(self):
        records = normal()[:LAST_SNAPSHOT]
        records[19]['mono_ns'] = 0
        records[4]['run_id'] = OTHER_RUN_ID
        records[4]['mono_ns'] = 0
        log = read_log(SERVER, encode_log(records))
        self.assertEqual(
            [defect.line for defect in log.defects], [5, 5, 20, None, None])
        self.assertEqual(log.first_defect_line(), 5)


if __name__ == '__main__':
    unittest.main()
