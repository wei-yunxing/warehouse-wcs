#!/usr/bin/env bash
# 本机检查脚本：把 docs/08_build_and_run.md 第 7.2、7.3、8 节的检查做成一行命令。
#
# 用法（统一用 bash 调用，在哪个目录、哪个终端运行都可以）：
#   bash tools/run_checks.sh clean <预期提交号>   新克隆的干净构建检查（08 第 8 节）
#   bash tools/run_checks.sh coverage            内核库覆盖率，在当前工作区运行（08 第 7.2 节）
#   bash tools/run_checks.sh sanitizer           Sanitizer 构建，在当前工作区运行（08 第 7.3 节）
#
# 退出码：
#   0  全部通过
#   1  检查没有通过：构建失败、测试失败、汇总报错、C1 或 tools 检查不通过、插桩检查不通过等
#   2  用法错误：子命令不认识、参数缺失或格式不对、不是用 bash 运行
#
# 脚本启动后先用 env -i 重新运行自己，只保留 HOME、基础 PATH 和 LANG：
# 原终端加载过本工作区的 install/setup.bash 时，留下的 ROS 环境变量会让构建混用旧产物。
# 这样也不必先手动进入干净的 shell 再粘贴多行命令。
#
# clean 目前只适用于 M1–M2。M3 起要先把外部场景仓库放进克隆的 src/，届时再扩展这个子命令。

# 用 sh 运行时，后面的 bash 语法会报出难懂的错误，所以先用 POSIX 写法拦下。
if [ -z "$BASH_VERSION" ]; then
  echo "请用 bash 运行：bash tools/run_checks.sh <子命令>" >&2
  exit 2
fi

# 不用 set -e：测试失败后还要继续汇总，各步的退出码在下面逐一判断。
# 不用 set -u：/opt/ros/humble/setup.bash 中引用了未设置的变量，与 set -u 冲突。

if [ "$WCS_CLEAN_ENV" != "1" ]; then
  # 换成绝对路径，重新运行时不受当前目录影响。
  script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P) || exit 1
  exec env -i HOME="$HOME" PATH=/usr/local/bin:/usr/bin:/bin LANG=C.UTF-8 WCS_CLEAN_ENV=1 \
    bash --noprofile --norc "$script_dir/$(basename "${BASH_SOURCE[0]}")" "$@"
fi

# 第二道保险：上面的重新运行一旦被改坏，就会带着原终端的 ROS 环境构建，检查结果不可信。
if [ -n "$ROS_DISTRO" ] || [ -n "$AMENT_PREFIX_PATH" ] || [ -n "$COLCON_PREFIX_PATH" ]; then
  echo "环境不干净，停止检查：以下变量应当为空" >&2
  printf '  ROS_DISTRO=%s\n  AMENT_PREFIX_PATH=%s\n  COLCON_PREFIX_PATH=%s\n' \
    "$ROS_DISTRO" "$AMENT_PREFIX_PATH" "$COLCON_PREFIX_PATH" >&2
  exit 1
fi

usage_error() {
  echo "用法：" >&2
  echo "  bash tools/run_checks.sh clean <预期提交号>   （提交号为 7–40 位小写十六进制）" >&2
  echo "  bash tools/run_checks.sh coverage" >&2
  echo "  bash tools/run_checks.sh sanitizer" >&2
  exit 2
}

# 仓库根目录按脚本自身的位置确定，与从哪个目录运行无关。
repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
if [ ! -f "$repo_root/src/wcs_core/package.xml" ]; then
  printf '找不到 %s/src/wcs_core/package.xml，脚本不在本仓库的 tools/ 下。\n' "$repo_root" >&2
  exit 2
fi

# 测试和汇总的退出码分别判断，任一不为 0 都算失败：只看其中一个时，另一个的失败会被漏掉
# （例如测试全部通过、但结果文件读不出来时，只有 test-result 报错）。
check_test_codes() {
  local test_rc=$1
  local result_rc=$2
  if [ "$test_rc" -ne 0 ] || [ "$result_rc" -ne 0 ]; then
    printf '测试没有通过：colcon test 退出码 %s，colcon test-result 退出码 %s\n' "$test_rc" "$result_rc"
    return 1
  fi
  return 0
}

