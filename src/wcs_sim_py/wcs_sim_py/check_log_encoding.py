"""
把核对日志的一条记录编码成一行字节（06 第 7.2、7.3 节）.

只有纯函数，不读时钟、不碰文件。C++ 一侧另有实现，两边以 06 为准逐字节一致。
"""

import json
import re

# 单独的代理码位不能编码成 UTF-8，按 06 第 7.2 节换成 U+FFFD。
_SURROGATE_PATTERN = re.compile(r'[\ud800-\udfff]')


def replace_surrogates(text):
    """
    把字符串中的每个代理码位换成 U+FFFD.

    返回换好的字符串，以及是否发生过替换。原文中本来就有的 U+FFFD 不算替换。
    """
    cleaned = _SURROGATE_PATTERN.sub('\ufffd', text)
    return cleaned, cleaned != text


def encode_record(seq, mono_ns, run_id, kind, fields):
    """
    编码一条核对日志记录，返回以换行结尾的一行字节.

    fields 是这种记录自己的字段，按写出的顺序排列；不修改传入的内容。
    取值类型不在 06 第 7.2 节允许的范围内时抛 TypeError。
    """
    cleaned, replaced = _clean_fields(fields)
    record = {
        'seq': seq,
        'mono_ns': mono_ns,
        'run_id': run_id,
        'kind': kind,
        'replaced': replaced,
    }
    record.update(cleaned)
    return _encode_line(record)


def encode_failure(mono_ns, run_id, call, errno, error, failed_seq):
    """
    编码错误文件中的 LOG_FAILURE 记录，返回以换行结尾的一行字节.

    它不属于核对日志，不带 seq 和 replaced（06 第 7.4 节）。
    """
    fields = {
        'mono_ns': mono_ns,
        'run_id': run_id,
        'kind': 'LOG_FAILURE',
        'call': call,
        'errno': errno,
        'error': error,
        'failed_seq': failed_seq,
        # 只有编排节点有核实清单，仿真设备写 null。
        'verify_list': None,
    }
    # 系统说明里也可能有不能编码的字符，照样替换；这种记录没有地方记下替换过。
    cleaned, _ = _clean_fields(fields)
    return _encode_line(cleaned)


def _clean_fields(fields):
    """返回替换过代理码位的新字典，以及发生过替换的字段名."""
    cleaned = {}
    replaced = []
    for name, value in fields.items():
        cleaned[name], was_replaced = _clean_value(name, value)
        if was_replaced:
            replaced.append(name)
    return cleaned, replaced


def _clean_value(name, value):
    """处理一个字段的值，返回新值和是否发生过替换."""
    if isinstance(value, str):
        return replace_surrogates(value)
    # Python 的布尔值也是整数，json.dumps 会把它写成 true、false。
    if value is None or isinstance(value, int):
        return value, False
    if isinstance(value, list):
        return _clean_list(name, value)
    # json.dumps 会不报错地写出小数和 NaN，核对时才发现日志不合规，所以在这里拦住。
    raise TypeError(f'字段 {name} 的类型不能写进核对日志: {type(value).__name__}')


def _clean_list(name, items):
    """处理字符串数组或对象数组，返回新列表和字符串是否发生过替换."""
    cleaned_items = []
    if all(isinstance(item, str) for item in items):
        any_replaced = False
        for item in items:
            cleaned, was_replaced = replace_surrogates(item)
            cleaned_items.append(cleaned)
            any_replaced = any_replaced or was_replaced
        return cleaned_items, any_replaced
    if all(isinstance(item, dict) for item in items):
        for item in items:
            cleaned, replaced = _clean_fields(item)
            nested = {'replaced': replaced}
            nested.update(cleaned)
            cleaned_items.append(nested)
        # 对象里的替换只记在该对象自己的 replaced 中，不记到外层。
        return cleaned_items, False
    raise TypeError(f'字段 {name} 只能是字符串数组或对象数组')


def _encode_line(record):
    """写成不带空格的 JSON，加换行，编码成 UTF-8."""
    text = json.dumps(record, ensure_ascii=False, separators=(',', ':'))
    return (text + '\n').encode('utf-8')
