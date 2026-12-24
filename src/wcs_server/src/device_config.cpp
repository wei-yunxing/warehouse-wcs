// 设备配置读取、校验和登记的实现（06 第 8 节）。

#include "wcs_server/device_config.hpp"

#include <yaml-cpp/eventhandler.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include "wcs_server/text_file.hpp"

namespace wcs
{
namespace server
{
namespace
{

constexpr std::size_t MAX_ID_LENGTH = 64;  // 06 第 7.1 节

/// 写法问题：出现的位置和原因。
struct WritingProblem
{
  YAML::Mark mark;
  std::string reason;
};

/// 在解析事件这一层检查写法：节点树中看不出锚点、别名、空值的原拼写和第二个文档。
/// 只记第一个问题。
class WritingChecker : public YAML::EventHandler
{
public:
  int document_count() const {return document_count_;}
  const std::optional<WritingProblem> & problem() const {return problem_;}

  void OnDocumentStart(const YAML::Mark & mark) override
  {
    ++document_count_;
    if (document_count_ > 1) {
      record(mark, "只能有一个 YAML 文档");
    }
  }
  void OnDocumentEnd() override {}
  // 不带引号、不带标签的 null、Null、NULL、~ 和空值走这里，原拼写已经丢掉。
  void OnNull(const YAML::Mark & mark, YAML::anchor_t anchor) override
  {
    record(
      mark, anchor != YAML::NullAnchor ? "不接受锚点" : "不接受空值写法，要用这样的字符串时加引号");
  }
  void OnAlias(const YAML::Mark & mark, YAML::anchor_t) override {record(mark, "不接受别名");}
  void OnScalar(
    const YAML::Mark & mark, const std::string & tag, YAML::anchor_t anchor,
    const std::string &) override
  {
    check_node(mark, tag, anchor, "tag:yaml.org,2002:str");
  }
  void OnSequenceStart(
    const YAML::Mark & mark, const std::string & tag, YAML::anchor_t anchor,
    YAML::EmitterStyle::value) override
  {
    check_node(mark, tag, anchor, "tag:yaml.org,2002:seq");
  }
  void OnSequenceEnd() override {}
  void OnMapStart(
    const YAML::Mark & mark, const std::string & tag, YAML::anchor_t anchor,
    YAML::EmitterStyle::value) override
  {
    check_node(mark, tag, anchor, "tag:yaml.org,2002:map");
  }
  void OnMapEnd() override {}

private:
  // "?" 表示不带引号、不带标签；"!" 表示带引号、块标量或单独的 !。
  void check_node(
    const YAML::Mark & mark, const std::string & tag, YAML::anchor_t anchor,
    const std::string & default_tag)
  {
    if (anchor != YAML::NullAnchor) {
      record(mark, "不接受锚点");
    } else if (tag != "?" && tag != "!" && tag != default_tag) {
      record(mark, "不接受的标签：" + tag);
    }
  }

  void record(const YAML::Mark & mark, const std::string & reason)
  {
    if (!problem_.has_value()) {
      problem_ = WritingProblem{mark, reason};
    }
  }