# 08 第 8 节第二、三步（M1–M2）。
run_clean() {
  local expected=$1

  check_dir=$(mktemp -d /tmp/wcs_clean_check.XXXXXXXX) || return 1
  printf '本次检查目录：%s\n' "$check_dir"

  # 克隆的是仓库当前分支已提交的内容，未提交的修改不在其中：
  # 要确认的正是“只靠已提交的文件能否构建并通过测试”，漏提交的文件会在这里暴露。
  git clone -- "$repo_root" "$check_dir/ws" || return 1
  local head
  head=$(git -C "$check_dir/ws" rev-parse HEAD) || return 1
  case "$head" in
    "$expected"*) ;;
    *)
      printf '提交号不符：预期 %s，克隆得到 %s\n' "$expected" "$head"
      return 1
      ;;
  esac
  git -C "$check_dir/ws" log -1 --oneline

  source /opt/ros/humble/setup.bash || return 1
  cd "$check_dir/ws" || return 1

  # 构建失败时后面各项都没有意义，立即结束。
  if ! colcon build; then
    echo "构建失败"
    return 1
  fi

  # 以下各项失败也继续执行，一次收集全部信息。
  local test_rc result_rc c1_rc flake8_rc pep257_rc unittest_rc
  colcon test --return-code-on-test-failure
  test_rc=$?
  colcon test-result --all --verbose 2>&1 | tee "$check_dir/test_result.txt"
  result_rc=${PIPESTATUS[0]}

  # 警告只统计、不判失败：09 第 2.5 节规定 M7 起才把警告当作错误，在此之前按本机验收记录。
  local warn_count
  if ls log/latest_build/*/stdout_stderr.log > /dev/null 2>&1; then
    warn_count=$(cat log/latest_build/*/stdout_stderr.log | grep -ci warning)
  else
    warn_count="没有找到构建日志"
  fi

  python3 tools/check_transition_coverage.py 2>&1 | tee "$check_dir/c1.txt"
  c1_rc=${PIPESTATUS[0]}

  # tools/ 在所有包之外，colcon test 检查不到，按 09 第 4 节单独运行。
  ament_flake8 tools
  flake8_rc=$?
  ament_pep257 tools
  pep257_rc=$?
  python3 -m unittest discover -s tools 2>&1 | tee "$check_dir/unittest.txt"
  unittest_rc=${PIPESTATUS[0]}

  # 汇总中的各行取自上面保存的输出；找不到时明确写出，不留空。
  local summary_line c1_line ran_line unittest_line
  summary_line=$(grep '^Summary:' "$check_dir/test_result.txt" | tail -n 1)
  c1_line=$(grep '^结论' "$check_dir/c1.txt" | tail -n 1)
  ran_line=$(grep '^Ran ' "$check_dir/unittest.txt" | tail -n 1)
  unittest_line=$(grep -E '^(OK|FAILED)' "$check_dir/unittest.txt" | tail -n 1)

  local failed_items=""
  if [ "$test_rc" -ne 0 ]; then failed_items="$failed_items colcon-test"; fi
  if [ "$result_rc" -ne 0 ]; then failed_items="$failed_items colcon-test-result"; fi
  if [ "$c1_rc" -ne 0 ]; then failed_items="$failed_items C1"; fi
  if [ "$flake8_rc" -ne 0 ]; then failed_items="$failed_items ament_flake8"; fi
  if [ "$pep257_rc" -ne 0 ]; then failed_items="$failed_items ament_pep257"; fi
  if [ "$unittest_rc" -ne 0 ]; then failed_items="$failed_items tools-unittest"; fi

  {
    echo
    echo "===== 干净构建检查汇总 ====="
    printf '提交号：%s\n' "$head"
    echo "构建：通过"
    printf 'colcon test 退出码：%s\n' "$test_rc"
    printf 'colcon test-result 退出码：%s；%s\n' "$result_rc" "${summary_line:-没有 Summary 行}"
    printf '编译警告（含 warning 的行数，只报告）：%s\n' "$warn_count"
    printf 'C1：%s；退出码 %s\n' "${c1_line:-没有结论行}" "$c1_rc"
    printf 'ament_flake8 tools 退出码：%s\n' "$flake8_rc"
    printf 'ament_pep257 tools 退出码：%s\n' "$pep257_rc"
    printf 'tools 单元测试：%s，%s；退出码 %s\n' \
      "${ran_line:-没有 Ran 行}" "${unittest_line:-没有结果行}" "$unittest_rc"
    if [ -z "$failed_items" ]; then
      echo "结论：全部通过"
    else
      printf '结论：不通过，不通过的项：%s\n' "$failed_items"
    fi
  } | tee "$check_dir/summary.txt"

  if [ -n "$failed_items" ]; then
    return 1
  fi
  return 0
}

