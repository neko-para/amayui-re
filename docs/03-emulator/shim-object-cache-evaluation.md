# shim 对象缓存评估：D3D9 surface 包装 / GDI 字体（能不能缓存、能缓存什么）

> 来源：需求单 `REQ-01M9HGNCCRHNT3VVVETPKAQ25D`。日期 **2026-12-11**（分析 + 独立复审，均只读：
> 未 build / 未 ctest / 未跑游戏）。平台口径：本机 macOS arm64；需求单里的 2026-12-11 读数是 **win32 / D3D12**。
> 本文只写**口径、代码证据、读数出处、待核**；⛔ 不把任何一次读数当承诺或断言。

## 0. 一句话

两类对象**身份都不能缓存**：surface 身份缓存会改 guest 可见身份（本仓现行"每次 `GetSurfaceLevel` 新建"，
已有用例断言），HFONT 按 LOGFONT 复用句柄**违反微软文档**（每次 `CreateFont*` 返回新对象、`DeleteObject` 后句柄失效）。
能做的只有**与身份无关的宿主工**：`comLog` 早退、同锁内取代际、同对象连续查询合并、句柄表二次 `get` 合并、
`SelectObject` 同值快路径；上限估计 **~0.5–1.5 ms/帧**（次数 × 单价，不是读数保证）。
真机 surface 身份语义若要追，**另开语义单**；本单不改语义、不做 C4。

## 1. 范围与证据面

- 代码：`apps/emulator-lift/src/{core/com.{h,cpp},win32-shim/d3dx9.cpp,win32-shim/gdi32_{font,object}.cpp,host/font.cpp,core/{heap,handles,log}.h}`
- 测试：`apps/emulator-lift/tests/{d3dx9,d3d9,d3d9_pipeline,gdi,gdi_font,gdi_charset_face,gdi_width,mechanism}.cpp`
- 先例：`REQ-01M6ZZZ6PEVSFB93C6VJPKC04C`（surface 持父纹理）· `REQ-01M6X4NFHCW1Y6YDJ4DYFA92PS`（代际）· `REQ-01M7VQNQ5E3ANQQR0RNSQRVX9K`（槽计划缓存 / C4 语义单 / C8 不做）
- 本轮**没有**取的证据：真机 D3D9 surface 身份与 refcount 基线；2026-12-11 那次 run 的完整命令行、日志档、原始表。见 §7。

## 2. 代码面的宿主成本

### 2.1 `IDirect3DTexture9::GetSurfaceLevel`（`win32-shim/d3dx9.cpp:610-652`）

一次调用：`requireTexture`（`com->find` + `com->userOf`，`:412`/`:416`，2 锁 2 查）→ 参数校验 → `createD3dxSurfaceObject`
（`:1900-1922`）→ `ComRegistry::createObject`（`core/com.cpp:180-363`）→ 写回。`createObject` 里**命中槽计划**后仍然：

| 动作 | 证据 | 量 |
|---|---|---|
| 槽数 = `max_offset/4 + 1` | `com.cpp:248`；`surfaceMethods()` 最大 offset `0x40`（`d3dx9.cpp:865-877`） | **17 槽** |
| vtable 分配（清零） | `com.cpp:257-258` | **68 B** |
| 逐槽 `installPlannedSlot`（`byStubEa` + feeder 转发） | `com.cpp:263-274`、`:165`、`:176`；feeder 转发在 AOT 是 no-op（`audio.cpp:1473-1477`） | **17 次** |
| 对象头 | `com.cpp:326-336` | 12 B + 3 次 `wr32` |
| 宿主分配 | `com.cpp:184`、`:357`、`:359` | **3 次**（MSVC SSO=15：两个 17 字符串 + `objects_` 节点；libc++ SSO=22 时**不**分配 ⇒ 平台差） |
| 锁 / 查表 | `com.cpp:183`、`:215`、`:349`（重入 `:377-381`）、`:359` | 2 锁 + 3 查 |
| 日志 | `:360` → `comLog`（`:44-50`，**无**前置可见性判断） | 每次一次 `snprintf` 前缀 |
| 逐调用日志 | `d3dx9.cpp:649`，宏在 `:69-83`，`core/d3d_log.h:1-20` 默认 OFF | 编译期消失，不是成本 |

