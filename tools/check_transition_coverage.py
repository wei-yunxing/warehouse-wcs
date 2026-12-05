"""
核对 04 规格第 9 节 M1 列的编号与测试名（07 第 5 节 C1）.

编号只从 04 规格读取，不写死在这里，规格改动后脚本不会悄悄用旧的清单。
测试名来自 gtest 的结果文件，并与测试源码核对是否齐全；怎样计入见 leading_ids。
结果文件必须属于 CTest 最近一次运行，并且对应的目标都通过（见 check_ctest_record）。
本脚本只读文件，不写文件。

退出码：0 全部编号都有通过的测试；3 有编号没有通过的测试；2 输入或格式有问题，没有得出结论。
不用 1：它是 Python 未捕获异常的退出码，留给脚本自身出错。
"""

import argparse
from collections import Counter
from dataclasses import dataclass
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ElementTree

EXIT_PASSED = 0
EXIT_INPUT_ERROR = 2
EXIT_NOT_COVERED = 3

# 仓库根目录由脚本位置算出，从哪个目录运行都一样
ROOT = Path(__file__).resolve().parent.parent

# 这个套件验证不变量检查器不误报，名字中的编号只说明走过的流程（07 第 2 节）
EXCLUDED_SUITE = 'InvariantPositive'
# 报错时最多列出几个测试名，避免一份结果文件缺失就刷屏
MAX_LISTED = 10

# 04 规格第 9 节的标题和表格开头。表头去掉全部空白后逐字比较：
# 表格一变就报错，不猜新格式的意思；只差空白、列对齐时照常读。
SECTION_HEADING = '## 9. 各阶段生效范围'
TABLE_HEADER = '|规格项|M1（纯内核）|后续阶段|'
# 分隔线的一格：三个以上的 -，两端可带表示对齐的冒号
SEPARATOR_CELL = re.compile(':?-{3,}:?')
NOT_IN_FIRST_STAGE = '—'
# 定义编号的小节，按在 04 中的先后排列。其他小节的表格只引用编号，不读，
# 否则引用表、说明表会被当成定义。
DEFINITION_HEADINGS = [
    '### 2.1 车辆状态', '### 3.1 事件有效性规则', '### 3.2 订单受理规则', '### 3.3 转移表',
    '## 8. 不变量']

# 编号的写法：T、V 后接两位数字，E、A、I 后接一位数字。
# 用 [0-9] 而不用 \d：\d 还会匹配全角数字。
ID = '(?:[TV][0-9]{2}|[EAI][0-9])'
# 一格文字中的编号，前后不能再有字母或数字，避免从更长的词里截出一段。
CELL_ID = re.compile(f'(?<![A-Za-z0-9])({ID})(?![A-Za-z0-9])')
# 一格中相邻两个编号之间的文字，去掉空白后：
# - 恰好是 04 用的连接号 –（U+2013）：范围，展开成中间的每个编号；
# - 含有下面的分隔符，并且去掉分隔符后什么都不剩，或剩下的是说明文字
#   （字母、数字或汉字，如“I7：M2；I5”中的 M2）：两个单独的编号；
# - 其他写法（-、~、—、..、至、到、只有空白等）一律报错。照两个单独的编号读，
#   中间的编号会读丢，而且可能被别的格中的编号掩盖，所以不猜。
RANGE_DASH = '–'
ID_SEPARATORS = '、，,；;（）()'
# 定义编号的表格行，例如“| T01 | 无 | 提交订单 | …”，允许缩进和列对齐的空白。
DEFINITION_ROW = re.compile(f'\\s*\\|\\s*({ID})\\s*\\|')
# 测试名开头连写的编号，后面必须紧跟下划线。
LEADING_IDS = re.compile(f'((?:{ID})+)_')
LOOKS_LIKE_ID = re.compile('[TVEAI][0-9]')
# CTest 记录名（Testing/TAG 的第一行），例如 20261205-0834。核对写法，
# 避免拼进路径后指到 Testing 目录以外。
CTEST_TAG = re.compile('[0-9]{8}-[0-9]{4}')
# CTest 记录中 gtest 目标的标签；cpplint 等检查目标不对应结果文件，不看
GTEST_LABEL = 'gtest'
GTEST_SUFFIX = '.gtest.xml'
# colcon 在套件名前加上包名，结果文件中条目的 classname 是“包名.套件名”
CLASSNAME_PREFIX = 'wcs_core.'
# 结果文件中测试条目的（status，result，是否有 <skipped> 子元素）→ 是否通过。
# 不在表中的组合一律报错：认不出的写法既不能猜成通过，也不能悄悄当成没有运行。
CASE_STATES = {
    ('run', 'completed', False): True,
    # GTEST_SKIP()：本机的 gtest 只写 result，新版本还会加 <skipped> 子元素
    ('run', 'skipped', False): False,
    ('run', 'skipped', True): False,
    # 名字以 DISABLED_ 开头的测试
    ('notrun', 'suppressed', False): False,
}
# 测试源码中的测试宏，从行首开始，名字可以换行写
TEST_MACRO = re.compile(r'^(TEST|TEST_F|TEST_P)\(\s*(\w+)\s*,\s*(\w+)\s*\)', re.MULTILINE)
# 全局 Environment 的准备步骤跳过时，本机的 gtest 一个测试都不运行，进程却正常结束，
# 结果文件把全部测试记成完成，从结果和 CTest 记录都看不出来，只能在源码中拦下
GLOBAL_ENVIRONMENT = 'AddGlobalTestEnvironment'
DISABLED_PREFIX = 'DISABLED_'


