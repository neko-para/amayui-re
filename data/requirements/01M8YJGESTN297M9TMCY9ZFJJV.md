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

## 2026-12-04 追加：mac 开发树 ON 可用（打包仍未做）

> ★ 2026-12-04 后续裁决：`LIFT_AOT_CORE_DLL` 这个 option **已删除** ⇒ core DLL 是**唯一形状**。
> 下面"重配必须显式带 ON""回退开关 OFF 仍可用"两句是当时状态，现已失效（configure 直接跑、
> 两种形状的写法都不再有）；本单剩下的 mac 打包判据不变。

- 实测（macOS arm64 · Ninja · RelWithDebInfo · clang）：`cmake --preset macos-arm64 -DLIFT_AOT_CORE_DLL=ON`
  ⇒ configure 只打 CMakeLists:406 的"平台未验证"warning；构建出 `libemulator-lift-aot-core.dylib`（22.4 MB）+
  薄壳 `emulator-lift-aot`（35 KB）/ `emulator-lift-gui`（266 KB）。
- `otool -L`：两壳唯一非系统依赖 = `@rpath/libemulator-lift-aot-core.dylib`；`LC_RPATH` = **构建树绝对路径**
  `.../apps/emulator-lift/out`。`out/emulator-lift-aot --help` / `gui --help` exit 0；从 `/tmp` 起也 exit 0。
- 具名用例 `^(cli-aot-flags|bundle-manifest-exit2|gui-config-preflight)$` = **3/3 Passed**（壳切成新形状后复跑仍绿）。
- ⇒ **开发构建树 `apps/emulator-lift/out` 可用**；该树 cache 现为 `LIFT_AOT_CORE_DLL=ON`。⚠ 重配必须显式带
  `-DLIFT_AOT_CORE_DLL=ON`（preset 不设这个键，新 cache 会回默认 OFF）。
- 仍未做（本单判据不变）：`.app/Contents/Frameworks` 布局；`install_name` 换成 `@rpath`/`@loader_path` 相对路径
  （现在是构建树绝对 rpath ⇒ 发行包不能直接用）；`tools/lib/package.mjs` 的非系统 dylib 闭包；
  `--help` 逐字节相同、`package.mjs --plan --platform macos-arm64` 的 `problems` 为空都**未验**。
- 计时未做（用户 2026-12-04 口径：LTO 少一次必然更快；计时只会被机器负载污染，不作判据）。

## 判据

- mac 上 `-DLIFT_AOT_CORE_DLL=ON` 能出 `.app`：dylib 在 `Contents/Frameworks/`，`install_name` / `@rpath` 正确，
  `otool -L` 不出现构建机绝对路径；`node tools/package.mjs --plan --platform macos-arm64` 的 `problems` 为空。
- `--help` 与两 exe 形状逐字节相同；`ctest -R '^(present-window|message-pump|gui-config-preflight|lift-aot-split-manifest)$'` 在 mac 上绿。
- 回退开关 `-DLIFT_AOT_CORE_DLL=OFF` 在 mac 上仍可用。

## 未做

- 本机是 win32，mac 侧未动、未验；Linux 同属未验（显式 ON 只是不拦，不保证）。
- 不顺手改 `package.mjs` 的其它平台分支；不改单 PE 形状（图标 / VERSIONINFO 仍各留壳）。
