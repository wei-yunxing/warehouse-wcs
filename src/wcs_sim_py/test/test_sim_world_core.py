"""
sim_world 从判断到应答全过程的测试（04 第 4.7、8 节，06 第 7.4 节，07 第 1 节）.

用真实文件，失败由 FaultySystem 在指定的系统调用上注入。
"""

from dataclasses import replace
import errno
import io
import json
import os
import tempfile
import unittest
from unittest import mock

from faulty_system import FakeClock, FaultySystem
from wcs_sim_py.check_log import CheckLog
from wcs_sim_py.device_config import Cargo, DeviceConfig, Station
from wcs_sim_py.sim_world_core import SimWorld, TransferReply
from wcs_sim_py.transfer_judge import TransferRequest

RUN_A = '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b'
RUN_B = '0123456789abcdef0123456789abcdef'
RUN_C = 'ffffffffffffffffffffffffffffffff'
MAIN = 'sim_world.jsonl'
COMMITTED = 'sim_world.committed'
ERRORS = 'sim_world.errors.jsonl'
NO_SPACE = OSError(errno.ENOSPC, 'no space')
WRITE = ('write', MAIN)
FSYNC = ('fsync', MAIN)

# 编号故意不按顺序，用来核对写出时排过序。
DEVICES = DeviceConfig(
    (Station('STATION_B', 'UNLOAD', 5.0, 2.0, 0.0), Station('STATION_A', 'LOAD', 1.0, 2.0, 0.0)),
    ('robot2', 'robot1'))
CARGO = (Cargo('CARGO-02', 'STATION_B'), Cargo('CARGO-01', 'STATION_A'))

LOAD = TransferRequest('OP-1', RUN_A, 'CARGO-01', 'STATION_A', 'robot1')
UNLOAD = TransferRequest('OP-2', RUN_A, 'CARGO-01', 'robot1', 'STATION_B')
CONFLICT = replace(LOAD, to_location='robot2')
# 货物不在 robot2，所以不移动。
MISPLACED = TransferRequest('OP-3', RUN_A, 'CARGO-02', 'robot2', 'STATION_A')

MOVED = TransferReply('MOVED', '')
NOT_MOVED = TransferReply('NOT_MOVED', '货物不在来源位置，实际在 STATION_B')
CONFLICTED = TransferReply('REJECTED_CONFLICT', '操作号已用于不同内容，本次没有移动')
OTHER_RUN_ID = TransferReply('REJECTED_RUN_ID', '运行编号不符，须整体重启')
INVALID_RUN_ID = TransferReply('REJECTED_RUN_ID', '运行编号无效')


def make_line(seq, kind, fields, run_id=RUN_A):
    """拼出一行；没有失败时每条记录读一次时钟，所以时间是 999 加序号."""
    run_id_text = 'null' if run_id is None else f'"{run_id}"'
    return (
        f'{{"seq":{seq},"mono_ns":{999 + seq},"run_id":{run_id_text},'
        f'"kind":"{kind}","replaced":[]{fields}}}\n').encode('utf-8')


LOAD_FIELDS = (
    ',"op_id":"OP-1","cargo_id":"CARGO-01","from_location":"STATION_A","to_location":"robot1"')
HEAD = (
    make_line(1, 'START', ',"process":"sim_world","station_id":null', run_id=None)
    + make_line(
        2, 'WORLD_INIT', ',"locations":["STATION_A","STATION_B","robot1","robot2"],"cargo":['
        '{"replaced":[],"cargo_id":"CARGO-01","location":"STATION_A"},'
        '{"replaced":[],"cargo_id":"CARGO-02","location":"STATION_B"}]', run_id=None))
BIND_LINE = make_line(3, 'BIND', '')
LOAD_LINE = make_line(4, 'TRANSFER_FIRST', LOAD_FIELDS + ',"result":"MOVED","detail":""')


class SimWorldTestCase(unittest.TestCase):
    """提供临时目录、替身和已经写完开头记录的 SimWorld."""

    def setUp(self):
        patcher = mock.patch('sys.stderr', new_callable=io.StringIO)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.reset({})

    def reset(self, plan):
        """换一个空目录和一套新的替身，plan 是要注入的失败."""
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = directory.name
        self.system = FaultySystem()
        self.system.plan.update(plan)
        self.errors = []
        self.infos = []
        check_log = CheckLog(
            self.directory, 'sim_world', self.errors.append,
            system=self.system, clock=FakeClock().read)
        self.world = SimWorld(
            check_log, DEVICES, CARGO, self.errors.append, self.infos.append)

    def read(self, name):
        with open(os.path.join(self.directory, name), 'rb') as stream:
            return stream.read()

    def exists(self, name):
        return os.path.lexists(os.path.join(self.directory, name))

    def check(self, request, reply, *lines):
        """要求应答是 reply，应答前恰好写出 lines 并以刷新收尾."""
        main = self.read(MAIN)
        call_count = len(self.system.calls)
        self.assertEqual(self.world.handle_transfer(request), reply)
        self.assertEqual(self.read(MAIN), main + b''.join(lines))
        self.assertEqual(self.system.calls[call_count:], [WRITE] * len(lines) + [FSYNC])