class InputError(Exception):
    """输入读不懂或互相矛盾，得不出结论."""


@dataclass
class SpecIds:
    """
    从 04 规格读出的编号，都按规格中定义的先后排列.

    first_stage 是 M1 列的编号；later 是只属于后续阶段的编号；
    partial 是 first_stage 中带分支说明的编号，测试名分不出它们走的是哪个分支。
    """

    first_stage: list
    later: list
    partial: list


@dataclass
class GtestResults:
    """从 gtest 结果文件读出的测试，每个测试是（套件名，测试名）."""

    file_count: int
    passed: list
    not_run: list


@dataclass
class Coverage:
    """
    编号与测试名的对应关系.

    tests_by_id 是编号 → 测试全名的列表，包括后续阶段的编号；suites 是 M1 编号的测试
    按套件的计数；malformed 是开头像编号但写法不合规的测试全名。
    """

    tests_by_id: dict
    suites: Counter
    excluded_count: int
    malformed: list


def ids_in_cell(cell):
    """
    取出一格文字中的全部编号，按出现的先后，范围展开成单个编号.

    没有编号时返回空列表。编号之间的写法见 ID_SEPARATORS 上方的说明；写法不认识、
    两个范围连写（T01–T03–T05）、范围两端前缀不同或左边不小于右边时，抛出 InputError。
    """
    matches = list(CELL_ID.finditer(cell))
    is_range = [_is_range(cell, matches[i], matches[i + 1]) for i in range(len(matches) - 1)]
    for i in range(1, len(is_range)):
        if is_range[i - 1] and is_range[i]:
            raise InputError(f'范围不能连写：{cell}')

    ids = []
    i = 0
    while i < len(matches):
        first = matches[i].group(1)
        if i < len(is_range) and is_range[i]:
            ids.extend(_expand_range(first, matches[i + 1].group(1), cell))
            i += 2
        else:
            ids.append(first)
            i += 1
    return ids


def _is_range(cell, left, right):
    """判断相邻两个编号之间是范围还是分隔，写法不认识时抛出 InputError."""
    # 空白只为排版，不影响意思：“T01 – T12”与“T01–T12”相同
    between = ''.join(cell[left.end():right.start()].split())
    if between == RANGE_DASH:
        return True
    rest = ''.join(char for char in between if char not in ID_SEPARATORS)
    # 有分隔符时，只剩符号（如“、…、”）是在表示省略，中间的编号同样会读丢
    if rest != between and (rest == '' or re.search(r'\w', rest)):
        return False
    raise InputError(
        f'{left.group(1)} 和 {right.group(1)} 之间写的是“{between}”：'
        f'范围只能用 {RANGE_DASH}（U+2013），分开的编号用顿号、逗号、分号或括号隔开，'
        f'否则中间的编号会读丢：{cell}')


def _expand_range(first, last, cell):
    """把范围展开成单个编号；两端前缀不同，或左边不小于右边时，抛出 InputError."""
    start = int(first[1:])
    end = int(last[1:])
    if first[0] != last[0] or start >= end:
        raise InputError(f'范围 {first}–{last} 前缀不同，或左边不小于右边：{cell}')
    width = len(first) - 1  # T、V 两位，E、A、I 一位
    return [f'{first[0]}{number:0{width}}' for number in range(start, end + 1)]


