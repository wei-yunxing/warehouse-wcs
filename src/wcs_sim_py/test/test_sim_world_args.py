"""sim_world 命令行参数的测试（06 第 8.2 节，04 第 8 节运行目录）."""

import itertools
import os
import tempfile
import unittest

from wcs_sim_py.sim_world_args import ArgumentError, parse_arguments, SimWorldArgs

OPTIONS = ('--wcs-devices', '--wcs-sim-world', '--wcs-log-dir')


class SimWorldArgsTest(unittest.TestCase):
    """每个测试从三个合法的值出发，只改动要测的那一处."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        # 两个配置文件故意不建立：解析参数时不检查它们是否存在。
        self.values = {
            '--wcs-devices': os.path.join(directory.name, 'devices.yaml'),
            '--wcs-sim-world': os.path.join(directory.name, 'sim_world.yaml'),
            '--wcs-log-dir': directory.name,
        }

    def build(self, *options):
        """按给定顺序拼出参数列表，每个选项带上 self.values 中的值."""
        arguments = []
        for option in options:
            arguments += [option, self.values[option]]
        return arguments

    def others(self, excluded):
        """除 excluded 以外的两个选项及其值."""
        return self.build(*[option for option in OPTIONS if option != excluded])

    def expected(self):
        """与 self.values 对应的解析结果."""
        return SimWorldArgs(
            self.values['--wcs-devices'],
            self.values['--wcs-sim-world'],
            self.values['--wcs-log-dir'])

    def assert_rejected(self, arguments, name, category):
        """要求解析失败，原因中既有出错的参数名，也有错误类别."""
        with self.assertRaises(ArgumentError) as context:
            parse_arguments(arguments)
        reason = str(context.exception)
        self.assertIn(name, reason)
        self.assertIn(category, reason)

    def test_any_order_is_accepted(self):
        for order in itertools.permutations(OPTIONS):
            with self.subTest(order=order):
                self.assertEqual(parse_arguments(self.build(*order)), self.expected())

    def test_relative_config_paths_are_returned_unchanged(self):
        self.values['--wcs-devices'] = 'config/devices.yaml'
        # 只有 "--" 开头才算另一个选项，单个 "-" 开头的仍是值。
        self.values['--wcs-sim-world'] = '-sim_world.yaml'
        self.assertEqual(parse_arguments(self.build(*OPTIONS)), self.expected())

    def test_missing_option_is_rejected(self):
        for option in OPTIONS:
            with self.subTest(option=option):
                self.assert_rejected(self.others(option), option, '缺少选项')

    def test_empty_list_is_rejected(self):
        self.assert_rejected([], '--wcs-devices', '缺少选项')

    def test_duplicate_option_is_rejected(self):
        for option in OPTIONS:
            with self.subTest(option=option):
                self.assert_rejected(
                    self.build(*OPTIONS) + self.build(option), option, '重复的选项')

    def test_missing_value_at_end_is_rejected(self):
        for option in OPTIONS:
            with self.subTest(option=option):
                self.assert_rejected(self.others(option) + [option], option, '缺少值')

    def test_missing_value_before_option_is_rejected(self):
        for option in OPTIONS:
            with self.subTest(option=option):
                self.assert_rejected([option] + self.others(option), option, '缺少值')

    def test_value_starting_with_dashes_is_rejected(self):
        self.assert_rejected(
            ['--wcs-devices', '--other'] + self.others('--wcs-devices'),
            '--wcs-devices', '缺少值')

    def test_empty_value_is_rejected(self):
        for option in OPTIONS:
            with self.subTest(option=option):
                self.assert_rejected(self.others(option) + [option, ''], option, '值为空')

    def test_unknown_argument_is_rejected(self):
        for argument in ('--verbose', 'extra', '--wcs-devices=x', '--wcs-dev'):
            with self.subTest(argument=argument):
                self.assert_rejected(
                    self.build(*OPTIONS) + [argument], argument, '不认识的参数')

    def test_relative_log_dir_is_rejected(self):
        # "." 一定存在，所以只会因为不是绝对路径而被拒绝。
        self.values['--wcs-log-dir'] = '.'
        self.assert_rejected(self.build(*OPTIONS), '--wcs-log-dir', '不是绝对路径')

    def test_missing_log_dir_is_rejected(self):
        self.values['--wcs-log-dir'] = os.path.join(self.values['--wcs-log-dir'], 'missing')
        self.assert_rejected(self.build(*OPTIONS), '--wcs-log-dir', '不是已有的目录')

    def test_log_dir_being_a_file_is_rejected(self):
        path = os.path.join(self.values['--wcs-log-dir'], 'file')
        with open(path, 'wb'):
            pass
        self.values['--wcs-log-dir'] = path
        self.assert_rejected(self.build(*OPTIONS), '--wcs-log-dir', '不是已有的目录')


if __name__ == '__main__':
    unittest.main()