class NormalFlowTest(SimWorldTestCase):

    def test_start(self):
        call_count = len(self.system.calls)
        self.assertTrue(self.world.start())
        self.assertEqual(self.read(MAIN), HEAD)
        self.assertEqual(self.system.calls[call_count:], [WRITE, WRITE, FSYNC])

    def test_five_results(self):
        self.world.start()
        self.check(LOAD, MOVED, BIND_LINE, LOAD_LINE)
        self.check(MISPLACED, NOT_MOVED, make_line(
            5, 'TRANSFER_FIRST',
            ',"op_id":"OP-3","cargo_id":"CARGO-02","from_location":"robot2",'
            '"to_location":"STATION_A","result":"NOT_MOVED",'
            '"detail":"货物不在来源位置，实际在 STATION_B"'))
        self.check(LOAD, MOVED, make_line(
            6, 'TRANSFER_REPLAY', LOAD_FIELDS + ',"result":"MOVED","first_seq":4'))
        self.check(replace(UNLOAD, run_id=RUN_B), OTHER_RUN_ID, make_line(
            7, 'TRANSFER_REJECT',
            f',"op_id":"OP-2","request_run_id":"{RUN_B}","cargo_id":"CARGO-01",'
            '"from_location":"robot1","to_location":"STATION_B",'
            '"result":"REJECTED_RUN_ID","detail":"运行编号不符，须整体重启"'))
        self.check(CONFLICT, CONFLICTED, make_line(
            8, 'TRANSFER_REJECT',
            f',"op_id":"OP-1","request_run_id":"{RUN_A}","cargo_id":"CARGO-01",'
            '"from_location":"STATION_A","to_location":"robot2",'
            '"result":"REJECTED_CONFLICT","detail":"操作号已用于不同内容，本次没有移动"'))
        self.assertEqual(self.world.find_cargo('CARGO-01'), 'robot1')
        self.assertEqual(self.world.find_cargo('CARGO-02'), 'STATION_B')
        self.assertIsNone(self.world.find_cargo('CARGO-99'))

    def test_rejected_before_binding(self):
        self.world.start()
        self.check(replace(LOAD, run_id='bad'), INVALID_RUN_ID, make_line(
            3, 'TRANSFER_REJECT',
            ',"op_id":"OP-1","request_run_id":"bad","cargo_id":"CARGO-01",'
            '"from_location":"STATION_A","to_location":"robot1",'
            '"result":"REJECTED_RUN_ID","detail":"运行编号无效"', run_id=None))
        # 之后的第一个有效编号仍会绑定，而且只写一条 BIND。
        self.check(
            LOAD, MOVED, make_line(4, 'BIND', ''),
            make_line(5, 'TRANSFER_FIRST', LOAD_FIELDS + ',"result":"MOVED","detail":""'))
        self.world.handle_transfer(UNLOAD)
        self.assertEqual(self.read(MAIN).count(b'"kind":"BIND"'), 1)

    def test_replay_refers_to_first_decision(self):
        self.world.start()
        for request in (LOAD, MISPLACED, UNLOAD, LOAD, LOAD, MISPLACED, UNLOAD):
            self.world.handle_transfer(request)
        replays = []
        for line in self.read(MAIN).splitlines():
            record = json.loads(line)
            if record['kind'] == 'TRANSFER_REPLAY':
                replays.append((record['op_id'], record['result'], record['first_seq']))
        self.assertEqual(replays, [
            ('OP-1', 'MOVED', 4), ('OP-1', 'MOVED', 4), ('OP-3', 'NOT_MOVED', 5),
            ('OP-2', 'MOVED', 6)])

    def test_only_first_other_run_id_raises_alarm(self):
        self.world.start()
        self.world.handle_transfer(LOAD)
        self.world.handle_transfer(replace(UNLOAD, run_id='bad'))
        self.world.handle_transfer(CONFLICT)
        self.assertEqual(self.errors, [])
        for run_id in (RUN_B, RUN_B, RUN_C):
            self.world.handle_transfer(replace(UNLOAD, run_id=run_id))
        prefix = '拒绝 TransferCargo: '
        other = prefix + "运行编号不符，须整体重启；操作号 'OP-2'，请求的运行编号 "
        self.assertEqual(self.errors, [other + repr(RUN_B)])
        self.assertEqual(self.infos, [
            prefix + "运行编号无效；操作号 'OP-2'，请求的运行编号 'bad'",
            prefix + "操作号已用于不同内容，本次没有移动；操作号 'OP-1'，"
            f"请求的运行编号 '{RUN_A}'",
            other + repr(RUN_B), other + repr(RUN_C)])


