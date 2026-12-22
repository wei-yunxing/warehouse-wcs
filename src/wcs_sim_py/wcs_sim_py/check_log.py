"""
核对日志的写入器：建立、写出、刷新、停写、结束（04 第 8 节，06 第 7 节）.

第一次写入或刷新失败后进入停写：只留下一条错误记录，不再碰主文件，也不建立提交标记。
各方法须在同一个线程中调用，内部不加锁。
"""

import os
import sys
import time

from wcs_sim_py.check_log_encoding import encode_failure, encode_record

# 三个状态互斥，所以用一个变量表示，不用几个布尔值拼。
_OPEN = 'OPEN'
_STOPPED = 'STOPPED'
_COMMITTED = 'COMMITTED'

# 打开方式和权限由 06 第 7.1 节规定。
_MAIN_FLAGS = os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_EXCL | os.O_CLOEXEC
_COMMIT_FLAGS = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_CLOEXEC
_ERRORS_FLAGS = os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_CLOEXEC
_FILE_MODE = 0o600


def _read_monotonic_ns():
    """本机单调时钟的纳秒数，各进程的时间可以互相比较先后."""
    return time.clock_gettime_ns(time.CLOCK_MONOTONIC)


class CheckLogError(Exception):
    """核对日志建立失败，进程不能启动."""


