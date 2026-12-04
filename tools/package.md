# `tools/package.mjs` —— 发行打包（mac 非沙盒 `.app` / win zip）

> 域 `package`；模型在 `tools/lib/package.mjs`，CLI 是薄壳。
> **形状 / 输入 / 不变量**的唯一机器真源是 `pnpm tools package describe`，本文不复制字段表，只写落点、坑与怎么查。
> 设计真源仍是 `docs/03-emulator/release-packaging.md`（§2/§3/§6）。

## 1. 它和 `release` 的分工

| | `tools/release.mjs` | `tools/package.mjs` |
|---|---|---|
| 产物 | **翻译补丁包** `dist/patch/<ver>.zip` · **测试安装树** `dist/install/` | **可执行发行包**：mac `.app` / win zip |
| 核心不变量 | 译文完整性（patch 键集 + `resultSha`） | 链接闭包 + 包形状 + 已签 `.app` 原样复制（签名归 CMake install）+ `resources/manifest.json` |
| 输入 | patch.json + 基线 + 入库 AGF/字体/文本 | **同一批翻译件** + CMake install tree `out/gui-stage` 的完整发行入口（mac 已签 `.app` / win `AGE-CN.exe`） |

两者共用 `collectChanged()`（BIN 逐支复核 `resultSha`）与 `distributionFonts()`；
⛔ 不存在第二份"包内文件清单"，`resources/manifest.json` 是**派生**的。
zip 的读写由 `adm-zip` 承担（`tools/lib/zip.mjs` 只固定 mtime / version-made-by / external attrs / 条目序）；
⛔ 不要再手写 central directory / local header —— 那是规范细节，不是本仓要维护的东西。

## 2. 落点（本地默认）

```text
dist/release/
└── <版本>/                                      ← release/CHANGELOG.md 第一节（changelogVersion）
    ├── AmayuiCN-<stem>-macos-arm64.zip
    ├── AmayuiCN-<stem>-win64.zip
    ├── macos-arm64/
    │   └── AmayuiCN-<stem>-macos-arm64/         ← 分发根（zip 解开后的唯一顶层目录）
    │       ├── AmayuiCN.app/                    ← 整棵复制自 CMake install tree
    │       │   └── Contents/{Info.plist, MacOS/{AGE-CN,libemulator-lift-aot-core.dylib},
    │       │                  Resources/AppIcon.icns, _CodeSignature/…}
    │       ├── amayui.json
    │       ├── fonts/
    │       ├── resources/{age/AGE.EXE,*.BIN,*.AGF,manifest.json}
    │       ├── 安装说明.md                     ← release/安装说明-模拟器.md
    │       └── CHANGELOG.md
    └── win64/
        └── AmayuiCN-<stem>-win64/
            ├── AGE-CN.exe + 由 PE 导入闭包算出的 DLL
            └── …（与 mac 同构）
```

* `<stem>` 与补丁包同一命名真源：开发版 `v1.15-dev`，发布版 `v1.15-261005`。
* `--out <dir>` **只换根**；版本目录 / 平台子目录规则不变。
* `dist/release/` 是生成物（`dist/` 已 gitignore）；⛔ 不写 `dist/install` / `dist/patch` / `out/` / 真源。

## 3. 坑（实现时踩过的，改之前先读）

1. **入口只认 install tree，⛔ 没有 `--exe` 逃生口**。唯一函数是
   `installEntryPath(installRoot, platform)`：mac `AmayuiCN.app/Contents/MacOS/AGE-CN`、win `AGE-CN.exe`。
   `--install-root` 缺省 `<build-dir>/gui-stage`，由 CMake target `emulator-lift-gui-stage`
   （`cmake --install --component gui`）产出。缺了就是 exit 1；⛔ 不看构建树里的 `emulator-lift-gui`、⛔ 不看 `out/tests/`。
2. **图标 / Info.plist 不再由 package 生成**。CMake install tree 的 `AmayuiCN.app` 已经带
   `Contents/Info.plist`、`Contents/Resources/AppIcon.icns` 与 `Contents/_CodeSignature`；package 整棵复制，
   ⛔ 不写、⛔ 不重签（写了就会破坏封条）。`tools/lib/icns.mjs` 仍供 `tools/make-icns.mjs` 与单测使用。
3. **zip 里的执行位**。mac 主可执行 `Contents/MacOS/AGE-CN` 必须是 **0755**，
   其余（core dylib / Info.plist / 图标 / `_CodeSignature`）0644；
   模式来自固定表（`MAC_EXEC_MODE` / `FILE_MODE`），⛔ 不用 `fs.stat().mode`（umask / 平台会让字节漂）。
   `buildZip(entries, {unix:true})` 只在 mac 包用；win zip 与现有 `release pack` 保持 `unix:false`，字节行为不变。
4. **签名归 CMake install**：`cmake --install` 先签 `Contents/MacOS/libemulator-lift-aot-core.dylib`，
   再签 `AmayuiCN.app`（ad-hoc、不公证）；可用 `codesign --verify --deep --strict` 只读复核。
   package ⛔ **不调 codesign、不重签**，只整棵复制已签好的 `.app` 再打 zip；资源 / 配置 / 字体都在 `.app`
   **外面**，所以玩家改 `amayui.json` 不碰封条。
5. **`LSMinimumSystemVersion` 由 CMake install 的 Info.plist 固定 `12.0`**。package 不再写 plist，
   只读入口的 `LC_BUILD_VERSION.minos`：`> 12.0` 只 **warn**（提示用 `CMAKE_OSX_DEPLOYMENT_TARGET=12.0` 重建）。
