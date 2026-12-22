"""
设备配置读取的测试：06 第 8.3 节的共用校验用例，以及表外的读取失败情形.

基线是 06 第 8.1 节的两个样例，表中每个输入只在基线上做一处改动。
"""

from dataclasses import dataclass, replace
import os
import tempfile
import unittest

from wcs_sim_py.device_config import Cargo, DeviceConfig, load_cargo, load_devices, Station
from wcs_sim_py.strict_yaml import ConfigError

DEVICES = """\
# config/devices.yaml
stations:
  - id: STATION_A
    role: LOAD                         # LOAD / UNLOAD / BOTH
    pose: {x: 1.0, y: 2.0, yaw: 0.0}   # map 坐标系，单位米、弧度
  - id: STATION_B
    role: UNLOAD
    pose: {x: 5.0, y: 2.0, yaw: 3.14}
amrs:
  - id: robot1
"""

SIM_WORLD = """\
# config/sim_world.yaml
cargo:
  - {id: CARGO-01, location: STATION_A}
"""

STATION_A = Station('STATION_A', 'LOAD', 1.0, 2.0, 0.0)
STATION_B = Station('STATION_B', 'UNLOAD', 5.0, 2.0, 3.14)
BASE_DEVICES = DeviceConfig((STATION_A, STATION_B), ('robot1',))
BASE_CARGO = (Cargo('CARGO-01', 'STATION_A'),)

STATIONS_BLOCK = DEVICES[DEVICES.index('stations:'):DEVICES.index('amrs:')]
STATION_A_BLOCK = DEVICES[DEVICES.index('  - id: STATION_A'):DEVICES.index('  - id: STATION_B')]


@dataclass(frozen=True)
class Case:
    """一个输入：两个文件改动后的内容和期望结果."""

    label: str
    devices: str
    cargo: str  # None 表示只校验 devices.yaml
    expected: object  # 接受时是取得的值，拒绝时是原因中应出现的文字


def change(text, old, new):
    """把 text 中恰好出现一次的 old 换成 new，避免改动没有生效."""
    if text.count(old) != 1:
        raise AssertionError(f'基线中应当恰好有一处 {old!r}')
    return text.replace(old, new)


def devices_case(label, devices, expected):
    """只涉及 devices.yaml 的输入."""
    return Case(label, devices, None, expected)


def cargo_case(label, cargo, expected, devices=DEVICES):
    """在合法的 devices.yaml 之上校验 sim_world.yaml 的输入."""
    return Case(label, devices, cargo, expected)


def station_b_id(value, expected):
    """改 stations[1].id."""
    return devices_case(value, change(DEVICES, 'id: STATION_B', 'id: ' + value), expected)


def station_a_x(value, expected):
    """改 stations[0].pose.x."""
    return devices_case(value, change(DEVICES, 'x: 1.0', 'x: ' + value), expected)


def station_a_role(value, expected):
    """改 stations[0].role."""
    return devices_case(value, change(DEVICES, 'role: LOAD', 'role: ' + value), expected)


def cargo_id(value, expected):
    """改 cargo[0].id."""
    return cargo_case(value, change(SIM_WORLD, 'id: CARGO-01', 'id: ' + value), expected)


def cargo_location(value, expected):
    """改 cargo[0].location."""
    return cargo_case(
        value, change(SIM_WORLD, 'location: STATION_A', 'location: ' + value), expected)


def with_station_a(**changes):
    """期望值：基线中只有 STATION_A 的某些字段不同."""
    return replace(BASE_DEVICES, stations=(replace(STATION_A, **changes), STATION_B))


def with_station_b(**changes):
    """期望值：基线中只有 STATION_B 的某些字段不同."""
    return replace(BASE_DEVICES, stations=(STATION_A, replace(STATION_B, **changes)))


