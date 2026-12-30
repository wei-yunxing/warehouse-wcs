"""
离线核对一次运行的核对日志（04 第 8 节“离线核对”，用法见 08 第 7.4 节）.

现在核对每份日志是否完整，以及运行归属：缺了谁的日志，谁不在设备名单上，整次运行是否作废。
还没有核对 I6、I7，所以结论不会是“通过”。

单条记录是否合法由 check_log_format.py 判断，一份日志的完整性由 check_log_file.py 判断。
本脚本只读，不在运行目录中建立或修改任何文件。

退出码：3 不通过或未知；2 参数有误，或运行目录列不出，没有得出结论。
不用 1：它是 Python 未捕获异常的退出码，留给脚本自身出错。
"""

import argparse
from dataclasses import dataclass
import os
import re
import stat
import sys

from check_log_file import LogFile
from check_log_file import read_log
from check_log_format import is_run_id

EXIT_INPUT_ERROR = 2
EXIT_NOT_PASSED = 3

SERVER = 'wcs_server'
SIM_WORLD = 'sim_world'
STATION_PREFIX = 'station_sim.'

# 进程名和三个文件的后缀（06 第 7.1 节）。工作站编号中没有点，所以只有一种切法。
# 用 [0-9] 而不用 \d：\d 还会匹配全角数字
FILE_NAME = re.compile(
    r'(wcs_server|sim_world|station_sim\.[A-Za-z_][A-Za-z0-9_]{0,63})'
    r'(?:\.jsonl|\.committed|\.errors\.jsonl)')

# 整次结论（08 第 7.4 节）
VOID = '结论：未知（整次运行作废）'
RANGE_LOST = '结论：未知（核实范围还原不了）'
NOT_PASSED = '结论：不通过'


@dataclass(frozen=True)
class ProcessLog:
    """
    一个进程的日志.

    problems 是三个文件本身的问题，content.defects 是主文件内容的不符。
    主文件没有读到时 content 中没有记录，原因在 problems 中。
    """

    problems: tuple
    content: LogFile

    def is_complete(self):
        return not self.problems and not self.content.defects


@dataclass(frozen=True)
class RunCheck:
    """
    对运行目录的核对结果.

    logs 是 {进程名: ProcessLog}，只含至少有一个文件的进程。
    devices_problem 是设备名单不可用的原因，可用时为 None；不可用时 missing 只含固定要有的
    两个进程，outsiders 为空。
    void_reasons 不为空表示整次运行作废；server_run_id 为 None 时没有判断。
    """

    logs: dict
    unknown_names: tuple
    devices_problem: str | None
    missing: tuple
    outsiders: tuple
    server_run_id: str | None
    void_reasons: tuple
    is_range_lost: bool


# ---------- 读一个进程的三个文件（04 第 8 节“结束与完整”第 1 项） ----------

def read_process_log(run_dir, name):
    """读一个进程的三个文件；某个文件出错只影响这一份日志."""
    base = os.path.join(run_dir, name)
    content, problems = _read_main(f'{base}.jsonl')
    problems += _check_marker(f'{base}.committed')
    problems += _check_error_file(f'{base}.errors.jsonl')
    log = LogFile(name, (), ()) if content is None else read_log(name, content)
    return ProcessLog(tuple(problems), log)


def _read_main(path):
    """返回 (内容, 问题列表)，没有读到时内容为 None."""
    try:
        # 先判断再打开：管道没有写入方时，打开它会一直等待
        if not stat.S_ISREG(os.lstat(path).st_mode):
            return None, ['主文件不是普通文件']
        with open(path, 'rb') as file:
            return file.read(), []
    except FileNotFoundError:
        return None, ['没有主文件']
    except OSError as error:
        return None, [f'主文件读不出：{error}']


def _check_marker(path):
    try:
        status = os.lstat(path)
    except FileNotFoundError:
        return ['没有提交标记']
    except OSError as error:
        return [f'不能确认提交标记：{error}']
    if not stat.S_ISREG(status.st_mode) or status.st_size != 0:
        return ['提交标记不是空的普通文件']
    return []


