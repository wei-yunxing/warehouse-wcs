// 截取编排节点的运行日志，供测试核对级别和文字。

#ifndef LOG_CAPTURE_HPP_
#define LOG_CAPTURE_HPP_

#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "rclcpp/rclcpp.hpp"

/// 一条运行日志。
struct LogLine
{
  int severity;
  std::string text;
};

/// 在它存在期间截取日志器 wcs_server 的日志，析构时换回原来的处理函数。
/// 处理函数只能是普通函数，所以内容放在静态成员里；同一时刻只能有一个本类的对象。
class LogCapture
{
public:
  LogCapture()
  : previous_(rcutils_logging_get_output_handler())
  {
    lines_.clear();
    rcutils_logging_set_output_handler(&LogCapture::handle);
  }

  ~LogCapture()
  {
    rcutils_logging_set_output_handler(previous_);
  }

  LogCapture(const LogCapture &) = delete;
  LogCapture & operator=(const LogCapture &) = delete;

  const std::vector<LogLine> & lines() const {return lines_;}

private:
  static void handle(
    const rcutils_log_location_t *, int severity, const char * name,
    rcutils_time_point_value_t, const char * format, va_list * arguments)
  {
    if (std::string(name) != "wcs_server") {
      return;
    }
    // vsnprintf 会用掉参数列表，先量长度的那一次用副本。
    va_list copy;
    va_copy(copy, *arguments);
    const int length = std::vsnprintf(nullptr, 0, format, copy);
    va_end(copy);
    std::vector<char> buffer(static_cast<std::size_t>(length) + 1);
    std::vsnprintf(buffer.data(), buffer.size(), format, *arguments);
    lines_.push_back(LogLine{severity, std::string(buffer.data())});
  }

  inline static std::vector<LogLine> lines_;
  rcutils_logging_output_handler_t previous_;
};

#endif  // LOG_CAPTURE_HPP_
