"""
check_invariants.py 的测试.

运行目录都在临时目录中用 run_log_builder.py 构造，从一次正常运行出发，只改一处。
权限错误用替身模拟，不用 chmod：以 root 运行时 chmod 拦不住读取，测试会假通过。
"""

import contextlib
import copy
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import check_invariants
from check_invariants import check_run
from check_invariants import conclude
from check_invariants import main
from check_invariants import NOT_PASSED
from check_invariants import RANGE_LOST
from check_invariants import VOID
from run_log_builder import build_normal_run
from run_log_builder import encode_log
from run_log_builder import make_record
from run_log_builder import RUN_ID
from run_log_builder import write_run

SCRIPT = Path(__file__).resolve().parent / 'check_invariants.py'

NORMAL = build_normal_run()
SERVER = 'wcs_server'
SIM_WORLD = 'sim_world'
STATION_A = 'station_sim.STATION_A'
STATION_B = 'station_sim.STATION_B'
OUTSIDER = 'station_sim.STATION_X'
OTHER_RUN_ID = '0' * 32

# 子进程的时限：读到管道时不能卡住，到时算失败
TIME_LIMIT_SEC = 30


def make_outsider_log(kind=None, **fields):
    """名单以外的一个工作站，没有收到过目标；给出 kind 时在绑定之后多一条记录."""
    station = copy.deepcopy(NORMAL[STATION_A])
    start, bind, end = station[0], station[2], station[-1]
    start['station_id'] = 'STATION_X'
    extra = [] if kind is None else [make_record(kind, bind['mono_ns'], **fields)]
    return [start, bind, *extra, end]


class RunTestCase(unittest.TestCase):

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.dir = Path(temporary.name) / 'run'
        self.dir.mkdir()
        self.logs = copy.deepcopy(NORMAL)

    def write(self):
        write_run(self.dir, self.logs)

    def path(self, name, suffix='.jsonl'):
        return self.dir / f'{name}{suffix}'

    def check(self):
        return check_run(str(self.dir), os.listdir(self.dir))

    def problems(self, check, name):
        """这份日志的全部问题：三个文件本身的，加上内容的 (行号, 原因)."""
        log = check.logs[name]
        return list(log.problems) + [
            (defect.line, defect.reason) for defect in log.content.defects]

    def incomplete(self, check):
        return {name for name, log in check.logs.items() if not log.is_complete()}

    def run_main(self, *args):
        """返回 (退出码, 标准输出, 标准错误)."""
        stdout = io.StringIO()
        stderr = io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            try:
                code = main(list(args))
            except SystemExit as error:
                code = error.code
        return code, stdout.getvalue(), stderr.getvalue()


