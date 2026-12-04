# ==== 拆分自顶层 CMakeLists.txt 的产品区（纯搬移，无语义改动；依据 .tmp/cmake/map.md §3/§4）====
# =====================================================================================
# 警告即错误（**唯一实现 + 唯一施加函数**：业务 target 与测试用同一份）
# ★ 为什么按**驱动**分档，⛔ 不能写一行 `-Wall -Wextra -Werror` 了事（2026-11-04 实测 + 用户确认）：
#   mac 侧那批**更强的警告**是靠 GNU 驱动的 `-Wall -Wextra` 表达的；而 **clang-cl 把 `-Wall`
#   当 MSVC 的 `/Wall`**，那等于 `-Weverything`（`-Wc++98-compat` / `-Wold-style-cast` /
#   `-Wdeprecated-declarations` 全开）⇒ 同一行 flag 在 Windows 上把整棵树编挂。
# ★ 于是：MSVC 口径（`cl` 与 `clang-cl`）用 `/W4 /WX`（等价档，且 `/WX` 是真的"警告即错误"，
#   不像 `-Werror` 会被 `cl` 当 D9002 静默忽略）；GNU 口径仍 `-Wall -Wextra -Werror`。
#   ⛔ 不要为了"能编过"把 `-WX` / `-Werror` 删掉 —— 那会让 `chore: enable werror` 的意图归零。
# ★ **unused 系列不作判据**（2026-11-19 用户裁决，业务 target 与测试**同一口径**）：
#   "未使用的函数 / 形参 / 变量"不是缺陷（夹具常用同一个签名、留着手工调试的辅助函数；
#   实例：`src/ui/script_quickjs.cpp` 的 `asciiFold`）⇒ 显式放行整个 unused 家族。
#   ⛔ 不要为了消这类警告去删 / 改业务代码；⛔ 也不要顺手放宽别的警告。
# ★ 施加点：`emulator-lift-runtime`（STATIC，定义处直接调）+
#   文件末尾的循环（本目录所有 `lift-*` / `emulator-lift-*` 可执行文件 ⇒ 产品与测试一视同仁，
#   新加 target / 新加用例不会漏）。
# ★ ⛔ 不用目录级 `add_compile_options`：目录属性会继承进子目录，而
#   `add_subdirectory(third_party/quickjs-ng)` 在本文件下半段 —— vendored C 不是我们的代码
#   （实测：给它加这一档 = 78 个错误）。
# ★ `_CRT_SECURE_NO_WARNINGS`：`getenv` / `fopen` 这类**可移植**用法在 MSVC 里被标成 deprecated；
#   这不是本仓要治的问题，显式关掉比逐个加 pragma 干净。
# =====================================================================================
function(lift_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /permissive-)
        # MSVC 的 unused 系列：C4100 未引用形参 / C4101 未引用局部变量 /
        # C4189 局部变量已初始化但未使用 / C4505 未引用局部函数。
        target_compile_options(${target} PRIVATE /wd4100 /wd4101 /wd4189 /wd4505)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            # clang-cl 认 GNU 形态的 `-Wno-*`；它另有两条 unused 告警是 `/wd` 关不掉的
            # （lambda capture / private field）。
            target_compile_options(${target} PRIVATE
                -Wno-unused-variable -Wno-unused-const-variable -Wno-unused-function
                -Wno-unused-parameter -Wno-unused-but-set-variable
                -Wno-unused-lambda-capture -Wno-unused-private-field)
        endif()
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        # GCC 认前五条；后两条是 clang 独有的（GCC 没有对应告警，也不认这些 flag ⇒ 不加）。
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror
            -Wno-unused-variable -Wno-unused-const-variable -Wno-unused-function
            -Wno-unused-parameter -Wno-unused-but-set-variable)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(${target} PRIVATE -Wno-unused-lambda-capture
                -Wno-unused-private-field)
        endif()
    endif()
endfunction()