  int document_count_ = 0;
  std::optional<WritingProblem> problem_;
};

/// 生成一条错误。yaml-cpp 的行号从 0 起；取不到位置时不写行号。
DeviceConfigError make_error(
  const std::string & path, const YAML::Mark & mark, const std::string & reason)
{
  DeviceConfigError error{path, std::nullopt, reason};
  if (!mark.is_null()) {
    error.line = mark.line + 1;
  }
  return error;
}

/// 读出唯一的文档。只在这里捕获 YAML 异常：之后校验取值时的异常是程序错误，
/// 不能报成格式错误。
std::variant<YAML::Node, DeviceConfigError> load_document(
  const std::string & text, const std::string & path)
{
  try {
    std::istringstream input(text);
    YAML::Parser parser(input);
    WritingChecker checker;
    // 必须设上限：yaml-cpp 0.7 遇到文档结束后多余的逗号，会一直返回空文档。
    while (checker.document_count() < 2 && parser.HandleNextDocument(checker)) {
    }
    if (checker.document_count() == 0) {
      return DeviceConfigError{path, std::nullopt, "文件中没有内容"};
    }
    if (checker.problem().has_value()) {
      return make_error(path, checker.problem()->mark, checker.problem()->reason);
    }
    return YAML::Load(text);
  } catch (const YAML::Exception & exception) {
    return make_error(path, exception.mark, "YAML 格式错误：" + exception.msg);
  }
}

// 不用 std::isdigit、std::isalpha：它们受区域设置影响，传入负的 char 是未定义行为。
bool is_digit(char character)
{
  return '0' <= character && character <= '9';
}

bool is_id_character(char character)
{
  return is_digit(character) || character == '_' ||
         ('a' <= character && character <= 'z') || ('A' <= character && character <= 'Z');
}

bool is_valid_device_id(const std::string & text)
{
  return !text.empty() && text.size() <= MAX_ID_LENGTH && !is_digit(text.front()) &&
         std::all_of(text.begin(), text.end(), is_id_character);
}

/// 从 index 起跳过连续的数字；一个都没有时返回 false。
bool skip_digits(const std::string & text, std::size_t & index)
{
  const std::size_t start = index;
  while (index < text.size() && is_digit(text[index])) {
    ++index;
  }
  return index > start;
}

// 整串匹配 -?[0-9]+(\.[0-9]+)?。不用 std::regex：很长的输入会让它递归过深。
bool is_decimal_number(const std::string & text)
{
  std::size_t index = (!text.empty() && text.front() == '-') ? 1 : 0;
  if (!skip_digits(text, index)) {
    return false;
  }
  if (index < text.size() && text[index] == '.') {
    ++index;
    if (!skip_digits(text, index)) {
      return false;
    }
  }
  return index == text.size();
}

/// 映射中认得的字段：键 -> 值。
using Fields = std::map<std::string, YAML::Node>;

/// 逐个字段校验节点树，收集全部错误。
/// 读取失败的字段返回默认值：只要有错误，调用方就丢掉整个结果。
class DeviceReader
{
public:
  explicit DeviceReader(const std::string & path)
  : path_(path)
  {
  }

  const std::vector<DeviceConfigError> & errors() const {return errors_;}

  DeviceConfig read(const YAML::Node & root)
  {
    DeviceConfig config;
    const Fields fields = read_mapping(root, {"stations", "amrs"});
    const auto stations = fields.find("stations");
    if (stations != fields.end() && is_non_empty_list(stations->second, "stations")) {
      for (const auto & item : stations->second) {
        config.stations.push_back(read_station(item));
      }
    }
    const auto amrs = fields.find("amrs");
    if (amrs != fields.end() && is_non_empty_list(amrs->second, "amrs")) {
      for (const auto & item : amrs->second) {
        const Fields amr = read_mapping(item, {"id"});
        const auto id = amr.find("id");
        if (id != amr.end()) {
          config.amr_ids.push_back(read_device_id(id->second));
        }
      }
    }
    return config;
  }

private:
  void add_error(const YAML::Node & node, const std::string & reason)
  {
    errors_.push_back(make_error(path_, node.Mark(), reason));
  }

  /// 键必须恰好是 keys。不是映射时只报这一条，返回空。
  Fields read_mapping(const YAML::Node & node, std::initializer_list<const char *> keys)
  {
    Fields fields;
    if (!node.IsMap()) {
      add_error(node, "应当是映射");
      return fields;
    }
    // 自己遍历查重复键：yaml-cpp 的 operator[] 遇到重复键只给出其中一个，不会报错。
    std::set<std::string> seen;
    for (const auto & entry : node) {
      const YAML::Node key = entry.first;
      if (!key.IsScalar()) {
        add_error(key, "键应当是标量");
      } else if (!seen.insert(key.Scalar()).second) {
        add_error(key, "重复的键：" + key.Scalar());
      } else if (std::find(keys.begin(), keys.end(), key.Scalar()) == keys.end()) {
        add_error(key, "多余的键：" + key.Scalar());  // 合并键 << 不展开，也在这里拒绝
      } else {
        fields.emplace(key.Scalar(), entry.second);
      }
    }
    for (const char * name : keys) {
      if (seen.count(name) == 0) {
        add_error(node, std::string("缺少键：") + name);
      }
    }
    return fields;
  }

  bool is_non_empty_list(const YAML::Node & node, const std::string & name)
  {
    if (!node.IsSequence()) {
      add_error(node, "应当是列表");
      return false;
    }
    if (node.size() == 0) {
      add_error(node, name + " 不能为空");
      return false;
    }
    return true;
  }

  // 只用 Scalar() 取原文，不用 as<…>()：库的类型推断会改变取值。
  std::optional<std::string> read_scalar(const YAML::Node & node)
  {
    if (!node.IsScalar()) {
      add_error(node, "应当是标量");
      return std::nullopt;
    }
    return node.Scalar();
  }

