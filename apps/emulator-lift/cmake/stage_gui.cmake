# stage_gui.cmake —— `emulator-lift-gui-stage` 的 install 后处理（只给 build / test 用）
#
# `cmake --install --component gui` 只负责 project targets（AGE-CN + core dylib/DLL）与
# install rpath / ad-hoc 签名；Windows 的 vcpkg DLL（SDL3 / freetype 等）不是 CMake target，
# 这里把 build 目录里的 *.dll 复制进 stage，保证 gui-config-preflight 的临时 distRoot
# 可以直接跑。package 仍按自己的 PE 导入闭包收 DLL（不依赖这份 copy）。
#
# mac 上不需要额外 DLL；`.stamp` 是 custom command 的完成标记。
if(NOT DEFINED BUILD_DIR OR NOT DEFINED STAGE_DIR)
    message(FATAL_ERROR "stage_gui.cmake: 需要 -DBUILD_DIR=... -DSTAGE_DIR=...")
endif()

file(MAKE_DIRECTORY "${STAGE_DIR}")
# 构建树的 .app 可能带着旧签名的 _CodeSignature；stage 是“未签名 install tree”，
# 签名由 package 对最终 .app 做一次。
file(REMOVE_RECURSE "${STAGE_DIR}/AmayuiCN.app/Contents/_CodeSignature")
file(GLOB _lift_stage_dlls "${BUILD_DIR}/*.dll")
foreach(_dll IN LISTS _lift_stage_dlls)
    file(COPY "${_dll}" DESTINATION "${STAGE_DIR}")
endforeach()
file(TOUCH "${STAGE_DIR}/.stamp")
