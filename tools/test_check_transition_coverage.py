"""
check_transition_coverage.py 的测试.

除 ParseSpecTest.test_real_spec 读真实的 04 规格外，其余都用小的样本：规格的反例在独立样本上改，
不因 04 中无关的措辞变化而失败；测试结果在临时目录中构造，不读真实的测试结果。
"""

import contextlib
import io
import os
from pathlib import Path
import re
import tempfile
import unittest
from unittest import mock
from xml.sax.saxutils import quoteattr

import check_transition_coverage
from check_transition_coverage import check_ctest_record
from check_transition_coverage import check_fresh
from check_transition_coverage import check_same_tests
from check_transition_coverage import count_tests
from check_transition_coverage import GtestResults
from check_transition_coverage import ids_in_cell
from check_transition_coverage import InputError
from check_transition_coverage import leading_ids
from check_transition_coverage import looks_like_id
from check_transition_coverage import parse_spec
from check_transition_coverage import read_ctest_record
from check_transition_coverage import read_results
from check_transition_coverage import read_source_tests
from check_transition_coverage import SpecIds

SPEC_PATH = Path(__file__).resolve().parent.parent / 'docs' / '04_spec.md'

# 规格样本，五个定义小节和第 9 节的写法与真实的 04 相同。
# M1：V01、V02、E1、A1、T01–T03、T13、I1、I2；后续阶段：A2、T27、I5；部分分支：T13
SPEC_SAMPLE = """# 规格样本

## 2. 订单状态

### 2.1 车辆状态

| 编号 | 状态 |
| --- | --- |
| V01 | 可用 |
| V02 | 忙 |

## 3. 状态转移

### 3.1 事件有效性规则

| 编号 | 规则 |
| --- | --- |
| E1 | 规则 |

### 3.2 订单受理规则

| 编号 | 规则 |
| --- | --- |
| A1 | 规则 |
| A2 | 规则 |

### 3.3 转移表

| 编号 | 起点 | 事件 |
| --- | --- | --- |
| T01 | 无 | 提交 |
| T02 | a | b |
| T03 | a | b |
| T13 | a | b |
| T27 | a | b |

## 8. 不变量

| 编号 | 内容 |
| --- | --- |
| I1 | x |
| I2 | x |
| I5 | x |

## 9. 各阶段生效范围

| 规格项 | M1（纯内核） | 后续阶段 |
| --- | --- | --- |
| T01–T03 | 实现并测试 | — |
| T13 | T13 的“FAULT”分支 | 其余分支：M4 |
| T27 | — | M4 |
| 车辆状态 V01–V02 | 实现（单车） | 多车：M6 |
| 事件有效性 E1 | 实现 | — |
| 受理规则 A1 | 实现 | A2：M4 |
| 超时（4.4 节） | 退避定时器 | 软超时：M4 |
| 不变量 | I1–I2 | I5：M4 |
"""
SAMPLE_FIRST_STAGE = ['V01', 'V02', 'E1', 'A1', 'T01', 'T02', 'T03', 'T13', 'I1', 'I2']
SAMPLE_LATER = ['A2', 'T27', 'I5']

