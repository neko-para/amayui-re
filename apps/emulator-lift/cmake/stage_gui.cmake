# stage_gui.cmake —— `amayui-stage` 的 install 后处理（只给 build / test 用）
#
# `cmake --install --component gui` 只负责 project targets（`amayui` + core dylib/DLL）与
# install rpath / ad-hoc 签名；Windows 的 vcpkg DLL（SDL3 / freetype 等）不是 CMake target，
# 这里把 build 目录里的 *.dll 复制进 stage，让 stage 是一棵**自带宿主 DLL**的可运行
# install tree（手工试跑 / 打包前抽查用）。package 仍按自己的 PE 导入闭包收 DLL（不依赖这份 copy）。
#
# mac 上不需要额外 DLL；`.stamp` 是 custom command 的完成标记。
if(NOT DEFINED BUILD_DIR OR NOT DEFINED STAGE_DIR OR NOT DEFINED GUI_APP_NAME)
    message(FATAL_ERROR "stage_gui.cmake: requires -DBUILD_DIR=... -DSTAGE_DIR=... -DGUI_APP_NAME=...")
endif()

file(MAKE_DIRECTORY "${STAGE_DIR}")
# 构建树的 .app 可能带着旧签名的 _CodeSignature；stage 是“未签名 install tree”，
# 签名由 package 对最终 .app 做一次。bundle 目录名由调用方（src/CMakeLists.txt）给出
# ⇒ ⛔ 这里不写字面量（否则 bundle 改名后本行静默 no-op）。
file(REMOVE_RECURSE "${STAGE_DIR}/${GUI_APP_NAME}/Contents/_CodeSignature")
file(GLOB _lift_stage_dlls "${BUILD_DIR}/*.dll")
foreach(_dll IN LISTS _lift_stage_dlls)
    get_filename_component(_lift_dll_name "${_dll}" NAME)
    # ★ 改名（S1b）后旧构建树里可能还留着旧 target 名的产物；`out/` 是 gitignored、不会自动清。
    #   `file(GLOB *.dll)` 会把它们一起复制进 stage ⇒ package 静默打到旧件。
    #   这里只跳过**旧名**，并在下面做一次硬闸（⛔ 不靠人记得清 out/）。
    if(_lift_dll_name MATCHES "^(emulator-lift-|AGE-CN)")
        message(STATUS "stage_gui: skip legacy artifact ${_lift_dll_name} (old target name leftover, not staged)")
        continue()
    endif()
    file(COPY "${_dll}" DESTINATION "${STAGE_DIR}")
endforeach()
foreach(_lift_legacy IN ITEMS "emulator-lift-aot-core.dll" "emulator-lift-aot.exe" "AGE-CN.exe"
                              "libemulator-lift-aot-core.dylib")
    if(EXISTS "${STAGE_DIR}/${_lift_legacy}")
        message(FATAL_ERROR
            "stage_gui: legacy artifact ${_lift_legacy} found in stage => clean old out/ artifacts and rerun"
            " (after rename, stale artifacts would be silently packaged = release would ship two DLL sets)")
    endif()
endforeach()
file(TOUCH "${STAGE_DIR}/.stamp")
