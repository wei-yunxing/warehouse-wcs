"""
读取并校验设备配置 devices.yaml 和货物初值 sim_world.yaml（06 第 8 节）.

其他读取方用另外的代码按同一份规则校验（03 第 3 节），这里的结论必须与 06 一致。
"""

from dataclasses import dataclass
import math
import re

from wcs_sim_py import strict_yaml

# 工作站和车辆的编号：1–64 个 ASCII 字母、数字、下划线，不以数字开头（06 第 7.1 节）。
_ID_PATTERN = re.compile(r'[A-Za-z_][A-Za-z0-9_]{0,63}')
# 十进制数（06 第 8.2 节第 6 条）。写 [0-9] 而不是 \d：\d 还接受全角等非 ASCII 数字。
_NUMBER_PATTERN = re.compile(r'-?[0-9]+(\.[0-9]+)?')
_ROLES = ('LOAD', 'UNLOAD', 'BOTH')


@dataclass(frozen=True)
class Station:
    """一个工作站（06 第 8.1 节）."""

    station_id: str
    role: str
    x: float
    y: float
    yaw: float


@dataclass(frozen=True)
class DeviceConfig:
    """devices.yaml 的内容，两项都保持文件中的顺序."""

    stations: tuple
    amr_ids: tuple


@dataclass(frozen=True)
class Cargo:
    """一件货物和它的初始位置."""

    cargo_id: str
    location: str


def load_devices(path):
    """读取 devices.yaml，返回 DeviceConfig；不合规时抛 ConfigError."""
    root = strict_yaml.load_document(path)
    top = strict_yaml.read_mapping(path, root, ('stations', 'amrs'))

    # 工作站和车辆放进同一个集合查重：它们在 sim_world 中同属一份位置名单。
    used_ids = set()
    stations = []
    for node in _read_non_empty_list(path, top['stations'], 'stations'):
        stations.append(_read_station(path, node, used_ids))
    amr_ids = []
    for node in _read_non_empty_list(path, top['amrs'], 'amrs'):
        fields = strict_yaml.read_mapping(path, node, ('id',))
        amr_ids.append(_read_device_id(path, fields['id'], used_ids))
    return DeviceConfig(tuple(stations), tuple(amr_ids))


def load_cargo(path, device_config):
    """读取 sim_world.yaml，返回 Cargo 的元组；不合规时抛 ConfigError."""
    root = strict_yaml.load_document(path)
    top = strict_yaml.read_mapping(path, root, ('cargo',))

    station_ids = {station.station_id for station in device_config.stations}
    used_ids = set()
    cargo = []
    # 与车辆、工作站不同，货物列表可以为空（06 第 8.2 节第 3 条）。
    for node in strict_yaml.read_list(path, top['cargo']):
        cargo.append(_read_cargo(path, node, station_ids, used_ids))
    return tuple(cargo)


def _read_non_empty_list(path, node, name):
    """读取一个不允许为空的列表."""
    items = strict_yaml.read_list(path, node)
    if not items:
        raise strict_yaml.make_error(path, node, f'{name} 不能为空')
    return items


def _read_station(path, node, used_ids):
    """读取 stations 中的一项."""
    fields = strict_yaml.read_mapping(path, node, ('id', 'role', 'pose'))
    station_id = _read_device_id(path, fields['id'], used_ids)
    role = strict_yaml.read_scalar(path, fields['role'])
    if role not in _ROLES:
        raise strict_yaml.make_error(
            path, fields['role'], f'role 只能是 LOAD、UNLOAD、BOTH，实际是 {role!r}')
    pose = strict_yaml.read_mapping(path, fields['pose'], ('x', 'y', 'yaw'))
    x = _read_number(path, pose['x'])
    y = _read_number(path, pose['y'])
    yaw = _read_number(path, pose['yaw'])
    return Station(station_id, role, x, y, yaw)


def _read_device_id(path, node, used_ids):
    """读取一个工作站或车辆编号，并记进 used_ids."""
    device_id = strict_yaml.read_scalar(path, node)
    # 用 fullmatch：match 加 "$" 会放过末尾的换行。
    if _ID_PATTERN.fullmatch(device_id) is None:
        raise strict_yaml.make_error(path, node, f'编号不合规: {device_id!r}')
    if device_id in used_ids:
        raise strict_yaml.make_error(path, node, f'编号重复: {device_id!r}')
    used_ids.add(device_id)
    return device_id


def _read_number(path, node):
    """读取一个十进制数."""
    text = strict_yaml.read_scalar(path, node)
    if _NUMBER_PATTERN.fullmatch(text) is None:
        raise strict_yaml.make_error(path, node, f'不是十进制数: {text!r}')
    # 超出双精度范围时 float() 返回无穷大而不报错；下溢得到 0 是允许的。
    value = float(text)
    if math.isinf(value):
        raise strict_yaml.make_error(path, node, f'数值超出范围: {text!r}')
    return value


def _read_cargo(path, node, station_ids, used_ids):
    """读取 cargo 中的一项，并把货物编号记进 used_ids."""
    fields = strict_yaml.read_mapping(path, node, ('id', 'location'))
    cargo_id = strict_yaml.read_scalar(path, fields['id'])
    # 只要求非空，只含空格也算非空（06 第 8.2 节第 7 条）。
    if cargo_id == '':
        raise strict_yaml.make_error(path, fields['id'], '货物编号为空')
    if cargo_id in used_ids:
        raise strict_yaml.make_error(path, fields['id'], f'货物编号重复: {cargo_id!r}')
    # M2–M3 每次从初值启动，车上没有货，所以位置不能是车辆编号。
    location = strict_yaml.read_scalar(path, fields['location'])
    if location not in station_ids:
        raise strict_yaml.make_error(
            path, fields['location'], f'货物位置不是工作站编号: {location!r}')
    used_ids.add(cargo_id)
    return Cargo(cargo_id, location)
