# ==== 拆分自顶层 CMakeLists.txt 的产品区（纯搬移，无语义改动；依据 .tmp/cmake/map.md §3/§4）====
# =====================================================================================
# ★ A2 · `emulator-lift-aot-core`（SHARED）：**唯一一份** AOT LTO 的落点。
#
#   组成 = 8 份 `lift_aot.part*.obj`（IR，bitcode）+ `emulator-lift-app`（`runApp` 与装配）+
#   `emulator-lift-runtime`（含 `lift_abi.cpp`）。★ `lift_abi.cpp` 必须和 8 个 part 在**同一个
#   链接**里：那 13 个 ABI 符号（`lift_tick` / `lift_note_write` / …）只有在同一趟 LTO 里才会被
#   内联进 lifted 代码 —— win32 的 `-9.25%` 窗口收益全靠这一条（AGENTS.md §12.8；读数
#   `docs/03-emulator/aot-lto-evaluation.md` §12）。⇒ ⛔ 不许把它拆成"exe 一份 + DLL 一份"。
#
#   ★ 导出面**只有** `lift::aot::runApp`（`aot_app.h` 的 `LIFT_CORE_API`）：壳从 import lib 只导入
#     这一个符号（+ CRT / SDL）。⛔ 不要顺手导出别的符号。
#   ★ 壳的链接行必须**没有** `-flto`（下面 configure 期硬闸断言）：壳里没有 IR，带了就是又回到
#     "同一批 IR 各 LTO 一遍"。
#   ★ 资源 / 图标：两个 exe 各自的 `.rc`（`lift_apply_win_resources`）**原样保留**；DLL 不挂 RC
#     （⛔ 不改单 PE，CLI 的 VERSIONINFO 与 GUI 的图标都留在各自的壳上）。
# =====================================================================================
if(LIFT_AOT_OBJS)
    add_library(emulator-lift-aot-core SHARED ${LIFT_AOT_OBJS})
else()
    # 替身（缺 clang / 执行源 / closure.txt）：仍产出 DLL，运行期由 `runApp` 响亮报告
    # "没有生成物"并 exit 1（与今天 stub 分支的处置同一套；⛔ 不静默跑成空壳）。
    file(WRITE "${LIFT_AOT_DIR}/lift_aot_stub.cpp"
         "// generated stub: no AOT IR in this tree (see CMakeLists.txt stub branch)\n")
    add_library(emulator-lift-aot-core SHARED "${LIFT_AOT_DIR}/lift_aot_stub.cpp")