class FileTest(RunTestCase):
    """三个文件本身：普通文件、提交标记、错误文件."""

    def expect_station_a(self, problems):
        """只有 STATION_A 的日志不完整，问题与预期相同，整次为不通过."""
        check = self.check()
        self.assertEqual(self.problems(check, STATION_A), problems)
        self.assertEqual(self.incomplete(check), {STATION_A} if problems else set())
        self.assertEqual(conclude(check), NOT_PASSED)
        return check

    def test_normal_run(self):
        self.write()
        check = self.expect_station_a([])
        self.assertEqual(set(check.logs), {SERVER, SIM_WORLD, STATION_A, STATION_B})
        self.assertEqual(
            (check.unknown_names, check.missing, check.outsiders, check.void_reasons),
            ((), (), (), ()))
        self.assertEqual((check.devices_problem, check.is_range_lost), (None, False))
        self.assertEqual(check.server_run_id, RUN_ID)

    def test_missing_main_file(self):
        self.write()
        self.path(STATION_A).unlink()
        check = self.expect_station_a(['没有主文件'])
        self.assertEqual(check.missing, ())
        self.assertEqual(check.logs[STATION_A].content.records, ())

    def test_only_marker_or_only_error_file(self):
        self.write()
        self.path(STATION_A).unlink()
        self.path(STATION_A, '.committed').rename(self.path(STATION_A, '.errors.jsonl'))
        check = self.expect_station_a(['没有主文件', '没有提交标记', '有错误文件'])
        self.assertEqual(check.missing, ())

    def test_main_file_is_symlink(self):
        self.write()
        # 目标是一份完整的日志，只因为是符号链接而不算
        target = self.dir.parent / 'target'
        self.path(STATION_A).rename(target)
        self.path(STATION_A).symlink_to(target)
        self.expect_station_a(['主文件不是普通文件'])

    def test_main_file_is_dangling_symlink(self):
        self.write()
        self.path(STATION_A).unlink()
        self.path(STATION_A).symlink_to('不存在')
        self.expect_station_a(['主文件不是普通文件'])

    def test_main_file_is_directory(self):
        self.write()
        self.path(STATION_A).unlink()
        self.path(STATION_A).mkdir()
        check = self.expect_station_a(['主文件不是普通文件'])
        self.assertEqual(check.unknown_names, ())

    def test_main_file_is_pipe(self):
        self.write()
        self.path(STATION_A).unlink()
        os.mkfifo(self.path(STATION_A))
        # 在子进程中运行：实现有误时会一直等待，由时限中止
        result = subprocess.run(
            [sys.executable, '-B', str(SCRIPT), str(self.dir)], stdin=subprocess.DEVNULL,
            capture_output=True, timeout=TIME_LIMIT_SEC, check=False)
        output = result.stdout.decode('utf-8').splitlines()
        self.assertEqual((result.returncode, output[-1]), (3, NOT_PASSED), result.stderr)
        self.assertIn('    主文件不是普通文件', output)

    def test_marker(self):
        def empty_target():
            target = self.dir.parent / 'empty'
            target.touch()
            return target

        marker = self.path(STATION_A, '.committed')
        wrong = '提交标记不是空的普通文件'
        cases = {
            '没有': (lambda: None, '没有提交标记'),
            '有内容': (lambda: marker.write_bytes(b'\n'), wrong),
            '目录': (marker.mkdir, wrong),
            '管道': (lambda: os.mkfifo(marker), wrong),
            '符号链接': (lambda: marker.symlink_to(empty_target()), wrong),
        }
        self.write()
        marker.unlink()
        for name, (create, problem) in cases.items():
            with self.subTest(marker=name):
                create()
                self.expect_station_a([problem])
                if marker.is_dir():
                    marker.rmdir()
                else:
                    marker.unlink(missing_ok=True)

    def test_error_file(self):
        self.write()
        error_file = self.path(STATION_A, '.errors.jsonl')
        for content in (b'', b'{"kind":"LOG_FAILURE"}\n', b'\xff\xfe'):
            with self.subTest(content=content):
                error_file.write_bytes(content)
                self.expect_station_a(['有错误文件'])
        error_file.unlink()
        error_file.symlink_to('不存在')
        self.expect_station_a(['有错误文件'])

    def test_every_process_is_checked(self):
        for name in NORMAL:
            with self.subTest(name=name):
                self.write()
                self.path(name, '.committed').unlink()
                check = self.check()
                self.assertEqual(self.problems(check, name), ['没有提交标记'])
                self.assertEqual(self.incomplete(check), {name})

    def test_content_defects_are_kept(self):
        del self.logs[STATION_A][-1]
        self.write()
        self.path(STATION_A, '.committed').unlink()
        self.expect_station_a(['没有提交标记', (None, '没有 END')])

    def test_lstat_fails(self):
        self.write()
        real_lstat = os.lstat
        for suffix, problem in (
                ('.jsonl', '主文件读不出：拒绝访问'),
                ('.committed', '不能确认提交标记：拒绝访问'),
                ('.errors.jsonl', '不能确认错误文件不存在：拒绝访问')):
            refused = str(self.path(STATION_A, suffix))

            def lstat(path, refused=refused):
                if path == refused:
                    raise PermissionError('拒绝访问')
                return real_lstat(path)

            with self.subTest(suffix=suffix):
                with mock.patch('os.lstat', lstat):
                    self.expect_station_a([problem])

    def test_open_or_read_fails(self):
        self.write()
        refused = str(self.path(STATION_A))
        broken = mock.MagicMock()
        broken.__enter__.return_value.read.side_effect = OSError('读取出错')

        def refuse():
            raise PermissionError('拒绝访问')

        for action, problem in (
                (refuse, '主文件读不出：拒绝访问'), (lambda: broken, '主文件读不出：读取出错')):
            def fake_open(path, mode, action=action):
                return action() if path == refused else open(path, mode)

            with self.subTest(problem=problem):
                with mock.patch.object(check_invariants, 'open', fake_open, create=True):
                    self.expect_station_a([problem])
                    code, output, errors = self.run_main(str(self.dir))
                self.assertEqual((code, errors), (3, ''))
                self.assertEqual(output.splitlines()[-1], NOT_PASSED)


