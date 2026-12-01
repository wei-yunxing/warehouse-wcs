"""check_transition_coverage.py 的测试."""

from pathlib import Path
import unittest

from check_transition_coverage import ids_in_cell
from check_transition_coverage import InputError
from check_transition_coverage import leading_ids
from check_transition_coverage import looks_like_id
from check_transition_coverage import parse_spec

SPEC_PATH = Path(__file__).resolve().parent.parent / 'docs' / '04_spec.md'


class IdsInCellTest(unittest.TestCase):

    def test_ranges_and_single_ids_are_expanded(self):
        self.assertEqual(
            ids_in_cell('T01–T03、T29，车辆状态 V01–V02，I1–I3、I9'),
            ['T01', 'T02', 'T03', 'V01', 'V02', 'I1', 'I2', 'I3', 'T29', 'I9'])

    def test_cell_without_ids_is_empty(self):
        for cell in ['', '—', '退避定时器、取消超时', '超时（4.4 节）', '多车：M6', 'FAULT']:
            with self.subTest(cell=cell):
                self.assertEqual(ids_in_cell(cell), [])

    def test_wrong_width_or_embedded_id_is_ignored(self):
        for cell in ['T1', 'T001', 'E10', 'I0x', 'ST01', 'T０１', 'E１']:
            with self.subTest(cell=cell):
                self.assertEqual(ids_in_cell(cell), [])

    def test_bad_range_is_rejected(self):
        for cell in ['T12–T01', 'T05–T05', 'T01–V05', 'E6–E1']:
            with self.subTest(cell=cell):
                with self.assertRaisesRegex(InputError, cell):
                    ids_in_cell(cell)


class LeadingIdsTest(unittest.TestCase):

    def test_single_id(self):
        self.assertEqual(leading_ids('T07_ToSourceNavFailedRetriesExhausted_Fails'), ['T07'])
        self.assertEqual(leading_ids('I2_StationHasAtMostOneActiveOrder'), ['I2'])

    def test_joined_ids_all_count(self):
        self.assertEqual(
            leading_ids('T06T07_ThreeFailuresWithDefaultParams_FailedOnThird'), ['T06', 'T07'])
        self.assertEqual(leading_ids('T07E2_X'), ['T07', 'E2'])

    def test_repeated_id_counts_once(self):
        self.assertEqual(leading_ids('T06T06_X'), ['T06'])

    def test_id_not_followed_by_underscore_does_not_count(self):
        for name in [
                'T01ToT17_HappyPath_CommandSequence',
                'T26ThenAccepted_OldOpAbandonedOnlyAfterAccept',
                'E2E_FullFlow', 'T07', 'T06T07']:
            with self.subTest(name=name):
                self.assertEqual(leading_ids(name), [])
                self.assertTrue(looks_like_id(name))

    def test_wrong_width_does_not_count(self):
        for name in ['T7_X', 'V001_X', 'T016_X', 'E10_X']:
            with self.subTest(name=name):
                self.assertEqual(leading_ids(name), [])
                self.assertTrue(looks_like_id(name))

    def test_later_ids_do_not_count(self):
        self.assertEqual(leading_ids('E3_CancelTimeoutAfterT09_Stale'), ['E3'])
        self.assertEqual(leading_ids('EndedOrderHoldingResources_ReportedOnlyByI1AndI2'), [])

    def test_name_without_id(self):
        for name in [
                '', 'SelfLoopsAndStaleEvents_NoViolation', 'ADR05_AllFree_AllThreeHeldByOrder',
                'DISABLED_T07_X', 'Replay/cancel_during_nav', '_T07_X', 't07_X']:
            with self.subTest(name=name):
                self.assertEqual(leading_ids(name), [])
                self.assertFalse(looks_like_id(name))


