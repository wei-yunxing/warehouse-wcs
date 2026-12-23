"""
sim_world 的 ROS 节点和执行循环的测试（04 第 4.7 节，05 第 1.3 节，03 第 5 节）.

节点与客户端在同一进程内真实收发，只验证转换和接线，业务规则由不依赖 ROS 的测试覆盖。
"""

import errno
import json
import os
import tempfile
import time
from types import SimpleNamespace
import unittest

from faulty_system import FakeClock, FaultySystem
import rclpy
from rclpy.executors import SingleThreadedExecutor
from wcs_interfaces.srv import GetCargo, TransferCargo
from wcs_sim_py.check_log import CheckLog
from wcs_sim_py.device_config import Cargo, DeviceConfig, Station
from wcs_sim_py.sim_world_core import SimWorld
from wcs_sim_py.sim_world_main import run_sim_world
from wcs_sim_py.sim_world_node import NoReply, SimWorldNode

RUN_A = '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b'
RUN_B = '0123456789abcdef0123456789abcdef'
MAIN = 'sim_world.jsonl'
COMMITTED = 'sim_world.committed'
NO_SPACE = OSError(errno.ENOSPC, 'no space')
# 启动时刷新第 1 次；没有请求时，结束记录之后的刷新是第 3 次。
SECOND_FSYNC = ('fsync', MAIN, 2)
THIRD_FSYNC = ('fsync', MAIN, 3)

DEVICES = DeviceConfig(
    (Station('STATION_A', 'LOAD', 1.0, 2.0, 0.0), Station('STATION_B', 'UNLOAD', 5.0, 2.0, 0.0)),
    ('robot1',))
CARGO = (Cargo('CARGO-01', 'STATION_A'),)

# 等待条件成立的上限，只在出错时才会等这么久。
WAIT_LIMIT_SEC = 10.0
# 判断“没有应答”时继续观察的时间。
QUIET_SEC = 1.0


def setUpModule():
    rclpy.init()


def tearDownModule():
    rclpy.shutdown()


def make_transfer(op_id, run_id=RUN_A, from_location='STATION_A', to_location='robot1'):
    return TransferCargo.Request(
        op_id=op_id, run_id=run_id, cargo_id='CARGO-01',
        from_location=from_location, to_location=to_location)


