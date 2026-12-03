# mac 上的 A2 形状：core dylib 进 .app/Contents/Frameworks + @rpath + package 闭包

- id: REQ-01M8YJGESTN297M9TMCY9ZFJJV
- type: req
- status: open
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- tags: [emulator-lift, aot, release, macos]

## 一句话

A2 形状（`LIFT_AOT_CORE_DLL=ON`：AOT IR + app + runtime 收进 `emulator-lift-aot-core.dll`，两个 exe 变薄壳）
已在 **win32** 落地并验证；**mac 默认 OFF** —— `.app/Contents/Frameworks` + `@rpath` + `tools/lib/package.mjs`
的非系统 dylib 闭包都还没做。本单负责让 mac 也走同一形状（或显式裁决"mac 永远保持两 exe"）。

## 现状

- win32：默认 ON；DLL 16,989,184 B / `.text` ≈ 单份 IR；薄壳 aot.exe 330,240 / gui.exe 1,138,688；
  `--help` 与旧形状逐字节相同；`lift-gen` 生成的 8 份 part 只 LTO 一次。读数见 `repo:docs/03-emulator/aot-lto-evaluation.md` §13。
- mac / Linux：默认 OFF（configure 打一行说明），仍是两 exe 各自全量 LTO。
- `tools/lib/package.mjs` 对**非系统 dylib** 直接判 problem（mac 分支），`.app/Contents/Frameworks` 未实现。

## 判据

- mac 上 `-DLIFT_AOT_CORE_DLL=ON` 能出 `.app`：dylib 在 `Contents/Frameworks/`，`install_name` / `@rpath` 正确，
  `otool -L` 不出现构建机绝对路径；`node tools/package.mjs --plan --platform macos-arm64` 的 `problems` 为空。
- `--help` 与两 exe 形状逐字节相同；`ctest -R '^(present-window|message-pump|gui-config-preflight|lift-aot-split-manifest)$'` 在 mac 上绿。
- 回退开关 `-DLIFT_AOT_CORE_DLL=OFF` 在 mac 上仍可用。

## 未做

- 本机是 win32，mac 侧未动、未验；Linux 同属未验（显式 ON 只是不拦，不保证）。
- 不顺手改 `package.mjs` 的其它平台分支；不改单 PE 形状（图标 / VERSIONINFO 仍各留壳）。
