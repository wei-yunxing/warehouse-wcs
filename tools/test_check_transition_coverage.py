"""
check_transition_coverage.py 的测试.

除 ParseSpecTest 读真实的 04 规格外，其余都在临时目录中构造小的样本，不读真实的测试结果。
"""

import contextlib
import io
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock
from xml.sax.saxutils import quoteattr

import check_transition_coverage
from check_transition_coverage import check_fresh
from check_transition_coverage import check_same_tests
from check_transition_coverage import count_tests
from check_transition_coverage import GtestResults
from check_transition_coverage import ids_in_cell
from check_transition_coverage import InputError
from check_transition_coverage import leading_ids
from check_transition_coverage import looks_like_id
from check_transition_coverage import parse_spec
from check_transition_coverage import read_results
from check_transition_coverage import read_source_tests
from check_transition_coverage import SpecIds

SPEC_PATH = Path(__file__).resolve().parent.parent / 'docs' / '04_spec.md'

# 小的规格样本：M1 是 T01、T02、T13、V01，后续阶段是 T27
SMALL_SPEC = """# 规格

| T01 | a |
| T02 | a |
| T13 | a |
| T27 | a |
| V01 | a |

## 9. 各阶段生效范围

| 规格项 | M1（纯内核） | 后续阶段 |
| --- | --- | --- |
| T01–T02、V01 | 实现并测试 | — |
| T13 | T13 的“FAULT”分支 | 其余分支：M4 |
| T27 | — | M4 |
"""

# colcon 在测试程序崩溃、没有写出结果时留下的文件
CRASH_XML = """<?xml version="1.0" encoding="UTF-8"?>
<testsuite name="wcs_core" tests="1" failures="0" time="0.1" errors="1" skipped="0">
  <testcase classname="wcs_core" name="test_a.gtest.missing_result" time="0.1">
    <error message="The test did not generate a result file"/>
  </testcase>
</testsuite>
"""


def case_xml(suite, name, status='run', result='completed', child=''):
    """返回一个测试条目的 XML."""
    return (
        f'<testcase name={quoteattr(name)} status="{status}" result="{result}" '
        f'classname={quoteattr("wcs_core." + suite)}>{child}</testcase>')


def result_xml(cases, tests=None, failures=0, errors=0):
    """返回一个结果文件的内容，tests 默认等于条目数."""
    count = len(cases) if tests is None else tests
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        f'<testsuites tests="{count}" failures="{failures}" errors="{errors}">'
        f'<testsuite>{"".join(cases)}</testsuite></testsuites>\n')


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


