// 启动参数校验的实现。

#include "wcs_server/startup_params.hpp"

#include <yaml-cpp/eventhandler.h>
#include <yaml-cpp/yaml.h>

#include <charconv>
#include <cstddef>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace wcs
{
namespace server
{
namespace
{

constexpr std::int64_t MAX_KERNEL_VALUE = std::numeric_limits<int>::max();
// 外壳时长要能换算成纳秒并放进 int64：9223372036854775807 纳秒 ≈ 9223372036 秒。
constexpr std::int64_t MAX_SHELL_DURATION_SEC = 9223372036;

/// 一个必须写出的参数和它的合法范围（两端都算在内）。
struct IntParam
{
  const char * name;
  std::int64_t min;
  std::int64_t max;
};

// 缺失和取值错误按这张表的顺序报告。
// 内核参数的下界与 Orchestrator::configure 的检查一致：尝试次数至少 1，时长至少 0。
const IntParam PARAMS[] = {
  {"nav_max_attempts", 1, MAX_KERNEL_VALUE},
  {"nav_backoff_sec", 0, MAX_KERNEL_VALUE},
  {"station_max_attempts", 1, MAX_KERNEL_VALUE},
  {"station_backoff_sec", 0, MAX_KERNEL_VALUE},
  {"cancel_timeout_sec", 0, MAX_KERNEL_VALUE},
  {"goal_response_timeout_sec", 1, MAX_SHELL_DURATION_SEC},
  {"device_poll_period_sec", 1, MAX_SHELL_DURATION_SEC},
};

// M4 才加入的参数（04 第 4.3 节）。单独报“本阶段不支持”，让人知道名字没有写错。
const char * const LATER_PARAMS[] = {
  "nav_soft_timeout_sec",
  "nav_hard_timeout_sec",
  "station_soft_timeout_sec",
  "station_hard_timeout_sec",
};

/// 只数文档个数，记下第二个文档的起始位置；不保存任何内容。
class DocumentCounter : public YAML::EventHandler
{
public:
  int count() const {return count_;}
  const YAML::Mark & second_start() const {return second_start_;}

  void OnDocumentStart(const YAML::Mark & mark) override
  {
    ++count_;
    if (count_ == 2) {
      second_start_ = mark;
    }
  }
  void OnDocumentEnd() override {}
  void OnNull(const YAML::Mark &, YAML::anchor_t) override {}
  void OnAlias(const YAML::Mark &, YAML::anchor_t) override {}
  void OnScalar(
    const YAML::Mark &, const std::string &, YAML::anchor_t, const std::string &) override {}
  void OnSequenceStart(
    const YAML::Mark &, const std::string &, YAML::anchor_t,
    YAML::EmitterStyle::value) override {}
  void OnSequenceEnd() override {}
  void OnMapStart(
    const YAML::Mark &, const std::string &, YAML::anchor_t,
    YAML::EmitterStyle::value) override {}
  void OnMapEnd() override {}

private:
  int count_ = 0;
  YAML::Mark second_start_;
};

/// 生成一条错误。yaml-cpp 的行列号从 0 起，这里换成从 1 起；取不到位置时留空。
ParamsError make_error(
  ParamsErrorKind kind, const std::string & path, const YAML::Mark & mark,
  const std::string & name, const std::string & reason)
{
  ParamsError error{kind, path, std::nullopt, std::nullopt, name, reason};
  if (!mark.is_null()) {
    error.line = mark.line + 1;
    error.column = mark.column + 1;
  }
  return error;
}

/// 生成一条没有位置的错误。
ParamsError make_error(
  ParamsErrorKind kind, const std::string & path, const std::string & name,
  const std::string & reason)
{
  return ParamsError{kind, path, std::nullopt, std::nullopt, name, reason};
}

// 是否符合 ^-?(0|[1-9][0-9]*)$。不用 yaml-cpp 的 as<int>()：它把 010 按八进制读成 8，
// 把 0x10 读成 16。
bool is_decimal_integer(const std::string & text)
{
  const std::size_t start = (!text.empty() && text[0] == '-') ? 1 : 0;
  const std::string digits = text.substr(start);
  if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) {
    return false;
  }
  return digits.size() == 1 || digits[0] != '0';
}

/// 读出一个参数的取值。失败时追加一条错误并返回空。
std::optional<std::int64_t> read_value(
  const IntParam & param, const YAML::Node & value, const YAML::Mark & key_mark,
  const std::string & path, std::vector<ParamsError> & errors)
{
  // Tag() 为 "?" 表示不带引号、没有显式类型标签的单个值。
  // 带引号和块标量的 Tag() 是 "!"，!!int 之类是完整的标签名。
  if (!value.IsScalar() || value.Tag() != "?" || !is_decimal_integer(value.Scalar())) {
    errors.push_back(
      make_error(
        ParamsErrorKind::WRONG_TYPE, path, key_mark, param.name,
        "类型不对：应当是不带引号的十进制整数"));
    return std::nullopt;
  }

  const std::string text = value.Scalar();
  std::int64_t number = 0;
  // 格式已经检查过，这里只可能因为超出 int64 而失败。
  const std::from_chars_result parsed =
    std::from_chars(text.data(), text.data() + text.size(), number);
  if (parsed.ec != std::errc()) {
    errors.push_back(
      make_error(
        ParamsErrorKind::NOT_REPRESENTABLE, path, key_mark, param.name,
        "超出可表示范围：" + text));
    return std::nullopt;
  }
  if (number < param.min || number > param.max) {
    errors.push_back(
      make_error(
        ParamsErrorKind::OUT_OF_RANGE, path, key_mark, param.name,
        "取值 " + text + " 超出范围，应在 " + std::to_string(param.min) + " 到 " +
        std::to_string(param.max) + " 之间"));
    return std::nullopt;
  }
  return number;
}

bool is_current_param(const std::string & name)
{
  for (const IntParam & param : PARAMS) {
    if (name == param.name) {
      return true;
    }
  }
  return false;
}

bool is_later_param(const std::string & name)
{
  for (const char * later : LATER_PARAMS) {
    if (name == later) {
      return true;
    }
  }
  return false;
}

/// 校验顶层映射。root 必须是映射。
ParseResult validate_map(const YAML::Node & root, const std::string & path)
{
  std::vector<ParamsError> errors;
  // 参数名 -> (键的位置, 值)。重复的键只保留第一次。
  std::map<std::string, std::pair<YAML::Mark, YAML::Node>> fields;
  std::set<std::string> seen_names;

  // 自己遍历查重复键：yaml-cpp 的 operator[] 遇到重复键只给出其中一个，不会报错。
  for (const auto & entry : root) {
    const YAML::Node key = entry.first;
    if (!key.IsScalar()) {
      errors.push_back(
        make_error(
          ParamsErrorKind::KEY_NOT_SCALAR, path, key.Mark(), "", "键必须是单个值"));
      continue;
    }
    const std::string name = key.Scalar();
    if (!seen_names.insert(name).second) {
      errors.push_back(
        make_error(ParamsErrorKind::DUPLICATE_KEY, path, key.Mark(), name, "这个参数写了两次"));
      continue;
    }
    if (is_current_param(name)) {
      fields.emplace(name, std::make_pair(key.Mark(), entry.second));
    } else if (is_later_param(name)) {
      errors.push_back(
        make_error(
          ParamsErrorKind::NOT_SUPPORTED_YET, path, key.Mark(), name,
          "本阶段不支持这个参数"));
    } else {
      errors.push_back(
        make_error(ParamsErrorKind::UNKNOWN_KEY, path, key.Mark(), name, "未定义的参数名"));
    }
  }

  std::map<std::string, std::int64_t> values;
  for (const IntParam & param : PARAMS) {
    const auto found = fields.find(param.name);
    if (found == fields.end()) {
      errors.push_back(
        make_error(ParamsErrorKind::MISSING_KEY, path, param.name, "缺少这个参数"));
      continue;
    }
    const std::optional<std::int64_t> value = read_value(
      param, found->second.second, found->second.first, path, errors);
    if (value.has_value()) {
      values.emplace(param.name, *value);
    }
  }

  // 有任何错误就不生成配置，不让部分取值或默认值被使用。
  if (!errors.empty()) {
    return errors;
  }
  // 走到这里七项都已读到且在范围内，内核五项可以放进 int。
  StartupConfig config;
  config.kernel.nav_max_attempts = static_cast<int>(values.at("nav_max_attempts"));
  config.kernel.nav_backoff_sec = static_cast<int>(values.at("nav_backoff_sec"));
  config.kernel.station_max_attempts = static_cast<int>(values.at("station_max_attempts"));
  config.kernel.station_backoff_sec = static_cast<int>(values.at("station_backoff_sec"));
  config.kernel.cancel_timeout_sec = static_cast<int>(values.at("cancel_timeout_sec"));
  config.goal_response_timeout_sec = values.at("goal_response_timeout_sec");
  config.device_poll_period_sec = values.at("device_poll_period_sec");
  return config;
}

/// 读出唯一的一个文档。格式错误、没有文档、多于一个文档时返回错误。
///
/// 只在这里捕获 YAML 异常：之后校验取值时若出现异常，是程序自身的错误，
/// 不能报成“YAML 格式错误”，误导操作员去改文件。
std::variant<YAML::Node, ParamsError> load_single_document(
  const std::string & text, const std::string & path)
{
  try {
    // 先数文档个数。YAML::Load 只读第一个文档，其余内容会被静默丢掉。
    std::istringstream input(text);
    YAML::Parser parser(input);
    DocumentCounter counter;
    // 必须设上限：yaml-cpp 0.7 遇到文档结束后多余的逗号，会一直返回空文档，不会结束。
    // 每一次调用本身能结束，目前只有短输入的实测证据，没有一般性的保证。
    while (counter.count() < 2 && parser.HandleNextDocument(counter)) {
    }
    if (counter.count() == 0) {
      return make_error(ParamsErrorKind::EMPTY_FILE, path, "", "参数文件是空的");
    }
    if (counter.count() > 1) {
      return make_error(
        ParamsErrorKind::MULTIPLE_DOCUMENTS, path, counter.second_start(), "",
        "多于一个文档，或文档结束后有多余内容");
    }
    return YAML::Load(text);
  } catch (const YAML::Exception & exception) {
    return make_error(
      ParamsErrorKind::YAML_SYNTAX, path, exception.mark, "", "YAML 格式错误：" + exception.msg);
  }
}

}  // namespace

ParseResult parse_startup_params(const std::string & text, const std::string & path)
{
  const std::variant<YAML::Node, ParamsError> loaded = load_single_document(text, path);
  if (std::holds_alternative<ParamsError>(loaded)) {
    return std::vector<ParamsError>{std::get<ParamsError>(loaded)};
  }

  const YAML::Node & root = std::get<YAML::Node>(loaded);
  // 显式写 null 或 ~ 与空文档在这里分不开，一并按空文件报告。
  if (root.IsNull()) {
    return std::vector<ParamsError>{
      make_error(ParamsErrorKind::EMPTY_FILE, path, "", "参数文件是空的")};
  }
  if (!root.IsMap()) {
    return std::vector<ParamsError>{
      make_error(
        ParamsErrorKind::NOT_A_MAP, path, root.Mark(), "", "顶层必须是“参数名: 取值”的映射")};
  }
  return validate_map(root, path);
}

std::optional<ParamsError> apply_kernel_params(
  core::Orchestrator & orchestrator, const StartupConfig & config, const std::string & path)
{
  if (orchestrator.configure(config.kernel)) {
    return std::nullopt;
  }
  return make_error(ParamsErrorKind::KERNEL_REJECTED, path, "", "内核拒绝启动配置");
}

ParamsError make_timer_creation_error(const std::string & path, const std::string & detail)
{
  return make_error(
    ParamsErrorKind::TIMER_CREATION_FAILED, path, "device_poll_period_sec",
    "设备轮询定时器创建失败：" + detail);
}

std::string describe_params_error(const ParamsError & error)
{
  std::string text = error.path;
  if (error.line.has_value()) {
    text += ":" + std::to_string(error.line.value());
    if (error.column.has_value()) {
      text += ":" + std::to_string(error.column.value());
    }
  }
  if (!error.name.empty()) {
    text += "：" + error.name;
  }
  return text + "：" + error.reason;
}

}  // namespace server
}  // namespace wcs
