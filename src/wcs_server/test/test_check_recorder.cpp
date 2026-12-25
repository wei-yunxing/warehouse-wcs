// 核对日志入口的测试：转交记录，锁存第一次写入失败（04 第 4.6 节第 6 项）。

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

#include "wcs_server/check_log_encoding.hpp"
#include "wcs_server/check_log_records.hpp"
#include "wcs_server/check_recorder.hpp"

using wcs::server::CheckLogRecord;
using wcs::server::CheckRecorder;
using wcs::server::LoggedCommand;
using wcs::server::LoggedStage;
using wcs::server::RecordFailure;
using wcs::server::encode_record;
using wcs::server::make_goal_response_record;
using wcs::server::make_send_stage_record;

namespace
{

const char * const NAV_OP = "ORD-000001-01-NAV_SOURCE";
const char * const LOAD_OP = "ORD-000002-02-LOAD";

const CheckLogRecord STAGE =
  make_send_stage_record(NAV_OP, LoggedCommand::SEND_NAV, LoggedStage::CALLED);
const CheckLogRecord RESPONSE = make_goal_response_record(LOAD_OP, true);

/// 编码成一行再比较，记录的种类和每个字段都核对到。
std::string to_line(const CheckLogRecord & record)
{
  return encode_record(1, 0, "", record.kind, record.fields);
}

/// 假写入器：记下收到的记录，按 is_ok 返回。
struct FakeWriter
{
  bool is_ok = true;
  std::vector<std::string> lines;
  CheckRecorder recorder{[this](const CheckLogRecord & record) {
      lines.push_back(to_line(record));
      return is_ok;
    }};
};

}  // namespace

TEST(CheckRecorder, WriteOk_PassedOnUnchanged)
{
  FakeWriter writer;

  EXPECT_TRUE(writer.recorder.write(STAGE, NAV_OP));
  EXPECT_TRUE(writer.recorder.write(RESPONSE, LOAD_OP));

  EXPECT_EQ(writer.lines, (std::vector<std::string>{to_line(STAGE), to_line(RESPONSE)}));
  EXPECT_FALSE(writer.recorder.take_failure().has_value());
}

TEST(CheckRecorder, FirstFailure_LatchedAndWriterNotCalledAgain)
{
  FakeWriter writer;
  EXPECT_TRUE(writer.recorder.write(RESPONSE, LOAD_OP));
  EXPECT_FALSE(writer.recorder.has_failure());
  writer.is_ok = false;

  EXPECT_FALSE(writer.recorder.write(STAGE, NAV_OP));
  EXPECT_TRUE(writer.recorder.has_failure());
  // 写入器恢复正常也不再写：日志已经有缺口。
  writer.is_ok = true;
  EXPECT_FALSE(writer.recorder.write(RESPONSE, LOAD_OP));

  EXPECT_EQ(writer.lines, (std::vector<std::string>{to_line(RESPONSE), to_line(STAGE)}));
  const std::optional<RecordFailure> failure = writer.recorder.take_failure();
  ASSERT_TRUE(failure.has_value());
  EXPECT_EQ(failure.value().kind, "SEND_STAGE");
  EXPECT_EQ(failure.value().op_id, NAV_OP);
}

TEST(CheckRecorder, FailureTaken_OnlyOnceAndStillNotWriting)
{
  FakeWriter writer;
  writer.is_ok = false;
  writer.recorder.write(STAGE, NAV_OP);
  EXPECT_TRUE(writer.recorder.take_failure().has_value());
  EXPECT_FALSE(writer.recorder.has_failure());
  EXPECT_FALSE(writer.recorder.take_failure().has_value());
  writer.is_ok = true;

  EXPECT_FALSE(writer.recorder.write(RESPONSE, LOAD_OP));

  EXPECT_EQ(writer.lines.size(), 1u);
  EXPECT_FALSE(writer.recorder.take_failure().has_value());
}
