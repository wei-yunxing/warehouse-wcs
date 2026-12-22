"""
核对日志写入器的测试（04 第 8 节，06 第 7 节，07 第 1 节的故障矩阵）.

用真实文件，失败由 FaultySystem 在指定的系统调用上注入。
"""

import errno
import io
import json
import os
import stat
import tempfile
import time
import unittest
from unittest import mock

from wcs_sim_py.check_log import CheckLog, CheckLogError
from wcs_sim_py.sim_world_records import make_start, make_transfer_first

RUN_ID = '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b'
MAIN = 'sim_world.jsonl'
COMMITTED = 'sim_world.committed'
ERRORS = 'sim_world.errors.jsonl'

NO_SPACE = OSError(errno.ENOSPC, 'no space')
IO_ERROR = OSError(errno.EIO, 'io error')
INTERRUPTED = InterruptedError(errno.EINTR, 'interrupted')

# 标准流程写出的四行。替身时钟从 1000 起，每读一次加 1。
START_LINE = (
    b'{"seq":1,"mono_ns":1000,"run_id":null,"kind":"START","replaced":[],'
    b'"process":"sim_world","station_id":null}\n')
BIND_LINE = (
    b'{"seq":2,"mono_ns":1001,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
    b'"kind":"BIND","replaced":[]}\n')
FIRST_LINE = (
    b'{"seq":3,"mono_ns":1002,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
    b'"kind":"TRANSFER_FIRST","replaced":[],"op_id":"ORD-000001-02-LOAD",'
    b'"cargo_id":"CARGO-01","from_location":"STATION_A","to_location":"robot1",'
    b'"result":"MOVED","detail":""}\n')
END_LINE = (
    b'{"seq":4,"mono_ns":1003,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
    b'"kind":"END","replaced":[],"total":4}\n')


class FaultySystem:
    """把系统调用转给 os，记下每次调用，并按计划让其中某一次失败."""

    def __init__(self):
        self.calls = []
        # 键是 (调用名, 文件名, 对这个文件的第几次)。值是要抛出的异常；
        # 对 write 也可以是整数，表示这一次只写出这么多字节。
        self.plan = {}
        self.write_limit = None
        self._names = {}
        self._counts = {}

    def _next_action(self, call, name):
        """取出这一次调用的计划，没有计划时返回 None."""
        key = (call, name)
        self._counts[key] = self._counts.get(key, 0) + 1
        return self.plan.get((call, name, self._counts[key]))

    def open(self, path, flags, mode):
        name = os.path.basename(path)
        self.calls.append(('open', name, flags, mode))
        action = self._next_action('open', name)
        if action is not None:
            raise action
        fd = os.open(path, flags, mode)
        self._names[fd] = name
        return fd

    def lstat(self, path):
        name = os.path.basename(path)
        self.calls.append(('lstat', name))
        action = self._next_action('lstat', name)
        if action is not None:
            raise action
        return os.lstat(path)

    def write(self, fd, data):
        name = self._names[fd]
        self.calls.append(('write', name))
        action = self._next_action('write', name)
        if isinstance(action, OSError):
            raise action
        if action is None:
            action = self.write_limit
        if action is None:
            return os.write(fd, data)
        if action == 0:
            return 0
        return os.write(fd, data[:action])

    def fsync(self, fd):
        name = self._names[fd]
        self.calls.append(('fsync', name))
        action = self._next_action('fsync', name)
        if action is not None:
            raise action
        os.fsync(fd)

    def close(self, fd):
        name = self._names.pop(fd)
        self.calls.append(('close', name))
        action = self._next_action('close', name)
        # 真的关掉再报错，避免测试进程泄漏描述符。
        os.close(fd)
        if action is not None:
            raise action


class FakeClock:
    """从 1000 起，每读一次加 1."""

    def __init__(self):
        self.now = 999

    def read(self):
        self.now += 1
        return self.now