class TempDirTest(unittest.TestCase):
    """提供一个临时目录，测试结束后自动删除."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.dir = Path(directory.name)

    def write(self, relative_path, content):
        """写一个文件，内容可以是文字（按 UTF-8）或字节，返回路径."""
        path = self.dir / relative_path
        path.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(content, str):
            content = content.encode('utf-8')
        path.write_bytes(content)
        return path

    def assert_input_error(self, function, *expected):
        with self.assertRaises(InputError) as caught:
            function()
        for part in expected:
            self.assertIn(part, str(caught.exception))


class ReadResultsTest(TempDirTest):

    def assert_rejected(self, *expected):
        self.assert_input_error(lambda: read_results(self.dir), *expected)

    def test_passed_and_not_run_are_separated(self):
        self.write('a.gtest.xml', result_xml([
            case_xml('S', 'T01_Passed'),
            case_xml('S', 'DISABLED_T02_Off', 'notrun', 'suppressed'),
            case_xml('S', 'T13_Skipped', 'run', 'skipped'),
            case_xml('S', 'V01_Odd', 'notrun', 'completed')]))
        self.write('b.gtest.xml', result_xml([case_xml('Inst/P', 'Replay/x')]))
        results = read_results(self.dir)
        self.assertEqual(results.file_count, 2)
        self.assertEqual(results.passed, [('S', 'T01_Passed'), ('Inst/P', 'Replay/x')])
        self.assertEqual(
            results.not_run,
            [('S', 'DISABLED_T02_Off'), ('S', 'T13_Skipped'), ('S', 'V01_Odd')])

    def test_missing_directory_is_rejected(self):
        self.assert_input_error(lambda: read_results(self.dir / 'none'), '没有测试结果')

    def test_directory_without_gtest_files_is_rejected(self):
        self.write('cpplint.xunit.xml', result_xml([]))
        self.assert_rejected('没有测试结果', 'colcon test')

    def test_invalid_xml_is_rejected(self):
        for content in [
                '', '不是 XML', '<testsuites>',
                '<?xml version="1.0" encoding="no-such-code"?><testsuites/>',
                '<?xml version="1.0" encoding="gbk"?><testsuites/>']:
            with self.subTest(content=content):
                self.write('a.gtest.xml', content)
                self.assert_rejected('a.gtest.xml 不是有效的 XML')

    def test_missing_root_attribute_is_rejected(self):
        for name in ['tests', 'failures', 'errors']:
            with self.subTest(name=name):
                self.write(
                    'a.gtest.xml', result_xml([case_xml('S', 'A')]).replace(f' {name}=', ' x='))
                self.assert_rejected('a.gtest.xml 的 <testsuites>', f'缺少属性 {name}')

    def test_missing_case_attribute_is_rejected(self):
        for name in ['name', 'status', 'result', 'classname']:
            with self.subTest(name=name):
                case = case_xml('S', 'A').replace(f' {name}=', ' x=')
                self.write('a.gtest.xml', result_xml([case]))
                self.assert_rejected('a.gtest.xml 的 <testcase>', f'缺少属性 {name}')

    def test_failed_case_is_rejected_with_its_name(self):
        for child in ['<failure message="x"/>', '<error message="x"/>']:
            with self.subTest(child=child):
                # 根元素的计数没有更新时，也要从条目中发现
                self.write('a.gtest.xml', result_xml([
                    case_xml('S', 'Good'), case_xml('S', 'Bad', child=child)]))
                self.assert_rejected('a.gtest.xml 中有失败的测试', '失败的条目：Bad')

    def test_failure_count_without_failed_case_is_rejected(self):
        for counts in [{'failures': 1}, {'errors': 1}]:
            with self.subTest(counts=counts):
                self.write('a.gtest.xml', result_xml([case_xml('S', 'A')], **counts))
                self.assert_rejected('a.gtest.xml 中有失败的测试')

    def test_crashed_program_is_rejected(self):
        self.write('test_a.gtest.xml', CRASH_XML)
        self.assert_rejected('test_a.gtest.xml 中有失败的测试', 'test_a.gtest.missing_result')

    def test_wrong_case_count_is_rejected(self):
        for tests in ['0', '2', 'x']:
            with self.subTest(tests=tests):
                self.write('a.gtest.xml', result_xml([case_xml('S', 'A')], tests=tests))
                self.assert_rejected(f'a.gtest.xml 记录有 {tests} 个测试，实际有 1 个条目')

    def test_repeated_case_is_rejected(self):
        self.write('a.gtest.xml', result_xml([case_xml('S', 'A'), case_xml('S', 'A')]))
        self.assert_rejected('测试 S.A 出现了两次：a.gtest.xml 和 a.gtest.xml')

    def test_same_case_in_two_files_is_rejected(self):
        self.write('a.gtest.xml', result_xml([case_xml('S', 'A')]))
        self.write('b.gtest.xml', result_xml([case_xml('S', 'A', 'notrun', 'suppressed')]))
        self.assert_rejected('测试 S.A 出现了两次：a.gtest.xml 和 b.gtest.xml')

    def test_same_name_in_other_suite_is_accepted(self):
        self.write('a.gtest.xml', result_xml([case_xml('S', 'A'), case_xml('R', 'A')]))
        self.assertEqual(len(read_results(self.dir).passed), 2)


class ReadSourceTestsTest(TempDirTest):

    def test_all_macros_are_read(self):
        self.write('a.cpp', 'TEST(S, A)\n{\n}\nTEST_F(F, B) {}\n')
        self.write('b.cpp', 'TEST_P(P, C)\n{\n}\nTEST(\n  S,\n  LongName)\n{\n}\n')
        self.write('c.hpp', 'TEST(S, InHeader)\n')
        self.assertEqual(
            read_source_tests(self.dir),
            {('S', 'A'), ('F', 'B'), ('P', 'C'), ('S', 'LongName')})

    def test_line_comment_is_not_read_but_disabled_block_is(self):
        self.write('a.cpp', (
            'TEST(S, A)\n// TEST(S, Commented)\n#if 0\nTEST(S, InIf)\n#endif\n'
            '/*\nTEST(S, InBlock)\n*/\nINSTANTIATE_TEST_SUITE_P(I, S, x)\n'))
        self.assertEqual(
            read_source_tests(self.dir), {('S', 'A'), ('S', 'InIf'), ('S', 'InBlock')})

    def test_directory_without_tests_is_rejected(self):
        self.assert_input_error(lambda: read_source_tests(self.dir / 'none'), '没有测试', '0 个')
        self.write('a.cpp', 'int main() {}\n')
        self.assert_input_error(lambda: read_source_tests(self.dir), '没有测试', '读了 1 个')

    def test_other_encoding_is_rejected(self):
        self.write('a.cpp', '// 中文注释\nTEST(S, A)\n'.encode('gbk'))
        self.assert_input_error(lambda: read_source_tests(self.dir), 'a.cpp 不是 UTF-8 编码')


class CheckFreshTest(TempDirTest):

    def setUp(self):
        super().setUp()
        self.source = self.write('src/a.cpp', 'x')
        self.nested = self.write('src/include/a.hpp', 'x')
        self.first = self.write('results/a.gtest.xml', 'x')
        self.second = self.write('results/b.gtest.xml', 'x')
        for path in [self.source, self.nested, self.first, self.second]:
            os.utime(path, (1000, 1000))

    def check(self):
        check_fresh([self.first, self.second], [self.dir / 'src'])

    def test_same_time_or_newer_is_accepted(self):
        self.check()
        os.utime(self.first, (2000, 2000))
        self.check()

    def test_older_result_is_rejected_with_both_files(self):
        os.utime(self.nested, (1060, 1060))
        os.utime(self.second, (1100, 1100))
        self.assert_input_error(
            self.check, '测试结果比源码旧', 'a.hpp 比最旧的结果新 60.0 秒',
            '过期的结果：a.gtest.xml')

    def test_every_stale_result_is_listed(self):
        os.utime(self.source, (1001, 1001))
        self.assert_input_error(self.check, '过期的结果：a.gtest.xml、b.gtest.xml')

    def test_second_source_directory_is_checked(self):
        os.utime(self.write('scenarios/a.yaml', 'x'), (3000, 3000))
        self.assert_input_error(
            lambda: check_fresh([self.first], [self.dir / 'src', self.dir / 'scenarios']),
            'a.yaml 比最旧的结果新')

    def test_empty_source_directory_is_rejected(self):
        (self.dir / 'empty').mkdir()
        for name in ['empty', 'none']:
            with self.subTest(name=name):
                self.assert_input_error(
                    lambda: check_fresh([self.first], [self.dir / 'src', self.dir / name]),
                    '没有文件，无法判断')


class CheckSameTestsTest(TempDirTest):

    def check(self, passed, source, not_run=()):
        check_same_tests(
            GtestResults(file_count=1, passed=list(passed), not_run=list(not_run)), set(source))

    def test_same_tests_are_accepted(self):
        self.check(
            [('S', 'A'), ('Inst/P', 'Replay/x'), ('Inst/P', 'Replay/y')],
            [('S', 'A'), ('P', 'Replay'), ('S', 'DISABLED_B')],
            [('S', 'DISABLED_B')])

    def test_only_in_source_is_rejected(self):
        # 缺结果文件、只跑了一部分、#if 0、没有实例化的 TEST_P 都是这种情形
        self.assert_input_error(
            lambda: self.check([('S', 'A')], [('S', 'A'), ('P', 'Replay')]),
            '只在源码中：P.Replay；', '只在结果中：无')

    def test_only_in_results_is_rejected(self):
        self.assert_input_error(
            lambda: self.check([('S', 'A'), ('S', 'Old')], [('S', 'A')]),
            '只在源码中：无；', '只在结果中：S.Old')

    def test_long_list_is_shortened(self):
        source = [('S', f'A{n:02}') for n in range(12)]
        self.assert_input_error(
            lambda: self.check([('S', 'A00')], source), '、S.A10 等 11 个；')


class CountTestsTest(TempDirTest):

    SPEC = SpecIds(first_stage=['T01', 'T02', 'V01'], later=['T27'], partial=[])

    def count(self, passed, not_run=()):
        passed = [('InvariantPositive', 'T02_Flow')] + list(passed)
        return count_tests(
            self.SPEC, GtestResults(file_count=1, passed=passed, not_run=list(not_run)))

    def test_ids_are_counted_by_leading_run(self):
        coverage = self.count([('S', 'T01_A'), ('S', 'T01V01_B'), ('R', 'NoId_AfterT02')])
        self.assertEqual(
            coverage.tests_by_id, {'T01': ['S.T01_A', 'S.T01V01_B'], 'V01': ['S.T01V01_B']})
        self.assertEqual(coverage.suites, {'S': 2})
        self.assertEqual(coverage.malformed, [])

    def test_excluded_suite_is_not_counted(self):
        coverage = self.count([])
        self.assertEqual(coverage.tests_by_id, {})
        self.assertEqual(coverage.excluded_count, 1)

    def test_missing_excluded_suite_is_rejected(self):
        for passed in [[], [('InvariantOk', 'T01_A')], [('InvariantPositive2', 'T01_A')]]:
            with self.subTest(passed=passed):
                results = GtestResults(file_count=1, passed=passed, not_run=[])
                self.assert_input_error(
                    lambda: count_tests(self.SPEC, results),
                    '找不到被排除的套件 InvariantPositive')

    def test_later_id_is_kept_but_not_counted_as_first_stage(self):
        coverage = self.count([('S', 'T27_A')])
        self.assertEqual(coverage.tests_by_id, {'T27': ['S.T27_A']})
        self.assertEqual(coverage.suites, {})

    def test_unknown_id_is_rejected(self):
        for name in ['T30_A', 'E7_A', 'V00_A', 'T01T30_A']:
            with self.subTest(name=name):
                self.assert_input_error(
                    lambda: self.count([('S', name)]), '04 规格中没有编号', f'S.{name}')

    def test_malformed_names_are_listed(self):
        coverage = self.count([('S', 'T01ToT02_A'), ('S', 'V001_A')])
        self.assertEqual(coverage.malformed, ['S.T01ToT02_A', 'S.V001_A'])
        self.assertEqual(coverage.tests_by_id, {})

    def test_not_run_tests_are_not_counted(self):
        coverage = self.count([], [('S', 'T01_Skipped'), ('S', 'DISABLED_V01_A')])
        self.assertEqual(coverage.tests_by_id, {})

    def test_parameterized_test_counts_under_source_suite(self):
        coverage = self.count([('Inst/S', 'T01_A/0'), ('Inst/InvariantPositive', 'T02_B/0')])
        self.assertEqual(coverage.tests_by_id, {'T01': ['Inst/S.T01_A/0']})
        self.assertEqual(coverage.suites, {'S': 1})
        self.assertEqual(coverage.excluded_count, 2)


class MainTest(TempDirTest):
    """在临时目录中放一份小的仓库，检查退出码和输出."""

    TESTS = [
        ('OrderTransition', 'T01T02_Joined'), ('OrderTransition', 'T13_Fault'),
        ('OrderTransition', 'T01ToT13_Flow'), ('Admission', 'NoId'),
        ('InvariantPositive', 'V01_Flow'), ('Vehicle', 'V01_Acquire')]
    # 写文件时明确设定修改时间：结果总是晚于源码，与写入的先后、时间戳的粒度无关。
    # 过期的情形由测试自己用 os.utime 设定
    SOURCE_TIME = 1000
    RESULT_TIME = 2000

    def setUp(self):
        super().setUp()
        patcher = mock.patch.object(check_transition_coverage, 'ROOT', self.dir)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.results_dir = Path('build/wcs_core/test_results/wcs_core')
        self.write('docs/04_spec.md', SMALL_SPEC)
        self.write('scenarios/a.yaml', 'x')
        self.save(self.TESTS)

    def write(self, relative_path, content):
        path = super().write(relative_path, content)
        is_result = path.is_relative_to(self.dir / self.results_dir)
        time = self.RESULT_TIME if is_result else self.SOURCE_TIME
        os.utime(path, (time, time))
        return path

    def save(self, tests, cases=None):
        """写源码和结果；cases 为结果中的条目，默认与源码一致、全部通过."""
        macros = [f'TEST({suite}, {name})\n{{\n}}\n' for suite, name in tests]
        self.write('src/wcs_core/test/a.cpp', ''.join(macros))
        if cases is None:
            cases = [case_xml(suite, name) for suite, name in tests]
        self.write(self.results_dir / 'a.gtest.xml', result_xml(cases))

    def renamed(self, old, new):
        """返回把一个测试名换掉后的测试列表."""
        self.assertIn(old, [name for _, name in self.TESTS])
        return [(suite, new if name == old else name) for suite, name in self.TESTS]

    def run_main(self, *argv):
        """返回（退出码，标准输出，标准错误）."""
        out = io.StringIO()
        err = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = check_transition_coverage.main([str(arg) for arg in argv])
        return code, out.getvalue(), err.getvalue()

    def assert_not_covered(self, *expected):
        code, out, err = self.run_main()
        self.assertEqual((code, err), (3, ''))
        for part in expected:
            self.assertIn(part, out)

    def assert_input_rejected(self, *expected):
        code, out, err = self.run_main()
        # 没有得出结论时，标准输出不能有看起来像结论的内容
        self.assertEqual((code, out), (2, ''))
        self.assertTrue(err.startswith('输入错误：'), err)
        for part in expected:
            self.assertIn(part, err)

    def test_all_covered(self):
        code, out, err = self.run_main()
        self.assertEqual((code, err), (0, ''))
        self.assertEqual(out, (
            '规格：04 第 9 节，M1 列 4 个编号，后续阶段 1 个\n'
            '测试结果：1 个文件，6 个测试，通过 6，没有运行 0\n'
            '源码核对：6 个测试宏，与测试结果一致\n'
            '\n编号  测试数\n'
            'T01   1\n      OrderTransition.T01T02_Joined\n'
            'T02   1\n      OrderTransition.T01T02_Joined\n'
            'T13   1\n      OrderTransition.T13_Fault\n'
            'V01   1\n      Vehicle.V01_Acquire\n'
            '\n缺少的编号：无\n'
            '不在 M1 列的编号：无\n'
            '只实现部分分支的编号（测试名分不出分支，见 07 第 5 节）：T13\n'
            '不计入的套件：InvariantPositive，1 个测试\n'
            '开头像编号但写法不合规，没有计入（1 个）：\n  OrderTransition.T01ToT13_Flow\n'
            '没有运行的测试：无\n'
            '计入 3 个测试，按套件：OrderTransition 2、Vehicle 1\n'
            '结论：通过，4 / 4\n'))

    def test_id_removed_from_only_test(self):
        # 套件 InvariantPositive 中还有 V01_Flow，不能用它顶替
        self.save(self.renamed('V01_Acquire', 'Acquire'))
        self.assert_not_covered('缺少的编号：V01\n', '结论：没有通过，3 / 4')

    def test_id_mistyped_in_only_test(self):
        self.save(self.renamed('V01_Acquire', 'V001_Acquire'))
        self.assert_not_covered('缺少的编号：V01\n', '  Vehicle.V001_Acquire\n')

    def test_only_test_commented_out(self):
        self.save([test for test in self.TESTS if test[1] != 'V01_Acquire'])
        source = (self.dir / 'src/wcs_core/test/a.cpp').read_text(encoding='utf-8')
        self.write('src/wcs_core/test/a.cpp', source + '// TEST(Vehicle, V01_Acquire)\n')
        self.assert_not_covered('缺少的编号：V01\n')

    def test_only_test_disabled(self):
        tests = self.renamed('V01_Acquire', 'DISABLED_V01_Acquire')
        cases = [
            case_xml(suite, name, *(
                ['notrun', 'suppressed'] if name.startswith('DISABLED_') else []))
            for suite, name in tests]
        self.save(tests, cases)
        self.assert_not_covered(
            '缺少的编号：V01\n', '没有运行的测试（1 个）：\n  Vehicle.DISABLED_V01_Acquire\n')

    def test_only_test_skipped(self):
        cases = [
            case_xml(suite, name, 'run', 'skipped' if suite == 'Vehicle' else 'completed')
            for suite, name in self.TESTS]
        self.save(self.TESTS, cases)
        self.assert_not_covered(
            '缺少的编号：V01\n', '没有运行的测试（1 个）：\n  Vehicle.V01_Acquire\n')

    def test_later_id_does_not_change_conclusion(self):
        self.save(self.TESTS + [('Timer', 'T27_A')])
        code, out, err = self.run_main()
        self.assertEqual((code, err), (0, ''))
        self.assertIn('不在 M1 列的编号：T27（1 个测试）\n', out)
        self.assertIn('计入 3 个测试', out)

    def test_later_id_cannot_replace_missing_id(self):
        self.save(self.renamed('V01_Acquire', 'T27_Acquire'))
        self.assert_not_covered('缺少的编号：V01\n', '不在 M1 列的编号：T27（1 个测试）\n')

    def test_unknown_id(self):
        self.save(self.renamed('V01_Acquire', 'T30_Acquire'))
        self.assert_input_rejected('04 规格中没有编号 T30：Vehicle.T30_Acquire')

    def test_excluded_suite_renamed(self):
        self.save([
            ('InvariantOk' if suite == 'InvariantPositive' else suite, name)
            for suite, name in self.TESTS])
        self.assert_input_rejected('找不到被排除的套件')

    def test_results_missing(self):
        (self.dir / self.results_dir / 'a.gtest.xml').unlink()
        self.assert_input_rejected('没有测试结果')

    def test_one_of_two_result_files_missing(self):
        self.write('src/wcs_core/test/b.cpp', 'TEST(Timer, T01_B)\n')
        path = self.write(
            self.results_dir / 'b.gtest.xml', result_xml([case_xml('Timer', 'T01_B')]))
        self.assertEqual(self.run_main()[0], 0)
        path.unlink()
        self.assert_input_rejected('只在源码中：Timer.T01_B；')

    def test_old_result_file_left_behind(self):
        self.write(self.results_dir / 'old.gtest.xml', result_xml([case_xml('Timer', 'Old')]))
        self.assert_input_rejected('只在结果中：Timer.Old')

    def test_empty_result_file(self):
        self.write(self.results_dir / 'a.gtest.xml', '')
        self.assert_input_rejected('a.gtest.xml 不是有效的 XML')

    def test_crashed_program(self):
        self.write(self.results_dir / 'a.gtest.xml', CRASH_XML)
        self.assert_input_rejected('a.gtest.xml 中有失败的测试')

    def test_stale_result(self):
        # 两个目录都要比较
        for relative_path in ['src/wcs_core/CMakeLists.txt', 'scenarios/a.yaml']:
            with self.subTest(relative_path=relative_path):
                path = self.write(relative_path, 'x')
                os.utime(path, (self.RESULT_TIME + 100, self.RESULT_TIME + 100))
                self.assert_input_rejected(
                    '测试结果比源码旧', f'{path.name} 比最旧的结果新 100.0 秒')
                # 恢复成不过期，下一个目录单独检查
                self.write(relative_path, 'x')
                self.assertEqual(self.run_main()[0], 0)

    def test_test_in_disabled_block(self):
        self.write(
            'src/wcs_core/test/b.cpp', '#if 0\nTEST(Timer, T01_Off)\n#endif\n')
        self.assert_input_rejected('只在源码中：Timer.T01_Off；')

    def test_spec_problems(self):
        for content, expected in [
                (SMALL_SPEC.replace('T01–T02', 'T01-T02、T99'), '只在第 9 节中：T99'),
                (SMALL_SPEC.replace('| 规格项 | M1（纯内核） |', '| 规格项 | M1 |'), '表格开头变了'),
                (SMALL_SPEC.encode('gbk'), '04_spec.md 不是 UTF-8 编码')]:
            with self.subTest(expected=expected):
                self.write('docs/04_spec.md', content)
                self.assert_input_rejected(expected)

    def test_spec_missing(self):
        (self.dir / 'docs/04_spec.md').unlink()
        self.assert_input_rejected('04_spec.md')

    def test_source_with_other_encoding(self):
        self.write('src/wcs_core/test/b.cpp', '// 中文\n'.encode('gbk'))
        self.assert_input_rejected('b.cpp 不是 UTF-8 编码')

    def test_paths_from_arguments_relative_to_current_directory(self):
        moved = self.dir / 'elsewhere'
        moved.mkdir()
        (self.dir / 'docs/04_spec.md').rename(moved / 'spec.md')
        (self.dir / self.results_dir).rename(moved / 'results')
        (self.dir / 'src/wcs_core/test').rename(moved / 'tests')
        self.write('src/wcs_core/package.xml', 'x')
        self.addCleanup(os.chdir, os.getcwd())
        os.chdir(moved)
        code, out, err = self.run_main(
            '--results-dir', 'results', '--spec', 'spec.md', '--tests-dir', 'tests')
        self.assertEqual((code, err), (0, ''))
        self.assertIn('结论：通过，4 / 4', out)

    def test_wrong_argument_exits_with_input_error(self):
        with self.assertRaises(SystemExit) as caught:
            self.run_main('--no-such-option')
        self.assertEqual(caught.exception.code, 2)

    def test_bug_is_not_turned_into_input_error(self):
        # 没有捕获的异常由 Python 以退出码 1 结束
        with mock.patch.object(
                check_transition_coverage, 'count_tests', side_effect=RuntimeError):
            with self.assertRaises(RuntimeError):
                self.run_main()


if __name__ == '__main__':
    unittest.main()