**状态块与像素都不在这里**：surface 复用纹理的 `'TEX1'` 状态块（`win32-shim/d3dx9_surface.h:14-16`、`d3dx9.cpp:612-613/642`）。

`Release`（`d3dx9.cpp:706-720`）：`find`（`:708`）+ `refCount`（`:714`）+ `release`（`:715` → `com.cpp:412-492` 的
`releaseImpl`）= 3 次加锁；到 0 时再 `erase` + 3 次 `wr32` 抹头 + **2 次 guest 堆 free**（`core/heap.cpp:135-150`，
含 `coalesce` `:222-250`）+ `comLog` + `giveBackOwner` 再进一次 `releaseImpl`（`com.cpp:461-468`）。

### 2.2 GDI 字体（`win32-shim/gdi32_font.cpp:135-188`）

`CreateFontIndirectA` = 60 B `LOGFONTA` 读（`:143-160`）+ 码页派生（`:164-165`）+ `gdiCreateFont`
（`host/font.cpp:1134-1140`：`new GdiFontObject` + `HandleTable::add` + **又一次 `get` 只为挂 `destroy`**）。
**没有栅格 / 度量 / FreeType**（全文无 `FontEngine`/`gdiTextMetrics` 调用）⇒ "字体贵在度量"的假设不成立。
`DeleteObject`（`gdi32_object.cpp:138-178`）的句柄表成本 = **1 + O(#活 DC) + 2 次 `get()`**（`selectedAnywhere` 遍历
`liveDcs()`，`:34-42`、`core/handles.h:78`）。`SelectObject`（`:56-136`）每次**整份拷贝** `GdiFontDesc`（`:119`）。
`GetCurrentObject`（`:190-212`）只有 1 次 `get` + 分支。

## 3. 能缓存什么 / 不能缓存什么 / 为什么

| 对象 | 不能 | 为什么 | 能（guest 不可见） |
|---|---|---|---|
| surface wrapper | **身份缓存**（pin / weak 都不做） | **pin**（cache 持一份引用）会让 guest 最后一次 `Release` 返回 1 而非 0、父纹理被钉住（打破 `tests/d3dx9.cpp:2070/2161/2813` 与 `tests/d3d9_pipeline.cpp:1735`）；**weak**（存 `(texture,level)→EA+generation`、命中只 `addRef`）只打破 `d3d9_pipeline.cpp:1735` 的 `e1!=e2`，但读数 Get:Release 是 1:1（需求单 `:27`）⇒ Release 到 0 对象即销毁 ⇒ 命中率很可能≈0 | 锁/查表合并、`comLog` 早退、同锁内取代际 |
| HFONT | **身份缓存**（按 LOGFONT 复用句柄） | 微软文档：每个 `CreateFont*` 返回**新对象**的句柄；`DeleteObject` 后该句柄**失效**（§9 引用）。共享句柄 ⇒ 一个 owner 的 Delete 毁掉另一个的句柄，或"被选中所以删不掉"——两个方向都 guest 可见 | 宿主 payload 对象池、`SelectObject` 同值快路径、`gdiCreateFont` 二次 `get` 合并 |
| `GetCurrentObject` | 不需要缓存 | 只读 DC 状态（`gdi32_object.cpp:190-212`） | — |

> 措辞：`tests/...` 的期望是**本仓当前实现的快照**，不是文档不变量。04C 自己就写明 A 方案"代价是
> `tests/d3dx9.cpp` 里既有 Release 返回值期望要跟着改"（`data/requirements/01M6ZZZ6PEVSFB93C6VJPKC04C.md:30-31`）。
> 语义单可以改它们，但必须显式列"既有期望变化"。

## 4. 读数与 P0 复核（先排除便宜的，再谈缓存）

**读数出处**：需求单 `:25-31`（2026-12-11 手动 run，HEAD `507C…09F2`，SAVE23 + 4 插件，window-hidden，247 帧 / 23.1 s，
win32 D3D12；带 `LIFT_RENDER_PROF` 的 +4 ms/帧计时开销）。它是**观察**，不是判据。
**平台口径（2026-12-11 追加）**：本文的 `~0.5–1.5 ms/帧`（P1 上限估计）、`~1–2 ms/帧`（字体 P3）与 `109 ms/帧`（需求单观察）都是 **win32 次数 × 单价的上限估计 / 观察**——最近提交的读数来自 **win32 / D3D12**，它比本机 **macOS arm64** 慢。⇒ **mac 上必须用与下面命令面相同的 P0 命令重测**（`--log-level warn` / `info`、`--max-frames 247`、SAVE23 + 4 插件、同一构建），mac 的数字**不能由 win32 外推**（跨平台一律不互相外推）。

**复现/复核命令面**（同一场景、同一构建，先默认日志档，再 info 档对照）：

```bash
# 0) 目录口径：--game-dir = 含 AGE.EXE 的安装目录（--exe 是显式覆盖，run_app.cpp:651-656）；
#    --appdata 必须是本次私有的临时目录（真游戏会写存档）。
# 1) 默认日志档（warn）——对照臂；先确认这一档的单次成本
amayui-cli --game-dir <安装目录> --appdata <临时目录> --present window --present-hidden \
  --skip-logo --audio off --max-frames 247 --profile --log-level warn \
  --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud
# 2) info 档——分离「日志放大」（shimLog / comLog 会真格式化 + fflush(stderr)）
amayui-cli --game-dir <安装目录> --appdata <临时目录> --present window --present-hidden \
  --skip-logo --audio off --max-frames 247 --profile --log-level info \
  --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud
# 3) 读数取 `shim:` 表里的四个名字：GetSurfaceLevel / Surface9::Release / CreateFontIndirectA / SelectObject
#    同时记 present: sink=… / freq: / 取时开销 / 样本数 n / handles.slots / com.objects / heap_blocks / 活 DC 数
#    ★ win32 与 mac 各跑一遍，读数**分列**；⛔ 不跨平台比较 µs/ms
```

**判定树**（按顺序排除）：
0. **平台**：先记录 run 的身份行——`present   : sink=driver=<renderer> video=<video_driver> gpu=<gpu_driver> …`（`aot_host.cpp:696-698`；字段来自 `SdlWindow::describe()`，`win32-obj/present_sdl.cpp:1855-1868`）与 `freq:` 行（mac 无 TSC ⇒ `freq: 不可用`，dispatch 区间按 `steady_clock` ns）。mac 预期走 SDL GPU / Metal（以该行实读为准，⛔ 本文不写死）。读数表**按平台分列**（win32 一列、mac 一列）；⛔ **不把两平台的 µs/ms 放同一列比较**。
1. 原始读数来自哪张表（`--profile` 的 `shim:`？`--profile-slow-frames`？`LIFT_RENDER_PROF`？）——<待核>。
2. 该 run 的 `--log-level`：若是 `info`，`shimLog`（`CreateFontIndirectA` 每次 1–2 行）与 `comLog`（每次 COM 建/销 1 行）
   会真的 `vfprintf` + `fflush(stderr)`（`core/log.h:140-154`）⇒ 单次 10–15 µs **完全可解释**。**首选假设**。
3. `freq:` 行与取时开销（TSC 校准；`aot_host.cpp:1026-1039`）——排除换算放大。
4. 每个 shim 的样本数 `n`（`平均ns` 是每 shim 每 64 次采样，n 小则外推不可信；`aot_host.cpp:1117-1131`）。
5. `handles.size()` 起止（槽只增不减，`core/handles.cpp:65-66`）、`com->objectCount()`、`heap_blocks`、活 DC 数。
6. 判定：warn 档回落到 ~1–2 µs/次 ⇒ 字体优化整体 drop，surface 只剩"固定税"；info 档与 warn 档差 10 µs 量级 ⇒ 根因是日志档；
   两档都 10 µs+ ⇒ 才是真实宿主成本。

⚠ 跨 run 的 ms 在本仓口径里**只作方向指示**（`docs/03-emulator/aot-render-thread-evaluation.md:10-15`）；
2026-11 的 410/610 µs/次已被同文档归为机器/驱动状态（`:142`）。07VQ 的 `<6.9 µs/次` 是 **SAVE05 + C1 后 + 只测 Get**
的读数（`data/requirements/01M7VQNQ5E3ANQQR0RNSQRVX9K.md:22`）⇒ 只能当**同机制量级参考**，不是本单的"上界"，也不能直接与
SAVE23/win32 的读数配对比较。

## 5. 固定宿主机税（上限估计，不是读数保证）

| 改动 | 落点 | 等价性 | 每次省（估） |
|---|---|---|---|
| `comLog` 前置 `logVisible` | `core/com.cpp:44-50` | 真零语义（`logV` 内部同一件事，`log.h:141`） | ~0.1 µs |
| `createObject` 同锁内取 owner 代际 | `com.cpp:349`（锁 `:183`） | 真零语义 | ~0.05–0.1 µs |
| `requireTexture` 合并 `find`+`userOf` | `d3dx9.cpp:412-416` | **串行 guest 下等价**（所有 `ComRegistry` 调用点都在 shim 体内，`core/com.h:280-282`；shim 在 `GuestToken::Guard` 下串行，`core/shims.cpp:668`） | ~0.05–0.15 µs |
| `shimSurfaceRelease` 一次加锁取旧值/剩余值 | `d3dx9.cpp:708-715` | 串行 guest 下等价；保留"重复 Release 必须出声"（`com.cpp:415-420`） | ~0.1–0.3 µs |
| `gdiCreateFont` 二次 `get` 合并 | `host/font.cpp:1134-1140` | 真零语义 | ~0.03–0.05 µs |
| `SelectObject` 同值快路径 | `gdi32_object.cpp:116-124` | 真零语义（Win32 选同一对象返回它本身、DC 不变） | 至多 ~0.05 µs |

合计（P1，含字体 E/F）**上限估计 ~0.5–1.5 ms/帧**（surface ~0.5–0.9 + 字体 ~0.3–0.4；按需求单次数乘以上述单价）。
字体 side 的 `GdiFontObject` 对象池 / `SelectObject` 同值快路径 / `gdiCreateFont` 二次 `get` 合并属 **P3**：
代码面上限 **~1–2 ms/帧**（10 208 次/帧 × 0.1–0.2 µs，含 E/F、**不与上表相加**）；若 P0 把单次成本打回 1–2 µs 则整体 drop。

⛔ 不做：plan 命中路径跳过 `byStubEa`（17 次无锁 O(1) ≈0.1 µs，且 `com.cpp:166-168` 说该检查今天不可达，跳过削弱结构诊断）；
vtable 池化（`tests/mechanism.cpp:525` 断言 + 07VQ C8 已裁不做）；guest 堆块池化。

## 6. 测试面

- **已有守卫**（改哪个系统跑哪几条）：`d3dx9`（`surface-keeps-parent-alive`、`surface-getdevice-refcount`、`texture+draw`）·
  `d3dx9-gpu` · `d3d9`/`d3d9-gpu`（`reset-recreates-target`、`backbuffer-and-render-target`）·
  `d3d9-pipeline`/`d3d9-pipeline-gpu`（`render-target-lifetime`、`owner-lifetime-and-stale-generation`）·
  `mechanism`（`com-generation-stale-holder`、`com-slot-plan-hit-and-conflict`）· `gdi`（`objects`、`delete-object-dc`）·
  `gdi-font`（`objects`/`metrics-stable`/`metrics-size-change`/`metrics-bold-differs`）· `gdi-font-charset-face` · `gdi-font-fallback` / `-assets` · `gdi-width`。
- **建议新增 3 条**（都是**今天绿**的回归守卫，红由**注入**证明，不靠"修前红"）：
  `d3dx9/surface-identity-register`（两个同时在手的 Get ⇒ 不同 EA、各自 refcount 1、父纹理 +2；注入"复用旧 EA"即红）·
  `gdi/font-handle-identity`（同 LOGFONT 两次 Create ⇒ 不同句柄，删 A 不影响 B；注入"按 LOGFONT 复用句柄"即红）·
  `gdi/font-desc-cache-key`（仅当做 desc 缓存：同 EA 改写 LOGFONT 后度量必须变；注入"按指针/EA 做键"即红）。
- ⛔ 不写：`font-select-same-noop`（同 LOGFONT 与不同 lfHeight 不能同时成立；同值快路径无可见语义差，用计数器 + 注入证明）；
  `mechanism` 增补（现有用例已断言 `nextStubSlot`/vtable/`byStubEa`，且 `byStubEa` 检查今天不可达）。
- `--profile` 计数：仿 `GuestHeap` 的常开计数器 + 一次性打印（`core/heap.h:48-49`、`aot_host.cpp:684`），只随 `--profile` 在
  `aot_host.cpp:997-1133` 打一块 `shim-cache:`（`created/destroyed/hit/miss/live/peak` + `handles.slots` + `com.objects` + `dc.live`）；
  `calls` 口径不动（`ShimDef::call_count`）⇒ 只作归因，不进语义指纹、不写 test、不加 mutation 条目。

## 7. 后续单（本单不实施）

1. **真机 surface 身份语义单**（父级已定：另开，不在本单）：两案并列——
   A) 共享计数 / 纹理拥有（更接近外部实现观察：Get 增的是 surface 与纹理的成对计数）；
   B) 宿主 cache pin（简单，但多一条"guest 最后一次 Release 返回 1"的偏离）。选哪案由该单裁。