class DirectoryTest(RunTestCase):
    """文件名、设备名单、缺少的和名单以外的日志."""

    def test_unknown_names_do_not_matter(self):
        self.write()
        names = [
            'notes.txt', 'wcs_server', 'wcs_server.json', 'wcs_server.jsonl.bak',
            'wcs_server.STATION_A.jsonl', 'sim_world.errors', 'station_sim.jsonl',
            'station_sim..jsonl', 'station_sim.1A.jsonl', 'station_sim.A-B.jsonl',
            'station_sim.A１.jsonl', 'station_sim.站.jsonl', 'station_sim.A.jsonl\n',
            f'station_sim.{"A" * 65}.jsonl', 'WCS_SERVER.jsonl', 'mock_nav_server.jsonl']
        for name in names:
            (self.dir / name).touch()
        (self.dir / 'folder').mkdir()
        check = self.check()
        self.assertEqual(check.unknown_names, tuple(sorted(names + ['folder'])))
        self.assertEqual(set(check.logs), set(NORMAL))
        self.assertEqual(self.incomplete(check), set())
        self.assertEqual(conclude(check), NOT_PASSED)

    def test_longest_station_id(self):
        self.write()
        name = f'station_sim.{"A" * 64}'
        self.path(name).touch()
        check = self.check()
        self.assertEqual(check.unknown_names, ())
        self.assertEqual(check.outsiders, (name,))

    def test_missing_logs(self):
        for name in (SIM_WORLD, STATION_A, STATION_B):
            with self.subTest(name=name):
                self.logs = copy.deepcopy(NORMAL)
                del self.logs[name]
                for file in self.dir.iterdir():
                    file.unlink()
                self.write()
                check = self.check()
                self.assertEqual(check.missing, (name,))
                self.assertEqual(self.incomplete(check), set())
                # wcs_server 完整，范围仍能还原
                self.assertEqual(conclude(check), NOT_PASSED)

    def test_vehicle_needs_no_log(self):
        self.logs[SERVER][1]['amrs'] = ['robot1', 'robot2']
        self.write()
        self.assertEqual(self.check().missing, ())

    def test_station_without_goal_belongs_to_the_run(self):
        station = self.logs[STATION_B]
        self.logs[STATION_B] = [station[0], {**station[-1], 'run_id': None}]
        self.write()
        check = self.check()
        self.assertEqual((check.missing, check.outsiders, check.void_reasons), ((), (), ()))
        self.assertEqual(self.incomplete(check), set())

    def test_outsider(self):
        self.logs[OUTSIDER] = make_outsider_log()
        self.write()
        check = self.check()
        self.assertEqual(check.outsiders, (OUTSIDER,))
        self.assertEqual(self.incomplete(check), set())
        self.assertEqual(conclude(check), NOT_PASSED)
        output = self.run_main(str(self.dir))[1]
        self.assertIn(f'名单以外的日志：\n  {OUTSIDER}（0 条 EXEC_START）\n', output)

    def test_outsider_with_execution(self):
        self.logs[OUTSIDER] = make_outsider_log(
            'EXEC_START', op_id='OP-1', order_id='ORD-000001', op_type='LOAD',
            cargo_id='CARGO-01', amr_id='robot1')
        self.write()
        output = self.run_main(str(self.dir))[1]
        self.assertIn(f'名单以外的日志：\n  {OUTSIDER}（1 条 EXEC_START）\n', output)

    def test_incomplete_outsider(self):
        self.logs[OUTSIDER] = make_outsider_log()[:-1]
        self.write()
        check = self.check()
        self.assertEqual(self.problems(check, OUTSIDER), [(None, '没有 END')])
        self.assertEqual(self.incomplete(check), {OUTSIDER})

    def test_outsider_with_only_marker(self):
        self.write()
        self.path(OUTSIDER, '.committed').touch()
        check = self.check()
        self.assertEqual(check.outsiders, (OUTSIDER,))
        self.assertEqual(self.problems(check, OUTSIDER), ['没有主文件'])

    def test_unusable_device_list(self):
        def remove(server):
            del server[1]

        def move(server):
            server[1], server[2] = server[2], server[1]

        def repeat(server):
            server.insert(10, copy.deepcopy(server[1]))

        for damage, problem in (
                (remove, '没有读得出的 DEVICES'), (move, 'DEVICES 在第 3 行，应在第 2 行'),
                (repeat, '有 2 条 DEVICES')):
            with self.subTest(problem=problem):
                self.logs = copy.deepcopy(NORMAL)
                self.logs[OUTSIDER] = make_outsider_log()
                damage(self.logs[SERVER])
                self.write()
                check = self.check()
                self.assertEqual(check.devices_problem, problem)
                # 不知道谁在名单以外
                self.assertEqual((check.missing, check.outsiders), ((), ()))
                self.assertEqual(conclude(check), RANGE_LOST)
                output = self.run_main(str(self.dir))[1]
                self.assertIn(
                    f'设备名单不可用（{problem}），没有判断哪些工作站缺日志、哪些在名单以外\n',
                    output)
                self.assertNotIn('名单以外的日志', output)

    def test_server_log_missing(self):
        del self.logs[SERVER]
        del self.logs[SIM_WORLD]
        self.write()
        check = self.check()
        self.assertEqual(check.missing, (SERVER, SIM_WORLD))
        self.assertEqual(check.devices_problem, '没有 wcs_server 的日志')
        self.assertIsNone(check.server_run_id)
        self.assertEqual(conclude(check), RANGE_LOST)

    def test_empty_directory(self):
        code, output, errors = self.run_main(str(self.dir))
        self.assertEqual((code, errors), (3, ''))
        self.assertIn('日志：无\n缺少的日志：\n  wcs_server\n  sim_world\n', output)
        self.assertEqual(output.splitlines()[-1], RANGE_LOST)


