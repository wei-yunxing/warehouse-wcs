// 启动参数的校验，以及把内核参数交给内核（Q36；03 第 7 节“启动参数”；04 第 4.3、4.5 节）。
// 只处理文本和普通值，不读文件（见 params_file.hpp），不依赖 ROS。

#ifndef WCS_SERVER__STARTUP_PARAMS_HPP_
#define WCS_SERVER__STARTUP_PARAMS_HPP_

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "wcs_core/orchestrator.hpp"

namespace wcs
{
namespace server
{

/// 启动参数出错的类别。读取层用前两项，内核拒绝用 KERNEL_REJECTED，定时器创建失败用
/// TIMER_CREATION_FAILED，其余由校验层产生。
enum class ParamsErrorKind
{
  FILE_NOT_FOUND,      // 参数文件不存在
  FILE_READ_FAILED,    // 文件在，但读不出内容
  EMPTY_FILE,          // 空内容、只有注释，或只有一个空文档
  MULTIPLE_DOCUMENTS,  // 多于一个文档，或文档结束后有多余内容
  YAML_SYNTAX,         // YAML 语法错误
  NOT_A_MAP,           // 顶层不是映射
  KEY_NOT_SCALAR,      // 键不是单个值
  DUPLICATE_KEY,       // 同一个键写了两次
  MISSING_KEY,         // 缺少必须写出的参数
  WRONG_TYPE,          // 不是不带引号的十进制整数
  NOT_REPRESENTABLE,   // 超出 64 位整数能表示的范围
  OUT_OF_RANGE,        // 超出这个参数的合法范围
  NOT_SUPPORTED_YET,   // 本阶段还不支持的参数（软、硬超时，M4 起）
  UNKNOWN_KEY,         // 没有定义过的参数名
  KERNEL_REJECTED,     // 内核拒绝启动配置
  TIMER_CREATION_FAILED  // 参数合法，但设备轮询定时器创建失败（04 第 4.5 节）
};

/// 一条启动参数错误。
struct ParamsError
{
  ParamsErrorKind kind = ParamsErrorKind::EMPTY_FILE;
  std::string path;              // 参数文件路径
  std::optional<int> line;       // 行号，从 1 起；取不到时为空
  std::optional<int> column;     // 列号，从 1 起；取不到时为空
  std::string name;              // 参数名；与某个参数无关时为空
  std::string reason;            // 给人看的中文原因
};

/// 校验通过的全部启动参数。
struct StartupConfig
{
  core::CoreParams kernel;                     // 传给内核的五项
  std::int64_t goal_response_timeout_sec = 0;  // 外壳使用（04 第 4.5 节）
  std::int64_t device_poll_period_sec = 0;     // 外壳使用（04 第 4.5 节）
};

/// 要么是完整的配置，要么是错误列表（非空），两者不会同时出现。
using ParseResult = std::variant<StartupConfig, std::vector<ParamsError>>;

/// 校验参数文件的内容。
///
/// 文件级错误（空、多文档、语法、顶层不是映射）只有一条，立即返回。
/// 之后的错误全部报告，顺序为：先按文件中出现的顺序报告键的问题
/// （键不是单个值、重复、本阶段不支持、未定义），再按固定的参数顺序报告缺失和取值问题。
/// 与某个键有关的行列号指向这个键。
///
/// @param text 参数文件的全部内容
/// @param path 文件路径，只写进错误信息
ParseResult parse_startup_params(const std::string & text, const std::string & path);

/// 把五项内核参数交给内核。只能在内核处理第一个事件之前调用。
///
/// @param orchestrator 要配置的内核
/// @param config       校验通过的配置
/// @param path         参数文件路径，只写进错误信息
/// @return 成功时为空；内核返回 false 时返回 KERNEL_REJECTED。内核不给出原因，这里也不推断
std::optional<ParamsError> apply_kernel_params(
  core::Orchestrator & orchestrator, const StartupConfig & config, const std::string & path);

/// 生成“设备轮询定时器创建失败”的错误，参数名固定为 device_poll_period_sec（04 第 4.5 节）。
///
/// @param path   参数文件路径，只写进错误信息
/// @param detail 创建失败时得到的原因
ParamsError make_timer_creation_error(const std::string & path, const std::string & detail);

/// 把一条启动参数错误写成一行给人看的文字：“路径:行:列：参数名：原因”，没有的部分不写。
std::string describe_params_error(const ParamsError & error);

}  // namespace server
}  // namespace wcs

#endif  // WCS_SERVER__STARTUP_PARAMS_HPP_