2. **C4（`GetSurfaceLevel` 同 `(texture,0)` 去重）仍是 07VQ 的"另开语义单"**；本单不做 C4。其 −35…−50 ms 是
   **劣化机器/不同场景**的估计（`01M7VQN...:55`），⛔ 不作承诺。
3. **P0 读数根因归类**：机器/驱动 ⇒ 链 `REQ-01M9GG8D2881D6VDXWCXJBY077`；仪器（`--log-level info` / TSC 换算）⇒ 记本文件或开仪器单；
   真实成本 ⇒ 再决定字体 P3。

## 8. 待核（⛔ 不当结论）

- 2026-12-11 读数的**来源表/命令**、`--log-level`、`freq:`/取时开销、每个 shim 的样本数 `n`、`handles.size()` 起止、活 DC 数。
- 游戏是否依赖 `Release` 返回值 / surface 指针比较（不改语义就不需要，语义单需要）。
- 字体 `LOGFONT` 的实际种类数与缓存命中率（决定 payload/desc 缓存是否有意义）。
- `HandleTable::entries_` 槽增长对 `add` 摊销成本的影响（P0 一并记 `handles.size()`）。
- 07VQ C8"对象头/vtable 池化 ≈0 / 破 arena 指纹"的原始读数未复查（本文只把它当既有裁决引用）。