class RangeTest(RunTestCase):
    """核实范围能不能还原：wcs_server 和某个工作站同时不完整才算还原不了."""

    def conclude_after(self, incomplete=(), missing=()):
        for name in incomplete:
            del self.logs[name][-1]
        for name in missing:
            del self.logs[name]
        self.write()
        return conclude(self.check())

    def test_only_server_incomplete(self):
        self.assertEqual(self.conclude_after([SERVER]), NOT_PASSED)

    def test_only_station_incomplete(self):
        self.assertEqual(self.conclude_after([STATION_A]), NOT_PASSED)

    def test_server_and_sim_world(self):
        # sim_world 不是工作站，不影响范围
        self.assertEqual(self.conclude_after([SERVER, SIM_WORLD]), NOT_PASSED)

    def test_server_incomplete_and_sim_world_missing(self):
        self.assertEqual(self.conclude_after([SERVER], [SIM_WORLD]), NOT_PASSED)

    def test_server_and_station_incomplete(self):
        self.assertEqual(self.conclude_after([SERVER, STATION_A]), RANGE_LOST)

    def test_server_incomplete_and_station_missing(self):
        self.assertEqual(self.conclude_after([SERVER], [STATION_B]), RANGE_LOST)

    def test_server_and_outsider_incomplete(self):
        self.logs[OUTSIDER] = make_outsider_log()
        self.assertEqual(self.conclude_after([SERVER, OUTSIDER]), RANGE_LOST)

    def test_server_incomplete_with_complete_outsider(self):
        self.logs[OUTSIDER] = make_outsider_log()
        self.assertEqual(self.conclude_after([SERVER]), NOT_PASSED)

    def test_server_main_file_missing(self):
        self.write()
        self.path(SERVER).unlink()
        check = self.check()
        self.assertEqual(self.problems(check, SERVER), ['没有主文件'])
        self.assertEqual(check.missing, ())
        self.assertEqual(conclude(check), RANGE_LOST)