class CheckLog:
    """
    一个进程的核对日志.

    write、bind、flush、finish 返回是否成功，写入或刷新出错时不抛异常。
    提交之后再调用这四个方法是程序错误，抛 RuntimeError。
    """

    def __init__(self, directory, name, log_error, system=os, clock=_read_monotonic_ns):
        """
        在 directory 中新建主文件 <name>.jsonl；不成功时抛 CheckLogError.

        log_error 接收一个字符串，写进错误级日志。system 提供 open、lstat、write、
        fsync、close，clock 返回纳秒数；这两个参数用于在测试中注入失败和固定时间。
        """
        self._name = name
        self._log_error = log_error
        self._system = system
        self._clock = clock
        self._run_id = None
        self._last_seq = 0
        self._state = _OPEN
        self._committed_path = os.path.join(directory, name + '.committed')
        self._errors_path = os.path.join(directory, name + '.errors.jsonl')

        main_path = os.path.join(directory, name + '.jsonl')
        try:
            self._fd = system.open(main_path, _MAIN_FLAGS, _FILE_MODE)
        except OSError as error:
            raise CheckLogError(f'不能新建 {main_path}: {error.strerror}') from error
        # 先建主文件再检查：占住名字之后，同名的另一个进程就不会再建立这两个文件。
        for path in (self._committed_path, self._errors_path):
            if not self._is_absent(path):
                self._close_main_quietly()
                raise CheckLogError(f'同名文件已存在，或不能确认它不存在: {path}')

    def last_seq(self):
        """最近一条成功写出的记录的序号，还没有时为 0."""
        return self._last_seq

    def write(self, kind, fields):
        """写出一条记录；返回时整行已经交给操作系统，但还没有刷新到磁盘."""
        self._check_not_committed()
        if self._state == _STOPPED:
            return False
        seq = self._last_seq + 1
        # 编码放在 try 外面：内容不合规是程序错误，不能当成写入失败。
        line = encode_record(seq, self._clock(), self._run_id, kind, fields)
        try:
            self._write_all(self._fd, line)
        except OSError as error:
            self._stop('write', error, seq)
            return False
        self._last_seq = seq
        return True

    def bind(self, run_id):
        """绑定运行编号并写 BIND；重复绑定抛 RuntimeError."""
        self._check_not_committed()
        if self._run_id is not None:
            raise RuntimeError('运行编号只能绑定一次')
        # 先记下编号再写：BIND 自己也带这个编号，写失败时错误记录同样带它。
        self._run_id = run_id
        return self.write('BIND', {})

    def flush(self):
        """把已写出的记录刷新到磁盘."""
        self._check_not_committed()
        if self._state == _STOPPED:
            return False
        try:
            self._system.fsync(self._fd)
        except OSError as error:
            self._stop('fsync', error, None)
            return False
        return True

    def finish(self):
        """写结束记录、关闭主文件并建立提交标记，返回是否已提交."""
        self._check_not_committed()
        # 结束记录不能比它前面的记录先落盘，所以写之前、写之后各刷新一次。
        if not self.flush():
            return False
        # 总数包括结束记录自己，等于它的序号。
        if not self.write('END', {'total': self._last_seq + 1}):
            return False
        if not self.flush():
            return False

        # 先清掉 _fd：关闭出错后描述符的状态不确定，不能再关第二次。
        main_fd = self._fd
        self._fd = None
        try:
            self._system.close(main_fd)
        except OSError as error:
            self._stop('close', error, None)
            return False

        # 提交标记最后建立：有它就说明前面每一步都成功了。
        try:
            marker_fd = self._system.open(self._committed_path, _COMMIT_FLAGS, _FILE_MODE)
        except OSError as error:
            self._stop('commit', error, None)
            return False
        self._state = _COMMITTED
        try:
            self._system.close(marker_fd)
        except OSError as error:
            # 标记已经建立，关闭它出错不改变已提交，只报告。
            message = f'{self._name} 核对日志已提交，但关闭提交标记出错: {error.strerror}'
            self._log_error(message)
            self._print_error(message)
        return True

    def _check_not_committed(self):
        """提交之后日志已经封口，再使用说明调用方的顺序写错了."""
        if self._state == _COMMITTED:
            raise RuntimeError('核对日志已经提交，不能再使用')

    def _is_absent(self, path):
        """只有明确得到“不存在”才返回 True；用 lstat 是为了连悬空的符号链接也能发现."""
        try:
            self._system.lstat(path)
        except OSError as error:
            return isinstance(error, FileNotFoundError)
        return False

    def _write_all(self, fd, data):
        """写完全部字节，写不完时抛 OSError."""
        remaining = data
        while remaining:
            try:
                count = self._system.write(fd, remaining)
            except InterruptedError:
                # Python 通常会自己重试；信号处理函数介入等情形仍可能漏出来，规格要求重写同一段。
                continue
            if count == 0:
                # 没有错误号，但再试可能一直不前进，按失败处理。
                raise OSError(0, 'write 返回 0')
            # 只补剩下的部分，从头重写会在文件里留下重复的前缀。
            remaining = remaining[count:]

    def _stop(self, call, error, failed_seq):
        """第一次失败后的停写处理，只会执行一次."""
        self._state = _STOPPED
        # 先关主文件：描述符用尽时，能给错误文件腾出一个。
        self._close_main_quietly()
        message = f'{self._name} 核对日志停写: {call} 失败: {error.strerror}'
        line = encode_failure(
            self._clock(), self._run_id, call, error.errno, error.strerror, failed_seq)
        try:
            self._write_errors_file(line)
        except OSError as file_error:
            self._print_error(f'{message}；错误文件也写不进: {file_error.strerror}')
        self._log_error(message)

    def _write_errors_file(self, line):
        """写出错误文件中唯一的一条记录，任何一步出错都抛 OSError."""
        fd = self._system.open(self._errors_path, _ERRORS_FLAGS, _FILE_MODE)
        try:
            self._write_all(fd, line)
            self._system.fsync(fd)
        finally:
            self._system.close(fd)

    def _close_main_quietly(self):
        """放弃主文件时关闭它；结果已经是失败，关闭出错没有新的信息，所以忽略."""
        if self._fd is None:
            return
        main_fd = self._fd
        self._fd = None
        try:
            self._system.close(main_fd)
        except OSError:
            pass

    def _print_error(self, message):
        """向标准错误输出一行；它是最后的出口，自己写不出时没有别处可报告."""
        try:
            print(message, file=sys.stderr, flush=True)
        except OSError:
            pass