def leading_ids(name):
    """
    取出测试名开头的编号（07 第 2 节），没有则返回空列表.

    只认开头连写的一串编号，并且紧跟下划线；同一个编号写两次只算一次。
    其他位置的编号是在描述场景，不算：少算会让核对更严，多算会掩盖遗漏。
    """
    match = LEADING_IDS.match(name)
    if match is None:
        return []
    return list(dict.fromkeys(re.findall(ID, match.group(1))))


def looks_like_id(name):
    """
    测试名的开头是否像编号，不管写法是否正确.

    像编号而 leading_ids 取不到的，是写法不合规的名字，要列出来给人看。
    """
    return LOOKS_LIKE_ID.match(name) is not None


def parse_spec(text):
    """
    从 04 规格的全文读出编号，返回 SpecIds.

    第 9 节的编号必须与定义小节（DEFINITION_HEADINGS）中的编号完全一致，M1 列不能
    一个编号都没有，否则抛出 InputError。这样表格写法变化造成的少取、错取都会报错，
    不需要逐种预料。
    """
    lines = text.splitlines()
    defined = _defined_ids(lines)

    # 编号 → 出现的行号，报错时用
    first_stage = {}
    later = {}
    partial = set()
    for line_number, cells in _table_rows(lines):
        item, first_stage_cell, later_cell = cells
        item_ids = set(ids_in_cell(item))
        first_stage_ids = set(ids_in_cell(first_stage_cell))
        # M1 格是“—”：整行属于后续阶段。否则第 1、2 列都属于 M1：
        # 不变量一行的编号写在第 2 列。
        is_first_stage = first_stage_cell != NOT_IN_FIRST_STAGE
        target = first_stage if is_first_stage else later
        for spec_id in item_ids | first_stage_ids:
            target.setdefault(spec_id, []).append(line_number)
        for spec_id in set(ids_in_cell(later_cell)):
            later.setdefault(spec_id, []).append(line_number)
        # 同一行里编号在第 2 列又出现一次，说明写的是它的分支
        partial.update(item_ids & first_stage_ids)

    # 放在互相核对之前：表格内容整个丢失时，这句比“只在定义表中”列出全部编号更准
    if not first_stage:
        raise InputError('第 9 节的 M1 列没有读到任何编号')
    _check_no_overlap(first_stage, later)
    _check_same_as_defined(set(first_stage) | set(later), defined)
    return SpecIds(
        first_stage=[spec_id for spec_id in defined if spec_id in first_stage],
        later=[spec_id for spec_id in defined if spec_id in later],
        partial=[spec_id for spec_id in defined if spec_id in partial])


def _section(lines, heading):
    """
    返回一个标题下的各行，每项是（行号，文字），行号从 1 开始.

    标题去掉首尾空白后整行比较，必须恰好有一个，否则抛出 InputError。
    到下一个任何级别的标题为止：标题后面的表格属于别的小节。
    04 中没有代码块，去掉行首空白后以 # 开头的行都是标题。
    """
    found = [i for i, line in enumerate(lines) if line.strip() == heading]
    if len(found) != 1:
        raise InputError(f'“{heading}”应当恰好有一个，实际有 {len(found)} 个')
    rows = []
    for i in range(found[0] + 1, len(lines)):
        if lines[i].lstrip().startswith('#'):
            break
        rows.append((i + 1, lines[i]))
    return rows


def _defined_ids(lines):
    """
    返回定义小节中的编号，按小节和行的先后，重复定义（跨小节也算）时抛出 InputError.

    只读 DEFINITION_HEADINGS 中的小节，其他小节的表格首列即使是编号也不算定义。
    """
    ids = []
    for heading in DEFINITION_HEADINGS:
        for _, line in _section(lines, heading):
            match = DEFINITION_ROW.match(line)
            if match is None:
                continue
            if match.group(1) in ids:
                raise InputError(f'{match.group(1)} 定义了不止一次')
            ids.append(match.group(1))
    return ids