class StopTest(SimWorldTestCase):
    """07 第 1 节故障矩阵“业务记录写出、sim_world 应答之前的刷新”."""

    def test_no_reply_after_failure(self):
        replay = make_line(
            5, 'TRANSFER_REPLAY', LOAD_FIELDS + ',"result":"MOVED","first_seq":4')
        first = BIND_LINE + LOAD_LINE
        # 每项：要注入的失败、失败之前正常处理的请求、遇到失败的请求、开头之后留下的内容。
        cases = {
            'BIND 写出': ({(*WRITE, 3): NO_SPACE}, [], LOAD, b''),
            'TRANSFER_FIRST 写出': ({(*WRITE, 4): NO_SPACE}, [], LOAD, BIND_LINE),
            'TRANSFER_FIRST 写出一部分': (
                {(*WRITE, 4): 10, (*WRITE, 5): NO_SPACE}, [], LOAD,
                BIND_LINE + LOAD_LINE[:10]),
            '首次判定之后的刷新': ({(*FSYNC, 2): NO_SPACE}, [], LOAD, first),
            'TRANSFER_REPLAY 写出': ({(*WRITE, 5): NO_SPACE}, [LOAD], LOAD, first),
            '重放之后的刷新': ({(*FSYNC, 3): NO_SPACE}, [LOAD], LOAD, first + replay),
            'TRANSFER_REJECT 写出': ({(*WRITE, 5): NO_SPACE}, [LOAD], CONFLICT, first),
        }
        for label, (plan, before, failing, content) in cases.items():
            with self.subTest(label=label):
                self.reset(plan)
                self.assertTrue(self.world.start())
                for request in before:
                    self.assertEqual(self.world.handle_transfer(request), MOVED)
                self.assertIsNone(self.world.handle_transfer(failing))
                self.assertIn('不应答 TransferCargo', self.infos[-1])
                self.assertIn("'OP-1'", self.infos[-1])

                # 计划中的失败已经用完，磁盘相当于恢复正常，但仍不再处理请求。
                calls = list(self.system.calls)
                info_count = len(self.infos)
                for request in (UNLOAD, LOAD, replace(UNLOAD, run_id=RUN_B)):
                    self.assertIsNone(self.world.handle_transfer(request))
                self.assertEqual(self.infos[info_count:], [
                    f"不应答 TransferCargo: 核对日志已停写或已结束；操作号 '{op_id}'"
                    for op_id in ('OP-2', 'OP-1', 'OP-2')])
                # 装货已经发生，不改回去；之后的卸货没有发生。
                self.assertEqual(self.world.find_cargo('CARGO-01'), 'robot1')
                self.assertFalse(self.world.finish())
                self.assertEqual(self.system.calls, calls)
                self.assertEqual(self.read(MAIN), HEAD + content)
                self.assertEqual(len(self.errors), 1)
                self.assertEqual(self.read(ERRORS).count(b'\n'), 1)
                self.assertFalse(self.exists(COMMITTED))

    def test_unrecorded_not_moved_is_not_answered_later(self):
        # 结论没有写进日志，重发时也不能答 NOT_MOVED：日志里查不到依据。
        self.reset({(*WRITE, 4): NO_SPACE})
        self.world.start()
        self.assertIsNone(self.world.handle_transfer(MISPLACED))
        self.assertIsNone(self.world.handle_transfer(MISPLACED))
        self.assertEqual(self.read(MAIN), HEAD + BIND_LINE)