def _check_error_file(path):
    try:
        os.lstat(path)
    except FileNotFoundError:
        return []
    except OSError as error:
        return [f'不能确认错误文件不存在：{error}']
    # 内容不影响判断：空文件也说明写入失败过
    return ['有错误文件']


# ---------- 运行归属（04 第 8 节“运行归属”） ----------

def check_run(run_dir, file_names):
    """核对运行目录；file_names 是目录中直接列出的全部名字."""
    names = set()
    unknown_names = []
    for file_name in sorted(file_names):
        match = FILE_NAME.fullmatch(file_name)
        if match:
            names.add(match.group(1))
        else:
            unknown_names.append(file_name)
    logs = {name: read_process_log(run_dir, name) for name in sorted(names)}

    server = logs.get(SERVER)
    stations, devices_problem = _find_stations(server)
    listed = [STATION_PREFIX + station for station in stations or ()]
    missing = [name for name in (SERVER, SIM_WORLD, *listed) if name not in logs]
    # 名单不可用时，不知道谁在名单以外
    outsiders = [] if stations is None else [
        name for name in logs if name.startswith(STATION_PREFIX) and name not in listed]

    server_records = [] if server is None else server.content.select()
    server_run_id = server_records[0][1].run_id if server_records else None
    void_reasons = [] if server_run_id is None else [
        f'{name} {reason}' for name, log in logs.items() if name != SERVER
        for reason in _find_other_run_ids(log.content, server_run_id)]

    return RunCheck(
        logs=logs, unknown_names=tuple(unknown_names), devices_problem=devices_problem,
        missing=tuple(missing), outsiders=tuple(outsiders), server_run_id=server_run_id,
        void_reasons=tuple(void_reasons),
        is_range_lost=_is_range_lost(logs, stations, missing))


def _find_stations(server):
    """从设备名单取出工作站，返回 (工作站, 不可用的原因)，有一项为 None."""
    if server is None:
        return None, '没有 wcs_server 的日志'
    devices = server.content.select('DEVICES')
    if not devices:
        return None, '没有读得出的 DEVICES'
    if len(devices) > 1:
        return None, f'有 {len(devices)} 条 DEVICES'
    line, record = devices[0]
    if line != 2:
        return None, f'DEVICES 在第 {line} 行，应在第 2 行'
    return tuple(record.fields['stations']), None


def _find_other_run_ids(log, server_run_id):
    """
    列出设备日志中与 wcs_server 不同的运行编号.

    记录自己带的编号，同一个只列第一次；因编号被拒的请求逐条列出。
    """
    reasons = []
    seen = set()
    for line, record in log.select():
        if record.run_id not in (None, server_run_id) and record.run_id not in seen:
            seen.add(record.run_id)
            reasons.append(f'第 {line} 行：记录的运行编号是 {record.run_id}')
        if _is_run_id_reject(record):
            requested = record.fields['request_run_id']
            # 空串或格式不对的编号不触发作废
            if is_run_id(requested) and requested != server_run_id:
                reasons.append(f'第 {line} 行：拒绝了带运行编号 {requested} 的请求')
    return reasons


def _is_run_id_reject(record):
    return record.kind == 'REJECT_RUN_ID' or (
        record.kind == 'TRANSFER_REJECT' and record.fields['result'] == 'REJECTED_RUN_ID')


def _is_range_lost(logs, stations, missing):
    """核实范围是否还原不了（04 第 8 节“范围还原不了时”）."""
    # 没有 wcs_server 主文件时读不到设备名单，也属于这一种
    if stations is None:
        return True
    if logs[SERVER].is_complete():
        return False
    return any(name.startswith(STATION_PREFIX) for name in missing) or any(
        name.startswith(STATION_PREFIX) and not log.is_complete() for name, log in logs.items())


# ---------- 报告 ----------