def _table_rows(lines):
    """返回第 9 节表格的内容行，每项是（行号，三格文字），行号从 1 开始."""
    rows = [
        (line_number, line.strip()) for line_number, line in _section(lines, SECTION_HEADING)
        if line.strip().startswith('|')]
    header = ''.join(rows[0][1].split()) if rows else ''
    separator = rows[1][1] if len(rows) > 1 else ''
    if header != TABLE_HEADER or not _is_separator(separator):
        raise InputError(
            f'第 9 节的表格开头变了：表头去掉空白后应当是“{TABLE_HEADER}”，'
            '下一行是 3 格的分隔线（每格三个以上的 -，两端可带冒号）')

    result = []
    for line_number, row in rows[2:]:
        cells = [cell.strip() for cell in row[1:-1].split('|')]
        if not row.endswith('|') or len(cells) != 3:
            raise InputError(f'第 {line_number} 行不是 3 列：{row}')
        result.append((line_number, cells))
    return result


def _is_separator(row):
    """表格行是否为 3 格的分隔线；每格去掉空白后必须匹配 SEPARATOR_CELL."""
    cells = row[1:-1].split('|')
    return (
        row.startswith('|') and row.endswith('|') and len(cells) == 3 and
        all(SEPARATOR_CELL.fullmatch(cell.strip()) for cell in cells))


def _check_no_overlap(first_stage, later):
    """同一个编号不能既属于 M1 又属于后续阶段."""
    problems = []
    for spec_id in sorted(set(first_stage) & set(later)):
        first_lines = '、'.join(str(n) for n in first_stage[spec_id])
        later_lines = '、'.join(str(n) for n in later[spec_id])
        problems.append(f'{spec_id}（M1：第 {first_lines} 行；后续阶段：第 {later_lines} 行）')
    if problems:
        raise InputError('编号同时属于 M1 和后续阶段：' + '，'.join(problems))


def _check_same_as_defined(listed, defined):
    """第 9 节列出的编号必须与各定义表中的编号完全一致."""
    only_defined = [spec_id for spec_id in defined if spec_id not in listed]
    only_listed = sorted(listed - set(defined))
    if only_defined or only_listed:
        raise InputError(
            '第 9 节与定义表的编号不一致，'
            f'只在定义表中：{"、".join(only_defined) or "无"}；'
            f'只在第 9 节中：{"、".join(only_listed) or "无"}')


def read_text(path):
    """读取 UTF-8 文本，编码不对时抛出写明文件名的 InputError."""
    try:
        return path.read_text(encoding='utf-8')
    except UnicodeDecodeError as error:
        raise InputError(f'{path} 不是 UTF-8 编码：{error}')


def full_name(test):
    """返回测试全名，例如 Vehicle.V01_AcquireAll_AmrAssigned."""
    return f'{test[0]}.{test[1]}'


def source_key(test):
    """
    把结果文件中的测试换成源码中的写法.

    参数化测试在结果中是“实例名/套件名”和“测试名/参数名”，源码中只有套件名和测试名。
    """
    suite, name = test
    return suite.split('/')[-1], name.split('/')[0]


def join_limited(names):
    """把名字连成一行，太多时只列前几个并写明总数."""
    if len(names) <= MAX_LISTED:
        return '、'.join(names) or '无'
    return '、'.join(names[:MAX_LISTED]) + f' 等 {len(names)} 个'


def result_files(results_dir):
    """返回目录中的 gtest 结果文件，一个都没有时抛出 InputError."""
    files = sorted(results_dir.glob('*' + GTEST_SUFFIX))
    if not files:
        raise InputError(f'{results_dir} 中没有测试结果（*.gtest.xml），先构建并运行 colcon test')
    return files


def read_ctest_record(build_dir):
    """
    读取 CTest 最近一次运行的记录，返回 gtest 目标名 → 状态（如 passed、failed）.

    记录是 build_dir/Testing/TAG 第一行指向的 Test.xml。找不到、写法不对、
    条目缺少名字或状态、同一个目标出现两次时，抛出 InputError。
    """
    tag_path = build_dir / 'Testing' / 'TAG'
    if not tag_path.is_file():
        raise InputError(f'找不到 {tag_path}，先运行 colcon test')
    lines = read_text(tag_path).splitlines()
    tag = lines[0] if lines else ''
    if CTEST_TAG.fullmatch(tag) is None:
        raise InputError(f'{tag_path} 的第一行不是 CTest 的记录名：“{tag}”')
    record_path = build_dir / 'Testing' / tag / 'Test.xml'
    if not record_path.is_file():
        raise InputError(f'找不到 {record_path}，CTest 的记录不完整，重新运行 colcon test')

    statuses = {}
    for test in _parse_xml(record_path).findall('Testing/Test'):
        if GTEST_LABEL not in [label.text for label in test.findall('Labels/Label')]:
            continue
        name = test.findtext('Name')
        status = test.get('Status')
        if not name or not status:
            raise InputError(f'{record_path} 中有 gtest 条目缺少名字或状态')
        # 不能让后一条覆盖前一条：前一条可能是没有通过的
        if name in statuses:
            raise InputError(f'{record_path} 中目标 {name} 出现了两次')
        statuses[name] = status
    return statuses


