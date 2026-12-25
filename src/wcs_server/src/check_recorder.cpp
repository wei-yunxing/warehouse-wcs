// 核对日志入口的实现。

#include "wcs_server/check_recorder.hpp"

#include <optional>
#include <string>

namespace wcs
{
namespace server
{

CheckRecorder::CheckRecorder(const WriteRecord & write_record)
: write_record_(write_record)
{
}

bool CheckRecorder::write(const CheckLogRecord & record, const std::string & op_id)
{
  if (is_failed_) {
    return false;
  }
  if (write_record_(record)) {
    return true;
  }
  is_failed_ = true;
  failure_ = RecordFailure{record.kind, op_id};
  return false;
}

bool CheckRecorder::has_failure() const
{
  return failure_.has_value();
}

std::optional<RecordFailure> CheckRecorder::take_failure()
{
  const std::optional<RecordFailure> taken = failure_;
  failure_.reset();
  return taken;
}

}  // namespace server
}  // namespace wcs
