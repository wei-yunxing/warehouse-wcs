"""
读取并校验 sim_world 的命令行参数（06 第 8.2 节）.

传进来的列表应当已经去掉程序名和 ROS 参数。
"""

from dataclasses import dataclass
import os

# 06 第 8.2 节参数表中 sim_world 的三个选项，都必须给出。
_OPTIONS = ('--wcs-devices', '--wcs-sim-world', '--wcs-log-dir')


class ArgumentError(Exception):
    """命令行参数不合规."""


@dataclass(frozen=True)
class SimWorldArgs:
    """sim_world 的启动参数."""

    devices_path: str
    sim_world_path: str
    log_dir: str


def parse_arguments(arguments):
    """
    解析参数列表，返回 SimWorldArgs；不合规时抛 ArgumentError.

    不用 argparse：它默认接受选项名的缩写，重复的选项静默取最后一个，这两点都不符合要求。
    """
    values = {}
    index = 0
    while index < len(arguments):
        option = arguments[index]
        # "--选项=值" 的写法整个匹配不上选项名，也在这里拒绝。
        if option not in _OPTIONS:
            raise ArgumentError(f'不认识的参数: {option!r}')
        if option in values:
            raise ArgumentError(f'重复的选项: {option}')
        # 下一个参数以 "--" 开头时是另一个选项，不能当成这个选项的值吞掉。
        if index + 1 >= len(arguments) or arguments[index + 1].startswith('--'):
            raise ArgumentError(f'缺少值: {option}')
        value = arguments[index + 1]
        if value == '':
            raise ArgumentError(f'值为空字符串: {option}')
        values[option] = value
        index += 2

    for option in _OPTIONS:
        if option not in values:
            raise ArgumentError(f'缺少选项: {option}')

    # 运行目录由启动文件建立，进程不自己创建（04 第 8 节）。
    log_dir = values['--wcs-log-dir']
    if not os.path.isabs(log_dir):
        raise ArgumentError(f'--wcs-log-dir 不是绝对路径: {log_dir!r}')
    if not os.path.isdir(log_dir):
        raise ArgumentError(f'--wcs-log-dir 不是已有的目录: {log_dir!r}')

    # 配置文件是否存在留给读取它的代码判断，那里能报告具体原因。
    return SimWorldArgs(values['--wcs-devices'], values['--wcs-sim-world'], log_dir)