def check_ctest_record(statuses, files):
    """
    核对 CTest 记录：gtest 目标必须全部通过，并与结果文件一一对应，否则抛出 InputError.

    结果文件中没有失败，不等于测试程序正常结束：写完结果后在退出时崩溃，
    或全局的准备、收尾步骤失败，只有 CTest 的记录能看出来。只运行了一部分目标时，
    其余目标的结果文件是以前留下的，同样对不上。
    """
    targets = {path.name[:-len(GTEST_SUFFIX)] for path in files}
    not_passed = [
        f'{name}（{status}）' for name, status in sorted(statuses.items()) if status != 'passed']
    no_record = sorted(targets - set(statuses))
    no_file = sorted(set(statuses) - targets)
    if not_passed or no_record or no_file:
        raise InputError(
            'CTest 最近一次运行的记录与结果文件不符，'
            f'没有通过的目标：{join_limited(not_passed)}；'
            f'没有 CTest 记录的结果文件：{join_limited(no_record)}；'
            f'没有结果文件的目标：{join_limited(no_file)}。'
            '只运行了一部分目标时，重新运行完整的 colcon test')


def read_results(results_dir):
    """
    读取目录中全部 gtest 结果文件，返回 GtestResults.

    有失败的测试、条目数与文件记录的不符、同一个测试出现两次时抛出 InputError：
    这样的结果不能用来证明任何编号有测试。
    """
    files = result_files(results_dir)
    results = GtestResults(file_count=len(files), passed=[], not_run=[])
    file_of = {}
    for path in files:
        for test, has_passed in _read_result_file(path):
            if test in file_of:
                raise InputError(
                    f'测试 {full_name(test)} 出现了两次：{file_of[test]} 和 {path.name}')
            file_of[test] = path.name
            (results.passed if has_passed else results.not_run).append(test)
    return results


def _read_result_file(path):
    """
    返回一个结果文件中的测试，每项是（测试，是否通过）.

    只接受 gtest 写出的结构：根元素 <testsuites>，其下只有 <testsuite>，再下只有
    <testcase>。结构、计数、classname 或状态不符时抛出 InputError：认不出的结果
    不能用来证明编号有测试，放在别处的条目也不能算数。
    """
    root = _parse_xml(path)
    if root.tag != 'testsuites':
        raise InputError(
            f'{path.name} 的根元素是 <{root.tag}>，gtest 写出的是 <testsuites>。'
            '测试程序崩溃或超时、没有写出结果时，colcon 留下的文件根元素是 <testsuite>')
    _check_counts(root, '根元素', path)

    cases = []
    for suite in root:
        if suite.tag != 'testsuite':
            raise InputError(f'{path.name} 的根元素下只能有 <testsuite>，出现了 <{suite.tag}>')
        suite_name = _attribute(suite, 'name', path)
        _check_counts(suite, f'套件 {suite_name} ', path)
        for case in suite:
            if case.tag in ('failure', 'error'):
                raise InputError(f'{path.name} 的套件 {suite_name} 下直接有 <{case.tag}>')
            if case.tag != 'testcase':
                raise InputError(
                    f'{path.name} 的套件 {suite_name} 下只能有 <testcase>，出现了 <{case.tag}>')
            cases.append((suite_name, case))

    failed = [
        case.get('name', '没有名字') for _, case in cases
        if case.find('failure') is not None or case.find('error') is not None]
    if failed:
        raise InputError(f'{path.name} 中有失败的测试，失败的条目：{join_limited(failed)}')
    tests = _attribute(root, 'tests', path)
    if tests != str(len(cases)):
        raise InputError(f'{path.name} 记录有 {tests} 个测试，实际有 {len(cases)} 个条目')
    return [_read_case(suite_name, case, path) for suite_name, case in cases]


