"""
TransferCargo 判断逻辑的测试（04 第 4.7 节）.

判断表各行：运行编号不符见 RunIdTest，同号同内容见 ReplayTest，同号异内容见 ConflictTest，
新操作号的“移动”和“其他”两行见 FirstDecisionTest。
"""

from dataclasses import replace
import unittest

from wcs_sim_py.device_config import Cargo
from wcs_sim_py.transfer_judge import Decision, TransferJudge, TransferRequest

RUN_A = '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b'
RUN_B = '0123456789abcdef0123456789abcdef'
RUN_C = 'ffffffffffffffffffffffffffffffff'

LOAD = TransferRequest('OP-1', RUN_A, 'CARGO-01', 'STATION_A', 'robot1')
UNLOAD = TransferRequest('OP-2', RUN_A, 'CARGO-01', 'robot1', 'STATION_B')

MOVED = Decision('FIRST', 'MOVED', '')
MOVED_AND_BOUND = Decision('FIRST', 'MOVED', '', newly_bound=True)
MOVED_REPLAY = Decision('REPLAY', 'MOVED', '')
INVALID_RUN_ID = Decision('REJECT', 'REJECTED_RUN_ID', '运行编号无效')
OTHER_RUN_ID = Decision('REJECT', 'REJECTED_RUN_ID', '运行编号不符，须整体重启')
CONFLICT = Decision('REJECT', 'REJECTED_CONFLICT', '操作号已用于不同内容，本次没有移动')

INVALID_RUN_IDS = {
    '空串': '',
    '31 位': RUN_A[:31],
    '33 位': RUN_A + '0',
    '含大写': 'F' + RUN_A[1:],
    '含 g': 'g' + RUN_A[1:],
    '前面带空格': ' ' + RUN_A,
    '后面带空格': RUN_A + ' ',
    '末尾带换行': RUN_A + '\n',
    '全角数字': '３' + RUN_A[1:],
}


class TransferJudgeTestCase(unittest.TestCase):
    """CARGO-01 在 STATION_A，CARGO-02 在 STATION_B，车上没有货."""

    def setUp(self):
        self.judge = self.create()

    def create(self):
        return TransferJudge(
            ['STATION_A', 'STATION_B', 'robot1'],
            (Cargo('CARGO-01', 'STATION_A'), Cargo('CARGO-02', 'STATION_B')))

    def check(self, request, decision, location):
        """判断一次请求，比对整个结果和 CARGO-01 之后的位置."""
        self.assertEqual(self.judge.decide(request), decision)
        self.assertEqual(self.judge.find_cargo('CARGO-01'), location)