STATION_B_RENAMED = change(DEVICES, 'id: STATION_B', 'id: STATION_C')
STATION_A_RENAMED = change(DEVICES, 'id: STATION_A', 'id: STATION_C')
CARGO_2_AT_A = '  - {id: CARGO-02, location: STATION_A}\n'
CARGO_2_AT_B = '  - {id: CARGO-02, location: STATION_B}\n'
REORDERED_STATION_A = """\
  - pose: {x: 1.0, y: 2.0, yaw: 0.0}
    role: LOAD
    id: STATION_A
"""

ACCEPTED = {
    'J1': [
        devices_case('devices 不改', DEVICES, BASE_DEVICES),
        cargo_case('sim_world 不改', SIM_WORLD, BASE_CARGO),
    ],
    'J2': [
        cargo_case('cargo: []', 'cargo: []\n', ()),
    ],
    'J3': [
        cargo_case(
            '追加 CARGO-02 在 A', SIM_WORLD + CARGO_2_AT_A,
            BASE_CARGO + (Cargo('CARGO-02', 'STATION_A'),)),
        cargo_case(
            '追加 CARGO-02 在 B', SIM_WORLD + CARGO_2_AT_B,
            BASE_CARGO + (Cargo('CARGO-02', 'STATION_B'),)),
    ],
    'J4': [
        cargo_id('" "', (Cargo(' ', 'STATION_A'),)),
    ],
    'J5': [
        devices_case(
            'BOTH', change(DEVICES, 'role: UNLOAD', 'role: BOTH'), with_station_b(role='BOTH')),
    ],
    'J6': [
        station_b_id('"STATION_B"', BASE_DEVICES),
        station_b_id('! STATION_B', BASE_DEVICES),
        station_b_id('NO', with_station_b(station_id='NO')),
        station_b_id('on', with_station_b(station_id='on')),
        station_b_id('"NULL"', with_station_b(station_id='NULL')),
        station_b_id('!!str NULL', with_station_b(station_id='NULL')),
        station_b_id('station_a', with_station_b(station_id='station_a')),
        station_b_id('_B1', with_station_b(station_id='_B1')),
        station_b_id('B' * 64, with_station_b(station_id='B' * 64)),
    ],
    'J7': [
        station_a_x('1', with_station_a(x=1.0)),
        station_a_x('01.5', with_station_a(x=1.5)),
        station_a_x('-0.0', with_station_a(x=0.0)),
        station_a_x('"1.0"', with_station_a(x=1.0)),
        station_a_x('!!str 1.0', with_station_a(x=1.0)),
        station_a_x('0.' + '0' * 400 + '1', with_station_a(x=0.0)),
    ],
    'J8': [
        devices_case('!!seq', change(DEVICES, 'stations:', 'stations: !!seq'), BASE_DEVICES),
    ],
    'J9': [
        devices_case(
            '键顺序 pose、role、id', change(DEVICES, STATION_A_BLOCK, REORDERED_STATION_A),
            BASE_DEVICES),
    ],
    'J10': [
        devices_case('STATION_C', STATION_B_RENAMED, with_station_b(station_id='STATION_C')),
        cargo_case('货物仍在 STATION_A', SIM_WORLD, BASE_CARGO, devices=STATION_B_RENAMED),
    ],
    'X11': [
        devices_case(
            '单独校验 devices', STATION_A_RENAMED, with_station_a(station_id='STATION_C')),
    ],
}