def _check_counts(element, where, path):
    """
    根元素或套件的 failures、errors 必须是 0；带 skipped 时也必须是 0.

    本机的 gtest 不写 skipped。它不是 0 时，条目可能把跳过的测试写成了完成，
    所以同样报错。
    """
    failures = _attribute(element, 'failures', path)
    errors = _attribute(element, 'errors', path)
    if failures != '0' or errors != '0':
        raise InputError(
            f'{path.name} 中有失败的测试：{where}的 failures={failures}，errors={errors}')
    skipped = element.get('skipped')
    if skipped is not None and skipped != '0':
        raise InputError(f'{path.name} 中有跳过的测试：{where}的 skipped={skipped}')


def _read_case(suite_name, case, path):
    """
    返回一个测试条目的（测试，是否通过）.

    classname 必须是“wcs_core.所在套件名”：条目被挪进别的套件时，
    它的 classname 和所在的套件对不上。状态组合查 CASE_STATES，查不到时抛出 InputError。
    """
    test = (suite_name, _attribute(case, 'name', path))
    classname = _attribute(case, 'classname', path)
    if classname != CLASSNAME_PREFIX + suite_name:
        raise InputError(
            f'{path.name} 中 {full_name(test)} 的 classname 是“{classname}”，'
            f'应当是“{CLASSNAME_PREFIX}{suite_name}”')
    status = _attribute(case, 'status', path)
    outcome = _attribute(case, 'result', path)
    has_skipped = case.find('skipped') is not None
    state = (status, outcome, has_skipped)
    if state not in CASE_STATES:
        raise InputError(
            f'{path.name} 中 {full_name(test)} 的状态组合不认识：status={status}，'
            f'result={outcome}，{"有" if has_skipped else "没有"} <skipped> 子元素')
    return test, CASE_STATES[state]


def _parse_xml(path):
    """返回 XML 文件的根元素，读不懂时抛出写明文件名的 InputError."""
    try:
        return ElementTree.parse(path).getroot()
    except (ElementTree.ParseError, LookupError, ValueError) as error:
        # 后两种是 XML 声明了不认识或不支持的编码
        raise InputError(f'{path.name} 不是有效的 XML：{error}')


def _attribute(element, name, path):
    """返回 XML 元素的属性，没有时抛出 InputError."""
    value = element.get(name)
    if value is None:
        raise InputError(f'{path.name} 的 <{element.tag}> 缺少属性 {name}')
    return value


def read_source_tests(tests_dir):
    """
    读取测试源码中的测试宏，返回（套件名，测试名）→（宏名，文件名）的字典.

    只读测试目录本层的 .cpp。下面几种情形抛出 InputError：测试目录或子目录中的
    .cpp、.hpp 用了全局 Environment；同一个测试出现两次；名字开头是编号的测试用了 TEST_P。
    不处理预处理指令和块注释：#if 0 中的测试会被读到，与别处同名时报“出现了两次”，
    否则结果文件中没有它，由 check_same_tests 报“只在源码中”。
    """
    _check_no_global_environment(tests_dir)
    files = sorted(tests_dir.glob('*.cpp'))
    tests = {}
    for path in files:
        for macro, suite, name in TEST_MACRO.findall(read_text(path)):
            test = (suite, name)
            # 同名的测试合并成一个时，没有编进任何目标的那一份会被另一份的结果顶替
            if test in tests:
                raise InputError(
                    f'测试 {full_name(test)} 在源码中出现了两次：{tests[test][1]} 和 {path.name}')
            # 参数化测试的每个实例在结果中各占一条，实例被过滤掉时结果中就没有它，
            # 看不出这个编号的情形是否都运行过，所以带编号的测试只用 TEST、TEST_F
            if macro == 'TEST_P' and looks_like_id(name.removeprefix(DISABLED_PREFIX)):
                raise InputError(
                    f'{path.name} 中的 {full_name(test)}：名字开头是编号的测试不能用 TEST_P')
            tests[test] = (macro, path.name)
    if not tests:
        raise InputError(f'{tests_dir} 中没有测试：读了 {len(files)} 个 .cpp 文件')
    return tests


