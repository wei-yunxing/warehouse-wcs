"""
sim_world 的 ROS 节点：TransferCargo 和 GetCargo 两个服务（05 第 1.1、1.3 节）.

只在 ROS 消息和 SimWorld 的类型之间转换，不做业务判断。
"""

from rclpy.node import Node
from wcs_interfaces.srv import GetCargo, TransferCargo

from wcs_sim_py.transfer_judge import (
    MOVED, NOT_MOVED, REJECTED_CONFLICT, REJECTED_RUN_ID, TransferRequest)

# 逐项写明，不用名字动态查找：表中没有的结论属于程序错误，要当场抛 KeyError。
_RESULT_VALUES = {
    MOVED: TransferCargo.Response.MOVED,
    NOT_MOVED: TransferCargo.Response.NOT_MOVED,
    REJECTED_RUN_ID: TransferCargo.Response.REJECTED_RUN_ID,
    REJECTED_CONFLICT: TransferCargo.Response.REJECTED_CONFLICT,
}


class NoReply(Exception):
    """
    这次请求不应答.

    rclpy 在服务回调返回后一定会尝试发出应答，所以用抛异常表示不应答（已实测可行）。
    异常会从执行器的 spin_once 中抛出，由执行循环接住，服务之后仍可用。
    """


class SimWorldNode(Node):
    """
    把两个服务接到已经启动的 SimWorld 上.

    回调不捕获未预期的异常：那时货物状态已经不可信，要让异常传到执行循环，
    由它结束进程并且不提交核对日志（03 第 5 节，09 第 2.3 节的例外）。
    """

    def __init__(self, sim_world):
        """sim_world 的开头记录必须已经刷新到磁盘，服务一建立就可能收到请求."""
        super().__init__('sim_world')
        self._sim_world = sim_world
        # 用绝对名：节点被放进其他命名空间时，工作站仍按 05 第 1.1 节的名称找到服务。
        self.create_service(
            TransferCargo, '/sim_world/transfer_cargo', self._handle_transfer_cargo)
        self.create_service(GetCargo, '/sim_world/get_cargo', self._handle_get_cargo)

    def _handle_transfer_cargo(self, request, response):
        """处理一次移货请求；SimWorld 决定不应答时抛 NoReply."""
        reply = self._sim_world.handle_transfer(TransferRequest(
            op_id=request.op_id,
            run_id=request.run_id,
            cargo_id=request.cargo_id,
            from_location=request.from_location,
            to_location=request.to_location))
        # 没有写进日志的结论不能发出去，也不能用默认值代替（04 第 4.7 节）。
        if reply is None:
            raise NoReply()
        response.result = _RESULT_VALUES[reply.result]
        response.detail = reply.detail
        return response

    def _handle_get_cargo(self, request, response):
        """查询货物位置；只读取，不需要写日志，所以日志停写之后照常回答."""
        location = self._sim_world.find_cargo(request.cargo_id)
        response.found = location is not None
        response.location = '' if location is None else location
        return response