endif()
# ★ 只有 EXTERNAL_OBJECT / 无 C++ TU 的 SHARED 库：链接语言必须显式给（否则 CMake 判不出）。
set_target_properties(emulator-lift-aot-core PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(emulator-lift-aot-core PRIVATE
    # ★ WHOLE_ARCHIVE 不是"多拉点代码"，是**导出面的必要条件**：`runApp` 的定义在
    #   `emulator-lift-app`（STATIC）的成员 `aot_app.cpp.obj` 里，而
    #   `__declspec(dllexport)` 落成该对象里的 `.drectve /EXPORT:` 指令；静态库成员只有在
    #   **被符号引用**时才会被链接器拉进来、才轮得到处理它的 `.drectve` ⇒ 普通静态链接下
    #   DLL 的 export table 是空的（实测：`emulator-lift-aot-core.dll` 870,400 B /
    #   `.text` 613,318 B / `lift_cc_*` 0 个；壳报 `undefined symbol runApp`）。
    #   WHOLE_ARCHIVE 把 app 的成员全部当输入对象 ⇒ 导出指令被处理。
    #   ⚠ 这些成员本来就是 runApp 的全部依赖（`aot_host` / `aot_dispatch` / `aot_run` / …），
    #     不会多出第二份语义；`/opt:ref` 仍会丢掉未被引用的段。
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,emulator-lift-app>"
    emulator-lift-runtime)
# 定义处 dllexport；消费者（两个壳）经 INTERFACE 自动拿 dllimport。
# ⚠ `runApp` 的**定义**在 `src/aot/aot_app.cpp` ⇒ 那个 TU 属于 `emulator-lift-app`（STATIC）。
#   `__declspec(dllexport)` 是编译期属性：**编 aot_app.cpp 的那个 target** 必须看到
#   `LIFT_CORE_EXPORTS`（DLL target 自己没有 TU，给它加定义不起作用）。app 在这个形状里
#   **只**被 DLL 链接（壳不再链它）⇒ 不会把 dllexport 带进别的模块。
target_compile_definitions(emulator-lift-app PRIVATE LIFT_CORE_EXPORTS)
target_compile_definitions(emulator-lift-aot-core INTERFACE LIFT_CORE_IMPORT)
# 壳的源码要 include `aot/aot_app.h` / `ui/config_ui.h`（都在 `src/` 下）。DLL 建立之前，
# 这个 include dir 是从 `emulator-lift-app`（PUBLIC runtime ⇒ PUBLIC src）来的；壳不再
# 链 app ⇒ 由 DLL 的 PUBLIC 头目录提供（与 `emulator-lift-core` / runtime 同一口径）。
target_include_directories(emulator-lift-aot-core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    # clang-cl 也走这一支：`/MAP` / `/STACK` 交给 lld-link。/debug 沿用 RelWithDebInfo
    # （PDB 与 MAP 都落在 preset 的 binaryDir = `out/`）。
    target_link_options(emulator-lift-aot-core PRIVATE
        "/MAP:${CMAKE_CURRENT_BINARY_DIR}/emulator-lift-aot-core.map"
        # ★ 与薄 exe 同一条理由（S7/D53）：lifted 代码在**调用线程**的栈上跑，32 MB 只是
        #   地址预留（按需提交）。线程栈来自主 exe 的 PE 头 ⇒ 壳的 `/STACK` 不能删；
        #   这里保留同一档是为了 DLL 自身入口 / 将来宿主嵌入时口径一致（⛔ 不是语义改动）。
        "/STACK:33554432")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    # 驱动语法差异与两个壳同口径（Apple ld64 只认小写 `-map`）。
    if(APPLE)
        target_link_options(emulator-lift-aot-core PRIVATE
            "-Wl,-map,${CMAKE_CURRENT_BINARY_DIR}/emulator-lift-aot-core.map")
    else()
        target_link_options(emulator-lift-aot-core PRIVATE
            "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/emulator-lift-aot-core.map")
    endif()
endif()
# 薄壳：只导入 `runApp`（import lib 由 CMake 生成）。⛔ 不再链 `emulator-lift-app`
# （否则 app + runtime 又被静态链进 exe = 两份代码 / 两份状态）。
target_link_libraries(emulator-lift-aot PRIVATE emulator-lift-aot-core)
# ★ vcpkg 的 applocal：`SHARED` target 由 toolchain（`add_library` 包装）自动加 POST_BUILD
#   `vcpkg z-applocal --target-binary=$<TARGET_FILE:...>`，与两个 exe 同一份写法 ⇒ DLL 的
#   vcpkg 依赖（SDL3 / freetype / Zydis / …）也落在 DLL 旁边（否则薄壳首次启动
#   `0xC0000135`）。⛔ 不另写第二条 z-applocal（会跑两遍）；核对方式：
#   `ninja -t commands emulator-lift-aot-core` 里必须有那一行（实测见 impl-report）。


# =====================================================================================
# ★ LTO 档：运行库一侧的接线（⛔ 只在 `LIFT_AOT_LTO=ON` 时执行；OFF 档一行都不加）。
#
#   为什么必须单独接线：只给 8 份 `.ll` 加 `-flto` 时，链接器只看得到**这 8 份**的 IR ⇒
#   能内联跨 part 的 `lift_cc_*`，但看不到 `lift_tick` / `lift_note_write` / `lift_dyn`
#   （它们在 `src/runtime/lift_abi.cpp`，是另一个 TU，且被静态库 `emulator-lift-runtime`
#   收着）。要让它们进 LTO，那个 TU 必须也是 bitcode；要连 shim 一起内联，整个库都必须
#   是 bitcode（`LIFT_AOT_LTO_RUNTIME`，默认 OFF）。
#   ⚠ `-flto` 在**链接行**：一旦链进去的静态库成员里有 bitcode，ld64 / ld.lld 不加它就不跑 LTO 后端 ⇒
#     这里用 `INTERFACE` 让所有链 `emulator-lift-runtime` 的 target（测试 exe / AOT 臂 /
#     `LIFT_S7_IAT=ON` 时的 `emulator-lift-gen`）
#     自动继承。**lld-link 相反**：它自动识别 bitcode 跑 LTO，`-flto` 只会打一条
#     `warning: ignoring unknown argument '-flto'`（warning，不是 error）并忽略 —— 保留它是无害的、
#     也是 mac / Linux 需要的形状，⛔ 不要按平台收窄（那会改动已被实测的形状而没有收益）。
#   ⚠ Linux（ld.lld）未验证；显式 `-DLIFT_AOT_LTO=ON` 属未验证路径 ⇒ 只告警，不拦
#     （硬闸仍按 ON 档断言 `-c -O2 -flto`）。
# =====================================================================================
if(LIFT_AOT_LTO)
    if(NOT APPLE AND NOT WIN32)
        message(WARNING
            "LIFT_AOT_LTO=ON is UNVERIFIED on Linux (ld.lld): linking will very likely fail."
            "the default profile only enables it on mac / win32; continuing because you asked for it explicitly.")
    endif()
    if(LIFT_AOT_LTO_ABI)
        # ★ win32 的结构性障碍与修正（2026-11-18，读数见 `docs/03-emulator/aot-lto-evaluation.md` §12）：
        #   RelWithDebInfo 的 MSVC 默认 flags 带 `/Ob1`（"只内联标了 inline 的函数"），clang-cl 把它落成
        #   函数级 **`noinline`** ⇒ `lift_tick` / `lift_note_write` / `lift_dyn` 的 IR 定义带 `noinline`，
        #   LTO **结构上**内联不了它们（实测：104,750 条 `lift_tick` 调用一条没少、窗口反而 +2.75%）。
        #   `/Ob2` 追加在 `-flto` 之后（clang-cl 后 `/Ob` 覆盖前 `/Ob`，3 行小文件验过）⇒ `noinline` 消失、
        #   tick/note 调用归零、`__text` −3.70%、窗口中位 −9.25%。**只 WIN32 加**：clang 不认 `/Ob` 系列。
        if(WIN32)
            set(_LIFT_AOT_ABI_COMPILE_OPTS "-flto;/Ob2")
        else()
            set(_LIFT_AOT_ABI_COMPILE_OPTS "-flto")
        endif()
        set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/lift_abi.cpp"
            PROPERTIES COMPILE_OPTIONS "${_LIFT_AOT_ABI_COMPILE_OPTS}")
    endif()
    if(LIFT_AOT_LTO_RUNTIME)
        # ★ "整个 runtime" 现在 = `emulator-lift-runtime` + `emulator-lift-core`（core 是它的一部分）。
        target_compile_options(emulator-lift-runtime PRIVATE -flto)
        target_compile_options(emulator-lift-core PRIVATE -flto)
        # core 里出现 bitcode ⇒ 直接链 core 的 target（默认档的 `emulator-lift-gen`）也要 `-flto`。
        target_link_options(emulator-lift-core INTERFACE -flto)
    endif()
    if(LIFT_AOT_LTO_ABI OR LIFT_AOT_LTO_RUNTIME)
        # 运行库里出现 bitcode ⇒ 每个链它的 target 的链接行都要 `-flto`。
        target_link_options(emulator-lift-runtime INTERFACE -flto)
    endif()
    # ★ `-flto` 只能出现在**有 IR 的那一侧**：core DLL 带它（8 份 part + `lift_abi.cpp` 都在里面）；
    #   壳里没有 IR，⛔ 不许带（带上就是又回到"同一批 IR 各 LTO 一遍"；下面 configure 期硬闸断言）。
    target_link_options(emulator-lift-aot-core PRIVATE -flto)
    message(STATUS
        "LIFT_AOT_LTO: ON (ABI=${LIFT_AOT_LTO_ABI} RUNTIME=${LIFT_AOT_LTO_RUNTIME}; shape=${LIFT_AOT_SHAPE})")
endif()
