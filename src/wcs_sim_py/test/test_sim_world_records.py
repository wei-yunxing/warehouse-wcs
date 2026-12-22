"""sim_world 各种记录的测试：种类名、字段、顺序和取值（06 第 7.4 节）."""

import unittest

from wcs_sim_py.check_log_encoding import encode_record
from wcs_sim_py.device_config import Cargo
from wcs_sim_py.sim_world_records import (
    make_start, make_transfer_first, make_transfer_reject, make_transfer_replay,
    make_world_init)

RUN_ID = '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b'
OP_ID = 'ORD-000001-02-LOAD'


class SimWorldRecordsTest(unittest.TestCase):

    def assert_record(self, record, kind, items):
        """比对种类名和字段；字典相等不看顺序，所以转成列表再比."""
        actual_kind, fields = record
        self.assertEqual(actual_kind, kind)
        self.assertEqual(list(fields.items()), items)

    def test_start(self):
        self.assert_record(
            make_start(), 'START', [('process', 'sim_world'), ('station_id', None)])

    def test_world_init_is_sorted(self):
        kind, fields = make_world_init(
            ['robot1', 'STATION_B', 'STATION_A'],
            (Cargo('CARGO-02', 'STATION_A'), Cargo('CARGO-01', 'STATION_B')))
        self.assertEqual(kind, 'WORLD_INIT')
        self.assertEqual(list(fields), ['locations', 'cargo'])
        self.assertEqual(fields['locations'], ['STATION_A', 'STATION_B', 'robot1'])
        self.assertEqual(
            [list(item.items()) for item in fields['cargo']],
            [
                [('cargo_id', 'CARGO-01'), ('location', 'STATION_B')],
                [('cargo_id', 'CARGO-02'), ('location', 'STATION_A')],
            ])

    def test_world_init_is_sorted_by_written_value(self):
        # 原值中 U+D800 在 U+E000 之前，写出时换成 U+FFFD，就排到了后面。
        kind, fields = make_world_init(
            ['\ud800', '\ue000'], (Cargo('\ud800', 'A'), Cargo('\ue000', 'A')))
        self.assertEqual(
            encode_record(2, 5, None, kind, fields),
            (
                '{"seq":2,"mono_ns":5,"run_id":null,"kind":"WORLD_INIT",'
                '"replaced":["locations"],"locations":["\ue000","\ufffd"],"cargo":['
                '{"replaced":[],"cargo_id":"\ue000","location":"A"},'
                '{"replaced":["cargo_id"],"cargo_id":"\ufffd","location":"A"}]}\n'
            ).encode('utf-8'))

    def test_world_init_without_cargo(self):
        self.assert_record(
            make_world_init(['STATION_A'], ()),
            'WORLD_INIT', [('locations', ['STATION_A']), ('cargo', [])])

    def test_transfer_first(self):
        for result in ('MOVED', 'NOT_MOVED'):
            with self.subTest(result=result):
                self.assert_record(
                    make_transfer_first(
                        OP_ID, 'CARGO-01', 'STATION_A', 'robot1', result, '说明'),
                    'TRANSFER_FIRST',
                    [
                        ('op_id', OP_ID), ('cargo_id', 'CARGO-01'),
                        ('from_location', 'STATION_A'), ('to_location', 'robot1'),
                        ('result', result), ('detail', '说明'),
                    ])

    def test_transfer_first_matches_example(self):
        kind, fields = make_transfer_first(
            OP_ID, 'CARGO-01', 'STATION_A', 'robot1', 'NOT_MOVED',
            '货物不在来源位置，实际在 "STATION_B"\n')
        self.assertEqual(
            encode_record(7, 9000000000, RUN_ID, kind, fields),
            (
                r'{"seq":7,"mono_ns":9000000000,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
                r'"kind":"TRANSFER_FIRST","replaced":[],"op_id":"ORD-000001-02-LOAD",'
                r'"cargo_id":"CARGO-01","from_location":"STATION_A","to_location":"robot1",'
                r'"result":"NOT_MOVED","detail":"货物不在来源位置，实际在 \"STATION_B\"\n"}'
                '\n'
            ).encode('utf-8'))

    def test_transfer_replay(self):
        for result in ('MOVED', 'NOT_MOVED'):
            with self.subTest(result=result):
                self.assert_record(
                    make_transfer_replay(
                        OP_ID, 'CARGO-01', 'STATION_A', 'robot1', result, 4),
                    'TRANSFER_REPLAY',
                    [
                        ('op_id', OP_ID), ('cargo_id', 'CARGO-01'),
                        ('from_location', 'STATION_A'), ('to_location', 'robot1'),
                        ('result', result), ('first_seq', 4),
                    ])

    def test_transfer_reject(self):
        for result in ('REJECTED_RUN_ID', 'REJECTED_CONFLICT'):
            with self.subTest(result=result):
                self.assert_record(
                    make_transfer_reject(
                        OP_ID, 'bad id', 'CARGO-01', 'STATION_A', 'robot1', result, '说明'),
                    'TRANSFER_REJECT',
                    [
                        ('op_id', OP_ID), ('request_run_id', 'bad id'),
                        ('cargo_id', 'CARGO-01'), ('from_location', 'STATION_A'),
                        ('to_location', 'robot1'), ('result', result), ('detail', '说明'),
                    ])

    def test_transfer_first_with_wrong_result_is_rejected(self):
        with self.assertRaises(ValueError):
            make_transfer_first(OP_ID, 'C', 'A', 'B', 'REJECTED_RUN_ID', '')

    def test_transfer_replay_with_wrong_result_is_rejected(self):
        with self.assertRaises(ValueError):
            make_transfer_replay(OP_ID, 'C', 'A', 'B', 'REJECTED_CONFLICT', 4)

    def test_transfer_reject_with_wrong_result_is_rejected(self):
        with self.assertRaises(ValueError):
            make_transfer_reject(OP_ID, '', 'C', 'A', 'B', 'NOT_MOVED', '')


if __name__ == '__main__':
    unittest.main()
