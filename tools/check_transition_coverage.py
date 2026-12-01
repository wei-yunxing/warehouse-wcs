"""
核对 04 规格第 9 节 M1 列的编号与测试名（07 第 5 节 C1）.

编号只从 04 规格读取，不写死在这里，规格改动后脚本不会悄悄用旧的清单。
测试名怎样计入见 leading_ids。
"""

from dataclasses import dataclass
import re
import sys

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


if __name__ == '__main__':
    # 读取测试结果和给出结论的部分还没有实现。不能以 0 退出，否则会被当成核对通过。
    print('核对流程尚未实现，没有得出结论', file=sys.stderr)
    sys.exit(2)