class FinishTest(SimWorldTestCase):

    def test_commit(self):
        self.world.start()
        self.world.handle_transfer(LOAD)
        self.assertTrue(self.world.finish())
        self.assertEqual(
            self.read(MAIN), HEAD + BIND_LINE + LOAD_LINE + make_line(5, 'END', ',"total":5'))
        self.assertEqual(self.read(COMMITTED), b'')
        self.assertFalse(self.exists(ERRORS))
        self.assertEqual(self.errors, [])

    def test_no_transfer_after_finish(self):
        for label, plan in (('已提交', {}), ('结束记录写不出', {(*WRITE, 5): NO_SPACE})):
            with self.subTest(label=label):
                self.reset(plan)
                self.world.start()
                self.world.handle_transfer(LOAD)
                self.assertEqual(self.world.finish(), plan == {})
                calls = list(self.system.calls)
                self.assertIsNone(self.world.handle_transfer(UNLOAD))
                self.assertEqual(self.world.find_cargo('CARGO-01'), 'robot1')
                self.assertEqual(self.system.calls, calls)


class WholeRunTest(SimWorldTestCase):

    def test_positions_can_be_rebuilt_from_log(self):
        with tempfile.TemporaryDirectory() as directory:
            check_log = CheckLog(directory, 'sim_world', self.errors.append)
            world = SimWorld(check_log, DEVICES, CARGO, self.errors.append, self.infos.append)
            self.assertTrue(world.start())
            results = set()
            for request in (
                    LOAD, MISPLACED, LOAD, replace(UNLOAD, run_id=RUN_B), CONFLICT, UNLOAD,
                    replace(MISPLACED, op_id='OP-4', from_location='STATION_B'), MISPLACED):
                results.add(world.handle_transfer(request).result)
            self.assertEqual(
                results, {'MOVED', 'NOT_MOVED', 'REJECTED_RUN_ID', 'REJECTED_CONFLICT'})
            self.assertTrue(world.finish())
            with open(os.path.join(directory, MAIN), encoding='utf-8') as stream:
                records = [json.loads(line) for line in stream]

        locations = {item['cargo_id']: item['location'] for item in records[1]['cargo']}
        firsts = {}
        replay_count = 0
        for record in records:
            if record['kind'] == 'TRANSFER_FIRST':
                firsts[record['seq']] = record
                if record['result'] == 'MOVED':
                    self.assertEqual(locations[record['cargo_id']], record['from_location'])
                    locations[record['cargo_id']] = record['to_location']
            if record['kind'] == 'TRANSFER_REPLAY':
                replay_count += 1
                first = firsts[record['first_seq']]
                for name in ('op_id', 'cargo_id', 'from_location', 'to_location', 'result'):
                    self.assertEqual(record[name], first[name])
        self.assertEqual(replay_count, 2)
        self.assertEqual(locations, {'CARGO-01': 'STATION_B', 'CARGO-02': 'STATION_A'})
        for cargo_id, location in locations.items():
            self.assertEqual(world.find_cargo(cargo_id), location)

    def run_standard_flow(self):
        """
        走完标准流程，返回每次请求的 (应答, 错误级日志条数, 主文件内容) 和是否已提交.

        后两项在应答的那一刻取得，用来核对应答之前的证据。
        """
        self.world.start()
        steps = []
        for request in (LOAD, LOAD, CONFLICT):
            reply = self.world.handle_transfer(request)
            steps.append((reply, len(self.errors), self.read(MAIN)))
        return steps, self.world.finish()

    def test_every_system_call_fails_once(self):
        create_calls = len(self.system.calls)
        normal_steps, committed = self.run_standard_flow()
        self.assertTrue(committed)
        self.assertEqual([step[0] for step in normal_steps], [MOVED, MOVED, CONFLICTED])
        normal_main = self.read(MAIN)

        # 新建日志时的调用不注入，但要计入“第几次”。
        points = []
        counts = {}
        for index, call in enumerate(self.system.calls):
            key = call[:2]
            counts[key] = counts.get(key, 0) + 1
            if index >= create_calls:
                points.append((*key, counts[key]))
        self.assertEqual(len(points), 16)

        for point in points:
            with self.subTest(point=point):
                self.reset({point: NO_SPACE})
                steps, committed = self.run_standard_flow()
                for step, normal_step in zip(steps, normal_steps):
                    if step[1] == 0:
                        self.assertEqual(step, normal_step)
                    else:
                        self.assertIsNone(step[0])
                self.assertEqual(len(self.errors), 1)
                # 标记建立之后关闭它出错，仍算已提交。
                self.assertEqual(committed, point == ('close', COMMITTED, 1))
                self.assertEqual(self.exists(COMMITTED), committed)
                self.assertEqual(self.exists(ERRORS), not committed)
                if committed:
                    self.assertEqual(self.read(MAIN), normal_main)


if __name__ == '__main__':
    unittest.main()