class CheckLogTestCase(unittest.TestCase):
    """提供临时目录、替身和标准流程."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = directory.name
        self.system = FaultySystem()
        self.clock = FakeClock()
        self.logged = []
        patcher = mock.patch('sys.stderr', new_callable=io.StringIO)
        self.stderr = patcher.start()
        self.addCleanup(patcher.stop)

    def create(self):
        return CheckLog(
            self.directory, 'sim_world', self.logged.append,
            system=self.system, clock=self.clock.read)

    def path(self, name):
        return os.path.join(self.directory, name)

    def read(self, name):
        with open(self.path(name), 'rb') as stream:
            return stream.read()

    def put(self, name, content):
        with open(self.path(name), 'wb') as stream:
            stream.write(content)

    def clear_directory(self):
        """每个子用例从空目录开始，前一个失败时不影响后一个."""
        for name in os.listdir(self.directory):
            os.remove(self.path(name))

    def write_first(self, log):
        kind, fields = make_transfer_first(
            'ORD-000001-02-LOAD', 'CARGO-01', 'STATION_A', 'robot1', 'MOVED', '')
        return log.write(kind, fields)

    def run_until_failure(self, log):
        """按标准流程逐步执行，返回第一个失败的步骤名；全部成功时返回 None."""
        if not log.write(*make_start()):
            return 'write START'
        if not log.flush():
            return 'flush START'
        if not log.bind(RUN_ID):
            return 'bind'
        if not self.write_first(log):
            return 'write FIRST'
        if not log.flush():
            return 'flush FIRST'
        if not log.finish():
            return 'finish'
        return None


class NormalFlowTest(CheckLogTestCase):

    def test_files_after_commit(self):
        self.assertIsNone(self.run_until_failure(self.create()))
        self.assertEqual(self.read(MAIN), START_LINE + BIND_LINE + FIRST_LINE + END_LINE)
        self.assertEqual(self.read(COMMITTED), b'')
        self.assertEqual(sorted(os.listdir(self.directory)), [COMMITTED, MAIN])
        for name in (MAIN, COMMITTED):
            self.assertEqual(stat.S_IMODE(os.lstat(self.path(name)).st_mode), 0o600)
        self.assertEqual(self.logged, [])
        self.assertEqual(self.stderr.getvalue(), '')

    def test_system_call_order(self):
        self.run_until_failure(self.create())
        self.assertEqual(self.system.calls, [
            (
                'open', MAIN,
                os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_EXCL | os.O_CLOEXEC, 0o600),
            ('lstat', COMMITTED),
            ('lstat', ERRORS),
            ('write', MAIN),
            ('fsync', MAIN),
            ('write', MAIN),
            ('write', MAIN),
            ('fsync', MAIN),
            ('fsync', MAIN),
            ('write', MAIN),
            ('fsync', MAIN),
            ('close', MAIN),
            ('open', COMMITTED, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_CLOEXEC, 0o600),
            ('close', COMMITTED),
        ])

    def test_record_is_in_file_after_flush(self):
        log = self.create()
        self.assertTrue(log.write(*make_start()))
        self.assertTrue(log.flush())
        self.assertEqual(self.read(MAIN), START_LINE)

    def test_default_system_and_clock(self):
        before = time.clock_gettime_ns(time.CLOCK_MONOTONIC)
        log = CheckLog(self.directory, 'sim_world', self.logged.append)
        self.assertIsNone(self.run_until_failure(log))
        after = time.clock_gettime_ns(time.CLOCK_MONOTONIC)
        times = [json.loads(line)['mono_ns'] for line in self.read(MAIN).splitlines()]
        self.assertEqual(len(times), 4)
        self.assertEqual([before] + times + [after], sorted([before] + times + [after]))

    def test_document_example_line(self):
        self.clock.read = lambda: 9000000000
        log = self.create()
        log.write(*make_start())
        log.bind(RUN_ID)
        for _ in range(4):
            self.write_first(log)
        log.write(*make_transfer_first(
            'ORD-000001-02-LOAD', 'CARGO-01', 'STATION_A', 'robot1', 'NOT_MOVED',
            '货物不在来源位置，实际在 "STATION_B"\n'))
        self.assertEqual(self.read(MAIN).splitlines(keepends=True)[6], (
            r'{"seq":7,"mono_ns":9000000000,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
            r'"kind":"TRANSFER_FIRST","replaced":[],"op_id":"ORD-000001-02-LOAD",'
            r'"cargo_id":"CARGO-01","from_location":"STATION_A","to_location":"robot1",'
            r'"result":"NOT_MOVED","detail":"货物不在来源位置，实际在 \"STATION_B\"\n"}'
            '\n').encode('utf-8'))

    def test_last_seq(self):
        self.system.plan[('write', MAIN, 3)] = NO_SPACE
        log = self.create()
        self.assertEqual(log.last_seq(), 0)
        log.write(*make_start())
        self.assertEqual(log.last_seq(), 1)
        log.bind(RUN_ID)
        self.assertEqual(log.last_seq(), 2)
        self.assertFalse(self.write_first(log))
        self.assertEqual(log.last_seq(), 2)

    def test_use_after_commit_is_an_error(self):
        log = self.create()
        self.run_until_failure(log)
        calls = list(self.system.calls)
        with self.assertRaises(RuntimeError):
            log.write(*make_start())
        with self.assertRaises(RuntimeError):
            log.bind(RUN_ID)
        with self.assertRaises(RuntimeError):
            log.flush()
        with self.assertRaises(RuntimeError):
            log.finish()
        self.assertEqual(self.system.calls, calls)

    def test_bind_after_commit_without_binding_is_an_error(self):
        log = self.create()
        self.assertTrue(log.finish())
        with self.assertRaisesRegex(RuntimeError, '已经提交'):
            log.bind(RUN_ID)

    def test_unsupported_value_is_not_a_write_failure(self):
        log = self.create()
        log.write(*make_start())
        with self.assertRaises(TypeError):
            log.write('KIND', {'value': 1.5})
        self.assertEqual(self.logged, [])
        self.assertEqual(os.listdir(self.directory), [MAIN])
        self.assertTrue(log.write('KIND', {'value': 1}))
        self.assertEqual(log.last_seq(), 2)
        # 失败的那一次也读了时钟，所以时间是 1002；序号没有跳。
        self.assertEqual(self.read(MAIN), START_LINE + (
            b'{"seq":2,"mono_ns":1002,"run_id":null,"kind":"KIND","replaced":[],"value":1}\n'))


class BindTest(CheckLogTestCase):

    def test_bind_twice_is_an_error(self):
        log = self.create()
        self.assertTrue(log.bind(RUN_ID))
        with self.assertRaisesRegex(RuntimeError, '只能绑定一次'):
            log.bind(RUN_ID)

    def test_bind_after_stop(self):
        self.system.plan[('fsync', MAIN, 1)] = IO_ERROR
        log = self.create()
        self.assertFalse(log.flush())
        calls = list(self.system.calls)
        self.assertFalse(log.bind(RUN_ID))
        with self.assertRaisesRegex(RuntimeError, '只能绑定一次'):
            log.bind(RUN_ID)
        self.assertEqual(self.system.calls, calls)

    def test_failed_bind_record_reports_run_id(self):
        self.system.plan[('write', MAIN, 1)] = NO_SPACE
        log = self.create()
        self.assertFalse(log.bind(RUN_ID))
        self.assertEqual(self.read(ERRORS), (
            b'{"mono_ns":1001,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
            b'"kind":"LOG_FAILURE","call":"write","errno":28,"error":"no space",'
            b'"failed_seq":1,"verify_list":null}\n'))
        with self.assertRaisesRegex(RuntimeError, '只能绑定一次'):
            log.bind(RUN_ID)


class PartialWriteTest(CheckLogTestCase):

    def assert_one_line(self, write_count):
        log = self.create()
        self.assertTrue(log.write(*make_start()))
        self.assertEqual(self.read(MAIN), START_LINE)
        self.assertEqual(self.system.calls.count(('write', MAIN)), write_count)
        self.assertEqual(self.logged, [])

    def test_one_byte_at_a_time(self):
        self.system.write_limit = 1
        self.assert_one_line(len(START_LINE))

    def test_part_then_rest(self):
        self.system.plan[('write', MAIN, 1)] = 10
        self.assert_one_line(2)

    def test_interrupted_before_any_byte(self):
        self.system.plan[('write', MAIN, 1)] = INTERRUPTED
        self.assert_one_line(2)

    def test_interrupted_after_part(self):
        self.system.plan[('write', MAIN, 1)] = 10
        self.system.plan[('write', MAIN, 2)] = INTERRUPTED
        self.assert_one_line(3)


class CreateFailureTest(CheckLogTestCase):

    def assert_not_created(self, expected_names):
        """要求建立失败、没有写入，目录中只有 expected_names，也没有自己输出."""
        with self.assertRaises(CheckLogError):
            self.create()
        self.assertEqual(sorted(os.listdir(self.directory)), sorted(expected_names))
        self.assertNotIn('write', [call[0] for call in self.system.calls])
        self.assertEqual(self.logged, [])
        self.assertEqual(self.stderr.getvalue(), '')

    def test_main_file_exists(self):
        for name in (MAIN, COMMITTED, ERRORS):
            self.put(name, b'old ' + name.encode())
        self.assert_not_created([MAIN, COMMITTED, ERRORS])
        for name in (MAIN, COMMITTED, ERRORS):
            self.assertEqual(self.read(name), b'old ' + name.encode())
        self.assertEqual(len(self.system.calls), 1)

    def test_commit_marker_or_errors_file_exists(self):
        for name in (COMMITTED, ERRORS):
            with self.subTest(name=name):
                self.clear_directory()
                self.put(name, b'old')
                self.assert_not_created([MAIN, name])
                self.assertEqual(self.read(name), b'old')
                self.assertEqual(self.read(MAIN), b'')
                self.assertEqual(self.system.calls[-1], ('close', MAIN))

    def test_dangling_symlink_counts_as_existing(self):
        for name in (COMMITTED, ERRORS):
            with self.subTest(name=name):
                self.clear_directory()
                os.symlink('nowhere', self.path(name))
                self.assert_not_created([MAIN, name])
                self.assertEqual(os.readlink(self.path(name)), 'nowhere')

    def test_main_file_is_dangling_symlink(self):
        os.symlink('nowhere', self.path(MAIN))
        self.assert_not_created([MAIN])

    def test_unknown_lstat_error_counts_as_existing(self):
        for name in (COMMITTED, ERRORS):
            with self.subTest(name=name):
                self.clear_directory()
                self.system = FaultySystem()
                self.system.plan[('lstat', name, 1)] = PermissionError(errno.EACCES, 'denied')
                self.assert_not_created([MAIN])

    def test_close_error_does_not_hide_the_reason(self):
        self.put(COMMITTED, b'old')
        self.system.plan[('close', MAIN, 1)] = IO_ERROR
        self.assert_not_created([MAIN, COMMITTED])


class StopTest(CheckLogTestCase):
    """故障矩阵：标准流程中的每个位置各失败一次."""

    def assert_stopped(self, step, main, failure, marker=None):
        """
        执行标准流程，核对第一次失败之后留下的全部证据.

        failure 是 LOG_FAILURE 中从 mono_ns 到 failed_seq 的内容；marker 是提交标记的内容，
        None 表示没有提交标记。
        """
        log = self.create()
        self.assertEqual(self.run_until_failure(log), step)
        self.assertEqual(self.read(MAIN), main)
        self.assertEqual(self.read(ERRORS), b'{' + failure + b',"verify_list":null}\n')
        self.assertEqual(stat.S_IMODE(os.lstat(self.path(ERRORS)).st_mode), 0o600)
        if marker is None:
            self.assertFalse(os.path.lexists(self.path(COMMITTED)))
        else:
            self.assertEqual(self.read(COMMITTED), marker)
        self.assertEqual(self.system.calls.count(('close', MAIN)), 1)
        self.assertEqual(self.system.calls[-4:], [
            ('open', ERRORS, os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_CLOEXEC, 0o600),
            ('write', ERRORS), ('fsync', ERRORS), ('close', ERRORS)])
        call = json.loads(self.read(ERRORS))['call']
        self.assertEqual(len(self.logged), 1)
        self.assertIn('sim_world', self.logged[0])
        self.assertIn(call + ' 失败', self.logged[0])
        self.assertEqual(self.stderr.getvalue(), '')

        # 计划中的失败都已用完，磁盘相当于恢复正常，但停写之后不再碰任何文件。
        calls = list(self.system.calls)
        self.assertFalse(log.write(*make_start()))
        self.assertFalse(log.flush())
        self.assertFalse(log.finish())
        self.assertEqual(self.system.calls, calls)
        self.assertEqual(self.read(MAIN), main)
        self.assertEqual(len(self.logged), 1)

    def failure(self, mono_ns, call, number, text, failed_seq, run_id=RUN_ID):
        """拼出 LOG_FAILURE 的内容；参数直接是 JSON 中的写法."""
        run_id_text = 'null' if run_id is None else f'"{run_id}"'
        return (
            f'"mono_ns":{mono_ns},"run_id":{run_id_text},"kind":"LOG_FAILURE",'
            f'"call":"{call}","errno":{number},"error":"{text}","failed_seq":{failed_seq}'
        ).encode('utf-8')

    def test_first_record_write(self):
        self.system.plan[('write', MAIN, 1)] = NO_SPACE
        self.assert_stopped(
            'write START', b'', self.failure(1001, 'write', 28, 'no space', 1, run_id=None))

    def test_first_flush(self):
        self.system.plan[('fsync', MAIN, 1)] = IO_ERROR
        self.assert_stopped(
            'flush START', START_LINE,
            self.failure(1001, 'fsync', 5, 'io error', 'null', run_id=None))

    def test_record_write_error(self):
        self.system.plan[('write', MAIN, 3)] = NO_SPACE
        self.assert_stopped(
            'write FIRST', START_LINE + BIND_LINE,
            self.failure(1003, 'write', 28, 'no space', 3))

    def test_record_write_returns_zero(self):
        self.system.plan[('write', MAIN, 3)] = 0
        self.assert_stopped(
            'write FIRST', START_LINE + BIND_LINE,
            self.failure(1003, 'write', 0, 'write 返回 0', 3))

    def test_record_write_error_after_part(self):
        self.system.plan[('write', MAIN, 3)] = 10
        self.system.plan[('write', MAIN, 4)] = NO_SPACE
        self.assert_stopped(
            'write FIRST', START_LINE + BIND_LINE + FIRST_LINE[:10],
            self.failure(1003, 'write', 28, 'no space', 3))

    def test_flush_after_record(self):
        self.system.plan[('fsync', MAIN, 2)] = IO_ERROR
        self.assert_stopped(
            'flush FIRST', START_LINE + BIND_LINE + FIRST_LINE,
            self.failure(1003, 'fsync', 5, 'io error', 'null'))

    def test_flush_before_end(self):
        self.system.plan[('fsync', MAIN, 3)] = IO_ERROR
        self.assert_stopped(
            'finish', START_LINE + BIND_LINE + FIRST_LINE,
            self.failure(1003, 'fsync', 5, 'io error', 'null'))

    def test_end_write(self):
        self.system.plan[('write', MAIN, 4)] = NO_SPACE
        self.assert_stopped(
            'finish', START_LINE + BIND_LINE + FIRST_LINE,
            self.failure(1004, 'write', 28, 'no space', 4))

    def test_flush_after_end(self):
        self.system.plan[('fsync', MAIN, 4)] = IO_ERROR
        self.assert_stopped(
            'finish', START_LINE + BIND_LINE + FIRST_LINE + END_LINE,
            self.failure(1004, 'fsync', 5, 'io error', 'null'))

    def test_close_main_file(self):
        self.system.plan[('close', MAIN, 1)] = IO_ERROR
        self.assert_stopped(
            'finish', START_LINE + BIND_LINE + FIRST_LINE + END_LINE,
            self.failure(1004, 'close', 5, 'io error', 'null'))

    def test_create_commit_marker(self):
        self.system.plan[('open', COMMITTED, 1)] = NO_SPACE
        self.assert_stopped(
            'finish', START_LINE + BIND_LINE + FIRST_LINE + END_LINE,
            self.failure(1004, 'commit', 28, 'no space', 'null'))

    def test_commit_marker_already_exists(self):
        # 建立写入器之后才出现的标记，只能在提交这一步发现。
        original_open = self.system.open

        def open_after_marker_appears(path, flags, mode):
            if path == self.path(COMMITTED):
                self.put(COMMITTED, b'other')
            return original_open(path, flags, mode)

        self.system.open = open_after_marker_appears
        self.assert_stopped(
            'finish', START_LINE + BIND_LINE + FIRST_LINE + END_LINE,
            self.failure(1004, 'commit', errno.EEXIST, os.strerror(errno.EEXIST), 'null'),
            marker=b'other')

    def test_close_error_while_stopping_is_ignored(self):
        self.system.plan[('fsync', MAIN, 2)] = IO_ERROR
        self.system.plan[('close', MAIN, 1)] = NO_SPACE
        self.assert_stopped(
            'flush FIRST', START_LINE + BIND_LINE + FIRST_LINE,
            self.failure(1003, 'fsync', 5, 'io error', 'null'))


class ReportingFailureTest(CheckLogTestCase):

    def test_close_commit_marker_error_keeps_commit(self):
        self.system.plan[('close', COMMITTED, 1)] = IO_ERROR
        log = self.create()
        self.assertIsNone(self.run_until_failure(log))
        self.assertEqual(self.read(COMMITTED), b'')
        self.assertFalse(os.path.lexists(self.path(ERRORS)))
        self.assertEqual(len(self.logged), 1)
        self.assertIn('sim_world', self.logged[0])
        self.assertIn('io error', self.logged[0])
        self.assertEqual(self.stderr.getvalue(), self.logged[0] + '\n')
        with self.assertRaises(RuntimeError):
            log.finish()

    def test_errors_file_failure_goes_to_stderr(self):
        cases = {
            'open': {('open', ERRORS, 1): NO_SPACE},
            'write': {('write', ERRORS, 1): NO_SPACE},
            'write 返回 0': {('write', ERRORS, 1): 0},
            'fsync': {('fsync', ERRORS, 1): NO_SPACE},
            'close': {('close', ERRORS, 1): NO_SPACE},
            'write 和 close': {
                ('write', ERRORS, 1): NO_SPACE, ('close', ERRORS, 1): NO_SPACE},
        }
        for label, plan in cases.items():
            with self.subTest(label=label):
                self.clear_directory()
                self.system = FaultySystem()
                self.system.plan.update(plan)
                self.system.plan[('fsync', MAIN, 1)] = IO_ERROR
                self.logged.clear()
                self.stderr.seek(0)
                self.stderr.truncate()
                log = self.create()
                log.write(*make_start())
                self.assertFalse(log.flush())
                output = self.stderr.getvalue()
                self.assertEqual(output.count('\n'), 1)
                self.assertIn('fsync 失败: io error', output)
                self.assertEqual(len(self.logged), 1)
                self.assertIn('fsync 失败: io error', self.logged[0])
                calls = list(self.system.calls)
                self.assertFalse(log.finish())
                self.assertEqual(self.system.calls, calls)
                self.assertFalse(os.path.lexists(self.path(COMMITTED)))


if __name__ == '__main__':
    unittest.main()