# MainTest 用的小样本：M1 是 T01、T02、T13、V01，后续阶段是 T27
SMALL_SPEC = """# 规格

### 2.1 车辆状态

| V01 | a |

### 3.1 事件有效性规则

### 3.2 订单受理规则

### 3.3 转移表

| T01 | a |
| T02 | a |
| T13 | a |
| T27 | a |

## 8. 不变量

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
    """
    返回一个结果文件的内容，写法与 gtest 相同，tests 默认等于条目数.

    条目按 classname 中的套件名分进各个 <testsuite>，套件按第一次出现的先后排列；
    没有 classname 的条目放进套件 S。
    """
    suites = {}
    for case in cases:
        match = re.search(r'classname="wcs_core\.([^"]*)"', case)
        suites.setdefault(match.group(1) if match else 'S', []).append(case)
    suite_xml = ''.join(
        f'<testsuite name={quoteattr(name)} tests="{len(members)}" failures="0" errors="0">'
        f'{"".join(members)}</testsuite>'
        for name, members in suites.items())
    count = len(cases) if tests is None else tests
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        f'<testsuites tests="{count}" failures="{failures}" errors="{errors}">'
        f'{suite_xml}</testsuites>\n')


# CTest 记录名，写在 Testing/TAG 的第一行，第二行是运行的模式
CTEST_TAG = '20261205-0834'


def ctest_xml(targets):
    """返回 CTest 记录 Test.xml 的内容；targets 的每项是（目标名，状态，标签列表）."""
    tests = []
    for name, status, labels in targets:
        label_xml = ''.join(f'<Label>{label}</Label>' for label in labels)
        tests.append(
            f'<Test Status="{status}"><Name>{name}</Name><Labels>{label_xml}</Labels></Test>')
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        f'<Site><Testing>{"".join(tests)}</Testing></Site>\n')


def gtest_targets(*names, status='passed'):
    """返回 ctest_xml 用的 gtest 目标列表，状态都相同."""
    return [(name, status, ['gtest']) for name in names]


# 失败的检查目标：不是 gtest，CTest 记录中有它也不影响核对
LINT_FAILED = ('cpplint', 'failed', ['cpplint', 'linter'])


class IdsInCellTest(unittest.TestCase):

    def test_ranges_and_single_ids_are_expanded(self):
        self.assertEqual(
            ids_in_cell('T01–T03、T29，车辆状态 V01–V02，I1–I3、I9'),
            ['T01', 'T02', 'T03', 'T29', 'V01', 'V02', 'I1', 'I2', 'I3', 'I9'])

    def test_ids_joined_by_separators_are_accepted(self):
        twelve = [f'T{n:02}' for n in range(1, 13)]
        for cell, expected in [
                ('A1–A5', ['A1', 'A2', 'A3', 'A4', 'A5']),
                ('T01–T12', twelve),
                # 连接号两侧的空白只为排版，照常展开
                ('T01 – T12', twelve),
                ('T13、T19', ['T13', 'T19']),
                # 分隔符之间夹着说明文字 M2
                ('I6、I7：M2；I5：M4', ['I6', 'I7', 'I5']),
                ('T13 的“FAULT”分支；T19 的“尝试用尽”和“FAULT”分支', ['T13', 'T19']),
                ('E1,E2;E3，E4', ['E1', 'E2', 'E3', 'E4']),
                # 括号也是分隔符，重复的编号由调用方合并
                ('I1–I3（含 I2）', ['I1', 'I2', 'I3', 'I2'])]:
            with self.subTest(cell=cell):
                self.assertEqual(ids_in_cell(cell), expected)

    def test_other_connector_between_ids_is_rejected(self):
        for cell, between in [
                ('T01-T12', '-'), ('T01~T12', '~'), ('T01—T12', '—'), ('T01..T12', '..'),
                ('T01 至 T12', '至'), ('T01到T12', '到'), ('I1-I9（含 I2、I3）', '-'),
                # 只有符号、没有说明文字时，有分隔符也不认
                ('T01、…、T12', '、…、'), ('T01 T12', '')]:
            with self.subTest(cell=cell):
                with self.assertRaises(InputError) as caught:
                    ids_in_cell(cell)
                self.assertIn(f'之间写的是“{between}”', str(caught.exception))
                self.assertIn(f'中间的编号会读丢：{cell}', str(caught.exception))

    def test_chained_range_is_rejected(self):
        with self.assertRaisesRegex(InputError, '范围不能连写：T01–T03–T05'):
            ids_in_cell('T01–T03–T05')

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
    """在规格样本上只改一处的文字；test_real_spec 读真实的 04."""

    def setUp(self):
        self.text = SPEC_SAMPLE

    def changed(self, old, new, text=None):
        """返回把 old 换成 new 的规格文字，old 必须恰好出现一次，否则改动可能没有生效."""
        text = self.text if text is None else text
        self.assertEqual(text.count(old), 1, old)
        return text.replace(old, new)

    def assert_rejected(self, text, *expected):
        with self.assertRaises(InputError) as caught:
            parse_spec(text)
        for part in expected:
            self.assertIn(part, str(caught.exception))

    def assert_same_as_sample(self, text):
        spec = parse_spec(text)
        self.assertEqual(spec.first_stage, SAMPLE_FIRST_STAGE)
        self.assertEqual(spec.later, SAMPLE_LATER)
        self.assertEqual(spec.partial, ['T13'])

    def line_number(self, text, start):
        """返回以 start 开头的那一行的行号，必须恰好有一行."""
        found = [n for n, line in enumerate(text.splitlines(), 1) if line.startswith(start)]
        self.assertEqual(len(found), 1, start)
        return found[0]

    def test_real_spec(self):
        # 按定义的先后精确比较：04 的编号有增减时，这里要跟着显式改，不能悄悄变少
        spec = parse_spec(SPEC_PATH.read_text(encoding='utf-8'))
        self.assertEqual(spec.first_stage, (
            [f'V{n:02}' for n in range(1, 6)] +
            [f'E{n}' for n in range(1, 7)] +
            [f'A{n}' for n in range(1, 6)] +
            [f'T{n:02}' for n in range(1, 27)] + ['T29', 'T30', 'T31'] +
            ['I1', 'I2', 'I3', 'I4', 'I9']))
        self.assertEqual(len(spec.first_stage), 50)
        self.assertEqual(spec.later, ['A6', 'T27', 'T28', 'I5', 'I6', 'I7', 'I8'])
        self.assertEqual(spec.partial, ['T13', 'T19'])

    def test_sample_spec(self):
        self.assert_same_as_sample(self.text)

    def test_whitespace_and_alignment_are_accepted(self):
        changes = [
            ('| V01 | 可用 |', '|V01| 可用 |'),
            ('| E1 | 规则 |', '| E1   | 规则 |'),
            ('| A1 | 规则 |', '  | A1 | 规则 |'),
            ('| 规格项 | M1（纯内核） | 后续阶段 |', '|规格项|M1（纯内核）|  后续阶段  |'),
            ('| --- | --- | --- |\n| T01–T03', '|:---|------|---:|\n| T01–T03'),
            ('| T01–T03 | 实现并测试 | — |', '  |  T01–T03   | 实现并测试 | — |  ')]
        for old, new in changes:
            with self.subTest(new=new):
                self.assert_same_as_sample(self.changed(old, new))
        text = self.text
        for old, new in changes:
            text = self.changed(old, new, text)
        self.assert_same_as_sample(text)

    def test_both_sides_with_spaces_are_read(self):
        # 定义行和第 9 节都改成不常见但合法的写法，两边必须都读到 V01，不能一起漏掉
        text = self.changed('| V01 | 可用 |', '|V01| 可用 |')
        text = self.changed(
            '| 车辆状态 V01–V02 | 实现（单车） | 多车：M6 |',
            ' | V01 | 实现（单车） | — |\n| 车辆状态 V02 | 实现（单车） | 多车：M6 |', text)
        self.assert_same_as_sample(text)

    def test_new_aligned_definition_must_be_listed(self):
        self.assert_rejected(
            self.changed('| E1 | 规则 |', '| E1 | 规则 |\n| E7   | 新增规则 |'),
            '只在定义表中：E7；')

    def test_separator_cells_are_checked(self):
        separator = '| --- | --- | --- |\n| T01–T03'
        for new in ['| :---: | ---: | ------ |', '|---|---|---|']:
            with self.subTest(new=new):
                self.assert_same_as_sample(self.changed(separator, new + '\n| T01–T03'))
        for new in [
                '| -- | --- | --- |', '| --- | --- |', '| --- | --- | --- | --- |',
                '| ::--- | --- | --- |', '| -:- | --- | --- |', '| --- | --- | ---',
                '| — | --- | --- |']:
            with self.subTest(new=new):
                self.assert_rejected(self.changed(separator, new + '\n| T01–T03'), '表格开头变了')

    def test_range_with_other_dash_is_rejected(self):
        for old, new, between in [
                ('| T01–T03 |', '| T01-T03 |', '-'),
                ('车辆状态 V01–V02', '车辆状态 V01~V02', '~'),
                ('| I1–I2 |', '| I1—I2 |', '—')]:
            with self.subTest(new=new):
                self.assert_rejected(self.changed(old, new), f'之间写的是“{between}”')

    def test_missing_id_is_rejected(self):
        self.assert_rejected(self.changed('| T01–T03 |', '| T01、T03 |'), '只在定义表中：T02；')

    def test_changed_header_is_rejected(self):
        self.assert_rejected(
            self.changed('| 规格项 | M1（纯内核） |', '| 规格项 | M1 |'), '表格开头变了')

    def test_missing_separator_is_rejected(self):
        self.assert_rejected(self.changed('| --- | --- | --- |\n| T01–T03', '| T01–T03'), '表格开头变了')

    def test_later_ids_moved_into_first_stage(self):
        spec = parse_spec(self.changed('| T27 | — |', '| T27 | 实现 |'))
        self.assertEqual(spec.first_stage, SAMPLE_FIRST_STAGE[:-2] + ['T27', 'I1', 'I2'])
        self.assertEqual(spec.later, ['A2', 'I5'])

    def test_id_also_in_later_column_of_same_row_is_rejected(self):
        text = self.changed('其余分支：M4', 'T13 的其余分支：M4')
        row = self.line_number(text, '| T13 | T13')
        self.assert_rejected(
            text, '同时属于 M1 和后续阶段', f'T13（M1：第 {row} 行；后续阶段：第 {row} 行）')

    def test_id_also_in_later_column_of_other_row_is_rejected(self):
        text = self.changed('| 多车：M6 |', '| 多车、T13：M6 |')
        first_row = self.line_number(text, '| T13 | T13')
        later_row = self.line_number(text, '| 车辆状态 V01–V02 |')
        self.assert_rejected(text, f'T13（M1：第 {first_row} 行；后续阶段：第 {later_row} 行）')

    def test_id_also_in_row_without_first_stage_is_rejected(self):
        text = self.changed('| T27 | — |', '| T27、T03 | — |')
        first_row = self.line_number(text, '| T01–T03 |')
        later_row = self.line_number(text, '| T27、T03 |')
        self.assert_rejected(text, f'T03（M1：第 {first_row} 行；后续阶段：第 {later_row} 行）')

    def test_missing_section_is_rejected(self):
        self.assert_rejected(
            self.changed('## 9. 各阶段生效范围', '## 9. 生效范围'),
            '“## 9. 各阶段生效范围”应当恰好有一个，实际有 0 个')

    def test_repeated_section_is_rejected(self):
        self.assert_rejected(self.text + '\n## 9. 各阶段生效范围\n', '实际有 2 个')

    def test_empty_text_is_rejected(self):
        self.assert_rejected('', '实际有 0 个')

    def test_section_without_table_is_rejected(self):
        text = self.text[:self.text.index('| 规格项')] + '没有表格\n'
        self.assert_rejected(text, '表格开头变了')

    def test_empty_first_stage_is_rejected(self):
        table_body = self.text[self.text.index('| T01–T03 |'):]
        for body in ['', '| 超时（4.4 节） | 退避定时器 | — |\n']:
            with self.subTest(body=body):
                self.assert_rejected(
                    self.changed(table_body, body), '第 9 节的 M1 列没有读到任何编号')

    def test_wrong_column_count_is_rejected(self):
        row = self.line_number(self.text, '| T27 | —')
        for new in ['| T27 | M4 |', '| T27 | — | M4 | 备注 |', '| T27 | — | M4']:
            with self.subTest(new=new):
                self.assert_rejected(
                    self.changed('| T27 | — | M4 |', new), f'第 {row} 行不是 3 列')

    def test_reversed_range_is_rejected(self):
        self.assert_rejected(self.changed('| T01–T03 |', '| T03–T01 |'), '范围 T03–T01')

    def test_id_without_definition_is_rejected(self):
        self.assert_rejected(
            self.changed('| T01–T03 |', '| T01–T03、T30 |'), '只在第 9 节中：T30')

    def test_repeated_definition_is_rejected(self):
        for old, new in [
                ('| V02 | 忙 |', '| V02 | 忙 |\n| V01 | 重复 |'),
                # 跨小节也算重复
                ('| E1 | 规则 |', '| E1 | 规则 |\n| V01 | 重复 |')]:
            with self.subTest(new=new):
                self.assert_rejected(self.changed(old, new), 'V01 定义了不止一次')

    def test_definitions_only_from_fixed_sections(self):
        # 定义小节以外的表格首列是编号：引用表、说明表，不算定义，也不算重复
        reference = '| 编号 | 说明 |\n| --- | --- |\n| V01 | 参见车辆表 |\n| T01 | 说明 |\n\n'
        text = self.changed('### 2.1 车辆状态', reference + '### 2.1 车辆状态')
        text = self.changed('## 8. 不变量', '## 7. 重启恢复流程\n\n' + reference + '## 8. 不变量', text)
        self.assert_same_as_sample(text)
        # 只在定义小节以外出现的编号，写进第 9 节时报错
        text = self.changed('## 8. 不变量', '## 7. 重启恢复流程\n\n| T30 | 说明 |\n\n## 8. 不变量')
        self.assert_rejected(
            self.changed('| T01–T03 |', '| T01–T03、T30 |', text), '只在第 9 节中：T30')

    def test_missing_definition_heading_is_rejected(self):
        for heading in [
                '### 2.1 车辆状态', '### 3.1 事件有效性规则', '### 3.2 订单受理规则',
                '### 3.3 转移表', '## 8. 不变量']:
            with self.subTest(heading=heading):
                self.assert_rejected(
                    self.changed(heading + '\n', heading + '（改）\n'),
                    f'“{heading}”应当恰好有一个，实际有 0 个')

    def test_table_stops_at_any_heading(self):
        for heading in ['## 10. 其他', '### 9.1 说明', '#### 补充', '  ### 缩进的标题']:
            with self.subTest(heading=heading):
                self.assert_same_as_sample(self.text + f'\n{heading}\n\n| T99 | 只有两列 |\n')
        # 不带标题直接再接一张表，仍算同一张表
        row = len(self.text.splitlines()) + 2
        self.assert_rejected(self.text + '\n| T99 | 只有两列 |\n', f'第 {row} 行不是 3 列')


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

    def write_changed(self, content, old, new):
        """把 content 中的 old 换成 new 后写成 a.gtest.xml；old 必须恰好出现一次."""
        self.assertEqual(content.count(old), 1, old)
        self.write('a.gtest.xml', content.replace(old, new))

    def test_passed_and_not_run_are_separated(self):
        # 四种认得的状态各一个，另一个文件中是参数化测试
        self.write('a.gtest.xml', result_xml([
            case_xml('S', 'T01_Passed'),
            case_xml('S', 'DISABLED_T02_Off', 'notrun', 'suppressed'),
            case_xml('S', 'T13_Skipped', 'run', 'skipped'),
            case_xml('R', 'V01_SkippedNewStyle', 'run', 'skipped', '<skipped/>')]))
        self.write('b.gtest.xml', result_xml([case_xml('Inst/P', 'Replay/x')]))
        results = read_results(self.dir)
        self.assertEqual(results.file_count, 2)
        self.assertEqual(results.passed, [('S', 'T01_Passed'), ('Inst/P', 'Replay/x')])
        self.assertEqual(
            results.not_run,
            [('S', 'DISABLED_T02_Off'), ('S', 'T13_Skipped'), ('R', 'V01_SkippedNewStyle')])

    def test_status_outside_whitelist_is_rejected(self):
        for status, result, child, has_skipped in [
                ('run', 'completed', '<skipped/>', '有'),
                ('notrun', 'completed', '', '没有'),
                ('RUN', 'completed', '', '没有'),
                ('typo', 'completed', '', '没有'),
                ('run', 'suppressed', '', '没有'),
                ('run', 'unknown', '', '没有'),
                ('notrun', 'skipped', '', '没有'),
                ('notrun', 'suppressed', '<skipped/>', '有')]:
            with self.subTest(status=status, result=result, child=child):
                self.write('a.gtest.xml', result_xml([
                    case_xml('S', 'A'), case_xml('S', 'V01_X', status, result, child)]))
                self.assert_rejected(
                    f'a.gtest.xml 中 S.V01_X 的状态组合不认识：status={status}，'
                    f'result={result}，{has_skipped} <skipped> 子元素')

    def test_root_must_be_testsuites(self):
        inventory = result_xml([case_xml('S', 'A')]).replace('testsuites', 'inventory')
        for content, tag in [(CRASH_XML, 'testsuite'), (inventory, 'inventory')]:
            with self.subTest(tag=tag):
                self.write('a.gtest.xml', content)
                self.assert_rejected(f'a.gtest.xml 的根元素是 <{tag}>，gtest 写出的是 <testsuites>')

    def test_cases_must_be_inside_suites(self):
        case = case_xml('S', 'A')
        normal = result_xml([case_xml('S', 'B')], tests=2)
        for new, tag in [
                (f'</testsuite>{case}</testsuites>', 'testcase'),
                (f'</testsuite><archive>{case}</archive></testsuites>', 'archive')]:
            with self.subTest(tag=tag):
                self.write_changed(normal, '</testsuite></testsuites>', new)
                self.assert_rejected(f'a.gtest.xml 的根元素下只能有 <testsuite>，出现了 <{tag}>')
        # 两个套件中的条目都读到
        self.write('a.gtest.xml', result_xml([case_xml('S', 'A'), case_xml('R', 'B')]))
        self.assertEqual(read_results(self.dir).passed, [('S', 'A'), ('R', 'B')])

    def test_suite_failure_counts_are_checked(self):
        normal = result_xml([case_xml('S', 'A')])
        suite = '<testsuite name="S" tests="1" failures="0" errors="0">'
        for new, expected in [
                ('<testsuite name="S" tests="1" failures="1" errors="0">',
                 '中有失败的测试：套件 S 的 failures=1，errors=0'),
                ('<testsuite name="S" tests="1" failures="0" errors="1">',
                 '中有失败的测试：套件 S 的 failures=0，errors=1'),
                ('<testsuite name="S" tests="1" errors="0">', '的 <testsuite> 缺少属性 failures'),
                ('<testsuite name="S" tests="1" failures="0">', '的 <testsuite> 缺少属性 errors'),
                ('<testsuite tests="1" failures="0" errors="0">', '的 <testsuite> 缺少属性 name')]:
            with self.subTest(new=new):
                self.write_changed(normal, suite, new)
                self.assert_rejected('a.gtest.xml ' + expected)

    def test_failure_directly_under_suite_is_rejected(self):
        normal = result_xml([case_xml('S', 'A')])
        for child, expected in [
                ('<failure message="x"/>', '套件 S 下直接有 <failure>'),
                ('<error message="x"/>', '套件 S 下直接有 <error>'),
                ('<properties/>', '套件 S 下只能有 <testcase>，出现了 <properties>')]:
            with self.subTest(child=child):
                self.write_changed(normal, '</testsuite>', child + '</testsuite>')
                self.assert_rejected(f'a.gtest.xml 的{expected}')

    def test_classname_must_match_suite(self):
        # 参数化测试的套件名带 /，classname 同样是“wcs_core.套件名”
        self.write('a.gtest.xml', result_xml([case_xml('Inst/P', 'Replay/x')]))
        self.assertEqual(read_results(self.dir).passed, [('Inst/P', 'Replay/x')])
        # 条目挪进别的套件，或 classname 写法不对
        normal = result_xml([case_xml('S', 'A'), case_xml('Vehicle', 'V01_X')])
        for classname in ['other.Vehicle', 'wcs_core.S', 'Vehicle', 'wcs_core.Vehicle.x']:
            with self.subTest(classname=classname):
                self.write_changed(
                    normal, 'classname="wcs_core.Vehicle"', f'classname="{classname}"')
                self.assert_rejected(
                    f'a.gtest.xml 中 Vehicle.V01_X 的 classname 是“{classname}”，'
                    '应当是“wcs_core.Vehicle”')

    def test_skipped_attribute_must_be_zero(self):
        normal = result_xml([case_xml('S', 'A')])
        for old, new, where in [
                ('<testsuites tests', '<testsuites skipped="1" tests', '根元素'),
                ('<testsuite name="S"', '<testsuite skipped="1" name="S"', '套件 S ')]:
            with self.subTest(where=where):
                self.write_changed(normal, old, new)
                self.assert_rejected(f'a.gtest.xml 中有跳过的测试：{where}的 skipped=1')
        # skipped 为 0 时照常读
        content = normal.replace('<testsuites tests', '<testsuites skipped="0" tests')
        self.write_changed(content, '<testsuite name="S"', '<testsuite skipped="0" name="S"')
        self.assertEqual(read_results(self.dir).passed, [('S', 'A')])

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
        self.assert_rejected('test_a.gtest.xml 的根元素是 <testsuite>', '没有写出结果')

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
        self.assertEqual(read_source_tests(self.dir), {
            ('S', 'A'): ('TEST', 'a.cpp'), ('F', 'B'): ('TEST_F', 'a.cpp'),
            ('P', 'C'): ('TEST_P', 'b.cpp'), ('S', 'LongName'): ('TEST', 'b.cpp')})

    def test_line_comment_is_not_read_but_disabled_block_is(self):
        self.write('a.cpp', (
            'TEST(S, A)\n// TEST(S, Commented)\n#if 0\nTEST(S, InIf)\n#endif\n'
            '/*\nTEST(S, InBlock)\n*/\nINSTANTIATE_TEST_SUITE_P(I, S, x)\n'))
        self.assertEqual(read_source_tests(self.dir), {
            ('S', 'A'): ('TEST', 'a.cpp'), ('S', 'InIf'): ('TEST', 'a.cpp'),
            ('S', 'InBlock'): ('TEST', 'a.cpp')})

    def test_directory_without_tests_is_rejected(self):
        self.assert_input_error(lambda: read_source_tests(self.dir / 'none'), '没有测试', '0 个')
        self.write('a.cpp', 'int main() {}\n')
        self.assert_input_error(lambda: read_source_tests(self.dir), '没有测试', '读了 1 个')

    def test_other_encoding_is_rejected(self):
        self.write('a.cpp', '// 中文注释\nTEST(S, A)\n'.encode('gbk'))
        self.assert_input_error(lambda: read_source_tests(self.dir), 'a.cpp 不是 UTF-8 编码')

    def test_global_environment_is_rejected(self):
        registration = '::testing::AddGlobalTestEnvironment(new Env);\n'
        for name, path, content in [
                ('cpp', 'a.cpp', registration),
                ('hpp', 'env.hpp', registration),
                ('subdirectory', 'helpers/env.hpp', registration),
                # 注释中出现也算
                ('comment', 'a.cpp', '// 不用 AddGlobalTestEnvironment\n')]:
            with self.subTest(name=name):
                self.write(f'{name}/b.cpp', 'TEST(S, A)\n')
                self.write(f'{name}/{path}', content)
                self.assert_input_error(
                    lambda: read_source_tests(self.dir / name),
                    f'{path} 使用了 AddGlobalTestEnvironment', '测试不使用全局 Environment')

    def test_source_without_global_environment_is_accepted(self):
        # 只有 Environment 字样、名字不完整，或写在 .cpp、.hpp 以外的文件中
        self.write('a.cpp', (
            'class Env : public ::testing::Environment {};\n'
            '// AddGlobalTest 和 Environment 分开写\nTEST(S, A)\n'))
        self.write('helpers/notes.md', 'AddGlobalTestEnvironment\n')
        self.write('helpers/env.txt', 'AddGlobalTestEnvironment\n')
        self.assertEqual(read_source_tests(self.dir), {('S', 'A'): ('TEST', 'a.cpp')})

    def test_repeated_test_is_rejected_with_file_names(self):
        for name, files, expected in [
                ('same_file', {'a.cpp': 'TEST(S, A)\n{\n}\nTEST_F(S, A)\n{\n}\n'},
                 'a.cpp 和 a.cpp'),
                ('two_files', {'a.cpp': 'TEST(S, A)\n', 'b.cpp': 'TEST(S, A)\n'},
                 'a.cpp 和 b.cpp'),
                ('test_and_param', {'a.cpp': 'TEST(S, A)\n', 'b.cpp': 'TEST_P(S, A)\n'},
                 'a.cpp 和 b.cpp')]:
            with self.subTest(name=name):
                for file_name, content in files.items():
                    self.write(f'{name}/{file_name}', content)
                self.assert_input_error(
                    lambda: read_source_tests(self.dir / name),
                    f'测试 S.A 在源码中出现了两次：{expected}')

    def test_same_name_in_other_suite_is_accepted(self):
        self.write('a.cpp', 'TEST(S, A)\n')
        self.write('b.cpp', 'TEST(R, A)\nTEST_P(P, A)\n')
        self.assertEqual(read_source_tests(self.dir), {
            ('S', 'A'): ('TEST', 'a.cpp'), ('R', 'A'): ('TEST', 'b.cpp'),
            ('P', 'A'): ('TEST_P', 'b.cpp')})

    def test_param_test_with_id_is_rejected(self):
        # 禁用的写法、位数不对的编号也算开头是编号
        for name in ['V01_X', 'DISABLED_T02_X', 'T7_X']:
            with self.subTest(name=name):
                self.write(f'{name}/a.cpp', f'TEST(S, Plain)\nTEST_P(S, {name})\n')
                self.assert_input_error(
                    lambda: read_source_tests(self.dir / name),
                    f'a.cpp 中的 S.{name}：名字开头是编号的测试不能用 TEST_P')
        # 不带编号的 TEST_P、带编号的 TEST 照常读
        self.write('ok/a.cpp', 'TEST_P(S, Replay)\nTEST(S, V01_X)\n')
        self.assertEqual(read_source_tests(self.dir / 'ok'), {
            ('S', 'Replay'): ('TEST_P', 'a.cpp'), ('S', 'V01_X'): ('TEST', 'a.cpp')})


class CtestRecordTest(TempDirTest):

    def write_record(self, targets, tag=CTEST_TAG):
        """在临时目录中写 CTest 记录：Testing/TAG 和它指向的 Test.xml."""
        self.write('Testing/TAG', f'{tag}\nExperimental\n')
        self.write(f'Testing/{tag}/Test.xml', ctest_xml(targets))

    def result_files(self, *targets):
        return [self.dir / 'results' / f'{target}.gtest.xml' for target in targets]

    def check(self, targets, *files):
        self.write_record(targets)
        check_ctest_record(read_ctest_record(self.dir), self.result_files(*files))

    def test_matching_passed_record_is_accepted(self):
        self.write_record(gtest_targets('test_a', 'test_b') + [LINT_FAILED])
        statuses = read_ctest_record(self.dir)
        self.assertEqual(statuses, {'test_a': 'passed', 'test_b': 'passed'})
        check_ctest_record(statuses, self.result_files('test_b', 'test_a'))

    def test_missing_or_bad_tag_is_rejected(self):
        self.assert_input_error(lambda: read_ctest_record(self.dir), '找不到', 'TAG', 'colcon test')
        for content in ['', '\n', 'Experimental\n', '../20261205-0834\n', '20261205-0834 \n',
                        '2026120-0834\n']:
            with self.subTest(content=content):
                self.write('Testing/TAG', content)
                self.assert_input_error(
                    lambda: read_ctest_record(self.dir), 'TAG 的第一行不是 CTest 的记录名')

    def test_missing_or_invalid_record_is_rejected(self):
        self.write('Testing/TAG', f'{CTEST_TAG}\nExperimental\n')
        self.assert_input_error(
            lambda: read_ctest_record(self.dir), '找不到', f'{CTEST_TAG}/Test.xml', '记录不完整')
        self.write(f'Testing/{CTEST_TAG}/Test.xml', '<Site>')
        self.assert_input_error(lambda: read_ctest_record(self.dir), 'Test.xml 不是有效的 XML')

    def test_incomplete_or_repeated_entry_is_rejected(self):
        for test_xml, expected in [
                ('<Test Status="passed"><Labels><Label>gtest</Label></Labels></Test>',
                 '缺少名字或状态'),
                ('<Test><Name>test_a</Name><Labels><Label>gtest</Label></Labels></Test>',
                 '缺少名字或状态'),
                (ctest_xml(gtest_targets('test_a') + [('test_a', 'failed', ['gtest'])]),
                 '目标 test_a 出现了两次')]:
            with self.subTest(expected=expected, test_xml=test_xml):
                if not test_xml.startswith('<?xml'):
                    test_xml = f'<Site><Testing>{test_xml}</Testing></Site>'
                self.write('Testing/TAG', f'{CTEST_TAG}\n')
                self.write(f'Testing/{CTEST_TAG}/Test.xml', test_xml)
                self.assert_input_error(lambda: read_ctest_record(self.dir), expected)

    def test_target_not_passed_is_rejected(self):
        for status in ['failed', 'notrun']:
            with self.subTest(status=status):
                targets = gtest_targets('test_a') + gtest_targets('test_b', status=status)
                self.assert_input_error(
                    lambda: self.check(targets, 'test_a', 'test_b'),
                    f'没有通过的目标：test_b（{status}）；', '没有 CTest 记录的结果文件：无；',
                    '没有结果文件的目标：无。')

    def test_partial_run_is_rejected(self):
        # 只运行了 test_a，test_b 的结果文件是以前留下的
        self.assert_input_error(
            lambda: self.check(gtest_targets('test_a'), 'test_a', 'test_b'),
            '没有通过的目标：无；', '没有 CTest 记录的结果文件：test_b；', '重新运行完整的 colcon test')

    def test_record_without_result_file_is_rejected(self):
        self.assert_input_error(
            lambda: self.check(gtest_targets('test_a', 'test_b'), 'test_a'),
            '没有结果文件的目标：test_b。')


class CheckFreshTest(TempDirTest):

    def setUp(self):
        super().setUp()
        self.source = self.write('src/a.cpp', 'x')
        self.nested = self.write('src/include/a.hpp', 'x')
        self.first = self.write('results/a.gtest.xml', 'x')
        self.second = self.write('results/b.gtest.xml', 'x')
        # 目录也参与比较，写完文件后再设定，否则目录是现在的时间
        for path in [
                self.source, self.nested, self.first, self.second,
                self.dir / 'src', self.dir / 'src/include']:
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
            self.check, '测试结果比源码旧', 'a.hpp 比最旧的结果新 60 秒；',
            '过期的结果：a.gtest.xml')

    def test_every_stale_result_is_listed(self):
        os.utime(self.source, (1001, 1001))
        self.assert_input_error(self.check, '过期的结果：a.gtest.xml、b.gtest.xml')

    def test_nanosecond_difference_is_detected(self):
        # 用接近现在的时间：这么大的秒数写成浮点数时，1 纳秒的差别会丢掉
        same = 1_700_000_000 * 1_000_000_000 + 1
        for path in [self.source, self.first, self.second]:
            os.utime(path, ns=(same, same))
        self.check()
        os.utime(self.source, ns=(same + 1, same + 1))
        self.assert_input_error(
            self.check, 'a.cpp 比最旧的结果新 0.000000001 秒', '过期的结果：a.gtest.xml、b.gtest.xml')

    def test_directory_time_is_compared(self):
        # 删除文件时，文件不在了，只有所在目录的修改时间变新
        self.nested.unlink()
        self.assert_input_error(self.check, f'{self.dir / "src/include"} 比最旧的结果新')
        os.utime(self.dir / 'src/include', (1000, 1000))
        self.check()
        # 源码目录本身也比较
        os.utime(self.dir / 'src', (1000, 1001))
        self.assert_input_error(self.check, f'{self.dir / "src"} 比最旧的结果新 1 秒')

    def test_second_source_directory_is_checked(self):
        os.utime(self.write('scenarios/a.yaml', 'x'), (3000, 3000))
        os.utime(self.dir / 'scenarios', (1000, 1000))
        self.assert_input_error(
            lambda: check_fresh([self.first], [self.dir / 'src', self.dir / 'scenarios']),
            'a.yaml 比最旧的结果新')

    def test_empty_source_directory_is_rejected(self):
        (self.dir / 'empty').mkdir()
        # 只有子目录、没有文件，同样无法判断
        (self.dir / 'only_dirs/sub').mkdir(parents=True)
        for name in ['empty', 'none', 'only_dirs']:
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
    # 写文件时明确设定文件和所在各层目录的修改时间：结果总是晚于源码，
    # 与写入的先后、时间戳的粒度无关。过期的情形由测试自己用 os.utime 设定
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
        self.write_ctest(gtest_targets('a') + [LINT_FAILED])

    def write(self, relative_path, content):
        path = super().write(relative_path, content)
        is_result = path.is_relative_to(self.dir / self.results_dir)
        time = self.RESULT_TIME if is_result else self.SOURCE_TIME
        os.utime(path, (time, time))
        self.set_directory_times(path.parent)
        return path

    def set_directory_times(self, directory):
        """把 directory 和它的各层上级目录（到临时目录为止）设成源码的时间."""
        while directory != self.dir:
            os.utime(directory, (self.SOURCE_TIME, self.SOURCE_TIME))
            directory = directory.parent

    def write_ctest(self, targets):
        """写 CTest 最近一次运行的记录；结果文件 a.gtest.xml 对应目标 a."""
        self.write('build/wcs_core/Testing/TAG', f'{CTEST_TAG}\nExperimental\n')
        self.write(f'build/wcs_core/Testing/{CTEST_TAG}/Test.xml', ctest_xml(targets))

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
            'CTest 记录：1 个 gtest 目标，全部通过，与结果文件一一对应\n'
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
        self.write_ctest(gtest_targets('a', 'b'))
        self.assertEqual(self.run_main()[0], 0)
        path.unlink()
        # CTest 运行过 b，结果文件却没有了
        self.assert_input_rejected('没有结果文件的目标：b。')
        # b 根本没有运行：CTest 记录和结果文件中都没有它，由源码核对发现
        self.write_ctest(gtest_targets('a'))
        self.assert_input_rejected('只在源码中：Timer.T01_B；')

    def test_old_result_file_left_behind(self):
        # 目标已经删除，结果文件是以前留下的
        self.write(self.results_dir / 'old.gtest.xml', result_xml([case_xml('Timer', 'Old')]))
        self.assert_input_rejected('没有 CTest 记录的结果文件：old；')
        # 即使 CTest 记录中也有它，源码中没有这个测试
        self.write_ctest(gtest_targets('a', 'old'))
        self.assert_input_rejected('只在结果中：Timer.Old')

    def test_target_failed_in_ctest(self):
        # 结果文件中没有失败，但测试程序没有正常结束，例如写完结果后崩溃
        self.write_ctest(gtest_targets('a', status='failed'))
        self.assert_input_rejected('没有通过的目标：a（failed）；')

    def test_partial_ctest_run(self):
        self.write('src/wcs_core/test/b.cpp', 'TEST(Timer, T01_B)\n')
        self.write(self.results_dir / 'b.gtest.xml', result_xml([case_xml('Timer', 'T01_B')]))
        # 这一次只运行了 b，a 的结果文件是以前留下的
        self.write_ctest(gtest_targets('b'))
        self.assert_input_rejected('没有 CTest 记录的结果文件：a；')

    def test_build_dir_argument(self):
        (self.dir / 'build/wcs_core').rename(self.dir / 'other_build')
        self.assert_input_rejected('没有测试结果')
        code, out, err = self.run_main('--build-dir', self.dir / 'other_build')
        self.assertEqual((code, err), (0, ''))
        self.assertIn('CTest 记录：1 个 gtest 目标', out)
        self.assertIn('结论：通过，4 / 4', out)

    def test_tests_dir_is_checked_for_freshness(self):
        source = (self.dir / 'src/wcs_core/test/a.cpp').read_text(encoding='utf-8')
        outside = self.write('outside/tests/a.cpp', source)
        os.utime(outside, (self.RESULT_TIME + 60, self.RESULT_TIME + 60))
        code, out, err = self.run_main('--tests-dir', outside.parent)
        self.assertEqual((code, out), (2, ''))
        self.assertIn(f'{outside} 比最旧的结果新 60 秒', err)
        # 比结果旧时照常核对
        os.utime(outside, (self.SOURCE_TIME, self.SOURCE_TIME))
        self.assertEqual(self.run_main('--tests-dir', outside.parent)[0], 0)

    def test_empty_result_file(self):
        self.write(self.results_dir / 'a.gtest.xml', '')
        self.assert_input_rejected('a.gtest.xml 不是有效的 XML')

    def test_crashed_program(self):
        self.write(self.results_dir / 'a.gtest.xml', CRASH_XML)
        self.assert_input_rejected('a.gtest.xml 的根元素是 <testsuite>')

    def test_stale_result(self):
        # 两个目录都要比较
        for relative_path in ['src/wcs_core/CMakeLists.txt', 'scenarios/a.yaml']:
            with self.subTest(relative_path=relative_path):
                path = self.write(relative_path, 'x')
                os.utime(path, (self.RESULT_TIME + 100, self.RESULT_TIME + 100))
                self.assert_input_rejected(
                    '测试结果比源码旧', f'{path.name} 比最旧的结果新 100 秒')
                # 恢复成不过期，下一个目录单独检查
                self.write(relative_path, 'x')
                self.assertEqual(self.run_main()[0], 0)

    def test_global_environment(self):
        self.write(
            'src/wcs_core/test/env.hpp', '::testing::AddGlobalTestEnvironment(new Env);\n')
        self.assert_input_rejected('env.hpp 使用了 AddGlobalTestEnvironment')

    def test_repeated_macro_in_unbuilt_file(self):
        # b.cpp 没有编进任何测试目标，同名的测试只有 a.cpp 中的那个运行了
        self.write('src/wcs_core/test/b.cpp', 'TEST(Vehicle, V01_Acquire)\n{\n}\n')
        self.assert_input_rejected('测试 Vehicle.V01_Acquire 在源码中出现了两次：a.cpp 和 b.cpp')

    def test_param_test_with_id(self):
        cases = [case_xml(suite, name) for suite, name in self.TESTS]
        cases.append(case_xml('Scenarios/ScenarioReplay', 'V01_Replay/0'))
        self.save(self.TESTS, cases)
        self.write('src/wcs_core/test/b.cpp', 'TEST_P(ScenarioReplay, V01_Replay)\n{\n}\n')
        self.assert_input_rejected(
            'b.cpp 中的 ScenarioReplay.V01_Replay：名字开头是编号的测试不能用 TEST_P')

    def test_test_in_disabled_block(self):
        self.write(
            'src/wcs_core/test/b.cpp', '#if 0\nTEST(Timer, T01_Off)\n#endif\n')
        self.assert_input_rejected('只在源码中：Timer.T01_Off；')

    def test_spec_problems(self):
        for content, expected in [
                (SMALL_SPEC.replace('T01–T02', 'T01-T02'), 'T01 和 T02 之间写的是“-”'),
                (SMALL_SPEC.replace('T01–T02', 'T01–T02、T99'), '只在第 9 节中：T99'),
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
        (self.dir / 'build/wcs_core').rename(moved / 'build')
        (self.dir / 'src/wcs_core/test').rename(moved / 'tests')
        self.write('src/wcs_core/package.xml', 'x')
        # 移走测试目录会更新目录的修改时间；测试目录也参与新旧比较
        self.set_directory_times(moved / 'tests')
        self.addCleanup(os.chdir, os.getcwd())
        os.chdir(moved)
        code, out, err = self.run_main(
            '--build-dir', 'build', '--spec', 'spec.md', '--tests-dir', 'tests')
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