class RunIdTest(TransferJudgeTestCase):
    """判断表第 1 行：运行编号为空、格式不对，或与绑定的不同."""

    def test_invalid_before_binding(self):
        for label, run_id in INVALID_RUN_IDS.items():
            with self.subTest(label=label):
                self.judge = self.create()
                self.check(replace(LOAD, run_id=run_id), INVALID_RUN_ID, 'STATION_A')
                self.assertIsNone(self.judge.run_id())
                # 被拒的请求不占用操作号，之后的有效编号仍能绑定。
                self.check(LOAD, MOVED_AND_BOUND, 'robot1')
                self.assertEqual(self.judge.run_id(), RUN_A)

    def test_invalid_after_binding(self):
        for label, run_id in INVALID_RUN_IDS.items():
            with self.subTest(label=label):
                self.judge = self.create()
                self.check(LOAD, MOVED_AND_BOUND, 'robot1')
                self.check(replace(UNLOAD, run_id=run_id), INVALID_RUN_ID, 'robot1')
                self.assertEqual(self.judge.run_id(), RUN_A)
                # 无效编号不算“见过不同的编号”，真正不同的编号来时仍要报第一次。
                self.check(
                    replace(UNLOAD, run_id=RUN_B),
                    replace(OTHER_RUN_ID, newly_mismatched=True), 'robot1')
                self.check(UNLOAD, MOVED, 'STATION_B')

    def test_only_first_valid_run_id_is_newly_bound(self):
        self.assertIsNone(self.judge.run_id())
        self.check(LOAD, MOVED_AND_BOUND, 'robot1')
        self.assertEqual(self.judge.run_id(), RUN_A)
        self.check(UNLOAD, MOVED, 'STATION_B')
        self.check(UNLOAD, MOVED_REPLAY, 'STATION_B')

    def test_binding_with_request_that_moves_nothing(self):
        self.check(
            replace(LOAD, cargo_id='CARGO-99'),
            Decision('FIRST', 'NOT_MOVED', "货物不认识: 'CARGO-99'", newly_bound=True),
            'STATION_A')
        self.assertEqual(self.judge.run_id(), RUN_A)

    def test_only_first_other_run_id_is_newly_mismatched(self):
        self.check(LOAD, MOVED_AND_BOUND, 'robot1')
        self.check(
            replace(UNLOAD, run_id=RUN_B),
            replace(OTHER_RUN_ID, newly_mismatched=True), 'robot1')
        self.check(replace(UNLOAD, run_id=RUN_B), OTHER_RUN_ID, 'robot1')
        self.check(replace(UNLOAD, run_id=RUN_C), OTHER_RUN_ID, 'robot1')
        self.assertEqual(self.judge.run_id(), RUN_A)

    def test_original_run_id_still_works_after_mismatch(self):
        self.check(LOAD, MOVED_AND_BOUND, 'robot1')
        self.judge.decide(replace(UNLOAD, run_id=RUN_B))
        self.check(LOAD, MOVED_REPLAY, 'robot1')
        # 被拒的请求带的是同一个操作号，没有写进操作记录，所以这里仍是新操作。
        self.check(UNLOAD, MOVED, 'STATION_B')

    def test_run_id_is_checked_before_operation(self):
        self.check(LOAD, MOVED_AND_BOUND, 'robot1')
        self.check(
            replace(LOAD, run_id=RUN_B),
            replace(OTHER_RUN_ID, newly_mismatched=True), 'robot1')


class FirstDecisionTest(TransferJudgeTestCase):
    """判断表第 4、5 行：新操作号."""

    def setUp(self):
        super().setUp()
        # 先用一条不移动货物的请求绑定编号，后面的结果就不带 newly_bound。
        self.judge.decide(replace(LOAD, op_id='OP-BIND', cargo_id='CARGO-99'))

    def check_not_moved(self, detail, **changes):
        """在装货请求上改动几项，要求首次判定为未移动."""
        self.check(
            replace(LOAD, **changes), Decision('FIRST', 'NOT_MOVED', detail), 'STATION_A')
        self.assertEqual(self.judge.find_cargo('CARGO-02'), 'STATION_B')

    def test_load_then_unload(self):
        self.check(LOAD, MOVED, 'robot1')
        self.check(UNLOAD, MOVED, 'STATION_B')

    def test_target_may_hold_other_cargo(self):
        self.check(replace(LOAD, to_location='STATION_B'), MOVED, 'STATION_B')
        self.assertEqual(self.judge.find_cargo('CARGO-02'), 'STATION_B')

    def test_unknown_cargo(self):
        self.check_not_moved("货物不认识: 'CARGO-99'", cargo_id='CARGO-99')
        self.assertIsNone(self.judge.find_cargo('CARGO-99'))

    def test_unknown_source(self):
        self.check_not_moved("来源位置不认识: 'X'", from_location='X')

    def test_unknown_target(self):
        self.check_not_moved("目标位置不认识: 'X'", to_location='X')

    def test_same_source_and_target(self):
        self.check_not_moved('来源与目标相同: STATION_A', to_location='STATION_A')

    def test_cargo_not_at_source(self):
        self.check_not_moved(
            '货物不在来源位置，实际在 STATION_A', from_location='STATION_B')

    def test_unknown_cargo_comes_before_unknown_source(self):
        self.check_not_moved(
            "货物不认识: 'CARGO-99'", cargo_id='CARGO-99', from_location='X')

    def test_unknown_source_comes_before_unknown_target(self):
        self.check_not_moved("来源位置不认识: 'X'", from_location='X', to_location='Y')

    def test_unknown_source_comes_before_same_unknown_target(self):
        # 目标不认识又与来源相同时，来源必然也不认识，所以结论总是来源不认识。
        self.check_not_moved("来源位置不认识: 'X'", from_location='X', to_location='X')

    def test_unknown_target_comes_before_cargo_not_at_source(self):
        self.check_not_moved(
            "目标位置不认识: 'X'", from_location='STATION_B', to_location='X')

    def test_same_location_comes_before_cargo_not_at_source(self):
        self.check_not_moved(
            '来源与目标相同: STATION_B', from_location='STATION_B', to_location='STATION_B')

    def test_empty_operation_id_is_an_ordinary_id(self):
        self.check(replace(LOAD, op_id=''), MOVED, 'robot1')
        self.check(replace(LOAD, op_id=''), MOVED_REPLAY, 'robot1')


