// mock_nav_server 可执行文件的测试：启动真实进程，核对退出码和输出。

#include <gtest/gtest.h>
#include <sys/wait.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <string>

namespace
{

struct ProcessResult
{
  int exit_code = -1;  // 没有启动或没有正常退出时为 -1
  std::string output;
};

/// 用 shell 运行一条命令，等它结束，收集它的标准输出。
ProcessResult run_command(const std::string & command)
{
  ProcessResult result;
  std::FILE * pipe = popen(command.c_str(), "r");
  if (pipe == nullptr) {
    return result;
  }
  std::array<char, 256> buffer;
  while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
    result.output += buffer.data();
  }
  const int status = pclose(pipe);
  if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  }
  return result;
}

/// 路径由 CMake 传入，加引号以防其中有空格。
std::string server_path()
{
  return "\"" + std::string(MOCK_NAV_SERVER_PATH) + "\"";
}

}  // namespace

// 前两个测试加 timeout 10：进程错误地继续运行时，由 timeout 结束它并返回 124，不留下残余进程。
TEST(MockNavServerProcess, UnknownArgument_ExitsWithError)
{
  // 只留标准错误：先把标准错误接到管道，再丢弃标准输出。
  const ProcessResult result =
    run_command("timeout 10 " + server_path() + " --unknown-option 2>&1 1>/dev/null");
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_NE(result.output.find("--unknown-option"), std::string::npos) << result.output;
}

TEST(MockNavServerProcess, InvalidTravelTime_ExitsWithError)
{
  const ProcessResult result = run_command(
    "timeout 10 " + server_path() + " --ros-args -p travel_time_ms:=0 2>&1");
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_NE(result.output.find("travel_time_ms"), std::string::npos) << result.output;
}

TEST(MockNavServerProcess, InterruptedWhileIdle_ExitsNormally)
{
  const auto started_at = std::chrono::steady_clock::now();
  // 2 秒后发中断信号；再过 10 秒还不退出就强制结束，那时退出码不是 0。
  const ProcessResult result = run_command(
    "timeout --preserve-status -s INT -k 10 2 " + server_path() + " 2>&1");
  EXPECT_EQ(result.exit_code, 0) << result.output;
  // 排除进程没等到信号就自己退出的情形。
  EXPECT_GE(std::chrono::steady_clock::now() - started_at, std::chrono::seconds(2));
  EXPECT_NE(result.output.find("/navigate_to_pose"), std::string::npos) << result.output;
}
