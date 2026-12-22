// station_sim 命令行参数的解析和检查（06 第 7.1 节、第 8.2 节末尾的参数表）。

#ifndef WCS_SIM__STATION_SIM_ARGS_HPP_
#define WCS_SIM__STATION_SIM_ARGS_HPP_

#include <string>
#include <variant>
#include <vector>

namespace wcs
{
namespace sim
{

/// 检查通过的命令行参数。
struct StationSimArgs
{
  std::string station_id;
  std::string log_dir;  // 绝对路径；检查时是已有的目录
};

/// 参数不能用的原因。
struct ArgumentError
{
  std::string reason;  // 给人看的中文原因
};

/// 判断工作站编号是否合规（06 第 7.1 节）：1–64 个字符，只由 ASCII 字母、数字和下划线组成，
/// 不以数字开头。编号要拼进服务名和文件名，所以两边的限制都要满足。
///
/// @param text 任意字节，可以为空
/// @return 合规时为 true
bool is_valid_station_id(const std::string & text);

/// 解析并检查 station_sim 的命令行参数。只检查，不创建目录。
///
/// @param arguments 已去掉程序名和 ROS 参数的参数
/// @return 两个选项都合法时为参数；否则为从左到右遇到的第一个错误，
///   选项都读完之后才检查有没有缺选项，再依次检查编号和目录
std::variant<StationSimArgs, ArgumentError> parse_station_sim_args(
  const std::vector<std::string> & arguments);

}  // namespace sim
}  // namespace wcs

#endif  // WCS_SIM__STATION_SIM_ARGS_HPP_
