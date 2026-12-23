// 运行编号的生成和格式检查的实现。

#include "wcs_server/run_id.hpp"

#include <unistd.h>

#include <cerrno>
#include <system_error>

namespace wcs
{
namespace server
{

int read_system_random(std::array<std::uint8_t, RUN_ID_BYTE_COUNT> & bytes)
{
  // 不超过 256 字节时 getentropy 要么取满要么失败，不用处理“只取到一部分”。
  return getentropy(bytes.data(), bytes.size()) == 0 ? 0 : errno;
}

std::variant<std::string, RunIdError> generate_run_id(const RandomSource & source)
{
  std::array<std::uint8_t, RUN_ID_BYTE_COUNT> bytes{};
  const int error_number = source(bytes);
  // 失败时数组里可能是部分数据或全零，用它拼出的编号可能与别的运行相同，所以直接返回。
  if (error_number != 0) {
    return RunIdError{
      "不能从操作系统取得随机数：" + std::generic_category().message(error_number)};
  }

  constexpr char HEX_DIGITS[] = "0123456789abcdef";
  std::string run_id;
  for (const std::uint8_t byte : bytes) {
    run_id.push_back(HEX_DIGITS[byte >> 4]);
    run_id.push_back(HEX_DIGITS[byte & 0x0F]);
  }
  return run_id;
}

bool is_valid_run_id(const std::string & text)
{
  return text.size() == 2 * RUN_ID_BYTE_COUNT &&
         text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

}  // namespace server
}  // namespace wcs