  StationConfig read_station(const YAML::Node & node)
  {
    StationConfig station;
    const Fields fields = read_mapping(node, {"id", "role", "pose"});
    const auto id = fields.find("id");
    if (id != fields.end()) {
      station.id = read_device_id(id->second);
    }
    const auto role = fields.find("role");
    if (role != fields.end()) {
      station.role = read_role(role->second);
    }
    const auto pose = fields.find("pose");
    if (pose != fields.end()) {
      station.pose = read_pose(pose->second);
    }
    return station;
  }

  std::string read_device_id(const YAML::Node & node)
  {
    const std::optional<std::string> id = read_scalar(node);
    if (!id.has_value()) {
      return "";
    }
    // 工作站和车辆放在一起查重：它们在仿真世界中同属一份位置名单。
    if (!is_valid_device_id(*id)) {
      add_error(node, "编号不合规：" + *id);
    } else if (!used_ids_.insert(*id).second) {
      add_error(node, "编号重复：" + *id);
    }
    return *id;
  }

  core::StationRole read_role(const YAML::Node & node)
  {
    const std::optional<std::string> role = read_scalar(node);
    if (!role.has_value()) {
      return {};
    }
    if (*role != "LOAD" && *role != "UNLOAD" && *role != "BOTH") {
      add_error(node, "role 只能是 LOAD、UNLOAD、BOTH：" + *role);
      return {};
    }
    core::StationRole result;
    result.can_load = *role != "UNLOAD";
    result.can_unload = *role != "LOAD";
    return result;
  }

  StationPose read_pose(const YAML::Node & node)
  {
    StationPose pose;
    const Fields fields = read_mapping(node, {"x", "y", "yaw"});
    const auto x = fields.find("x");
    if (x != fields.end()) {
      pose.x = read_number(x->second);
    }
    const auto y = fields.find("y");
    if (y != fields.end()) {
      pose.y = read_number(y->second);
    }
    const auto yaw = fields.find("yaw");
    if (yaw != fields.end()) {
      pose.yaw = read_number(yaw->second);
    }
    return pose;
  }

  double read_number(const YAML::Node & node)
  {
    const std::optional<std::string> text = read_scalar(node);
    if (!text.has_value()) {
      return 0.0;
    }
    if (!is_decimal_number(*text)) {
      add_error(node, "不是十进制数：" + *text);
      return 0.0;
    }
    // 超出范围时 strtod 返回无穷大。不看 errno：下溢也会置 ERANGE，而下溢要照常接受。
    const double value = std::strtod(text->c_str(), nullptr);
    if (std::isinf(value)) {
      add_error(node, "数值超出范围：" + *text);
    }
    return value;
  }

  const std::string path_;
  std::vector<DeviceConfigError> errors_;
  std::set<std::string> used_ids_;
};

std::string describe_rejection(const std::string & id, core::ResourceResult result)
{
  const std::string prefix = "内核拒绝登记 " + id + "：";
  if (result == core::ResourceResult::DUPLICATE_DEVICE) {
    return prefix + "编号已登记过";
  }
  if (result == core::ResourceResult::INVALID_ARGUMENT) {
    return prefix + "参数不合规";
  }
  return prefix + "未预期的结果 " + std::to_string(static_cast<int>(result));
}

}  // namespace

DeviceConfigResult parse_device_config(const std::string & text, const std::string & path)
{
  const std::variant<YAML::Node, DeviceConfigError> loaded = load_document(text, path);
  if (const DeviceConfigError * error = std::get_if<DeviceConfigError>(&loaded)) {
    return std::vector<DeviceConfigError>{*error};
  }
  DeviceReader reader(path);
  DeviceConfig config = reader.read(std::get<YAML::Node>(loaded));
  if (!reader.errors().empty()) {
    return reader.errors();
  }
  return config;
}

DeviceConfigResult load_device_config(const std::string & path)
{
  const std::variant<std::string, TextFileError> content = read_text_file(path);
  if (const TextFileError * error = std::get_if<TextFileError>(&content)) {
    return std::vector<DeviceConfigError>{{path, std::nullopt, error->reason}};
  }
  return parse_device_config(std::get<std::string>(content), path);
}

std::optional<std::string> register_devices(
  core::Orchestrator & orchestrator, const DeviceConfig & config)
{
  for (const StationConfig & station : config.stations) {
    const core::ResourceResult result = orchestrator.add_station(station.id, station.role);
    if (result != core::ResourceResult::OK) {
      return describe_rejection(station.id, result);
    }
  }
  for (const std::string & amr_id : config.amr_ids) {
    const core::ResourceResult result = orchestrator.add_vehicle(amr_id);
    if (result != core::ResourceResult::OK) {
      return describe_rejection(amr_id, result);
    }
  }
  return std::nullopt;
}

}  // namespace server
}  // namespace wcs