# 08 第 7.2 节，命令和参数与该节一致。
run_coverage() {
  source /opt/ros/humble/setup.bash || return 1
  cd "$repo_root" || return 1
  local workspace_root
  workspace_root=$(pwd -P)
  rm -rf coverage || return 1
  colcon --log-base coverage/log build \
    --build-base coverage/build --install-base coverage/install \
    --packages-up-to wcs_core \
    --cmake-args -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS=--coverage || return 1
  lcov --capture --initial --directory coverage/build/wcs_core \
    --output-file coverage/base.info || return 1

  local test_rc=0
  local result_rc=0
  colcon --log-base coverage/log test \
    --build-base coverage/build --install-base coverage/install \
    --packages-select wcs_core --return-code-on-test-failure \
    --ctest-args -L '^gtest$' || test_rc=$?
  colcon --log-base coverage/log test-result \
    --test-result-base coverage/build/wcs_core --all || result_rc=$?
  # 测试没有全部通过时，覆盖率数字不能作为证据，不生成报告。
  check_test_codes "$test_rc" "$result_rc" || return 1

  lcov --capture --directory coverage/build/wcs_core \
    --output-file coverage/test.info || return 1
  lcov --add-tracefile coverage/base.info --add-tracefile coverage/test.info \
    --output-file coverage/total.info || return 1
  lcov --extract coverage/total.info \
    "$workspace_root/src/wcs_core/src/*" \
    "$workspace_root/src/wcs_core/include/wcs_core/*" \
    --output-file coverage/wcs_core.info || return 1
  lcov --list coverage/wcs_core.info || return 1
  lcov --summary coverage/wcs_core.info || return 1

  # C1 的退出码 2、3 在这里都算“检查没有通过”，不能当成本脚本的用法错误。
  if ! python3 tools/check_transition_coverage.py --build-dir coverage/build/wcs_core; then
    echo "C1 核对没有通过"
    return 1
  fi
  return 0
}

# 08 第 7.3 节，命令、编译选项和运行选项与该节一致。
run_sanitizer() {
  source /opt/ros/humble/setup.bash || return 1
  cd "$repo_root" || return 1
  rm -rf sanitizer || return 1
  colcon --log-base sanitizer/log build \
    --build-base sanitizer/build --install-base sanitizer/install \
    --packages-up-to wcs_server \
    --cmake-args -DCMAKE_BUILD_TYPE=Debug \
    "-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -O1" || return 1

  # 编译选项没有生效时测试照样通过，所以先确认每个测试程序都链接了两个运行库。
  local pkg test_bins bin libs
  for pkg in wcs_core wcs_server; do
    test_bins=$(find "sanitizer/build/$pkg" -maxdepth 1 -type f -executable -name 'test_*' | sort)
    if [ -z "$test_bins" ]; then echo "没有找到测试程序：$pkg"; return 1; fi
    for bin in $test_bins; do
      libs=$(ldd "$bin")
      grep -q libasan <<< "$libs" || { echo "没有链接 libasan：$bin"; return 1; }
      grep -q libubsan <<< "$libs" || { echo "没有链接 libubsan：$bin"; return 1; }
    done
  done

  export ASAN_OPTIONS=detect_leaks=1:check_initialization_order=1:strict_init_order=1:detect_stack_use_after_return=1
  export UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
  local test_rc=0
  local result_rc=0
  colcon --log-base sanitizer/log test \
    --build-base sanitizer/build --install-base sanitizer/install \
    --packages-select wcs_core wcs_server --return-code-on-test-failure \
    --ctest-args -L '^gtest$' || test_rc=$?
  colcon --log-base sanitizer/log test-result \
    --test-result-base sanitizer/build --all --verbose || result_rc=$?
  check_test_codes "$test_rc" "$result_rc" || return 1

  # wcs_server 编译了却没有运行时，测试和汇总照样通过，所以核对每个测试程序都有结果文件。
  local result_file
  for bin in $(find sanitizer/build/wcs_server -maxdepth 1 -type f -executable -name 'test_*' | sort); do
    result_file="sanitizer/build/wcs_server/test_results/wcs_server/$(basename "$bin").gtest.xml"
    if [ ! -f "$result_file" ]; then echo "没有结果文件：$result_file"; return 1; fi
  done

  if ! python3 tools/check_transition_coverage.py --build-dir sanitizer/build/wcs_core; then
    echo "C1 核对没有通过"
    return 1
  fi
  return 0
}

case "$1" in
  clean)
    if [ "$#" -ne 2 ]; then usage_error; fi
    if ! [[ "$2" =~ ^[0-9a-f]{7,40}$ ]]; then usage_error; fi
    check_dir=""
    run_clean "$2"
    rc=$?
    # 检查目录任何情况下都保留，便于查看原因；由人核对路径后再删除。
    if [ -n "$check_dir" ]; then
      printf '核对后可删除：rm -rf %s\n' "$check_dir"
    fi
    ;;
  coverage)
    if [ "$#" -ne 1 ]; then usage_error; fi
    run_coverage
    rc=$?
    ;;
  sanitizer)
    if [ "$#" -ne 1 ]; then usage_error; fi
    run_sanitizer
    rc=$?
    ;;
  *)
    usage_error
    ;;
esac

if [ "$rc" -eq 0 ]; then
  printf '%s：全部通过\n' "$1"
else
  printf '%s：检查没有通过（退出码 1）\n' "$1"
fi
exit "$rc"