class VoidTest(RunTestCase):
    """运行编号与 wcs_server 不同时整次作废."""

    def rebind(self, name):
        for record in self.logs[name]:
            if record['run_id'] is not None:
                record['run_id'] = OTHER_RUN_ID

    def check_void(self, *reasons):
        self.write()
        check = self.check()
        self.assertEqual(check.void_reasons, reasons)
        self.assertEqual(conclude(check), VOID if reasons else NOT_PASSED)

    def test_device_bound_to_another_run(self):
        for name, line in ((STATION_A, 3), (SIM_WORLD, 3)):
            with self.subTest(name=name):
                self.logs = copy.deepcopy(NORMAL)
                self.rebind(name)
                # 同一个编号只列第一次
                self.check_void(f'{name} 第 {line} 行：记录的运行编号是 {OTHER_RUN_ID}')

    def test_incomplete_or_outside_logs_count_too(self):
        self.logs[OUTSIDER] = make_outsider_log()[:-1]
        self.rebind(OUTSIDER)
        self.check_void(f'{OUTSIDER} 第 2 行：记录的运行编号是 {OTHER_RUN_ID}')

    def test_every_run_id_is_listed(self):
        third = '1' * 32
        self.logs[STATION_A][5]['run_id'] = OTHER_RUN_ID
        self.logs[STATION_A][6]['run_id'] = third
        self.check_void(
            f'{STATION_A} 第 6 行：记录的运行编号是 {OTHER_RUN_ID}',
            f'{STATION_A} 第 7 行：记录的运行编号是 {third}')

    def test_rejected_run_ids(self):
        move = {'cargo_id': 'CARGO-01', 'from_location': 'STATION_A', 'to_location': 'robot1'}
        cases = (
            (STATION_A, 'REJECT_RUN_ID', {}),
            (SIM_WORLD, 'TRANSFER_REJECT', {**move, 'result': 'REJECTED_RUN_ID'}),
        )
        for name, kind, fields in cases:
            for run_id, is_void in (
                    (OTHER_RUN_ID, True), (RUN_ID, False), ('', False), ('run-1', False),
                    (RUN_ID.upper(), False), (OTHER_RUN_ID + '\n', False)):
                with self.subTest(name=name, run_id=run_id):
                    self.logs = copy.deepcopy(NORMAL)
                    time = self.logs[name][3]['mono_ns']
                    self.logs[name].insert(4, make_record(
                        kind, time, op_id='OP-1', request_run_id=run_id, detail='', **fields))
                    reason = f'{name} 第 5 行：拒绝了带运行编号 {run_id} 的请求'
                    self.check_void(*([reason] if is_void else []))

    def test_rejected_conflict_is_not_about_run_id(self):
        time = self.logs[SIM_WORLD][3]['mono_ns']
        self.logs[SIM_WORLD].insert(4, make_record(
            'TRANSFER_REJECT', time, op_id='OP-1', request_run_id=OTHER_RUN_ID,
            cargo_id='CARGO-01', from_location='STATION_A', to_location='robot1',
            result='REJECTED_CONFLICT', detail=''))
        self.check_void()

    def test_received_goal_with_another_run_id_is_not_enough(self):
        # 只有拒绝记录才说明设备因编号拒绝过
        self.logs[STATION_A][1]['request_run_id'] = OTHER_RUN_ID
        self.check_void()

    def test_server_run_id_is_the_first_readable_one(self):
        self.write()
        lines = encode_log(self.logs[SERVER]).split(b'\n')
        lines[0] = b'{'
        self.path(SERVER).write_bytes(b'\n'.join(lines))
        check = self.check()
        self.assertEqual(check.server_run_id, RUN_ID)
        self.assertEqual(check.void_reasons, ())

    def test_server_without_readable_record(self):
        self.rebind(STATION_A)
        self.write()
        self.path(SERVER).write_bytes(b'{\n')
        check = self.check()
        self.assertIsNone(check.server_run_id)
        self.assertEqual(check.void_reasons, ())
        self.assertEqual(conclude(check), RANGE_LOST)

    def test_void_comes_before_lost_range(self):
        self.rebind(STATION_A)
        del self.logs[SERVER][1]
        self.write()
        check = self.check()
        self.assertTrue(check.is_range_lost)
        self.assertEqual(conclude(check), VOID)


