# 🐞S3 pnpm verify 红 2 条：cmake-test-entry 的解析器不认识 CMake 脚本型 add_test（lift-aot-host-depth）

- id: REQ-01M8S7953GBQG8ZGH63BCEGQY6
- type: bug
- status: done
- parent: REQ-01M7JHSCSEX4Q58YPY462RNJQW
- verify: tools/test/cmake-test-entry.test.mjs#CMakeLists 的每条 add_test / add_executable 都被解析到（解析器不静默漏条）
- repro: tools/test/cmake-test-entry.test.mjs#scriptEntryEvidence
- severity: S3
- tags: [emulator-lift, tooling]

## 一句话

`pnpm verify` 红 2 条：`tools/test/cmake-test-entry.test.mjs` 的解析器只认 `add_test(... COMMAND <可执行 target>)`，
碰到 **CMake 脚本型**用例 `COMMAND ${CMAKE_COMMAND} -DFIXTURE=$<TARGET_FILE:X> -P <脚本>` 就判"解析不了"。

## 复现（2026-12-02 / win32 / HEAD `cf4153e`）

- `pnpm verify` ⇒ **exit 1，450 tests / 446 pass / 2 fail / 2 skip**。红的都是 `cmake-test-entry`：
  1. 「CMakeLists 的每条 add_test / add_executable 都被解析到（解析器不静默漏条）」⇒
     `add_test \`lift-aot-host-depth\` 的 COMMAND target \`${CMAKE_COMMAND}\` 没有 add_executable 源文件映射（解析不了 ⇒ 守卫无法判定）`
  2. 「没有 flag 的 add_test 与源文件里的用例名对得上（或落在显式例外表里且证据仍在）」⇒
     `add_test \`lift-aot-host-depth\`（target \`${CMAKE_COMMAND}\`）：源文件  里没有 main(`
- **不是 win32 特有**：判据是纯文本读 `CMakeLists.txt`，与 OS/盘符无关 ⇒ mac 上同一 HEAD 也会红（`CTX.md` 从未记过 `pnpm verify`）。

## 归因（已证明）

- `apps/emulator-lift/CMakeLists.txt` 里（`if(LIFT_AOT_HOST_DEPTH_GUARD)` 内 ⇒ assets 档）：
  ```cmake
  add_test(NAME lift-aot-host-depth COMMAND ${CMAKE_COMMAND}
           -DFIXTURE=$<TARGET_FILE:lift-host-depth>
           -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/host_depth_check.cmake")
  ```
  由 `c8217aa` 引入（本单是它的**门禁欠账**，不是它业务上的错）。
- 判定 = **解析器漏型**，不是注册方式违约：
  ① 两条判据防的是"解析不了 / 空壳用例 ctest 照样绿"，文本里从没写"COMMAND 必须是 target"；
  ② 全仓 `add_test` 里只有这一条用 `${CMAKE_COMMAND}`（另有 3 处 `-P` 都在 `add_custom_command`）；
  ③ 这条用例的判据（子进程 `std::_Exit(70)` 的**退出码 + stderr 四个子串**）**搬不进进程内** ⇒ 不能照 2026-11-16
     `lift_aot_split.cmake` 那样"把判据搬进被测试的二进制"。

## 修法（已落，只改 `tools/test/cmake-test-entry.test.mjs`）

- 新增 `scriptEntryEvidence()`：为脚本型条目建**等价证据链**（四条，缺一条红）：
  ① `-P` 后的脚本展开后**在盘上存在**（含未展开的 `${…}`/`$<…>` ⇒ 直接报"无法确认"）；
  ② 至少一个 `-D<名>=$<TARGET_FILE:<target>>`（否则没有"断言了哪个 target"这条链）；
  ③ 该 `<target>` 必须是**已注册的 `add_executable`**；
  ④ 该 `<名>` 必须在脚本正文（**去掉 CMake 注释后**）被引用。
- 两条原判据的语义一个字没松：解析不了 ⇒ 红（不是 skip）；例外表未被碰过（脚本条目在查表**之前** `continue`）。

## 判据 / 未做

- 判据 = `node --test tools/test/cmake-test-entry.test.mjs` 3/3 + `pnpm verify` exit 0（448 pass / 2 skip）。
- 负控（独立复审者做的，三处只破坏一处）：脚本不在盘上 / target 未注册 / `-D` 变量在脚本里没人读 ⇒ 都是 **exit 1 + 点名**。
- 变异条目：`mutate-check` 的 `lift-host-depth-typo`（脚本型 target 改成未注册 ⇒ 解析器必须点名并红），已实测红。
- 未做（已知残留弱点，登记不修）：第 ④ 条是 `String.includes` 子串匹配 —— 若将来 `-D` 的变量名极短（如 `D`）或只出现在字符串里，
  这条会接近恒真。当前 `FIXTURE` 在脚本里真引用三次，无影响；要收紧得解析 CMake 语法，代价远超收益。
