# 可复用函数：只定义 function，不建 target、不算路径。调用点在各自的 CMakeLists 里。

# ---- 警告即错误（业务 target 与测试用同一份实现）-------------------------------------
# MSVC 口径（cl 与 clang-cl）用 /W4 /WX（clang-cl 把 -Wall 当 /Wall = -Weverything）；
# GNU 口径用 -Wall -Wextra -Werror。unused 家族按裁决整体放行。
# ⛔ 不用目录级 add_compile_options：目录属性会继承进 third_party 的 vendored C。
function(lift_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /permissive-)
        # C4100 未引用形参 / C4101 未引用局部变量 / C4189 已初始化未使用 / C4505 未引用局部函数。
        target_compile_options(${target} PRIVATE /wd4100 /wd4101 /wd4189 /wd4505)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            # clang-cl 认 GNU 形态的 -Wno-*；lambda capture / private field 是 /wd 关不掉的。
            target_compile_options(${target} PRIVATE
                -Wno-unused-variable -Wno-unused-const-variable -Wno-unused-function
                -Wno-unused-parameter -Wno-unused-but-set-variable
                -Wno-unused-lambda-capture -Wno-unused-private-field)
        endif()
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror
            -Wno-unused-variable -Wno-unused-const-variable -Wno-unused-function
            -Wno-unused-parameter -Wno-unused-but-set-variable)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(${target} PRIVATE -Wno-unused-lambda-capture
                -Wno-unused-private-field)
        endif()
    endif()
endfunction()

# ---- Win32 资源：真机图标 + VERSIONINFO（只给产品 target，⛔ 不给测试）----------------
# 版本号真源 = project(VERSION)；.rc 由调用方 configure_file 生成，ico 显式传入。
function(lift_apply_win_resources target rc_file ico_file)
    if(NOT TARGET "${target}")
        message(FATAL_ERROR "lift_apply_win_resources: no such target: ${target}")
    endif()
    if(NOT EXISTS "${rc_file}")
        message(FATAL_ERROR "lift_apply_win_resources: missing rc: ${rc_file}")
    endif()
    target_sources("${target}" PRIVATE "${rc_file}")
    # llvm-rc 不产依赖文件 ⇒ 用 OBJECT_DEPENDS 钉住 rc.obj 与 ico 的关系（换图标会重编 RC）。
    set_source_files_properties("${rc_file}" PROPERTIES OBJECT_DEPENDS "${ico_file}")
    message(STATUS
        "${target}: win32 resources = ${rc_file} (ICON 1 + VERSIONINFO ${PROJECT_VERSION})")
endfunction()

# ---- out_var ← target 的有效链接选项里有没有 -flto -------------------------------------
# 判据 = 消费者真的继承到什么：自己的 LINK_OPTIONS / INTERFACE_LINK_OPTIONS + 递归直接依赖的
# INTERFACE_LINK_OPTIONS / INTERFACE_LINK_LIBRARIES（SHARED 的 PRIVATE 依赖不会传给消费者）。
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