class ParseSpecTest(unittest.TestCase):
    """用真实的 04 规格，以及在它上面只改一处的文字."""

    def setUp(self):
        self.text = SPEC_PATH.read_text(encoding='utf-8')

    def changed(self, old, new):
        """返回把 old 换成 new 的规格文字，old 必须恰好出现一次，否则改动可能没有生效."""
        self.assertEqual(self.text.count(old), 1, old)
        return self.text.replace(old, new)

    def assert_rejected(self, text, *expected):
        with self.assertRaises(InputError) as caught:
            parse_spec(text)
        for part in expected:
            self.assertIn(part, str(caught.exception))

    def line_number(self, text, start):
        """返回以 start 开头的那一行的行号，必须恰好有一行."""
        found = [n for n, line in enumerate(text.splitlines(), 1) if line.startswith(start)]
        self.assertEqual(len(found), 1, start)
        return found[0]

    def test_real_spec(self):
        spec = parse_spec(self.text)
        first_stage = (
            [f'T{n:02}' for n in range(1, 27)] + ['T29'] +
            [f'V{n:02}' for n in range(1, 6)] +
            [f'E{n}' for n in range(1, 7)] +
            [f'A{n}' for n in range(1, 6)] +
            ['I1', 'I2', 'I3', 'I4', 'I9'])
        self.assertEqual(len(spec.first_stage), 48)
        self.assertCountEqual(spec.first_stage, first_stage)
        self.assertEqual(len(spec.later), 7)
        self.assertCountEqual(spec.later, ['T27', 'T28', 'A6', 'I5', 'I6', 'I7', 'I8'])
        self.assertEqual(spec.partial, ['T13', 'T19'])

    def test_range_with_hyphen_is_rejected(self):
        self.assert_rejected(
            self.changed('T01–T12、', 'T01-T12、'),
            '只在定义表中：T02、T03、T04、T05、T06、T07、T08、T09、T10、T11；', '只在第 9 节中：无')

    def test_range_with_tilde_is_rejected(self):
        self.assert_rejected(
            self.changed('车辆状态 V01–V05', '车辆状态 V01~V05'), '只在定义表中：V02、V03、V04；')

    def test_missing_id_is_rejected(self):
        # 改后第 1 列只剩一个编号，样子与定义行相同，不能被当成重复定义
        self.assert_rejected(
            self.changed('| T13、T19 | T13 的“FAULT”分支；', '| T19 | '), '只在定义表中：T13；')

    def test_changed_header_is_rejected(self):
        self.assert_rejected(
            self.changed('| 规格项 | M1（纯内核） |', '| 规格项 | M1 |'), '表格开头变了')

    def test_missing_separator_is_rejected(self):
        header = '| 规格项 | M1（纯内核） | 后续阶段 |\n'
        self.assert_rejected(
            self.changed(header + '| --- | --- | --- |\n', header), '表格开头变了')

    def test_later_ids_moved_into_first_stage(self):
        spec = parse_spec(self.changed('| T27、T28 | — |', '| T27、T28 | 实现 |'))
        self.assertEqual(len(spec.first_stage), 50)
        self.assertIn('T27', spec.first_stage)
        self.assertIn('T28', spec.first_stage)
        self.assertEqual(len(spec.later), 5)

    def test_id_also_in_later_column_of_same_row_is_rejected(self):
        text = self.changed('“判定无法确定”和“硬超时”分支：M4', 'T13 的“硬超时”分支：M4')
        row = self.line_number(text, '| T13、T19 |')
        self.assert_rejected(
            text, '同时属于 M1 和后续阶段', f'T13（M1：第 {row} 行；后续阶段：第 {row} 行）')

    def test_id_also_in_later_column_of_other_row_is_rejected(self):
        text = self.changed('| 多车：M6 |', '| 多车、T13：M6 |')
        first_row = self.line_number(text, '| T13、T19 |')
        later_row = self.line_number(text, '| 车辆状态 V01–V05 |')
        self.assert_rejected(text, f'T13（M1：第 {first_row} 行；后续阶段：第 {later_row} 行）')

    def test_id_also_in_row_without_first_stage_is_rejected(self):
        text = self.changed('| T27、T28 | — |', '| T27、T28、T29 | — |')
        first_row = self.line_number(text, '| T01–T12、')
        later_row = self.line_number(text, '| T27、T28、T29 |')
        self.assert_rejected(text, f'T29（M1：第 {first_row} 行；后续阶段：第 {later_row} 行）')

    def test_missing_section_is_rejected(self):
        self.assert_rejected(
            self.changed('## 9. 各阶段生效范围', '## 9. 生效范围'), '实际有 0 个')

    def test_repeated_section_is_rejected(self):
        self.assert_rejected(self.text + '\n## 9. 各阶段生效范围\n', '实际有 2 个')

    def test_empty_text_is_rejected(self):
        self.assert_rejected('', '实际有 0 个')

    def test_section_without_table_is_rejected(self):
        self.assert_rejected('## 9. 各阶段生效范围\n\n没有表格\n', '表格开头变了')

    def test_wrong_column_count_is_rejected(self):
        row = self.line_number(self.text, '| T27、T28 |')
        for new in ['| T27、T28 | M4 |', '| T27、T28 | — | M4 | 备注 |', '| T27、T28 | — | M4']:
            with self.subTest(new=new):
                self.assert_rejected(
                    self.changed('| T27、T28 | — | M4 |', new), f'第 {row} 行不是 3 列')

    def test_reversed_range_is_rejected(self):
        self.assert_rejected(self.changed('T01–T12、', 'T12–T01、'), '范围 T12–T01')

    def test_id_without_definition_is_rejected(self):
        self.assert_rejected(
            self.changed('T20–T26、T29 |', 'T20–T26、T29、T30 |'), '只在第 9 节中：T30')

    def test_repeated_definition_is_rejected(self):
        self.assert_rejected('| V01 | x |\n' + self.text, 'V01 定义了不止一次')

    def test_table_after_section_is_not_read(self):
        spec = parse_spec(self.text + '\n## 10. 其他\n\n| T99 | 只有两列 |\n')
        self.assertEqual(len(spec.first_stage), 48)


if __name__ == '__main__':
    unittest.main()