class ReplayTest(TransferJudgeTestCase):
    """判断表第 2 行：同号同内容."""

    def test_moved_is_not_moved_again(self):
        self.check(LOAD, MOVED_AND_BOUND, 'robot1')
        self.check(LOAD, MOVED_REPLAY, 'robot1')

    def test_moved_after_cargo_went_elsewhere(self):
        self.check(LOAD, MOVED_AND_BOUND, 'robot1')
        self.check(UNLOAD, MOVED, 'STATION_B')
        self.check(LOAD, MOVED_REPLAY, 'STATION_B')

    def test_moved_after_cargo_came_back(self):
        # 货物又回到来源位置，重发也不能再移动一次。
        self.check(LOAD, MOVED_AND_BOUND, 'robot1')
        self.check(replace(UNLOAD, to_location='STATION_A'), MOVED, 'STATION_A')
        self.check(LOAD, MOVED_REPLAY, 'STATION_A')

    def test_not_moved_after_condition_is_met(self):
        detail = '货物不在来源位置，实际在 STATION_A'
        self.check(
            UNLOAD, Decision('FIRST', 'NOT_MOVED', detail, newly_bound=True), 'STATION_A')
        self.check(LOAD, MOVED, 'robot1')
        self.check(UNLOAD, Decision('REPLAY', 'NOT_MOVED', detail), 'robot1')


class ConflictTest(TransferJudgeTestCase):
    """判断表第 3 行：同号异内容."""

    def test_conflict_with_moved(self):
        self.check(LOAD, MOVED_AND_BOUND, 'robot1')
        for changes in (
                {'cargo_id': 'CARGO-02'}, {'from_location': 'STATION_B'},
                {'to_location': 'STATION_B'}):
            with self.subTest(changes=changes):
                self.check(replace(LOAD, **changes), CONFLICT, 'robot1')
                self.assertEqual(self.judge.find_cargo('CARGO-02'), 'STATION_B')
                self.check(LOAD, MOVED_REPLAY, 'robot1')

    def test_conflict_with_not_moved(self):
        # 原请求的来源写错；改对来源后内容可以执行，但操作号已经用过，仍不能移动。
        original = replace(LOAD, from_location='STATION_B')
        detail = '货物不在来源位置，实际在 STATION_A'
        self.check(
            original, Decision('FIRST', 'NOT_MOVED', detail, newly_bound=True), 'STATION_A')
        for changes in (
                {'cargo_id': 'CARGO-02'}, {'from_location': 'STATION_A'},
                {'to_location': 'STATION_A'}):
            with self.subTest(changes=changes):
                self.check(replace(original, **changes), CONFLICT, 'STATION_A')
                self.assertEqual(self.judge.find_cargo('CARGO-02'), 'STATION_B')
                self.check(original, Decision('REPLAY', 'NOT_MOVED', detail), 'STATION_A')


class InitialStateTest(unittest.TestCase):

    def test_arguments_are_not_modified(self):
        locations = ['STATION_A', 'robot1']
        cargo = [Cargo('CARGO-01', 'STATION_A')]
        judge = TransferJudge(locations, cargo)
        self.assertEqual(judge.decide(LOAD), MOVED_AND_BOUND)
        self.assertEqual(judge.find_cargo('CARGO-01'), 'robot1')
        self.assertEqual(locations, ['STATION_A', 'robot1'])
        self.assertEqual(cargo, [Cargo('CARGO-01', 'STATION_A')])

    def test_world_without_cargo(self):
        judge = TransferJudge(['STATION_A', 'robot1'], ())
        self.assertIsNone(judge.find_cargo('CARGO-01'))
        self.assertEqual(
            judge.decide(LOAD),
            Decision('FIRST', 'NOT_MOVED', "货物不认识: 'CARGO-01'", newly_bound=True))
        self.assertIsNone(judge.find_cargo('CARGO-01'))


if __name__ == '__main__':
    unittest.main()