def _check_no_global_environment(tests_dir):
    """
    测试目录及各层子目录中的 .cpp、.hpp 出现 AddGlobalTestEnvironment 时，抛出 InputError.

    注释中出现也算：只查字符串，简单，不会漏。
    """
    paths = sorted(list(tests_dir.rglob('*.cpp')) + list(tests_dir.rglob('*.hpp')))
    for path in paths:
        if GLOBAL_ENVIRONMENT in read_text(path):
            raise InputError(
                f'{path} 使用了 {GLOBAL_ENVIRONMENT}：测试不使用全局 Environment（09 第 5 节）。'
                '它的准备步骤跳过时，所有测试都不运行，结果文件却记成完成')


def check_fresh(files, source_dirs):
    """
    结果文件不能比源码旧，否则抛出 InputError.

    比较的是源码目录中的文件，以及源码目录本身和各层子目录：删除、改名、移入文件时，
    文件自己的修改时间不变，所在目录的会变新。时间用整数纳秒，浮点秒会丢掉很小的差别；
    时间完全相同不算过期，有的文件系统时间精度低，同一秒内写出的文件很常见。
    只比较修改时间：改了代码、没有重新构建就运行测试时，结果文件比源码新，
    这里发现不了；修改时间被改回更旧的值时也发现不了。
    """
    sources = []
    for source_dir in source_dirs:
        found = list(source_dir.rglob('*'))
        if not any(path.is_file() for path in found):
            raise InputError(f'{source_dir} 中没有文件，无法判断测试结果是否过期')
        sources.append(source_dir)
        sources.extend(path for path in found if path.is_file() or path.is_dir())
    source_times = {path: path.stat().st_mtime_ns for path in sources}
    result_times = {path: path.stat().st_mtime_ns for path in files}
    newest = max(sources, key=lambda path: source_times[path])
    newest_time = source_times[newest]
    stale = [path.name for path in files if result_times[path] < newest_time]
    if stale:
        seconds = format_seconds(newest_time - min(result_times.values()))
        raise InputError(
            f'测试结果比源码旧，重新构建并运行 colcon test：{newest} 比最旧的结果新 '
            f'{seconds} 秒；过期的结果：{join_limited(stale)}')


def format_seconds(nanoseconds):
    """
    把非负的纳秒数写成秒，精确到纳秒，去掉末尾多余的 0.

    例如 60000000000 写成 60，1 写成 0.000000001：只保留一位小数时，1 纳秒会显示成 0.0。
    """
    whole, fraction = divmod(nanoseconds, 1_000_000_000)
    return f'{whole}.{fraction:09d}'.rstrip('0').rstrip('.')


def check_same_tests(results, source_tests):
    """
    结果中的测试必须与源码中的测试完全一致，否则抛出 InputError.

    source_tests 是 read_source_tests 返回的字典，这里只用它的键。
    """
    run_tests = {source_key(test) for test in results.passed + results.not_run}
    source = set(source_tests)
    only_source = sorted(full_name(test) for test in source - run_tests)
    only_results = sorted(full_name(test) for test in run_tests - source)
    if only_source or only_results:
        raise InputError(
            f'测试结果与源码不一致，只在源码中：{join_limited(only_source)}；'
            f'只在结果中：{join_limited(only_results)}')


def count_tests(spec, results):
    """
    统计每个编号由哪些通过的测试验证，返回 Coverage.

    找不到要排除的套件，或测试名开头是 04 没有的编号时，抛出 InputError。
    """
    coverage = Coverage(tests_by_id={}, suites=Counter(), excluded_count=0, malformed=[])
    # 套件改名后不能悄悄算进去，所以找不到就报错
    all_suites = {source_key(test)[0] for test in results.passed + results.not_run}
    if EXCLUDED_SUITE not in all_suites:
        raise InputError(
            f'找不到被排除的套件 {EXCLUDED_SUITE}。套件改名或删除时，'
            '同步修改脚本中的 EXCLUDED_SUITE 和 07 第 2 节')

    for test in results.passed:
        suite = source_key(test)[0]
        if suite == EXCLUDED_SUITE:
            coverage.excluded_count += 1
            continue
        ids = leading_ids(test[1])
        if not ids and looks_like_id(test[1]):
            coverage.malformed.append(full_name(test))
        for spec_id in ids:
            if spec_id not in spec.first_stage and spec_id not in spec.later:
                raise InputError(f'04 规格中没有编号 {spec_id}：{full_name(test)}')
            coverage.tests_by_id.setdefault(spec_id, []).append(full_name(test))
        if any(spec_id in spec.first_stage for spec_id in ids):
            coverage.suites[suite] += 1
    return coverage