# ---- AOT 构建形状断言（configure 期；S1a 的新结构）--------------------------------------
# argument = AOT 生成物 part obj 列表（LIFT_AOT_OBJS；调用点在同一 scope 能读到）。
# ① `entry` 仍是 STATIC（`runApp` / 配置 API 的 `dllexport` 靠 WHOLE_ARCHIVE 生效）；
# ② DLL 是 SHARED、链 `$<LINK_LIBRARY:WHOLE_ARCHIVE,entry>` + `amayui-runtime`；
# ③ DLL 的链接行恒带 `-flto`，而两个薄壳**不带**（壳里没有 IR）；
# ④ 两个薄壳不链产品运行库 / entry / 解释器（⛔ 不许静态链进第二份代码 / 状态）；
# ⑤ part obj 只在 DLL；
# ⑥ `LIFT_CORE_EXPORTS` 只在 `entry`（DLL 没有自己的 TU，宏必须落在编符号的那一档）。
function(lift_assert_aot_shape objs)
    get_target_property(_lift_entry_kind entry TYPE)
    if(NOT _lift_entry_kind STREQUAL "STATIC_LIBRARY")
        message(FATAL_ERROR
            "AOT shape: entry (runApp + config API) must stay STATIC; actual=${_lift_entry_kind}")
    endif()
    list(LENGTH objs _lift_obj_count)

    get_target_property(_lift_core_kind emulator-lift-aot-core TYPE)
    if(NOT _lift_core_kind STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "AOT shape: emulator-lift-aot-core must be SHARED; actual=${_lift_core_kind}")
    endif()
    get_target_property(_lift_core_libs emulator-lift-aot-core LINK_LIBRARIES)
    foreach(_need IN ITEMS entry amayui-runtime)
        # entry 是 `$<LINK_LIBRARY:WHOLE_ARCHIVE,entry>` 形式 ⇒ 用子串判（不是 list 成员）。
        string(FIND "${_lift_core_libs}" "${_need}" _need_at)
        if(_need_at EQUAL -1)
            message(FATAL_ERROR
                "AOT shape: emulator-lift-aot-core must link ${_need} (one LTO covers IR + entry + runtime);"
                " actual LINK_LIBRARIES=`${_lift_core_libs}`")
        endif()
    endforeach()
    # ③ LTO 是唯一形状（2026-12-04 起）⇒ core DLL 的链接行恒带 `-flto`，两个薄壳恒不带
    #    （壳里没有 IR）；这几条无条件成立，⛔ 不再看任何 LTO option。
    get_target_property(_lift_core_link_opts emulator-lift-aot-core LINK_OPTIONS)
    list(FIND _lift_core_link_opts "-flto" _lift_core_flto_at)
    if(_lift_core_flto_at EQUAL -1)
        message(FATAL_ERROR
            "AOT shape: the AOT core DLL link line must carry `-flto`"
            " (the part objs + lift_abi.cpp are bitcode); actual LINK_OPTIONS=`${_lift_core_link_opts}`")
    endif()
    foreach(_shell IN ITEMS emulator-lift-aot emulator-lift-gui)
        _lift_target_link_has_flto(_lift_shell_flto "${_shell}")
        if(_lift_shell_flto)
            message(FATAL_ERROR
                "AOT shape: thin shell ${_shell} must NOT link with `-flto`"
                " (there is no IR in the shell; `-flto` there = the same AOT batch LTO'd twice)")
        endif()
    endforeach()
    # ④ 薄壳只许链 DLL（+ SDL / imgui 这类壳自己的依赖）；⛔ 产品运行库 / entry / 解释器一律不许。
    foreach(_shell IN ITEMS emulator-lift-aot emulator-lift-gui)
        get_target_property(_lift_shell_libs "${_shell}" LINK_LIBRARIES)
        foreach(_forbidden IN ITEMS
                amayui-runtime entry core host win32-obj win32-shim aot ui plugin
                lift-interp lift-session lift-build)
            list(FIND _lift_shell_libs "${_forbidden}" _lift_bad_at)
            if(NOT _lift_bad_at EQUAL -1)
                message(FATAL_ERROR
                    "AOT shape: thin shell ${_shell} must not link ${_forbidden} (that would statically"
                    " put a second copy of the product next to the DLL); actual LINK_LIBRARIES=`${_lift_shell_libs}`")
            endif()
        endforeach()
    endforeach()
    # ⑤ part obj：只在 DLL；两个壳一份都不许有。
    get_target_property(_lift_core_srcs emulator-lift-aot-core SOURCES)
    get_target_property(_lift_aot_srcs emulator-lift-aot SOURCES)
    get_target_property(_lift_gui_srcs emulator-lift-gui SOURCES)
    foreach(_obj IN LISTS objs)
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
    # ⑥ `LIFT_CORE_EXPORTS` 只在 entry（dllexport 是编译期属性；加错 target = 空导出表 / 静默）。
    get_target_property(_lift_entry_defs entry COMPILE_DEFINITIONS)
    if(NOT _lift_entry_defs)
        set(_lift_entry_defs "")
    endif()
    list(FIND _lift_entry_defs "LIFT_CORE_EXPORTS" _lift_entry_exports_at)
    if(_lift_entry_exports_at EQUAL -1)
        message(FATAL_ERROR
            "AOT shape: entry must define LIFT_CORE_EXPORTS (runApp + config API are dllexport there)")
    endif()
    foreach(_t IN ITEMS emulator-lift-aot-core amayui-runtime core host win32-obj win32-shim
                      aot ui plugin emulator-lift-aot emulator-lift-gui)
        get_target_property(_lift_defs "${_t}" COMPILE_DEFINITIONS)
        if(_lift_defs)
            list(FIND _lift_defs "LIFT_CORE_EXPORTS" _lift_exports_at)
            if(NOT _lift_exports_at EQUAL -1)
                message(FATAL_ERROR
                    "AOT shape: LIFT_CORE_EXPORTS must only be defined by entry; `${_t}` also defines it")
            endif()
        endif()
    endforeach()
    message(STATUS
        "AOT shape: IR (${_lift_obj_count} part objs) + entry + amayui-runtime -> emulator-lift-aot-core.dll; thin shells import runApp + config only")
endfunction()
