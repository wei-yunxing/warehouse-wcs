"""
检查一份核对日志是否完整（04 第 8 节“结束与完整”第 2–7 项）.

输入是进程名（06 第 7.1 节，如 station_sim.STATION_A）和主文件的字节内容，输出读出的记录和
全部不符之处。单条记录是否合法由 check_log_format.py 判断，这里只看记录之间的关系。

提交标记和错误文件不在这里检查。本模块不访问文件系统。
"""

from dataclasses import dataclass

from check_log_format import parse_record
from check_log_format import RecordError

# 第二条必须是这一种记录；station_sim 没有规定第二条
_SECOND_KINDS = {'wcs_server': 'DEVICES', 'sim_world': 'WORLD_INIT'}

# 设备绑定运行编号之前只能有这几种记录；TRANSFER_REJECT 另看结论
_KINDS_BEFORE_BIND = ('START', 'WORLD_INIT', 'GOAL_RECEIVED', 'REJECT_RUN_ID', 'END')

# 各种命令的 SEND_BEGIN 必须有值的目标字段（06 第 7.4 节 SEND_BEGIN 一行）
_TARGET_FIELDS = {
    'SEND_STATION_OP': (
        'order_id', 'amr_id', 'station_id', 'op_type', 'cargo_id', 'from_location',
        'to_location'),
    'SEND_NAV': ('order_id', 'amr_id', 'op_type', 'to_location'),
    'CANCEL_NAV': ('cancel_source', 'order_id', 'amr_id', 'op_type'),
}


@dataclass(frozen=True)
class Defect:
    """
    一处不符.

    line 为 None 表示只是缺少末尾的记录：进程中途退出就会这样，前面的记录仍然可信。
    """

    line: int | None
    reason: str


@dataclass(frozen=True)
class LogFile:
    """
    一份日志读出的内容.

    第 n 行的记录是 records[n - 1]，读不出的行为 None。
    defects 先是带行号的，按行号排列，再是不带行号的。
    """

    name: str
    records: tuple
    defects: tuple

    def select(self, *kinds):
        """读得出的 (行号, 记录)，按行的先后；给出种类时只要这几种."""
        return [
            (line, record) for line, record in _readable(self.records)
            if not kinds or record.kind in kinds]

    def first_defect_line(self):
        """
        第一处缺陷的行号，没有时为 None（04 第 8 节核实范围表“最后一次可信快照”）.

        只缺少末尾的记录时也是 None，所以不能用它判断日志是否完整。
        """
        return min(
            (defect.line for defect in self.defects if defect.line is not None), default=None)


def read_log(name, content):
    """读出一份日志并检查；name 是进程名，content 是主文件的全部字节."""
    process, _, station_id = name.partition('.')
    records, defects = _read_lines(content, process)
    defects += _check_sequence(records)
    defects += _check_time(records)
    defects += _check_opening(records, process, station_id)
    if process == 'wcs_server':
        defects += _check_server_run_id(records)
        defects += _check_send_pairs(records)
        defects += _check_send_targets(records)
        defects += _check_verify_list(records)
    else:
        defects += _check_device_run_id(records)
    defects += _check_end(records)
    defects.sort(key=lambda defect: (defect.line is None, defect.line or 0))
    return LogFile(name, tuple(records), tuple(defects))


def _readable(records):
    """逐条给出 (行号, 记录)，跳过读不出的行."""
    for line, record in enumerate(records, 1):
        if record is not None:
            yield line, record


def _read_lines(content, process):
    """切分成行并逐行解析，返回 (记录, 不符)."""
    # 只认 0x0A：splitlines 还会在 0x0D 等处断开，把坏行切成看似完整的几行
    segments = content.split(b'\n')
    # 最后一个换行之后的内容；正常时为空
    tail = segments.pop()
    records = []
    defects = []
    for line, segment in enumerate(segments, 1):
        try:
            records.append(parse_record(segment, process))
        except RecordError as error:
            records.append(None)
            defects.append(Defect(line, f'读不出：{error}'))
    if tail:
        # 碰巧能解析也不算：写入方可能只写出了这一行的一部分
        records.append(None)
        defects.append(Defect(len(records), '没有以换行结尾'))
    return records, defects


