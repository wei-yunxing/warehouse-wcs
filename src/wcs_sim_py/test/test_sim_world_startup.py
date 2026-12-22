"""sim_world 启动顺序的测试（04 第 8 节，06 第 8.2 节，07 第 1 节的故障矩阵）."""

import errno
import os
import tempfile
import unittest

from faulty_system import FakeClock, FaultySystem
from wcs_sim_py.check_log import CheckLog, CheckLogError
from wcs_sim_py.sim_world_args import ArgumentError
from wcs_sim_py.sim_world_core import TransferReply
from wcs_sim_py.sim_world_startup import create_sim_world
from wcs_sim_py.strict_yaml import ConfigError
from wcs_sim_py.transfer_judge import TransferRequest

MAIN = 'sim_world.jsonl'
COMMITTED = 'sim_world.committed'
ERRORS = 'sim_world.errors.jsonl'
NO_SPACE = OSError(errno.ENOSPC, 'no space')

DEVICES = """\
stations:
  - {id: STATION_B, role: UNLOAD, pose: {x: 5.0, y: 2.0, yaw: 3.14}}
  - {id: STATION_A, role: LOAD, pose: {x: 1.0, y: 2.0, yaw: 0.0}}
amrs:
  - id: robot1
"""
SIM_WORLD = """\
cargo:
  - {id: CARGO-02, location: STATION_B}
  - {id: CARGO-01, location: STATION_A}
"""

START_LINE = (
    b'{"seq":1,"mono_ns":1000,"run_id":null,"kind":"START","replaced":[],'
    b'"process":"sim_world","station_id":null}\n')
WORLD_INIT_LINE = (
    b'{"seq":2,"mono_ns":1001,"run_id":null,"kind":"WORLD_INIT","replaced":[],'
    b'"locations":["STATION_A","STATION_B","robot1"],"cargo":['
    b'{"replaced":[],"cargo_id":"CARGO-01","location":"STATION_A"},'
    b'{"replaced":[],"cargo_id":"CARGO-02","location":"STATION_B"}]}\n')
LOAD = TransferRequest(
    'OP-1', '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b', 'CARGO-01', 'STATION_A', 'robot1')


class SimWorldStartupTest(unittest.TestCase):
    """每个测试从合法的两个配置文件和空的日志目录出发."""

    def setUp(self):
        self.reset()

    def reset(self):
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
        self.system = FaultySystem()
        self.errors = []
        self.infos = []

    def put(self, path, text):
        with open(path, 'w', encoding='utf-8') as stream:
            stream.write(text)

    def read(self, name):
        with open(os.path.join(self.log_dir, name), 'rb') as stream:
            return stream.read()

    def create_log(self, directory, name, log_error):
        return CheckLog(
            directory, name, log_error, system=self.system, clock=FakeClock().read)

    def create(self):
        return create_sim_world(
            self.arguments, self.errors.append, self.infos.append, create_log=self.create_log)

    def assert_no_log(self, error_type, reason):
        """要求启动失败、原因中有 reason，日志目录仍为空，也没有自己输出."""
        with self.assertRaises(error_type) as context:
            self.create()
        self.assertIn(reason, str(context.exception))
        self.assertEqual(os.listdir(self.log_dir), [])
        self.assertEqual(self.errors + self.infos, [])

    def test_world_matches_config_files(self):
        world = self.create()
        self.assertEqual(self.read(MAIN), START_LINE + WORLD_INIT_LINE)
        self.assertEqual(self.system.calls[-1], ('fsync', MAIN))
        self.assertEqual(world.handle_transfer(LOAD), TransferReply('MOVED', ''))
        self.assertEqual(world.find_cargo('CARGO-01'), 'robot1')
        self.assertEqual(self.errors + self.infos, [])

    def test_default_check_log(self):
        world = create_sim_world(self.arguments, self.errors.append, self.infos.append)
        self.assertEqual(world.handle_transfer(LOAD), TransferReply('MOVED', ''))
        self.assertTrue(world.finish())
        self.assertEqual(sorted(os.listdir(self.log_dir)), [COMMITTED, MAIN])

    def test_argument_error(self):
        self.arguments.append('--other')
        self.assert_no_log(ArgumentError, '--other')

    def test_devices_error(self):
        self.put(self.devices_path, DEVICES.replace('UNLOAD', 'OTHER'))
        self.assert_no_log(ConfigError, self.devices_path)

    def test_sim_world_error(self):
        self.put(self.sim_world_path, SIM_WORLD.replace('STATION_A', 'robot1'))
        self.assert_no_log(ConfigError, self.sim_world_path)

    def test_devices_is_checked_before_sim_world(self):
        self.put(self.devices_path, DEVICES.replace('UNLOAD', 'OTHER'))
        self.put(self.sim_world_path, 'other: []\n')
        self.assert_no_log(ConfigError, self.devices_path)

    def test_existing_files_are_kept(self):
        for name in (MAIN, COMMITTED):
            with self.subTest(name=name):
                self.reset()
                self.put(os.path.join(self.log_dir, name), 'old')
                with self.assertRaisesRegex(CheckLogError, name):
                    self.create()
                self.assertEqual(self.read(name), b'old')
                self.assertNotIn('write', [call[0] for call in self.system.calls])

    def test_head_records_failure(self):
        cases = {
            'START 写出': (('write', MAIN, 1), b''),
            'WORLD_INIT 写出': (('write', MAIN, 2), START_LINE),
            '第一次刷新': (('fsync', MAIN, 1), START_LINE + WORLD_INIT_LINE),
        }
        for label, (point, content) in cases.items():
            with self.subTest(label=label):
                self.reset()
                self.system.plan[point] = NO_SPACE
                with self.assertRaisesRegex(CheckLogError, '开头的记录'):
                    self.create()
                self.assertEqual(self.read(MAIN), content)
                self.assertEqual(self.read(ERRORS).count(b'\n'), 1)
                self.assertEqual(sorted(os.listdir(self.log_dir)), [ERRORS, MAIN])
                self.assertEqual(len(self.errors), 1)


if __name__ == '__main__':
    unittest.main()