class CommandLineTest(RunTestCase):

    def test_usage_errors(self):
        self.write()
        run_dir = str(self.dir)
        file = str(self.path(SERVER))
        option = '--processes-exited'
        blank = '--processes-exited 的内容不能为空或只有空白'
        twice = '--processes-exited 至多给出一次'
        unlisted = '输入错误：列不出运行目录中的文件：'
        cases = {
            '缺少运行目录': ([], 'the following arguments are required: <运行目录>'),
            '只有确认': ([option, '张三'], 'the following arguments are required: <运行目录>'),
            '确认缺值': ([run_dir, option], 'expected one argument'),
            '确认为空': ([run_dir, option, ''], blank),
            '确认只有空白': ([run_dir, option, ' \t\n\u3000'], blank),
            '确认给出两次': ([run_dir, option, '张三', option, '张三'], twice),
            '确认给出两次，一次为空': ([run_dir, option, '', option, '张三'], twice),
            '参数名缩写': ([run_dir, '--processes', '张三'], 'unrecognized arguments'),
            '不认识的参数': ([run_dir, '--other'], 'unrecognized arguments: --other'),
            '多出的参数': ([run_dir, run_dir], 'unrecognized arguments'),
            '帮助': ([run_dir, '-h'], 'unrecognized arguments: -h'),
            '目录不存在': ([run_dir + '-other'], unlisted),
            '目录为空串': ([''], unlisted),
            '路径是文件': ([file], unlisted),
        }
        for name, (args, message) in cases.items():
            with self.subTest(case=name):
                code, output, errors = self.run_main(*args)
                self.assertEqual((code, output), (2, ''))
                self.assertIn(message, errors)

    def test_directory_cannot_be_listed(self):
        with mock.patch('os.listdir', side_effect=PermissionError('拒绝访问')):
            code, output, errors = self.run_main(str(self.dir))
        self.assertEqual((code, output), (2, ''))
        self.assertEqual(errors, '输入错误：列不出运行目录中的文件：拒绝访问\n')

    def test_report_of_normal_run(self):
        self.write()
        code, output, errors = self.run_main(
            str(self.dir), '--processes-exited', '  张三，14:05，ps 查看\\无残留  ')
        self.assertEqual((code, errors), (3, ''))
        self.assertEqual(output, f"""运行目录：{self.dir}
操作员的确认：  张三，14:05，ps 查看\\无残留{'  '}
日志：
  sim_world：完整
  station_sim.STATION_A：完整
  station_sim.STATION_B：完整
  wcs_server：完整
缺少的日志：无
名单以外的日志：无
不认识的文件：无
整次作废：否
I6、I7 还没有核对，实际比对数为 0
结论：不通过
""")

    def test_report_with_every_section(self):
        for record in self.logs[STATION_A][2:]:
            record['run_id'] = OTHER_RUN_ID
        self.logs[STATION_A][4]['mono_ns'] = 0
        del self.logs[STATION_A][-1]
        del self.logs[STATION_B]
        self.logs[OUTSIDER] = make_outsider_log()
        self.write()
        self.path(STATION_A, '.errors.jsonl').touch()
        (self.dir / '一\n二').touch()
        code, output, errors = self.run_main(str(self.dir))
        self.assertEqual((code, errors), (3, ''))
        previous = self.logs[STATION_A][3]['mono_ns']
        self.assertEqual(output, f"""运行目录：{self.dir}
操作员的确认：没有给出
日志：
  sim_world：完整
  station_sim.STATION_A：不完整
    有错误文件
    第 5 行：时间倒退：0，前一条是 {previous}
    缺少末尾的记录：没有 END
  station_sim.STATION_X：完整
  wcs_server：完整
缺少的日志：
  station_sim.STATION_B
名单以外的日志：
  station_sim.STATION_X（0 条 EXEC_START）
不认识的文件：
  一\\n二
整次作废：是，以下编号与 wcs_server 的 {RUN_ID} 不同
  station_sim.STATION_A 第 3 行：记录的运行编号是 {OTHER_RUN_ID}
I6、I7 还没有核对，实际比对数为 0
结论：未知（整次运行作废）
""")

    def test_report_of_lost_range(self):
        del self.logs[SERVER]
        self.write()
        code, output, errors = self.run_main(str(self.dir))
        self.assertEqual((code, errors), (3, ''))
        self.assertIn('整次作废：没有判断，wcs_server 没有读得出的记录\n', output)
        self.assertEqual(output.splitlines()[-1], '结论：未知（核实范围还原不了）')

    def test_station_name_from_device_list_is_escaped(self):
        self.logs[SERVER][1]['stations'].append('X\n结论：通过\x1b[2J')
        self.write()
        code, output, errors = self.run_main(str(self.dir))
        self.assertEqual((code, errors), (3, ''))
        self.assertIn(
            '缺少的日志：\n  station_sim.X\\n结论：通过\\x1b[2J\n名单以外的日志：无\n', output)

    def test_newline_and_backslash_in_file_names_look_different(self):
        self.write()
        (self.dir / 'a\nb').touch()
        (self.dir / 'a\\nb').touch()
        output = self.run_main(str(self.dir))[1]
        self.assertIn('不认识的文件：\n  a\\nb\n  a\\\\nb\n整次作废：否\n', output)

    def test_text_from_logs_stays_on_one_line(self):
        self.write()
        lines = encode_log(self.logs[STATION_A]).split(b'\n')
        lines[3] = '{"一\\n二\\u001b[0m\\ud800\u2028":1,"一\\n二\\u001b[0m\\ud800\u2028":1}'.encode()
        self.path(STATION_A).write_bytes(b'\n'.join(lines))
        output = self.run_main(str(self.dir))[1]
        # split 只在换行处断开；其他会断行的字符和控制字符一个也不能有
        self.assertEqual(output.split('\n'), output.splitlines() + [''])
        self.assertNotIn('\x1b', output)
        self.assertIn('    第 4 行：读不出：', output)

    def run_script(self, *args, encoding='utf-8'):
        """在子进程中运行，标准输出用指定的编码，返回完成的进程."""
        return subprocess.run(
            [sys.executable, '-B', str(SCRIPT), *args], stdin=subprocess.DEVNULL,
            capture_output=True, timeout=TIME_LIMIT_SEC, check=False,
            env={**os.environ, 'PYTHONIOENCODING': f'{encoding}:strict'})

    def test_bytes_that_are_not_utf8(self):
        self.write()
        with open(os.path.join(os.fsencode(self.dir), b'bad\xff'), 'wb'):
            pass
        result = self.run_script(str(self.dir), '--processes-exited', b'\xff ok')
        self.assertEqual((result.returncode, result.stderr), (3, b''))
        lines = result.stdout.decode('utf-8').splitlines()
        self.assertEqual(lines[1], '操作员的确认：\\udcff ok')
        self.assertIn('  bad\\udcff', lines)
        self.assertEqual(lines[-1], NOT_PASSED)

    def test_output_that_cannot_encode_chinese(self):
        self.write()
        result = self.run_script(str(self.dir), encoding='ascii')
        self.assertEqual((result.returncode, result.stderr), (3, b''))
        self.assertEqual(
            result.stdout.splitlines()[-1], NOT_PASSED.encode('ascii', 'backslashreplace'))

    def test_run_directory_is_not_changed(self):
        self.logs[STATION_A] = self.logs[STATION_A][:-1]
        self.logs[OUTSIDER] = make_outsider_log()
        self.write()
        self.path(SERVER, '.errors.jsonl').write_bytes(b'x')
        (self.dir / 'notes.txt').write_bytes(b'notes')

        def listing():
            return {
                path.name: (path.read_bytes(), path.stat().st_size, path.stat().st_mtime_ns)
                for path in self.dir.iterdir()}

        before = listing()
        directory_time = self.dir.stat().st_mtime_ns
        self.assertEqual(self.run_main(str(self.dir))[0], 3)
        self.assertEqual(listing(), before)
        self.assertEqual(self.dir.stat().st_mtime_ns, directory_time)


if __name__ == '__main__':
    unittest.main()