REJECTED = {
    'X1': [
        devices_case('空文件', '', '没有内容'),
        devices_case('[]', '[]\n', '应当是映射'),
        devices_case('STATION_A', 'STATION_A\n', '应当是映射'),
        devices_case('第二个文档', DEVICES + '---\n{}\n', '只能有一个'),
    ],
    'X2': [
        devices_case('删除 stations', change(DEVICES, STATIONS_BLOCK, ''), "缺少键: 'stations'"),
        devices_case(
            '删除 amrs', change(DEVICES, 'amrs:\n  - id: robot1\n', ''), "缺少键: 'amrs'"),
        devices_case('extra', DEVICES + 'extra: 1\n', "多余的键: 'extra'"),
        devices_case('重复 amrs', DEVICES + 'amrs: [{id: robot1}]\n', "重复的键: 'amrs'"),
        devices_case('重复 "amrs"', DEVICES + '"amrs": [{id: robot1}]\n', "重复的键: 'amrs'"),
    ],
    'X3': [
        devices_case(
            'extra', change(DEVICES, '  - id: STATION_A\n', '  - id: STATION_A\n    extra: 1\n'),
            "多余的键: 'extra'"),
        devices_case(
            '删除 role',
            change(DEVICES, '    role: LOAD                         # LOAD / UNLOAD / BOTH\n', ''),
            "缺少键: 'role'"),
        devices_case(
            '重复 role',
            change(DEVICES, '  - id: STATION_A\n', '  - id: STATION_A\n    role: LOAD\n'),
            "重复的键: 'role'"),
        devices_case(
            '合并键', change(DEVICES, 'role: LOAD', '<<: {role: LOAD}'), "多余的键: '<<'"),
        devices_case(
            '!!int 键', change(DEVICES, 'role: LOAD', '!!int role: LOAD'), '不接受的标签'),
    ],
    'X4': [
        devices_case('删除 yaw', change(DEVICES, ', yaw: 0.0}', '}'), "缺少键: 'yaw'"),
        devices_case('z', change(DEVICES, 'yaw: 0.0}', 'yaw: 0.0, z: 0.0}'), "多余的键: 'z'"),
        devices_case(
            '列表', change(DEVICES, '{x: 1.0, y: 2.0, yaw: 0.0}', '[1.0, 2.0, 0.0]'),
            '应当是映射'),
        devices_case(
            '标量', change(DEVICES, '{x: 1.0, y: 2.0, yaw: 0.0}', '1.0'), '应当是映射'),
        devices_case(
            '!!str', change(DEVICES, '{x: 1.0,', '!!str {x: 1.0,'), '不接受的标签'),
    ],
    'X5': [
        devices_case(
            'stations: []', change(DEVICES, STATIONS_BLOCK, 'stations: []\n'),
            'stations 不能为空'),
        devices_case(
            'amrs: []', change(DEVICES, 'amrs:\n  - id: robot1\n', 'amrs: []\n'),
            'amrs 不能为空'),
        devices_case(
            'stations: {}', change(DEVICES, STATIONS_BLOCK, 'stations: {}\n'), '应当是列表'),
        devices_case(
            'amrs: robot1', change(DEVICES, 'amrs:\n  - id: robot1\n', 'amrs: robot1\n'),
            '应当是列表'),
        devices_case(
            '工作站是标量', change(DEVICES, STATION_A_BLOCK, '  - STATION_A\n'), '应当是映射'),
    ],
    'X6': [
        station_b_id('NULL', '空值写法'),
        station_b_id('null', '空值写法'),
        station_b_id('Null', '空值写法'),
        station_b_id('~', '空值写法'),
        station_b_id('', '空值写法'),
        station_b_id('""', '编号不合规'),
        station_b_id('[STATION_B]', '应当是标量'),
        station_b_id('STATION-B', '编号不合规'),
        station_b_id('1STATION', '编号不合规'),
        station_b_id('STATIÓN_B', '编号不合规'),
        station_b_id('"STATION_B "', '编号不合规'),
        station_b_id('B' * 65, '编号不合规'),
        station_b_id('STATION_A', '编号重复'),
        station_b_id('!foo STATION_B', '不接受的标签'),
        station_b_id('&s STATION_B', '不接受锚点'),
    ],
    'X7': [
        devices_case('追加 robot1', DEVICES + '  - {id: robot1}\n', '编号重复'),
        devices_case(
            '与工作站同号', change(DEVICES, 'id: robot1', 'id: STATION_A'), '编号重复'),
        devices_case('robot-1', change(DEVICES, 'id: robot1', 'id: robot-1'), '编号不合规'),
    ],
    'X8': [
        station_a_role('load', 'role 只能是'),
        station_a_role('""', 'role 只能是'),
        station_a_role('LOAD_UNLOAD', 'role 只能是'),
    ],
    'X9': [
        station_a_x('1e3', '不是十进制数'),
        station_a_x('.5', '不是十进制数'),
        station_a_x('1.', '不是十进制数'),
        station_a_x('+1.0', '不是十进制数'),
        station_a_x('inf', '不是十进制数'),
        station_a_x('nan', '不是十进制数'),
        station_a_x('abc', '不是十进制数'),
        station_a_x('', '空值写法'),
        station_a_x('" 1.0"', '不是十进制数'),
        station_a_x(r'"1.0\n"', '不是十进制数'),
        station_a_x('!!int 1', '不接受的标签'),
        station_a_x('9' * 400, '超出范围'),
    ],
    'X10': [
        devices_case(
            '&p 和 *p',
            change(
                change(DEVICES, '{x: 1.0,', '&p {x: 1.0,'),
                '{x: 5.0, y: 2.0, yaw: 3.14}', '*p'),
            '不接受锚点'),
    ],
    'X11': [
        cargo_case('货物位置悬空', SIM_WORLD, '货物位置不是工作站', devices=STATION_A_RENAMED),
    ],
    'Y1': [
        cargo_case('空文件', '', '没有内容'),
        cargo_case('[]', '[]\n', '应当是映射'),
        cargo_case('第二个文档', SIM_WORLD + '---\n{}\n', '只能有一个'),
    ],
    'Y2': [
        # 文件只有 cargo 一个顶层键，删掉它之后是空映射。
        cargo_case('删除 cargo', '{}\n', "缺少键: 'cargo'"),
        cargo_case('顶层 extra', SIM_WORLD + 'extra: 1\n', "多余的键: 'extra'"),
        cargo_case(
            '货物 extra', change(SIM_WORLD, 'STATION_A}', 'STATION_A, extra: 1}'),
            "多余的键: 'extra'"),
        cargo_case('cargo: {}', 'cargo: {}\n', '应当是列表'),
    ],
    'Y3': [
        cargo_id('""', '货物编号为空'),
        cargo_id('NULL', '空值写法'),
        cargo_id('[CARGO-01]', '应当是标量'),
    ],
    'Y4': [
        cargo_case(
            '同号', SIM_WORLD + '  - {id: CARGO-01, location: STATION_B}\n', '货物编号重复'),
        cargo_case(
            '解码后同号', SIM_WORLD + r'  - {id: "\x43ARGO-01", location: STATION_B}' + '\n',
            '货物编号重复'),
    ],
    'Y5': [
        cargo_location('STATION_C', '货物位置不是工作站'),
        cargo_location('robot1', '货物位置不是工作站'),
        cargo_location('"STATION_A "', '货物位置不是工作站'),
    ],
}


