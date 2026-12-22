"""sim_world 从命令行参数到可以接受请求的启动顺序（04 第 8 节，06 第 8.2 节）."""

from wcs_sim_py.check_log import CheckLog, CheckLogError
from wcs_sim_py.device_config import load_cargo, load_devices
from wcs_sim_py.sim_world_args import parse_arguments
from wcs_sim_py.sim_world_core import SimWorld


def create_sim_world(arguments, log_error, log_info, create_log=CheckLog):
    """
    按规定的顺序启动，返回开头的记录已经刷新到磁盘的 SimWorld.

    arguments 已去掉程序名和 ROS 参数；create_log 用于在测试中注入失败。
    失败时抛 ArgumentError、ConfigError 或 CheckLogError，这里不输出，由调用方报告。
    """
    parsed = parse_arguments(arguments)
    device_config = load_devices(parsed.devices_path)
    cargo = load_cargo(parsed.sim_world_path, device_config)
    # 配置全部通过之后才建立日志：校验失败的进程不能留下自己的主文件（06 第 8.2 节第 8 条）。
    check_log = create_log(parsed.log_dir, 'sim_world', log_error)
    sim_world = SimWorld(check_log, device_config, cargo, log_error, log_info)
    if not sim_world.start():
        raise CheckLogError(f'核对日志开头的记录写出或刷新失败，日志目录: {parsed.log_dir}')
    return sim_world
