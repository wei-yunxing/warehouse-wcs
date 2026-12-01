"""
核对 04 规格第 9 节 M1 列的编号与测试名（07 第 5 节 C1）.

编号只从 04 规格读取，不写死在这里，规格改动后脚本不会悄悄用旧的清单。
测试名来自 gtest 的结果文件，并与测试源码核对是否齐全；怎样计入见 leading_ids。
本脚本只读文件，不写文件。

退出码：0 全部编号都有测试；3 有编号没有测试；2 输入或格式有问题，没有得出结论。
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

# 04 规格第 9 节的标题和表格开头。逐字比较：表格一变就报错，不猜新格式的意思。
SECTION_HEADING = '## 9. 各阶段生效范围'
TABLE_HEADER = '| 规格项 | M1（纯内核） | 后续阶段 |'
TABLE_SEPARATOR = '| --- | --- | --- |'
NOT_IN_FIRST_STAGE = '—'

# 编号的写法：T、V 后接两位数字，E、A、I 后接一位数字。
# 用 [0-9] 而不用 \d：\d 还会匹配全角数字。
ID = '(?:[TV][0-9]{2}|[EAI][0-9])'
# 一格文字中的编号，前后不能再有字母或数字，避免从更长的词里截出一段。
CELL_ID = re.compile(f'(?<![A-Za-z0-9])({ID})(?![A-Za-z0-9])')
# 范围只认 04 用的连接号 –（U+2013）。写成别的符号时只能取到两端，
# 中间的编号会在 parse_spec 的互相核对中暴露出来。
CELL_RANGE = re.compile(f'(?<![A-Za-z0-9])({ID})–({ID})(?![A-Za-z0-9])')
# 定义编号的表格行，例如“| T01 | 无 | 提交订单 | …”。
DEFINITION_ROW = re.compile(f'\\| ({ID}) \\|')
# 测试名开头连写的编号，后面必须紧跟下划线。
LEADING_IDS = re.compile(f'((?:{ID})+)_')
LOOKS_LIKE_ID = re.compile('[TVEAI][0-9]')
# 测试源码中的测试宏，从行首开始，名字可以换行写
TEST_MACRO = re.compile(r'^(?:TEST|TEST_F|TEST_P)\(\s*(\w+)\s*,\s*(\w+)\s*\)', re.MULTILINE)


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
    取出一格文字中的全部编号，范围展开成单个编号.

    没有编号时返回空列表。范围两端前缀不同，或左边不小于右边时，抛出 InputError。
    """
    ids = []
    for first, last in CELL_RANGE.findall(cell):
        if first[0] != last[0] or int(first[1:]) >= int(last[1:]):
            raise InputError(f'范围 {first}–{last} 前缀不同，或左边不小于右边：{cell}')
        width = len(first) - 1  # T、V 两位，E、A、I 一位
        for number in range(int(first[1:]), int(last[1:]) + 1):
            ids.append(f'{first[0]}{number:0{width}}')
    # 范围已经展开，去掉后再取单个编号，避免两端重复
    ids.extend(CELL_ID.findall(CELL_RANGE.sub(' ', cell)))
    return ids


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

    第 9 节的编号必须与前面各表定义的编号完全一致，否则抛出 InputError。
    这样表格写法变化造成的少取、错取都会报错，不需要逐种预料。
    """
    lines = text.splitlines()
    start = _find_section(lines)
    defined = _defined_ids(lines[:start])

    # 编号 → 出现的行号，报错时用
    first_stage = {}
    later = {}
    partial = set()
    for line_number, cells in _table_rows(lines, start):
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

    _check_no_overlap(first_stage, later)
    _check_same_as_defined(set(first_stage) | set(later), defined)
    return SpecIds(
        first_stage=[spec_id for spec_id in defined if spec_id in first_stage],
        later=[spec_id for spec_id in defined if spec_id in later],
        partial=[spec_id for spec_id in defined if spec_id in partial])


def _find_section(lines):
    """返回第 9 节标题的下标，必须恰好有一个."""
    found = [i for i, line in enumerate(lines) if line.rstrip() == SECTION_HEADING]
    if len(found) != 1:
        raise InputError(f'“{SECTION_HEADING}”应当恰好有一个，实际有 {len(found)} 个')
    return found[0]


def _defined_ids(lines):
    """
    返回各定义表中的编号，按出现顺序，重复定义时抛出 InputError.

    只能传入第 9 节之前的内容：第 9 节第 1 列如果只写一个编号，也会像定义行。
    """
    ids = []
    for line in lines:
        match = DEFINITION_ROW.match(line)
        if match is None:
            continue
        if match.group(1) in ids:
            raise InputError(f'{match.group(1)} 定义了不止一次')
        ids.append(match.group(1))
    return ids


def _table_rows(lines, start):
    """返回第 9 节表格的内容行，每项是（行号，三格文字），行号从 1 开始."""
    rows = []
    for i in range(start + 1, len(lines)):
        if lines[i].startswith('## '):
            break
        if lines[i].startswith('|'):
            rows.append((i + 1, lines[i].rstrip()))
    if [row for _, row in rows[:2]] != [TABLE_HEADER, TABLE_SEPARATOR]:
        raise InputError(f'第 9 节的表格开头变了，应当是“{TABLE_HEADER}”和“{TABLE_SEPARATOR}”')

    result = []
    for line_number, row in rows[2:]:
        cells = [cell.strip() for cell in row[1:-1].split('|')]
        if not row.endswith('|') or len(cells) != 3:
            raise InputError(f'第 {line_number} 行不是 3 列：{row}')
        result.append((line_number, cells))
    return result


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
    files = sorted(results_dir.glob('*.gtest.xml'))
    if not files:
        raise InputError(f'{results_dir} 中没有测试结果（*.gtest.xml），先构建并运行 colcon test')
    return files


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
    """返回一个结果文件中的测试，每项是（测试，是否通过）."""
    try:
        root = ElementTree.parse(path).getroot()
    except (ElementTree.ParseError, LookupError, ValueError) as error:
        # 后两种是 XML 声明了不认识或不支持的编码
        raise InputError(f'{path.name} 不是有效的 XML：{error}')

    cases = list(root.iter('testcase'))
    failures = _attribute(root, 'failures', path)
    errors = _attribute(root, 'errors', path)
    failed = [
        case.get('name', '没有名字') for case in cases
        if case.find('failure') is not None or case.find('error') is not None]
    # 测试程序崩溃或超时，colcon 会留下一份 errors 为 1 的结果，也在这里发现
    if failures != '0' or errors != '0' or failed:
        raise InputError(
            f'{path.name} 中有失败的测试（failures={failures}，errors={errors}），'
            f'失败的条目：{join_limited(failed)}')

    tests = _attribute(root, 'tests', path)
    if tests != str(len(cases)):
        raise InputError(f'{path.name} 记录有 {tests} 个测试，实际有 {len(cases)} 个条目')

    result = []
    for case in cases:
        # classname 是“包名.套件名”，包名由 colcon 加上
        suite = _attribute(case, 'classname', path).split('.')[-1]
        test = (suite, _attribute(case, 'name', path))
        status = _attribute(case, 'status', path)
        outcome = _attribute(case, 'result', path)
        # DISABLED_ 的测试是 notrun / suppressed，GTEST_SKIP 是 run / skipped
        result.append((test, status == 'run' and outcome == 'completed'))
    return result


def _attribute(element, name, path):
    """返回 XML 元素的属性，没有时抛出 InputError."""
    value = element.get(name)
    if value is None:
        raise InputError(f'{path.name} 的 <{element.tag}> 缺少属性 {name}')
    return value


def read_source_tests(tests_dir):
    """
    读取测试源码中的测试宏，返回（套件名，测试名）的集合.

    不处理预处理指令和块注释：#if 0 中的测试会被读到，但结果文件中没有它，
    由 check_same_tests 报告。
    """
    files = sorted(tests_dir.glob('*.cpp'))
    tests = set()
    for path in files:
        tests.update(TEST_MACRO.findall(read_text(path)))
    if not tests:
        raise InputError(f'{tests_dir} 中没有测试：读了 {len(files)} 个 .cpp 文件')
    return tests


def check_fresh(files, source_dirs):
    """
    结果文件不能比源码旧，否则抛出 InputError.

    只比较修改时间。改了代码、没有重新构建就运行测试时，结果文件比源码新，
    这里发现不了。
    """
    sources = []
    for source_dir in source_dirs:
        found = [path for path in source_dir.rglob('*') if path.is_file()]
        if not found:
            raise InputError(f'{source_dir} 中没有文件，无法判断测试结果是否过期')
        sources.extend(found)
    newest = max(sources, key=lambda path: path.stat().st_mtime)
    newest_time = newest.stat().st_mtime
    stale = [path.name for path in files if path.stat().st_mtime < newest_time]
    if stale:
        seconds = newest_time - min(path.stat().st_mtime for path in files)
        raise InputError(
            f'测试结果比源码旧，重新构建并运行 colcon test：{newest} 比最旧的结果新 '
            f'{seconds:.1f} 秒；过期的结果：{join_limited(stale)}')


def check_same_tests(results, source_tests):
    """结果中的测试必须与源码中的测试完全一致，否则抛出 InputError."""
    run_tests = {source_key(test) for test in results.passed + results.not_run}
    only_source = sorted(full_name(test) for test in source_tests - run_tests)
    only_results = sorted(full_name(test) for test in run_tests - source_tests)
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


def print_report(spec, results, source_tests, coverage):
    """打印核对结果，返回缺少测试的编号."""
    total = len(results.passed) + len(results.not_run)
    print(f'规格：04 第 9 节，M1 列 {len(spec.first_stage)} 个编号，后续阶段 {len(spec.later)} 个')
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
        '--results-dir', type=Path, default=ROOT / 'build/wcs_core/test_results/wcs_core',
        help='gtest 结果文件所在的目录')
    parser.add_argument(
        '--spec', type=Path, default=ROOT / 'docs/04_spec.md', help='04 规格')
    parser.add_argument(
        '--tests-dir', type=Path, default=ROOT / 'src/wcs_core/test', help='测试源码所在的目录')
    args = parser.parse_args(argv)

    try:
        spec = parse_spec(read_text(args.spec))
        results = read_results(args.results_dir)
        # 先查新旧：过期的结果往往也与源码不一致，“过期”说得更准
        check_fresh(result_files(args.results_dir), [ROOT / 'src/wcs_core', ROOT / 'scenarios'])
        source_tests = read_source_tests(args.tests_dir)
        check_same_tests(results, source_tests)
        coverage = count_tests(spec, results)
    except (InputError, OSError) as error:
        print(f'输入错误：{error}', file=sys.stderr)
        return EXIT_INPUT_ERROR

    missing = print_report(spec, results, source_tests, coverage)
    return EXIT_NOT_COVERED if missing else EXIT_PASSED


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
