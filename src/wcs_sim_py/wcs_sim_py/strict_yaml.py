"""
严格读取 YAML 配置文件（06 第 8.2 节）.

PyYAML 默认会转换类型、展开别名、让重复的键后写的覆盖先写的，这些都不符合 06，
所以这里自己检查解析事件，只从节点树中取原文，不让库构造 Python 对象。
"""

import yaml

# 允许的显式标签只有与节点种类相符的默认标签和单独的 "!"（06 第 8.2 节第 2 条）。
_SCALAR_TAGS = (None, '!', 'tag:yaml.org,2002:str')
_SEQUENCE_TAGS = (None, '!', 'tag:yaml.org,2002:seq')
_MAPPING_TAGS = (None, '!', 'tag:yaml.org,2002:map')

# 不带引号、不带任何标签时拒绝的写法：yaml-cpp 读取方会把它们当作空值，两边结论必须相同。
_NULL_SPELLINGS = ('', '~', 'null', 'Null', 'NULL')

# PyYAML 对坏输入不只抛 YAMLError。超出范围的 "\U" 转义会让内部的 chr() 抛 ValueError 或
# OverflowError（超大数值抛哪一种随 Python 版本变化）；嵌套太深时组合节点树抛 RecursionError。
_PARSE_ERRORS = (yaml.YAMLError, ValueError, OverflowError, RecursionError)


class ConfigError(Exception):
    """配置文件读取或校验失败."""

    def __init__(self, path, line, reason):
        """记录文件路径、行号（从 1 起，得不到时为 None）和原因."""
        super().__init__(path, line, reason)
        self.path = path
        self.line = line
        self.reason = reason

    def __str__(self):
        """拼成一行可直接打印的说明."""
        if self.line is None:
            return f'{self.path}: {self.reason}'
        return f'{self.path} 第 {self.line} 行: {self.reason}'


def load_document(path):
    """
    读取一个 YAML 文件，返回节点树的根节点.

    读取、解析或写法检查不通过时抛 ConfigError。
    """
    # 只读一次：事件检查和节点树必须看到同一份内容。
    data = _read_bytes(path)

    # 节点树中看不出锚点、别名和原来的写法，所以先在事件这一层检查。
    try:
        events = list(yaml.parse(data, Loader=yaml.BaseLoader))
    except _PARSE_ERRORS as error:
        raise _make_parse_error(path, error) from error
    _check_events(path, events)

    # BaseLoader 不做类型推断，"NO"、"on"、"1.0" 都保持原文。
    try:
        root = yaml.compose(data, Loader=yaml.BaseLoader)
    except _PARSE_ERRORS as error:
        raise _make_parse_error(path, error) from error
    if root is None:
        raise ConfigError(path, None, '文件中没有内容')
    return root


def make_error(path, node, reason):
    """生成带节点所在行号的 ConfigError."""
    return ConfigError(path, node.start_mark.line + 1, reason)


def read_mapping(path, node, keys):
    """
    读取一个映射，键必须恰好是 keys 中的那些.

    返回从键到值节点的字典。键按解码后的值比较，所以 x 与 "x" 是同一个键。
    """
    if not isinstance(node, yaml.MappingNode):
        raise make_error(path, node, '应当是映射')
    values = {}
    for key_node, value_node in node.value:
        if not isinstance(key_node, yaml.ScalarNode):
            raise make_error(path, key_node, '键应当是标量')
        key = key_node.value
        if key in values:
            raise make_error(path, key_node, f'重复的键: {key!r}')
        # 合并键 "<<" 不展开，在这里按多余的键拒绝。
        if key not in keys:
            raise make_error(path, key_node, f'多余的键: {key!r}')
        values[key] = value_node
    for key in keys:
        if key not in values:
            raise make_error(path, node, f'缺少键: {key!r}')
    return values


def read_list(path, node):
    """读取一个列表，返回各项的节点."""
    if not isinstance(node, yaml.SequenceNode):
        raise make_error(path, node, '应当是列表')
    return node.value


def read_scalar(path, node):
    """读取一个标量，返回解码后的原文字符串."""
    if not isinstance(node, yaml.ScalarNode):
        raise make_error(path, node, '应当是标量')
    return node.value


def _read_bytes(path):
    """按字节读入整个文件，编码问题留给解析器报告."""
    try:
        with open(path, 'rb') as stream:
            return stream.read()
    except OSError as error:
        # 文件不存在、是目录、没有权限都走这里。
        raise ConfigError(path, None, f'读取失败: {error.strerror}') from error


def _make_parse_error(path, error):
    """把解析或组合时的异常换成 ConfigError."""
    if isinstance(error, RecursionError):
        return ConfigError(path, None, '嵌套过深')
    # 只有一部分 YAMLError 带出错位置和简短说明。
    mark = getattr(error, 'problem_mark', None)
    line = None if mark is None else mark.line + 1
    detail = getattr(error, 'problem', None) or str(error)
    return ConfigError(path, line, f'YAML 解析失败: {detail}')


def _check_events(path, events):
    """检查文档个数、别名，以及每个节点的锚点、标签和空值写法."""
    document_count = 0
    for event in events:
        line = event.start_mark.line + 1
        if isinstance(event, yaml.DocumentStartEvent):
            document_count += 1
            if document_count > 1:
                raise ConfigError(path, line, '只能有一个 YAML 文档')
        elif isinstance(event, yaml.AliasEvent):
            raise ConfigError(path, line, '不接受别名')
        elif isinstance(event, yaml.ScalarEvent):
            _check_anchor_and_tag(path, line, event, _SCALAR_TAGS)
            # style 为 None 表示没有引号，也不是块标量。
            if event.tag is None and event.style is None and event.value in _NULL_SPELLINGS:
                raise ConfigError(path, line, '不接受空值写法，要用这样的字符串时加引号')
        elif isinstance(event, yaml.SequenceStartEvent):
            _check_anchor_and_tag(path, line, event, _SEQUENCE_TAGS)
        elif isinstance(event, yaml.MappingStartEvent):
            _check_anchor_and_tag(path, line, event, _MAPPING_TAGS)


def _check_anchor_and_tag(path, line, event, allowed_tags):
    """拒绝锚点和不在允许范围内的标签."""
    if event.anchor is not None:
        raise ConfigError(path, line, '不接受锚点')
    if event.tag not in allowed_tags:
        raise ConfigError(path, line, f'不接受的标签: {event.tag}')