6. **manifest 的边界**：`rel` 相对**分发根**，按字节序；`source` 是仓库相对真源（⛔ 绝对路径 / 主机名 / 时间戳）。
   只列 `resources/*.BIN`、`resources/*.AGF`、`resources/age/AGE.EXE`、`fonts/*.ttf`；
   ⛔ 不列 `manifest.json` 自己、不列 `.app` 内件、不列 AGERC（v1 不 bundle）、不列 win 的 exe/DLL。
   ★ **BIN/AGF 摊平在 `resources/` 根**（P0-2，2026-12-03 裁决）：运行期 VFS bundle 层把 guest 根
   直接映射到 `bundle_dir`（= `resources/`），引擎请求的是 guest 根名（`$1$SCINIT.BIN` / `MI040.AGF`）
   ⇒ ⛔ 不许再写成 `resources/BIN/` / `resources/AGF/` 子目录（那会让 manifest 全绿而运行期回落日文）。
7. **AGE.EXE 的 sha 必须等于 `out/aot/lift_pin.h` 的 pin**；BIN 只从 `patch.json` + 基线重建并经 `collectChanged` 逐支复核
   `resultSha` —— ⛔ **不从 `dist/install` 读**（那是下游生成树，可能过期 / 被手改）。
8. **LFS 指针会被当坏件**：AGE / AGF / 字体先查 magic；命中 `version https://git-lfs.github.com/spec/...` 就红，
   提示 `git lfs pull`。
9. **win64 需要 install tree 里的 `AGE-CN.exe`**：没有 ⇒ `--platform win64` / `all` 整体 exit 1、不产半包。
   `all` 是**原子**的；缺一件两平台都不落。win 的 DLL 集合由 PE 导入闭包算（⛔ 不维护第二份名单），
   DLL 仍从 `--build-dir` 收（vcpkg 依赖在那边）；
   系统 DLL 名单按"OS 自带"口径（含 `dxva2` / `evr` 等），VC 运行库按**前缀族**
   （`vcruntime140*` / `msvcp140*` / `concrt140*`）只 warn。win 包不在本机做启动冒烟，只在 stdout / describe 说明（⛔ 不写进包内文件）。
10. **缺件一个文件都不落**：先算完所有问题 → 写 `<out>/<ver>/.stage-*` → 回读复验 → 全平台都绿才 rename。
    失败整棵暂存撤掉；旧产物走"备份 → 替换 → 失败回滚"。★ 替换**成功之后**的备份清理失败只 warning
    （新包已经在盘上，⛔ 不许把它报成"没写出包"）；`plan` 保证过的主可执行在写之前消失 ⇒ **硬红**（不静默 skip）。
    AGERC 不随包 ⇒ 它的缺件不阻塞 `package`（只影响 `release pack`）。
11. **确定性**：固定 zip 时间戳 / 条目序 / 模式表 / 无 `generatedAt` ⇒ 同输入两次 `build --write` 的 zip 与 manifest 字节相同。
12. **只产宿主平台**：mac（darwin arm64）缺省 `macos-arm64`，win32 x64 缺省 `win64`；`--platform all` 必须显式要求。

## 4. 怎么查

```bash
# 前置：CMake install tree（package 只读它；⛔ 不在构建树里找 GUI 二进制）
cmake --build <build-dir> --target emulator-lift-gui-stage

# 形状 / 输入 / 不变量 / manifest 规则（唯一机器真源）
pnpm tools package describe

# 只算不写：缺件、版本、条目数、每个平台的入口 / DLL / minos 都打出来
# 入口显示的是 install root 下的确定相对路径（--install-root 缺省 <build-dir>/gui-stage）
pnpm tools package plan --platform macos-arm64

# 真落盘（缺省 dry-run）
pnpm tools package build --platform macos-arm64 --write

# 机器可读（含 problems / warnings）
node tools/package.mjs --plan --platform macos-arm64 --json

# 本系统的守卫（合成夹具；不跑全量 pnpm test）
node --test tools/test/package.test.mjs
```

查生成物：

```bash
# zip 里的条目与 POSIX 模式（读中央目录；mac 主可执行应为 0755）
node -e 'const fs=require("fs");import("./tools/lib/zip.mjs").then(({readZipEntries})=>{const z=readZipEntries(fs.readFileSync(process.argv[1]));for(const e of z)console.log(e.mode.toString(8),e.name)})' \
  dist/release/<版本>/AmayuiCN-<stem>-macos-arm64.zip

# 签名（只读复核；ad-hoc 签名由 CMake install 完成，package 不重签）
codesign --verify --deep --strict --verbose=2 \
  "dist/release/<版本>/macos-arm64/AmayuiCN-<stem>-macos-arm64/AmayuiCN.app"

# 包内清单
node -e 'console.log(JSON.parse(require("fs").readFileSync(process.argv[1])).files.length)' \
  "dist/release/<版本>/macos-arm64/AmayuiCN-<stem>-macos-arm64/resources/manifest.json"
```

## 5. 边界

* **只读 `out/`（含 `out/gui-stage` install tree）**：不构建、不调用 `cmake` / `ninja` / `ctest` / `release pack`。
* 外部命令只有 `ditto` / `otool`（mac，只读）；失败会作为 problem 报出来，不当 warning 吞掉。
  ⛔ package 不调 `codesign`：mac ad-hoc 签名由 CMake install 负责。
* 不引第三方依赖；zip 是纯 node。
* 测试按 `AGENTS.md` §18：改这个系统才跑 `node --test tools/test/package.test.mjs`；⛔ 不为了"感觉稳"跑全量。