## 9. 外部文档（URL + 它定了哪条合同）

- [IDirect3DTexture9::GetSurfaceLevel (d3d9.h)](https://learn.microsoft.com/en-us/windows/win32/api/d3d9/nf-d3d9-idirect3dtexture9-getsurfacelevel)：调用**增加** `IDirect3DSurface9` 接口的引用计数；不 `Release` 会泄漏。**未**逐字保证"同一指针"。
- [Operations on Graphic Objects](https://raw.githubusercontent.com/MicrosoftDocs/win32/refs/heads/docs/desktop-src/gdi/operations-on-graphic-objects.md)：*"Each of these functions returns a handle identifying a new object."*（创建函数一族，含 `CreateFontIndirect`）。
- [DeleteObject (wingdi.h)](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/nf-wingdi-deleteobject)：删除后**该句柄失效**；句柄无效或仍被选中 ⇒ 返回 0。
- [SelectObject (wingdi.h)](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/nf-wingdi-selectobject)：返回被替换对象的句柄；出错返回 NULL。
- de-facto（**不是文档保证**，仅作方向参考）：[SwiftShader D3D9 `Direct3DTexture9.cpp`](https://swiftshader.googlesource.com/SwiftShader/+/6e2ff45fa936ff77087852d22b1c910d2b3ab487/src/D3D9/Direct3DTexture9.cpp)（`surfaceLevel[level]->AddRef(); *surface = surfaceLevel[level];`）· [Wine d3d9 `device.c`](https://goma.googlesource.com/wine/+/d2479406e877ec19b334f6be7ec90a38e356b410/dlls/d3d9/tests/device.c) · [wine-devel 讨论](https://list.winehq.org/pipermail/wine-devel/2006-February/044861.html)。