class ConfigFileTestCase(unittest.TestCase):
    """提供临时目录、写文件和检查 ConfigError 的公共部分."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = directory.name
        self.devices_path = os.path.join(self.directory, 'devices.yaml')
        self.cargo_path = os.path.join(self.directory, 'sim_world.yaml')

    def write(self, path, content):
        """写入文本（按 UTF-8）或原始字节."""
        data = content.encode('utf-8') if isinstance(content, str) else content
        with open(path, 'wb') as stream:
            stream.write(data)

    def assert_config_error(self, path, reason, load, *arguments):
        """调用 load，要求它抛出指向 path、原因含 reason 的 ConfigError."""
        with self.assertRaises(ConfigError) as context:
            load(*arguments)
        error = context.exception
        self.assertEqual(error.path, path)
        self.assertIn(path, str(error))
        self.assertIn(reason, error.reason)
        return error


class SharedCaseTest(ConfigFileTestCase):
    """06 第 8.3 节的共用校验用例，每个编号一个测试."""

    def run_accepted(self, number, expected_count):
        executed = 0
        for case in ACCEPTED[number]:
            with self.subTest(number=number, input=case.label):
                executed += 1
                self.write(self.devices_path, case.devices)
                devices = load_devices(self.devices_path)
                if case.cargo is None:
                    self.assertEqual(devices, case.expected)
                else:
                    self.write(self.cargo_path, case.cargo)
                    self.assertEqual(load_cargo(self.cargo_path, devices), case.expected)
        self.assertEqual(executed, expected_count)

    def run_rejected(self, number, expected_count):
        executed = 0
        for case in REJECTED[number]:
            with self.subTest(number=number, input=case.label):
                executed += 1
                self.write(self.devices_path, case.devices)
                if case.cargo is None:
                    self.assert_config_error(
                        self.devices_path, case.expected, load_devices, self.devices_path)
                else:
                    self.write(self.cargo_path, case.cargo)
                    devices = load_devices(self.devices_path)
                    self.assert_config_error(
                        self.cargo_path, case.expected, load_cargo, self.cargo_path, devices)
        self.assertEqual(executed, expected_count)

    def test_case_totals(self):
        """两张表的输入总数与 06 一致，并且每个编号都有对应的测试."""
        self.assertEqual(sum(len(cases) for cases in ACCEPTED.values()), 27)
        self.assertEqual(sum(len(cases) for cases in REJECTED.values()), 74)
        names = unittest.defaultTestLoader.getTestCaseNames(SharedCaseTest)
        for number in ACCEPTED:
            self.assertIn(f'test_{number.lower()}_accepted', names)
        for number in REJECTED:
            self.assertIn(f'test_{number.lower()}_rejected', names)

    def test_j1_accepted(self):
        self.run_accepted('J1', 2)

    def test_j2_accepted(self):
        self.run_accepted('J2', 1)

    def test_j3_accepted(self):
        self.run_accepted('J3', 2)

    def test_j4_accepted(self):
        self.run_accepted('J4', 1)

    def test_j5_accepted(self):
        self.run_accepted('J5', 1)

    def test_j6_accepted(self):
        self.run_accepted('J6', 9)

    def test_j7_accepted(self):
        self.run_accepted('J7', 6)

    def test_j8_accepted(self):
        self.run_accepted('J8', 1)

    def test_j9_accepted(self):
        self.run_accepted('J9', 1)

    def test_j10_accepted(self):
        self.run_accepted('J10', 2)

    def test_x11_accepted(self):
        self.run_accepted('X11', 1)

    def test_x1_rejected(self):
        self.run_rejected('X1', 4)

    def test_x2_rejected(self):
        self.run_rejected('X2', 5)

    def test_x3_rejected(self):
        self.run_rejected('X3', 5)

    def test_x4_rejected(self):
        self.run_rejected('X4', 5)

    def test_x5_rejected(self):
        self.run_rejected('X5', 5)

    def test_x6_rejected(self):
        self.run_rejected('X6', 15)

    def test_x7_rejected(self):
        self.run_rejected('X7', 3)

    def test_x8_rejected(self):
        self.run_rejected('X8', 3)

    def test_x9_rejected(self):
        self.run_rejected('X9', 12)

    def test_x10_rejected(self):
        self.run_rejected('X10', 1)

    def test_x11_rejected(self):
        self.run_rejected('X11', 1)

    def test_y1_rejected(self):
        self.run_rejected('Y1', 3)

    def test_y2_rejected(self):
        self.run_rejected('Y2', 4)

    def test_y3_rejected(self):
        self.run_rejected('Y3', 3)

    def test_y4_rejected(self):
        self.run_rejected('Y4', 2)

    def test_y5_rejected(self):
        self.run_rejected('Y5', 3)


class OtherInputTest(ConfigFileTestCase):
    """06 第 8.3 节表外的输入."""

    def reject_devices(self, content, reason):
        """把 content 写成 devices.yaml 并要求它被拒绝."""
        self.write(self.devices_path, content)
        return self.assert_config_error(
            self.devices_path, reason, load_devices, self.devices_path)

    def test_missing_file_is_rejected(self):
        error = self.assert_config_error(
            self.devices_path, '读取失败', load_devices, self.devices_path)
        self.assertIsNone(error.line)
        self.assertEqual(str(error), f'{self.devices_path}: {error.reason}')

    def test_directory_is_rejected(self):
        self.assert_config_error(self.directory, '读取失败', load_devices, self.directory)

    def test_missing_cargo_file_is_rejected(self):
        self.assert_config_error(
            self.cargo_path, '读取失败', load_cargo, self.cargo_path, BASE_DEVICES)

    def test_invalid_utf8_is_rejected(self):
        self.reject_devices(b'stations: \xc3(\n', 'YAML 解析失败')

    def test_escape_out_of_range_is_rejected(self):
        for escape in (r'\UFFFFFFFF', r'\U00110000'):
            with self.subTest(escape=escape):
                self.reject_devices('stations: "' + escape + '"\n', 'YAML 解析失败')

    def test_too_deep_nesting_is_rejected(self):
        self.reject_devices(b'[' * 3000 + b']' * 3000, '嵌套过深')

    def test_alias_without_anchor_is_rejected(self):
        self.reject_devices(
            change(DEVICES, '{x: 5.0, y: 2.0, yaw: 3.14}', '*p'), '不接受别名')

    def test_non_scalar_key_is_rejected(self):
        self.reject_devices(
            change(DEVICES, '- id: robot1', '- {? [id] : robot1}'), '键应当是标量')

    def test_explicit_default_tags_are_accepted(self):
        content = change(DEVICES, '  - id: STATION_A', '  - !!map\n    id: STATION_A')
        content = change(content, '{x: 1.0,', '! {x: 1.0,')
        content = change(content, 'amrs:', 'amrs: !')
        self.write(self.devices_path, content)
        self.assertEqual(load_devices(self.devices_path), BASE_DEVICES)

    def test_file_order_is_kept(self):
        # 编号故意倒着写，读取方如果排序或用集合保存就会被发现。
        self.write(
            self.devices_path, change(DEVICES, '- id: robot1', '- id: robot2\n  - id: robot1'))
        devices = load_devices(self.devices_path)
        self.assertEqual(devices.amr_ids, ('robot2', 'robot1'))
        self.write(self.cargo_path, change(SIM_WORLD, 'cargo:\n', 'cargo:\n' + CARGO_2_AT_B))
        self.assertEqual(
            load_cargo(self.cargo_path, devices),
            (Cargo('CARGO-02', 'STATION_B'),) + BASE_CARGO)

    def test_non_specific_tag_null_cargo_id_is_accepted(self):
        self.write(self.cargo_path, change(SIM_WORLD, 'id: CARGO-01', 'id: ! NULL'))
        self.assertEqual(
            load_cargo(self.cargo_path, BASE_DEVICES), (Cargo('NULL', 'STATION_A'),))

    def test_id_with_trailing_newline_is_rejected(self):
        # 双引号中的 \n 解码后是真正的换行。
        self.reject_devices(
            change(DEVICES, 'id: STATION_B', r'id: "STATION_B\n"'), '编号不合规')

    def test_negative_pose_values_are_accepted(self):
        self.write(
            self.devices_path,
            change(DEVICES, '{x: 1.0, y: 2.0, yaw: 0.0}', '{x: -1.5, y: -2.5, yaw: -0.5}'))
        self.assertEqual(
            load_devices(self.devices_path), with_station_a(x=-1.5, y=-2.5, yaw=-0.5))

    def test_fullwidth_digit_is_rejected(self):
        self.reject_devices(change(DEVICES, 'x: 1.0', 'x: １'), '不是十进制数')

    def test_field_error_reports_line(self):
        error = self.reject_devices(change(DEVICES, 'role: LOAD', 'role: load'), 'role 只能是')
        self.assertEqual(error.line, 4)
        self.assertEqual(str(error), f'{self.devices_path} 第 4 行: {error.reason}')

    def test_event_error_reports_line(self):
        error = self.reject_devices(change(DEVICES, 'id: robot1', 'id: &r robot1'), '不接受锚点')
        self.assertEqual(error.line, 10)

    def test_syntax_error_reports_line(self):
        error = self.reject_devices('stations: []\namrs: ]\n', 'YAML 解析失败')
        self.assertEqual(error.line, 2)


if __name__ == '__main__':
    unittest.main()
