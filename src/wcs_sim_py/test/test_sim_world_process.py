"""
sim_world 可执行文件的测试：信号、退出码和启动失败（03 第 5 节，04 第 8 节）.

启动真实的进程，本测试进程中只有客户端。
"""

import json
import os
import signal
import subprocess
import tempfile
import threading
import time
import unittest

import rclpy
from rclpy.executors import SingleThreadedExecutor
from wcs_interfaces.srv import TransferCargo

PACKAGE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXECUTABLE = os.path.join(PACKAGE_DIR, 'scripts', 'sim_world')
MAIN = 'sim_world.jsonl'
COMMITTED = 'sim_world.committed'

DEVICES = """\
stations:
  - {id: STATION_A, role: LOAD, pose: {x: 1.0, y: 2.0, yaw: 0.0}}
amrs:
  - id: robot1
"""
SIM_WORLD = """\
cargo:
  - {id: CARGO-01, location: STATION_A}
"""

# 等待条件成立的上限，只在出错时才会等这么久。
WAIT_LIMIT_SEC = 10.0


def setUpModule():
    rclpy.init()


def tearDownModule():
    rclpy.shutdown()


class SimWorldProcess:
    """一个 sim_world 子进程，持续读取它的标准错误."""

    def __init__(self, arguments):
        environment = dict(os.environ)
        # 测的是源码，不是旧的安装结果；其余路径保留，接口包在那里。
        environment['PYTHONPATH'] = os.pathsep.join(
            [PACKAGE_DIR, environment.get('PYTHONPATH', '')])
        environment['PYTHONDONTWRITEBYTECODE'] = '1'
        self._process = subprocess.Popen(
            [EXECUTABLE] + arguments, env=environment, stderr=subprocess.PIPE)
        self._errors = b''
        # 管道写满时子进程会停在写日志上，所以由单独的线程一直读到它退出。
        self._reader = threading.Thread(target=self._read_errors)
        self._reader.start()

    def _read_errors(self):
        for line in self._process.stderr:
            self._errors += line

    def send_signal(self, signal_number):
        self._process.send_signal(signal_number)

    def wait(self):
        """等进程自己退出，返回退出码和全部标准错误；超过上限时抛 TimeoutExpired."""
        exit_code = self._process.wait(timeout=WAIT_LIMIT_SEC)
        self._reader.join()
        return exit_code, self._errors.decode('utf-8')

    def close(self):
        """进程还在就强制结束，不留残余进程."""
        if self._process.poll() is None:
            self._process.kill()
            self._process.wait()
        self._reader.join()
        self._process.stderr.close()


class SimWorldProcessTest(unittest.TestCase):
    """每个测试从合法的两个配置文件和空的运行目录出发."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.log_dir = os.path.join(directory.name, 'log')
        os.mkdir(self.log_dir)
        self.devices_path = os.path.join(directory.name, 'devices.yaml')
        self.sim_world_path = os.path.join(directory.name, 'sim_world.yaml')
        self.put(self.devices_path, DEVICES)
        self.put(self.sim_world_path, SIM_WORLD)
        self.arguments = [
            '--wcs-devices', self.devices_path, '--wcs-sim-world', self.sim_world_path,
            '--wcs-log-dir', self.log_dir]

    def put(self, path, text):
        with open(path, 'w', encoding='utf-8') as stream:
            stream.write(text)

    def read(self, name):
        with open(os.path.join(self.log_dir, name), encoding='utf-8') as stream:
            return stream.read()

    def launch(self):
        process = SimWorldProcess(self.arguments)
        self.addCleanup(process.close)
        return process

    def launch_until_ready(self):
        """启动进程并等到服务可用；客户端留给用例继续使用."""
        self.node = rclpy.create_node('test_client')
        self.addCleanup(self.node.destroy_node)
        self.executor = SingleThreadedExecutor()
        self.addCleanup(self.executor.shutdown)
        self.executor.add_node(self.node)
        self.client = self.node.create_client(TransferCargo, '/sim_world/transfer_cargo')
        process = self.launch()
        self.assertTrue(
            self.client.wait_for_service(timeout_sec=WAIT_LIMIT_SEC), '服务一直不可用')
        return process

    def move_cargo(self):
        """完成一次移货."""
        future = self.client.call_async(TransferCargo.Request(
            op_id='OP-1', run_id='3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b', cargo_id='CARGO-01',
            from_location='STATION_A', to_location='robot1'))
        deadline = time.monotonic() + WAIT_LIMIT_SEC
        while not future.done() and time.monotonic() < deadline:
            self.executor.spin_once(timeout_sec=0.01)
        self.assertTrue(future.done(), '没有等到应答')
        self.assertEqual(future.result().result, TransferCargo.Response.MOVED)

    def check_committed(self, process, kinds):
        """要求进程正常退出，日志已提交，记录种类依次是 kinds."""
        exit_code, errors = process.wait()
        self.assertEqual(exit_code, 0, errors)
        # 目录中恰好两个文件，也就没有错误文件。
        self.assertEqual(sorted(os.listdir(self.log_dir)), [COMMITTED, MAIN])
        self.assertEqual(self.read(COMMITTED), '')
        records = [json.loads(line) for line in self.read(MAIN).splitlines()]
        self.assertEqual([record['kind'] for record in records], kinds)
        self.assertEqual(records[-1]['total'], len(records))

    def check_startup_failure(self, *reasons):
        """要求进程以 1 退出，标准错误中有每一段原因."""
        exit_code, errors = self.launch().wait()
        self.assertEqual(exit_code, 1, errors)
        self.assertIn('sim_world 启动失败：', errors)
        for reason in reasons:
            self.assertIn(reason, errors)

    def test_interrupted_after_transfer(self):
        process = self.launch_until_ready()
        self.move_cargo()
        process.send_signal(signal.SIGINT)
        self.check_committed(process, ['START', 'WORLD_INIT', 'BIND', 'TRANSFER_FIRST', 'END'])

    def test_terminated_while_idle(self):
        process = self.launch_until_ready()
        process.send_signal(signal.SIGTERM)
        self.check_committed(process, ['START', 'WORLD_INIT', 'END'])

    def test_missing_option(self):
        del self.arguments[:2]
        self.check_startup_failure('缺少选项: --wcs-devices')
        self.assertEqual(os.listdir(self.log_dir), [])

    def test_unknown_ros_option(self):
        self.arguments += ['--ros-args', '--no-such-flag']
        self.check_startup_failure('--no-such-flag')
        self.assertEqual(os.listdir(self.log_dir), [])

    def test_invalid_config(self):
        self.put(self.devices_path, DEVICES.replace('LOAD', 'OTHER'))
        self.check_startup_failure(self.devices_path, 'role 只能是')
        self.assertEqual(os.listdir(self.log_dir), [])

    def test_main_file_exists(self):
        self.put(os.path.join(self.log_dir, MAIN), '旧运行的证据\n')
        self.check_startup_failure(MAIN)
        self.assertEqual(self.read(MAIN), '旧运行的证据\n')
        self.assertEqual(os.listdir(self.log_dir), [MAIN])


if __name__ == '__main__':
    unittest.main()
