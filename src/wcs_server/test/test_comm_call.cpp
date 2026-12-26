// 把通信异常转成返回值的测试（04 第 4.5 节“通信异常的范围”）。

#include <gtest/gtest.h>

#include <functional>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#include "wcs_server/comm_call.hpp"
#include "wcs_server/device_drivers.hpp"
#include "wcs_server/operation_records.hpp"

using wcs::server::LogLevel;
using wcs::server::run_send_call;
using wcs::server::run_server_check;
using wcs::server::SendCall;
using wcs::server::ServerCheck;
using wcs::server::WriteLog;

namespace
{

class CommCall : public ::testing::Test
{
protected:
  ServerCheck check(const std::function<bool()> & call)
  {
    return run_server_check(
      call, "检查车辆 amr_1", [this](const WriteLog & log) {logs_.push_back(log);});
  }

  SendCall send(const std::function<void()> & call)
  {
    return run_send_call(
      call,
      [this]() {
        context_query_count_ += 1;
        return is_context_valid_;
      },
      "发送操作 op_1", [this](const WriteLog & log) {logs_.push_back(log);});
  }

  /// 恰好写了一条 INFO 日志，全文为 text。
  void expect_single_log(const std::string & text)
  {
    ASSERT_EQ(logs_.size(), 1u);
    EXPECT_EQ(logs_[0].level, LogLevel::INFO);
    EXPECT_EQ(logs_[0].text, text);
  }

  bool is_context_valid_ = true;
  int context_query_count_ = 0;
  std::vector<WriteLog> logs_;
};

}  // namespace

TEST_F(CommCall, CheckReturns_ReadyOrNotReady)
{
  EXPECT_EQ(check([]() {return true;}), ServerCheck::READY);
  EXPECT_EQ(check([]() {return false;}), ServerCheck::NOT_READY);
  EXPECT_TRUE(logs_.empty());
}

TEST_F(CommCall, CheckThrowsStandardException_CheckFailedWithLog)
{
  EXPECT_EQ(
    check([]() -> bool {throw std::runtime_error("REASON-1");}), ServerCheck::CHECK_FAILED);
  expect_single_log("检查车辆 amr_1报错：REASON-1");
}

TEST_F(CommCall, CheckThrowsBadAlloc_Rethrown)
{
  EXPECT_THROW(check([]() -> bool {throw std::bad_alloc();}), std::bad_alloc);
  EXPECT_TRUE(logs_.empty());
}

// 派生类型按原来的类型抛出，不会变成 std::bad_alloc。
TEST_F(CommCall, CheckThrowsDerivedBadAlloc_Rethrown)
{
  EXPECT_THROW(
    check([]() -> bool {throw std::bad_array_new_length();}), std::bad_array_new_length);
  EXPECT_TRUE(logs_.empty());
}

TEST_F(CommCall, CheckThrowsNonStandard_Rethrown)
{
  EXPECT_THROW(check([]() -> bool {throw 7;}), int);
  EXPECT_TRUE(logs_.empty());
}

TEST_F(CommCall, SendReturns_Called)
{
  int call_count = 0;
  EXPECT_EQ(send([&call_count]() {call_count += 1;}), SendCall::CALLED);
  EXPECT_EQ(call_count, 1);
  EXPECT_TRUE(logs_.empty());
}

// 上下文失效本身不算报错：调用正常返回时照实记为 CALLED，由外壳在下一个检查点发现。
TEST_F(CommCall, SendReturnsWithInvalidContext_StillCalled)
{
  is_context_valid_ = false;
  EXPECT_EQ(send([]() {}), SendCall::CALLED);
  EXPECT_EQ(context_query_count_, 0);
  EXPECT_TRUE(logs_.empty());
}

TEST_F(CommCall, SendThrowsStandardException_CallFailedWithLog)
{
  EXPECT_EQ(send([]() {throw std::runtime_error("REASON-2");}), SendCall::CALL_FAILED);
  EXPECT_EQ(context_query_count_, 1);
  expect_single_log("发送操作 op_1报错：REASON-2");
}

TEST_F(CommCall, SendThrowsWithInvalidContext_ContextClosedWithLog)
{
  is_context_valid_ = false;
  EXPECT_EQ(send([]() {throw std::runtime_error("REASON-3");}), SendCall::CONTEXT_CLOSED);
  expect_single_log("发送操作 op_1报错：REASON-3");
}

// 上下文在调用过程中失效：以报错之后查到的为准，不用调用之前的。
TEST_F(CommCall, ContextLostDuringSend_ContextClosed)
{
  const auto lose_context = [this]() {
      is_context_valid_ = false;
      throw std::runtime_error("REASON-4");
    };
  EXPECT_EQ(send(lose_context), SendCall::CONTEXT_CLOSED);
  expect_single_log("发送操作 op_1报错：REASON-4");
}

// 内部错误不因上下文失效而改算通信异常。
TEST_F(CommCall, SendThrowsBadAlloc_Rethrown)
{
  for (const bool is_valid : {true, false}) {
    is_context_valid_ = is_valid;
    EXPECT_THROW(send([]() {throw std::bad_alloc();}), std::bad_alloc) << is_valid;
  }
  EXPECT_TRUE(logs_.empty());
}

TEST_F(CommCall, SendThrowsDerivedBadAlloc_Rethrown)
{
  EXPECT_THROW(send([]() {throw std::bad_array_new_length();}), std::bad_array_new_length);
  EXPECT_TRUE(logs_.empty());
}

TEST_F(CommCall, SendThrowsNonStandard_Rethrown)
{
  EXPECT_THROW(send([]() {throw 7;}), int);
  EXPECT_TRUE(logs_.empty());
}