def _check_sequence(records):
    """第 3 项：序号从 1 起连续."""
    defects = []
    previous = None
    for line, record in _readable(records):
        # 与前面接得上的不再报，否则一处跳号会使后面每一行都报
        follows = previous is not None and (
            record.seq - previous[1].seq == line - previous[0])
        if record.seq != line and not follows:
            defects.append(Defect(line, f'序号是 {record.seq}，应是 {line}'))
        previous = (line, record)
    return defects


def _check_time(records):
    """第 3 项：时间不倒退，相同不算."""
    defects = []
    previous = None
    for line, record in _readable(records):
        if previous is not None and record.mono_ns < previous.mono_ns:
            defects.append(Defect(
                line, f'时间倒退：{record.mono_ns}，前一条是 {previous.mono_ns}'))
        previous = record
    return defects


def _check_opening(records, process, station_id):
    """第 4 项：开头的一条或两条记录，各自唯一."""
    if not records:
        return [Defect(None, '文件为空')]
    expected = ['START']
    if process in _SECOND_KINDS:
        expected.append(_SECOND_KINDS[process])

    defects = []
    for line, kind in enumerate(expected, 1):
        if line > len(records):
            defects.append(Defect(None, f'没有第 {line} 条 {kind}'))
        elif records[line - 1] is not None and records[line - 1].kind != kind:
            defects.append(Defect(
                line, f'第 {line} 条应是 {kind}，实际是 {records[line - 1].kind}'))

    seen = set()
    for line, record in _readable(records):
        if record.kind in expected and record.kind in seen:
            defects.append(Defect(line, f'{record.kind} 重复出现'))
        seen.add(record.kind)
        if (record.kind == 'START' and process == 'station_sim'
                and record.fields['station_id'] != station_id):
            defects.append(Defect(
                line, f'station_id 是 {record.fields["station_id"]!r}，与文件名不符'))
    return defects


def _check_server_run_id(records):
    """第 5 项：编排节点的每条记录都带同一个运行编号."""
    defects = []
    expected = None
    for line, record in _readable(records):
        if expected is None:
            expected = record.run_id
        elif record.run_id != expected:
            defects.append(Defect(
                line, f'运行编号是 {record.run_id}，第一条读得出的记录是 {expected}'))
    return defects


def _check_device_run_id(records):
    """第 5 项：设备至多绑定一次，绑定前后的运行编号和记录种类."""
    defects = []
    bound = None
    for line, record in _readable(records):
        if record.kind == 'BIND':
            if bound is None:
                bound = record.run_id
            else:
                defects.append(Defect(line, 'BIND 重复出现'))
        if record.run_id != bound:
            expected = 'null（前面没有读得出的 BIND）' if bound is None else bound
            defects.append(Defect(line, f'运行编号是 {record.run_id}，应是 {expected}'))
        if bound is None and not _may_precede_bind(record):
            defects.append(Defect(line, f'前面没有读得出的 BIND，不能有 {record.kind}'))
    return defects


def _may_precede_bind(record):
    if record.kind == 'TRANSFER_REJECT':
        return record.fields['result'] == 'REJECTED_RUN_ID'
    return record.kind in _KINDS_BEFORE_BIND


def _is_stage_of(record, begin):
    """判断 record 是不是 begin 这条 SEND_BEGIN 的阶段记录."""
    return (
        record.kind == 'SEND_STAGE'
        and record.fields['op_id'] == begin.fields['op_id']
        and record.fields['command'] == begin.fields['command'])


