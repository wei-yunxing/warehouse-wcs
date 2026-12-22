"""
核对日志相关测试共用的替身：可以注入失败的系统调用，和固定的时钟.

文件名不以 test 开头，unittest 不会把它当成测试文件收集。
"""

import os


class FaultySystem:
    """把系统调用转给 os，记下每次调用，并按计划让其中某一次失败."""

    def __init__(self):
        self.calls = []
        # 键是 (调用名, 文件名, 对这个文件的第几次)。值是要抛出的异常；
        # 对 write 也可以是整数，表示这一次只写出这么多字节。
        self.plan = {}
        self.write_limit = None
        self._names = {}
        self._counts = {}

    def _next_action(self, call, name):
        """取出这一次调用的计划，没有计划时返回 None."""
        key = (call, name)
        self._counts[key] = self._counts.get(key, 0) + 1
        return self.plan.get((call, name, self._counts[key]))

    def open(self, path, flags, mode):
        name = os.path.basename(path)
        self.calls.append(('open', name, flags, mode))
        action = self._next_action('open', name)
        if action is not None:
            raise action
        fd = os.open(path, flags, mode)
        self._names[fd] = name
        return fd

    def lstat(self, path):
        name = os.path.basename(path)
        self.calls.append(('lstat', name))
        action = self._next_action('lstat', name)
        if action is not None:
            raise action
        return os.lstat(path)

    def write(self, fd, data):
        name = self._names[fd]
        self.calls.append(('write', name))
        action = self._next_action('write', name)
        if isinstance(action, OSError):
            raise action
        if action is None:
            action = self.write_limit
        if action is None:
            return os.write(fd, data)
        if action == 0:
            return 0
        return os.write(fd, data[:action])

    def fsync(self, fd):
        name = self._names[fd]
        self.calls.append(('fsync', name))
        action = self._next_action('fsync', name)
        if action is not None:
            raise action
        os.fsync(fd)

    def close(self, fd):
        name = self._names.pop(fd)
        self.calls.append(('close', name))
        action = self._next_action('close', name)
        # 真的关掉再报错，避免测试进程泄漏描述符。
        os.close(fd)
        if action is not None:
            raise action


class FakeClock:
    """从 1000 起，每读一次加 1."""

    def __init__(self):
        self.now = 999

    def read(self):
        self.now += 1
        return self.now