def print_report(spec, target_count, results, source_tests, coverage):
    """打印核对结果，target_count 是 CTest 记录中 gtest 目标的个数，返回缺少测试的编号."""
    total = len(results.passed) + len(results.not_run)
    print(f'规格：04 第 9 节，M1 列 {len(spec.first_stage)} 个编号，后续阶段 {len(spec.later)} 个')
    print(f'CTest 记录：{target_count} 个 gtest 目标，全部通过，与结果文件一一对应')
    print(
        f'测试结果：{results.file_count} 个文件，{total} 个测试，'
        f'通过 {len(results.passed)}，没有运行 {len(results.not_run)}')
    print(f'源码核对：{len(source_tests)} 个测试宏，与测试结果一致')

    print('\n编号  测试数')
    for spec_id in sorted(spec.first_stage):
        names = coverage.tests_by_id.get(spec_id, [])
        print(f'{spec_id:<4}  {len(names)}')
        for name in names:
            print(f'      {name}')

    missing = [i for i in sorted(spec.first_stage) if i not in coverage.tests_by_id]
    print(f'\n缺少的编号：{"、".join(missing) or "无"}')
    later = [
        f'{spec_id}（{len(coverage.tests_by_id[spec_id])} 个测试）'
        for spec_id in sorted(spec.later) if spec_id in coverage.tests_by_id]
    print(f'不在 M1 列的编号：{"、".join(later) or "无"}')
    print(
        '只实现部分分支的编号（测试名分不出分支，见 07 第 5 节）：'
        f'{"、".join(spec.partial) or "无"}')
    print(f'不计入的套件：{EXCLUDED_SUITE}，{coverage.excluded_count} 个测试')
    _print_list('开头像编号但写法不合规，没有计入', coverage.malformed)
    _print_list('没有运行的测试', [full_name(test) for test in results.not_run])
    suites = '、'.join(f'{suite} {coverage.suites[suite]}' for suite in sorted(coverage.suites))
    print(f'计入 {sum(coverage.suites.values())} 个测试，按套件：{suites or "无"}')

    covered_count = len(spec.first_stage) - len(missing)
    conclusion = '没有通过' if missing else '通过'
    print(f'结论：{conclusion}，{covered_count} / {len(spec.first_stage)}')
    return missing


def _print_list(title, names):
    """打印标题和名字列表，每行一个，没有名字时写“无”."""
    if not names:
        print(f'{title}：无')
        return
    print(f'{title}（{len(names)} 个）：')
    for name in names:
        print(f'  {name}')


def main(argv):
    """运行核对，返回退出码."""
    parser = argparse.ArgumentParser(
        description='核对 04 规格第 9 节 M1 列的编号是否都有测试（07 第 5 节 C1）。')
    parser.add_argument(
        '--build-dir', type=Path, default=ROOT / 'build/wcs_core',
        help='wcs_core 的构建目录，从中读取 CTest 记录（Testing/）和 gtest 结果文件'
        '（test_results/wcs_core/）')
    parser.add_argument(
        '--spec', type=Path, default=ROOT / 'docs/04_spec.md', help='04 规格')
    parser.add_argument(
        '--tests-dir', type=Path, default=ROOT / 'src/wcs_core/test', help='测试源码所在的目录')
    args = parser.parse_args(argv)

    # 结果文件和 CTest 记录都从同一个构建目录算出，不会一个来自这次构建、一个来自别处
    results_dir = args.build_dir / 'test_results' / 'wcs_core'
    try:
        spec = parse_spec(read_text(args.spec))
        files = result_files(results_dir)
        # 先查新旧：过期的结果往往也与源码不一致，“过期”说得更准。
        # 测试目录可以由参数指到别处，所以它也要比较
        check_fresh(files, [ROOT / 'src/wcs_core', ROOT / 'scenarios', args.tests_dir])
        statuses = read_ctest_record(args.build_dir)
        check_ctest_record(statuses, files)
        results = read_results(results_dir)
        source_tests = read_source_tests(args.tests_dir)
        check_same_tests(results, source_tests)
        coverage = count_tests(spec, results)
    except (InputError, OSError) as error:
        print(f'输入错误：{error}', file=sys.stderr)
        return EXIT_INPUT_ERROR

    missing = print_report(spec, len(statuses), results, source_tests, coverage)
    return EXIT_NOT_COVERED if missing else EXIT_PASSED


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
