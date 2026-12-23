"""sim_world 的进程入口：接管退出信号，按规定的次序启动和结束，决定退出码（03 第 5 节）."""

import signal
import sys

import rclpy
from rclpy.executors import SingleThreadedExecutor
import rclpy.logging
from rclpy.signals import SignalHandlerOptions
from rclpy.utilities import remove_ros_args

from wcs_sim_py.sim_world_node import NoReply, SimWorldNode
from wcs_sim_py.sim_world_startup import create_sim_world

EXIT_OK = 0
EXIT_ERROR = 1

# 退出标志只在两次等待之间检查，所以它也是空闲时收到信号后最多多等的时间。
_SPIN_TIMEOUT_SEC = 0.1


def run_sim_world(executor, sim_world, is_stop_requested, logger):
    """
    处理回调直到要求退出，然后提交核对日志；正在执行的回调总是做完.

    is_stop_requested 是没有参数的函数，返回是否要求退出；一开始就为真时不处理任何回调。
    正常结束并且核对日志已提交时返回 True；回调抛出异常，或日志没有提交时返回 False。
    """
    while not is_stop_requested():
        try:
            executor.spin_once(timeout_sec=_SPIN_TIMEOUT_SEC)
        except NoReply:
            # 不是故障，只是这次不应答；原因 SimWorld 已经写进运行日志。
            continue
        except Exception as error:
            # 不调用 finish()：回调中途抛出异常，状态已经不可信，
            # 提交了标记，离线核对就会把这份日志当成完整的证据。
            logger.error(
                f'运行中出错，不提交核对日志，进程退出：{type(error).__name__}: {error}')
            return False

    if not sim_world.finish():
        logger.error('核对日志没有提交，本次运行的日志按不完整处理')
        return False
    return True


def main():
    """
    运行到收到退出信号或出错为止，返回退出码.

    各步的次序不能调换，原因见每一步的注释。
    """
    # 最先安装：之后任何时刻收到信号，都会走完正常结束的步骤。
    is_stop_requested = _install_stop_handlers()
    logger = rclpy.logging.get_logger('sim_world')
    node = None
    executor = None
    try:
        # 不用 rclpy 默认的信号处理：它收到信号就关闭通信上下文，正在处理的请求无法应答。
        # 放在建立核对日志之前：ROS 参数写错时这里就会报错，不会留下这个进程的主文件。
        rclpy.init(args=sys.argv, signal_handler_options=SignalHandlerOptions.NO)
        arguments = remove_ros_args(args=sys.argv)[1:]  # 第一项是程序名
        sim_world = create_sim_world(arguments, logger.error, logger.info)
        node = SimWorldNode(sim_world)
        executor = SingleThreadedExecutor()
        executor.add_node(node)
    except Exception as error:
        # 要同时报到标准错误和运行日志（04 第 8 节“运行目录”），日志器默认两处都写。
        # 这时核对日志可能只有开头的记录；没有提交标记，按不完整处理。
        logger.error(f'sim_world 启动失败：{error}')
        return EXIT_ERROR
    else:
        is_committed = run_sim_world(executor, sim_world, is_stop_requested, logger)
        return EXIT_OK if is_committed else EXIT_ERROR
    finally:
        # 先停执行器再销毁节点，最后关闭通信上下文（09 第 2.6 节）。
        if executor is not None:
            executor.shutdown()
        if node is not None:
            node.destroy_node()
        rclpy.try_shutdown()


def _install_stop_handlers():
    """
    接管中断信号和终止信号，返回查询“是否已要求退出”的函数.

    Python 默认的处理会在任意一行抛出 KeyboardInterrupt，可能正好打断写核对日志，
    所以换成只置标志的处理函数。
    """
    is_requested = False

    def handle_stop_signal(_signal_number, _frame):
        nonlocal is_requested
        is_requested = True

    for signal_number in (signal.SIGINT, signal.SIGTERM):
        signal.signal(signal_number, handle_stop_signal)
    return lambda: is_requested
