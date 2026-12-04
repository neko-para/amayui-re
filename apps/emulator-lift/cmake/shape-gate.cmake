# ==== 拆分自顶层 CMakeLists.txt 的产品区（纯搬移，无语义改动；依据 .tmp/cmake/map.md §3/§4）====
# =====================================================================================
# ★ A2 形状硬闸（configure 期）："构建形状与输出默认档都是判据面"（AGENTS.md §12.8-3）。
#
#   **搬移**而不是删除既有口径：IR 编译 flags 的硬闸（必须恰好 `-c -O2` / `-c -O2 -flto`；
#   拒 `-O0/-O1/-Os/-Oz/-flto=thin/llc`）仍在生成块里，一条都没放宽；这里补的是**新形状的
#   链接面**，⛔ 不留"只在开发机上对"的形状。★ 2026-12-04 起只有 core DLL 这一种形状
#   （非 DLL 的 OFF 分支已删除）⇒ 只断言这一种。
#
#   ① `emulator-lift-aot-core` 必须是 SHARED、链 app + runtime、链接行带 `-flto`（LTO 档）；
#      8 份 part obj **只**在它里面，两个壳的 source 里一份都没有；两个壳**不链** `-flto`
#      （含 INTERFACE 传递 —— 壳里没有 IR，带上就是又回到"同一批 IR 各 LTO 一遍"）。
#   ② `emulator-lift-app` 仍是 STATIC（§12.8 的测试面 / app-config 都按这个形状链）。
# =====================================================================================
# `out_var` ← `target` 的**有效**链接选项里有没有 `-flto`。
#   ★ 判据是"消费者真的会继承到什么"：自己的 `LINK_OPTIONS` / `INTERFACE_LINK_OPTIONS` +
#     递归每个直接依赖的 `INTERFACE_LINK_OPTIONS` / `INTERFACE_LINK_LIBRARIES`
#     （**不是**依赖自己的 `LINK_LIBRARIES`：SHARED 库的 PRIVATE 依赖不会传给消费者；
#     静态库的 PRIVATE 依赖会以 `$<LINK_ONLY:…>` 出现在 INTERFACE 里，那条正是要跟的）。
function(_lift_target_link_has_flto out_var target)
    set(_found FALSE)
    set(_seen "")
    foreach(_prop LINK_OPTIONS INTERFACE_LINK_OPTIONS)
        get_target_property(_opts "${target}" ${_prop})
        if(_opts)
            foreach(_o IN LISTS _opts)
                if("${_o}" STREQUAL "-flto")
                    set(_found TRUE)
                endif()
            endforeach()
        endif()
    endforeach()
    set(_pending "")
    foreach(_prop LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(_libs "${target}" ${_prop})
        if(_libs)
            foreach(_l IN LISTS _libs)
                string(REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" _l "${_l}")
                if(TARGET "${_l}")
                    list(APPEND _pending "${_l}")
                endif()
            endforeach()
        endif()
    endforeach()
    while(_pending)
        list(POP_FRONT _pending _t)
        if("${_t}" IN_LIST _seen)
            continue()
        endif()
        list(APPEND _seen "${_t}")
        get_target_property(_opts "${_t}" INTERFACE_LINK_OPTIONS)
        if(_opts)
            foreach(_o IN LISTS _opts)
                if("${_o}" STREQUAL "-flto")
                    set(_found TRUE)
                endif()
            endforeach()
        endif()
        get_target_property(_libs "${_t}" INTERFACE_LINK_LIBRARIES)
        if(_libs)
            foreach(_l IN LISTS _libs)
                string(REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" _l "${_l}")
                if(TARGET "${_l}")
                    list(APPEND _pending "${_l}")
                endif()
            endforeach()
        endif()
    endwhile()
    set(${out_var} "${_found}" PARENT_SCOPE)
endfunction()

get_target_property(_lift_app_kind emulator-lift-app TYPE)
if(NOT _lift_app_kind STREQUAL "STATIC_LIBRARY")
    message(FATAL_ERROR
        "AOT shape: emulator-lift-app must stay STATIC (app-config / the test face link it); actual=${_lift_app_kind}")
endif()
list(LENGTH LIFT_AOT_OBJS _lift_obj_count)

get_target_property(_lift_core_kind emulator-lift-aot-core TYPE)
if(NOT _lift_core_kind STREQUAL "SHARED_LIBRARY")
    message(FATAL_ERROR "AOT shape: emulator-lift-aot-core must be SHARED; actual=${_lift_core_kind}")
endif()
get_target_property(_lift_core_libs emulator-lift-aot-core LINK_LIBRARIES)
foreach(_need IN ITEMS emulator-lift-app emulator-lift-runtime)
    # app 是 `$<LINK_LIBRARY:WHOLE_ARCHIVE,emulator-lift-app>` 形式 ⇒ 用子串判（不是 list 成员）。
    string(FIND "${_lift_core_libs}" "${_need}" _need_at)
    if(_need_at EQUAL -1)
        message(FATAL_ERROR
            "AOT shape: emulator-lift-aot-core must link ${_need} (one LTO covers IR + app + runtime);"
            " actual LINK_LIBRARIES=`${_lift_core_libs}`")
    endif()
endforeach()
if(LIFT_AOT_LTO)
    get_target_property(_lift_core_link_opts emulator-lift-aot-core LINK_OPTIONS)
    list(FIND _lift_core_link_opts "-flto" _lift_core_flto_at)
    if(_lift_core_flto_at EQUAL -1)
        message(FATAL_ERROR
            "AOT shape: with LIFT_AOT_LTO=ON, the AOT core DLL link line must carry `-flto`"
            " (the 8 part objs + lift_abi.cpp are bitcode); actual LINK_OPTIONS=`${_lift_core_link_opts}`")
    endif()
    foreach(_shell IN ITEMS emulator-lift-aot emulator-lift-gui)
        _lift_target_link_has_flto(_lift_shell_flto "${_shell}")
        if(_lift_shell_flto)
            message(FATAL_ERROR
                "AOT shape: thin shell ${_shell} must NOT link with `-flto`"
                " (there is no IR in the shell; `-flto` there = the same AOT batch LTO'd twice)")
        endif()
    endforeach()
endif()
foreach(_shell IN ITEMS emulator-lift-aot emulator-lift-gui)
    get_target_property(_lift_shell_libs "${_shell}" LINK_LIBRARIES)
    list(FIND _lift_shell_libs "emulator-lift-app" _lift_app_at)
    if(NOT _lift_app_at EQUAL -1)
        message(FATAL_ERROR
            "AOT shape: thin shell ${_shell} must not link emulator-lift-app (that would statically"
            " put a second copy of app/runtime next to the DLL); actual LINK_LIBRARIES=`${_lift_shell_libs}`")
    endif()
endforeach()
# 8 份 part obj：只在 DLL；两个壳一份都不许有。
get_target_property(_lift_core_srcs emulator-lift-aot-core SOURCES)
get_target_property(_lift_aot_srcs emulator-lift-aot SOURCES)
get_target_property(_lift_gui_srcs emulator-lift-gui SOURCES)
foreach(_obj IN LISTS LIFT_AOT_OBJS)
    list(FIND _lift_core_srcs "${_obj}" _in_core)
    list(FIND _lift_aot_srcs "${_obj}" _in_aot)
    list(FIND _lift_gui_srcs "${_obj}" _in_gui)
    if(_in_core EQUAL -1)
        message(FATAL_ERROR
            "AOT shape: generated part obj `${_obj}` is not a source of emulator-lift-aot-core")
    endif()
    if(NOT _in_aot EQUAL -1 OR NOT _in_gui EQUAL -1)
        message(FATAL_ERROR
            "AOT shape: generated part obj `${_obj}` must not be a source of the thin shells")
    endif()
endforeach()
message(STATUS
    "AOT shape: IR (${_lift_obj_count} part objs) + app + runtime -> emulator-lift-aot-core.dll; thin shells import runApp only")