def _check_send_pairs(records):
    """第 2 项：SEND_BEGIN 和它的 SEND_STAGE 相邻；相邻的行读不出时不判."""
    defects = []
    for line, record in _readable(records):
        if record.kind == 'SEND_BEGIN':
            if line == len(records):
                # 进程在调用中退出就会这样（06 第 7.4 节）
                defects.append(Defect(None, '最后一条 SEND_BEGIN 之后没有内容'))
                continue
            following = records[line]
            if following is not None and not _is_stage_of(following, record):
                defects.append(Defect(
                    line, f'SEND_BEGIN 的下一条不是它的 SEND_STAGE，是 {following.kind}'))
        elif record.kind == 'SEND_STAGE':
            previous = records[line - 2] if line > 1 else None
            # 前一条是 SEND_BEGIN 而不相配时，已经在那一条报过
            if line == 1 or (previous is not None and previous.kind != 'SEND_BEGIN'):
                defects.append(Defect(line, 'SEND_STAGE 的上一条不是 SEND_BEGIN'))
    return defects


def _check_send_targets(records):
    """第 2 项：只有被停止受理拦截的命令可以缺目标字段（06 第 7.4 节）."""
    defects = []
    for line, record in _readable(records):
        if record.kind != 'SEND_BEGIN' or line == len(records):
            continue
        stage = records[line]
        # 没有它的阶段记录时不知道是否被拦截；这一处已经由相邻关系或读不出的行报过
        if stage is None or not _is_stage_of(stage, record):
            continue
        if stage.fields['stage'] == 'NOT_SENT_STOPPED':
            continue
        # 取到空串也算取不到（06 第 7.4 节）
        missing = [
            name for name in _TARGET_FIELDS[record.fields['command']]
            if not record.fields[name]]
        if missing:
            defects.append(Defect(
                line, f'SEND_BEGIN 缺目标字段 {"、".join(missing)}，'
                f'阶段却是 {stage.fields["stage"]}'))
    return defects


def _check_verify_list(records):
    """第 6 项：有且只有一组核实清单，中间不插别的记录，之后紧接 END."""
    defects = []
    has_begun = False
    is_open = False
    items = 0
    has_unreadable = False
    for line, record in enumerate(records, 1):
        if record is None:
            has_unreadable = True
        elif record.kind == 'VERIFY_BEGIN':
            if has_begun:
                defects.append(Defect(line, 'VERIFY_BEGIN 重复出现'))
            has_begun = is_open = True
            items = 0
            has_unreadable = False
        elif record.kind == 'VERIFY_ITEM' and is_open:
            items += 1
        elif record.kind == 'VERIFY_END' and is_open:
            is_open = False
            # 中间有读不出的行时，不知道它是不是条目
            if record.fields['items'] != items and not has_unreadable:
                defects.append(Defect(
                    line, f'items 是 {record.fields["items"]}，实际有 {items} 条'))
            following = records[line] if line < len(records) else None
            if following is not None and following.kind != 'END':
                defects.append(Defect(
                    line + 1, f'核实清单之后应紧接 END，实际是 {following.kind}'))
        elif record.kind in ('VERIFY_ITEM', 'VERIFY_END'):
            defects.append(Defect(line, f'核实清单之外出现 {record.kind}'))
        elif is_open:
            defects.append(Defect(line, f'核实清单中间出现 {record.kind}'))

    if not has_begun:
        defects.append(Defect(None, '没有核实清单'))
    elif is_open:
        defects.append(Defect(None, '核实清单没有写完'))
    return defects


def _check_end(records):
    """第 7 项：最后一条是唯一的 END，总数等于行数."""
    ends = [(line, record) for line, record in _readable(records) if record.kind == 'END']
    if not ends:
        return [Defect(None, '没有 END')]
    defects = []
    first_line = ends[0][0]
    if first_line != len(records):
        defects.append(Defect(first_line, 'END 之后还有内容'))
    for line, record in ends:
        if record.fields['total'] != len(records):
            defects.append(Defect(
                line, f'total 是 {record.fields["total"]}，实际有 {len(records)} 行'))
    return defects