class SimWorldNodeTestCase(unittest.TestCase):
    """提供已启动的 SimWorld、它的节点和一个客户端节点，都在同一个执行器中."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = directory.name
        self.system = FaultySystem()
        self.log_errors = []
        self.run_errors = []
        check_log = CheckLog(
            self.directory, 'sim_world', self.log_errors.append,
            system=self.system, clock=FakeClock().read)
        self.world = SimWorld(check_log, DEVICES, CARGO, self.log_errors.append, lambda _: None)
        self.assertTrue(self.world.start())

        self.executor = SingleThreadedExecutor()
        self.addCleanup(self.executor.shutdown)
        self.add_node(SimWorldNode(self.world))
        self.client_node = self.add_node(rclpy.create_node('test_client'))
        self.transfer_client = self.client_node.create_client(
            TransferCargo, '/sim_world/transfer_cargo')
        self.query_client = self.client_node.create_client(GetCargo, '/sim_world/get_cargo')
        for client in (self.transfer_client, self.query_client):
            self.assertTrue(client.wait_for_service(timeout_sec=WAIT_LIMIT_SEC))
        self.no_reply_count = 0

    def add_node(self, node):
        self.executor.add_node(node)
        self.addCleanup(node.destroy_node)
        return node

    def spin_until(self, condition, limit_sec=WAIT_LIMIT_SEC):
        """处理回调直到条件成立，返回条件是否成立；不应答的次数另外记下."""
        deadline = time.monotonic() + limit_sec
        while not condition():
            if time.monotonic() >= deadline:
                return False
            try:
                self.executor.spin_once(timeout_sec=0.01)
            except NoReply:
                self.no_reply_count += 1
        return True

    def call(self, client, request):
        """发一次请求并等到应答."""
        future = client.call_async(request)
        self.assertTrue(self.spin_until(future.done), '没有等到应答')
        return future.result()

    def check_transfer(self, request, result, detail):
        response = self.call(self.transfer_client, request)
        self.assertEqual((response.result, response.detail), (result, detail))

    def check_cargo(self, cargo_id, found, location):
        response = self.call(self.query_client, GetCargo.Request(cargo_id=cargo_id))
        self.assertEqual((response.found, response.location), (found, location))

    def check_no_reply(self, request):
        """要求节点处理了这次请求，并且客户端始终收不到应答."""
        count = self.no_reply_count
        future = self.transfer_client.call_async(request)
        self.spin_until(lambda: future.done() or self.no_reply_count > count)
        self.assertFalse(self.spin_until(future.done, QUIET_SEC), '收到了不该有的应答')
        self.assertEqual(self.no_reply_count, count + 1)

    def read_records(self):
        with open(os.path.join(self.directory, MAIN), encoding='utf-8') as stream:
            return [json.loads(line) for line in stream]

    def read_kinds(self):
        return [record['kind'] for record in self.read_records()]

    def is_committed(self):
        return os.path.lexists(os.path.join(self.directory, COMMITTED))


class ServiceTest(SimWorldNodeTestCase):

    def test_moved(self):
        self.check_transfer(make_transfer('OP-1'), 1, '')
        # 五个请求字段的值互不相同，接错任何两个都会在记录中看出来。
        self.assertEqual(self.read_records()[-1], {
            'seq': 4, 'mono_ns': 1003, 'run_id': RUN_A, 'kind': 'TRANSFER_FIRST',
            'replaced': [], 'op_id': 'OP-1', 'cargo_id': 'CARGO-01',
            'from_location': 'STATION_A', 'to_location': 'robot1',
            'result': 'MOVED', 'detail': ''})
        self.check_cargo('CARGO-01', True, 'robot1')

    def test_other_results(self):
        # 用 05 第 1.3 节的数值而不是常量名，对照表接错时才能发现。
        self.check_transfer(
            make_transfer('OP-1', from_location='STATION_B'),
            2, '货物不在来源位置，实际在 STATION_A')
        self.check_transfer(
            make_transfer('OP-2', run_id=RUN_B), 3, '运行编号不符，须整体重启')
        self.check_transfer(
            make_transfer('OP-1', to_location='STATION_B'),
            4, '操作号已用于不同内容，本次没有移动')
        self.check_cargo('CARGO-01', True, 'STATION_A')

    def test_unknown_cargo(self):
        self.check_cargo('CARGO-99', False, '')

    def test_flush_failure_stops_replies(self):
        self.system.plan[SECOND_FSYNC] = NO_SPACE
        self.check_no_reply(make_transfer('OP-1'))
        self.check_no_reply(make_transfer('OP-2', from_location='robot1', to_location='STATION_B'))
        # 第一次移动已经发生，不改回去；停写之后的第二次没有再移动。
        self.check_cargo('CARGO-01', True, 'robot1')


class RunSimWorldTest(SimWorldNodeTestCase):

    def run_until(self, condition):
        """运行到条件成立为止；到上限时也要求退出，不让出错的用例一直等."""
        deadline = time.monotonic() + WAIT_LIMIT_SEC
        return run_sim_world(
            self.executor, self.world,
            lambda: condition() or time.monotonic() >= deadline,
            SimpleNamespace(error=self.run_errors.append))

    def add_timer(self, callback):
        return self.add_node(rclpy.create_node('test_timer')).create_timer(0.001, callback)

    def test_stop_while_running(self):
        calls = []
        self.add_timer(lambda: calls.append('timer'))
        self.assertTrue(self.run_until(lambda: calls))
        self.assertNotEqual(calls, [])
        self.assertTrue(self.is_committed())
        self.assertEqual(self.read_kinds(), ['START', 'WORLD_INIT', 'END'])
        self.assertEqual(self.run_errors, [])

    def test_stop_requested_beforehand(self):
        calls = []
        timer = self.add_timer(lambda: calls.append('timer'))
        deadline = time.monotonic() + WAIT_LIMIT_SEC
        while not timer.is_ready() and time.monotonic() < deadline:
            time.sleep(0.001)
        # 先确认确实有回调等着处理，否则下面的“没有处理”说明不了问题。
        self.assertTrue(timer.is_ready())
        self.assertTrue(self.run_until(lambda: True))
        self.assertEqual(calls, [])
        self.assertTrue(self.is_committed())

    def test_callback_error(self):
        def fail():
            raise RuntimeError('测试用的异常')

        self.add_timer(fail)
        self.assertFalse(self.run_until(lambda: False))
        self.assertFalse(self.is_committed())
        self.assertEqual(self.read_kinds(), ['START', 'WORLD_INIT'])
        self.assertEqual(len(self.run_errors), 1)
        self.assertIn('RuntimeError: 测试用的异常', self.run_errors[0])

    def test_finish_failure(self):
        self.system.plan[THIRD_FSYNC] = NO_SPACE
        self.assertFalse(self.run_until(lambda: True))
        self.assertFalse(self.is_committed())
        self.assertEqual(len(self.run_errors), 1)
        self.assertIn('没有提交', self.run_errors[0])

    def test_no_reply_keeps_running(self):
        self.system.plan[SECOND_FSYNC] = NO_SPACE
        transfer = self.transfer_client.call_async(make_transfer('OP-1'))
        queries = []

        def is_query_answered():
            # 停写之后才发查询，这样它的应答一定来自那次不应答之后的循环。
            if self.log_errors and not queries:
                queries.append(
                    self.query_client.call_async(GetCargo.Request(cargo_id='CARGO-01')))
            return bool(queries) and queries[0].done()

        self.assertFalse(self.run_until(is_query_answered))
        self.assertEqual(len(queries), 1)
        self.assertTrue(queries[0].done())
        response = queries[0].result()
        self.assertEqual((response.found, response.location), (True, 'robot1'))
        self.assertFalse(transfer.done())
        self.assertFalse(self.is_committed())


if __name__ == '__main__':
    unittest.main()
