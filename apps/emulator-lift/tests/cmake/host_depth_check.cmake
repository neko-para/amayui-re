# I6 宿主 call 深度守卫的**loud stop**判据（CTest `lift-aot-host-depth` 的被测入口）。
#
# 为什么由 `cmake -P` 起子进程：越限时 `lift_tick` 直接 `std::_Exit(70)`（`runtime/host_depth.h`：
# 那一刻生成代码还在跑，"等到能优雅停"本身就是溢出窗口）⇒ 进程内没法断言退出码与 stderr。
#
# 判据（两条都要过）：
#   ① `lift-host-depth`（无参）= 进程内 API 口径的断言，退出码 0；
#   ② `lift-host-depth --trigger` = 真实递归 + **真实 `lift_tick` 探针**越过 32 KiB 上限 ⇒
#      退出码 = 70，且 stderr 有**一次性**诊断行，点名 `host-call-depth` / `depth=` / `limit=` / `EA=`。
#      ⛔ 只判退出码不够（"整体非 0"可能是别的崩溃）⇒ 四个子串都要求。
if(NOT DEFINED FIXTURE)
  message(FATAL_ERROR "host_depth_check.cmake: FIXTURE is required")
endif()

execute_process(
  COMMAND "${FIXTURE}"
  RESULT_VARIABLE rc_api
  OUTPUT_VARIABLE out_api
  ERROR_VARIABLE err_api)
if(NOT rc_api EQUAL 0)
  message(FATAL_ERROR "lift-aot-host-depth: API checks failed (exit ${rc_api})\n--- stdout ---\n${out_api}\n--- stderr ---\n${err_api}")
endif()

execute_process(
  COMMAND "${FIXTURE}" --trigger
  RESULT_VARIABLE rc_trig
  OUTPUT_VARIABLE out_trig
  ERROR_VARIABLE err_trig)
if(NOT rc_trig EQUAL 70)
  message(FATAL_ERROR "lift-aot-host-depth: --trigger must exit 70 (loud host-call-depth stop), got ${rc_trig}\n--- stdout ---\n${out_trig}\n--- stderr ---\n${err_trig}")
endif()
foreach(_needle "host-call-depth" "depth=" "limit=" "EA=")
  string(FIND "${err_trig}" "${_needle}" _pos)
  if(_pos EQUAL -1)
    message(FATAL_ERROR "lift-aot-host-depth: 诊断行缺 `" "${_needle}" "`（一次性点名 depth / EA / limit 是判据）\n--- stderr ---\n${err_trig}")
  endif()
endforeach()

message(STATUS "lift-aot-host-depth: API checks ok · overflow => exit 70 + 一行点名 depth/EA/limit")
message(STATUS "  trigger stderr: ${err_trig}")