def make_report(run_dir, confirmation, check):
    """按 08 第 7.4 节写报告，返回各行；最后一行是结论."""
    lines = [f'运行目录：{_escape(run_dir)}']
    # 确认的原文照写，不转义（08 第 7.4 节）
    lines.append('操作员的确认：' + ('没有给出' if confirmation is None else confirmation))
    lines += _describe_logs(check)
    lines += _describe_names('缺少的日志', check.missing)
    if check.devices_problem is not None:
        lines.append(
            f'设备名单不可用（{check.devices_problem}），'
            '没有判断哪些工作站缺日志、哪些在名单以外')
    else:
        lines += _describe_names('名单以外的日志', [
            f'{name}（{len(check.logs[name].content.select("EXEC_START"))} 条 EXEC_START）'
            for name in check.outsiders])
    lines += _describe_names('不认识的文件', check.unknown_names)
    lines += _describe_void(check)
    lines.append('I6、I7 还没有核对，实际比对数为 0')
    lines.append(conclude(check))
    return lines


def conclude(check):
    """整次结论，从上到下取第一条符合的（04 第 8 节“核对结论”）."""
    if check.void_reasons:
        return VOID
    if check.is_range_lost:
        return RANGE_LOST
    # 日志全部完整时也是：实际比对数为 0 判为失败
    return NOT_PASSED


def _describe_logs(check):
    lines = ['日志：' if check.logs else '日志：无']
    for name, log in check.logs.items():
        lines.append(f'  {name}：{"完整" if log.is_complete() else "不完整"}')
        lines += [f'    {_escape(problem)}' for problem in log.problems]
        for defect in log.content.defects:
            place = '缺少末尾的记录' if defect.line is None else f'第 {defect.line} 行'
            lines.append(f'    {place}：{_escape(defect.reason)}')
    return lines


def _describe_names(title, names):
    if not names:
        return [f'{title}：无']
    # 名字来自文件名或日志中的设备名单，可能含换行；只在这里转义，调用处不另转义
    return [f'{title}：'] + [f'  {_escape(name)}' for name in names]


def _describe_void(check):
    if check.server_run_id is None:
        return ['整次作废：没有判断，wcs_server 没有读得出的记录']
    if not check.void_reasons:
        return ['整次作废：否']
    return [f'整次作废：是，以下编号与 wcs_server 的 {check.server_run_id} 不同'] + [
        f'  {reason}' for reason in check.void_reasons]


def _escape(text):
    """写成一行看得见的文字：控制字符、换行和不能编码的字符都转义."""
    return ''.join(
        char if char.isprintable() and char != '\\'
        else char.encode('unicode_escape').decode('ascii') for char in text)


def _write(stream, text):
    """输出文字；输出的编码写不了的字符转义，不报错."""
    encoding = stream.encoding or 'utf-8'
    stream.write(text.encode(encoding, 'backslashreplace').decode(encoding))


# ---------- 命令行 ----------

def _parse_args(argv):
    # 没有 -h：它的退出码是 0，而 0 在这里只表示核对通过
    parser = argparse.ArgumentParser(
        prog='check_invariants.py', add_help=False, allow_abbrev=False)
    parser.add_argument('run_dir', metavar='<运行目录>')
    parser.add_argument('--processes-exited', action='append', metavar='<谁、何时、怎样确认的>')
    args = parser.parse_args(argv)

    confirmations = args.processes_exited or []
    if len(confirmations) > 1:
        parser.error('--processes-exited 至多给出一次')
    if confirmations and not confirmations[0].strip():
        parser.error('--processes-exited 的内容不能为空或只有空白')
    return args.run_dir, confirmations[0] if confirmations else None


def main(argv):
    """运行核对，返回退出码；参数有误时由 argparse 以退出码 2 退出."""
    run_dir, confirmation = _parse_args(argv)
    try:
        file_names = os.listdir(run_dir)
    except OSError as error:
        _write(sys.stderr, f'输入错误：列不出运行目录中的文件：{error}\n')
        return EXIT_INPUT_ERROR
    check = check_run(run_dir, file_names)
    _write(sys.stdout, '\n'.join(make_report(run_dir, confirmation, check)) + '\n')
    return EXIT_NOT_PASSED


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
