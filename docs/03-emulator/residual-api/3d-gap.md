# 3D 缺失接口：路径判定 + 实施阶段计划

> **2026-12-03 状态**：P0（device 3 槽 + effect 2 槽）、P1（D3DXFrameFind）、P2（ComputeNormals + CloneFVF 加宽）、
> P3（CreateRenderTarget）均已实现并各有守卫；P4（Direct3DCreate9Ex）仍按证据不做。本文保留取证/偏差原文。


> 只读分析（2026-12-03 · macOS arm64 · HEAD `e228d28`）。未改产品 / 测试 / 文档 / 需求；未构建、未跑 CTest / 游戏。
> 语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`（PE sha `1937f086…d3b134`，与 `aot/intrinsics.txt` 同）。
> 口径：结论锚 **EA** 或 `文件:行`；【已核】= EA + 指令形状/参数个数（或源码逐行）；【待核】= 只有间接证据。
> 输入：`docs/03-emulator/residual-api/{com,imports,report}.md`（2026-12-03 普查）+ 用户 2026-12-03 新裁决 + lead 补充的
> “构建期预转写、运行时只查表”策略。

---

## 0. 裁决

**3D 默认实现。** 只有拿到“EA / 调用点 / 资源集合”证据、能证明某条**不在正常游玩路径**时，才允许标“不做”；
本文件把“实现 / 预翻译 / 有证据地排除”三档分开，⛔ 不混写：

| 档 | 内容 | 判据 |
|---|---|---|
| **真实接口实现** | 设备丢失最小语义（`TestCooperativeLevel` / `Reset` / `SetSoftwareVertexProcessing`）、effect `OnLostDevice` / `OnResetDevice`（状态级 no-op）、`D3DXFrameFind`、`D3DXComputeNormals` + `CloneMeshFVF` 的“加 NORMAL”加宽、`CreateRenderTarget` | 有 guest 调用点 EA，或已证明在 3D 模型/设备生命周期路径上 |
| **构建期预翻译表**（已有） | 4 份 `RT_RCDATA`（200/201/202/203）→ 5 条 PS binding + 1 条 VS binding（MSL + DXBC 双源，按资源 sha256 / (entry, profile) 查表） | 资源集合**固定且已 pin**；漏一个 ⇒ 启动硬等式红 / 运行期 `pipelineTrap()` 响亮停 |
| **有证据排除** | `Direct3DCreate9Ex`（+ 其 `IDirect3D9Ex`/`IDirect3DDevice9Ex` 面）、设备 `Create/SetVertexShader` 与 `Create/SetPixelShader`（+0x16C/+0x170/+0x1A8/+0x1AC） | 见 §2 #7、#10：调用面只在 MF/WMV/MP4 影片后端；shader 槽在 `.text`+`poly` 的**字节级**扫描里 0 个真实读写 |

**不做的边界（明确写出，避免被误读成“全表不补”）**：

- ⛔ **不按 SDK 全表补** `IDirect3DDevice9` 的 71 个 missing 槽：4 个有调用证据（本单做）、4 个 shader 槽已按证据排除、其余 63 个无调用证据；也不补 `ID3DXEffect` 的 55 个未声明槽。
  `com.md` §4 的反向结论仍然成立：223 个 `comUnsupported` 槽里只有 6 个有【已核】调用点。
  无证据槽继续 loud trap（trap 文本会点名 iface + 偏移）；将来真跑 3D 场景撞到哪个，**以那次现场为准**再补。
- ⛔ **不实现运行时 HLSL / shader 字节码翻译器**。effect 侧只走既有的“4 份资源 → 预写 MSL/DXBC → 查表”；
  设备 shader 槽若真被调用（当前 0 证据），也不是“顺手加一个翻译器”能收口的，必须先证明字节码集合固定、可预提取。
- `.x` 的文本格式 / `Skin` / `Animation*` / 非三角面 / 非规范 FVF 仍按 `REQ-01M8W453NH8RWMPANW5Y1J5J5E` 的
  数据证据（全库唯一 `.x` 是 MSZip binary、有 NORMAL）**响亮拒绝**；本文件不改这条口径。

---

## 1. 现状能力表

### 1.1 `IDirect3DDevice9` vtable（`src/shims/d3d9.cpp:1980`，哨兵 `:2032`，常量 `:71`）

槽总数 **119**（`0x00..0x1D8`）。表里声明 **48** 槽：`fn != nullptr` **47** + `0x1D8` 哨兵 `fn = nullptr`。
`0..0x1D8` 里表里没有的槽 = **71** ⇒ `comUnsupported` loud trap（`src/runtime/com.cpp:299-307`）。
⇒ 会 trap 的设备槽 = **71 missing + 0x1D8 哨兵 = 72**（`fn == nullptr` 的只有 `0x1D8` 这 1 个）。

| 分类 | 槽 | 现状 |
|---|---|---|
| fixed-function 主路径 | `0x44 Present` · `0x48 GetBackBuffer` · `0xA4/A8 Begin/EndScene` · `0xAC Clear` · `0xB0/B4/B8 Transform*` · `0xBC/C0 Viewport` · `0xC4 SetMaterial` · `0xCC/D4 Light` · `0xE4/E8 RenderState` · `0x104/0x10C/0x114 Texture/Sampler` · `0x144/148/14C/150 Draw*` · `0x158/15C/160/164/168 Decl/FVF` · `0x190 SetStreamSource` · `0x1A0 SetIndices` | **真实现**（EA 见 `d3d9.cpp:1980-2030` 的 ★ 注释） |
| 资源 / 表面 | `0x1C GetDeviceCaps` · `0x50 SetDialogBoxMode` · `0x68/6C Create VB/IB` · `0x78 UpdateSurface` · `0x80 GetRenderTargetData` · `0x90 CreateOffscreenPlainSurface` · `0x94 SetRenderTarget` · `0xEC CreateStateBlock` · `0x12C/130 Scissor` | **真实现** |
| **有调用证据、已实现** | `0x0C TestCooperativeLevel`（2 站点）· `0x40 Reset`（3）· `0x70 CreateRenderTarget`（1）· `0x134 SetSoftwareVertexProcessing`（2） | **真实现**（2026-12-03 P0/P3） |
| shader 槽 | `0x16C CreateVertexShader` · `0x170 SetVertexShader` · `0x1A8 CreatePixelShader` · `0x1AC SetPixelShader` | **缺**；`com.md` §4 与本次字节扫描均 **0 调用证据**（§2 #10） |
| 无调用证据 | 其余 63 个 missing 槽（`CreateTexture 0x5C`、`CreateDepthStencilSurface 0x74`、`StretchRect 0x88`、`GetTexture 0x100`…） | `comUnsupported`；⛔ 不按 SDK 表补 |
| **命名/元数错位（既有）** | 表里 `0x108 GetTexture` / `0x110 GetTextureStageState` / `0x118 GetSamplerState` / `0x11C ValidateDevice` | 真实槽序是 `0x100 GetTexture` / `0x108 GetTextureStageState` / `0x110 GetSamplerState` / `0x118 ValidateDevice` / `0x11C SetPaletteEntries`（本机 mingw `d3d9.h` 逐条核对）。**今天无 device 调用点**（`com.md` §4 反向结论），但若被调用会**元数错位**（栈按 `argc+1` 结算）⇒ §6 #6 |

`IDirect3D9`（`d3d9.cpp:1892`）：17 槽里声明 9 槽（`GetAdapterCount/ModeCount/EnumAdapterModes/GetAdapterDisplayMode/
CheckDeviceFormat/CreateDevice` + IUnknown），缺 8 槽；**没有 `IDirect3D9Ex` 面**。

### 1.2 `ID3DXEffect`（`src/shims/d3dx9_effect.cpp:2189`，陷阱注释 `:2186,2204-2206`）

- vtable 上界 `0x118` = 71 槽；声明 **16** 槽：`fn != nullptr` **13** + `fn == nullptr` **3**（`0x110 GetDevice` / `0x114 OnLostDevice` / `0x118 OnResetDevice`）；其余 55 槽 `comUnsupported` ⇒ 会 trap 的 effect 槽 = **55 missing + 3 null = 58**。
- 引擎实际调用面（S0 + A 单）：`+0x08 Release` · `+0x78 SetFloat` · `+0x88 SetVector` · `+0x98 SetMatrix` · `+0xD0 SetTexture` · `+0xE8 SetTechnique` · `+0xFC Begin` · `+0x100 BeginPass` · `+0x104 CommitChanges` · `+0x108 EndPass` · `+0x10C End`。**全部已实现**（只记状态；draw 由 `publishDrawProgram` 发布给流水线）。
- ★ `d3dx9_effect.cpp:2186/2205-2206` 的“`OnLostDevice`/`OnResetDevice` 未取证”**已被 EA 推翻**：`0x499CA1` / `0x4A8657`（§2 #5/#6）。
- caps：`fillCaps` 固定 `PS=0xFFFF0200` / `VS=0xFFFE0100`；`effectCapsGuard()` 用 4 份 pin 的**字节**解析 `required`，与 `kBindings ∪ kVertexBindings` 做**双向硬等式**（`caps.md` §3）。设备 vtable 的 shader 槽**不在**等式里（`caps.md` §3 末条）——这是正确口径，本单不把它改成“有 shader 槽才算 VS 能力”。

### 1.3 `ID3DXMesh` / `.x`（`src/shims/d3dx9_mesh.cpp:1110`；`src/runtime/d3dx9_mesh.h`）

- vtable 上界 `0x74`（接口外哨兵）；30 槽：`fn != nullptr` **22** + `fn == nullptr` **8**（`0x30 CloneMesh`、`0x50/54 Convert*`、`0x58 GenerateAdjacency`、`0x5C UpdateSemantics`、`0x68/6C Optimize*`、`0x74` 哨兵）。
- 已实现：`DrawSubset`（FVF 路 + 属性范围）、`GetNumFaces/Vertices`、`GetFVF/Declaration/NumBytesPerVertex/Options/Device`、`CloneMeshFVF`（**只支持同 FVF**，`d3dx9_mesh.cpp:896-901` 对异 FVF **loud trap**）、`GetVertexBuffer/GetIndexBuffer`、`Lock/Unlock Vertex/Index/Attribute`、`Get/SetAttributeTable`。
- `.x` 载入：`D3DXLoadMeshHierarchyFromXInMemory` 只收 MSZip / binary；文本 `.x` / `Skin` / `Animation*` / `PatchMesh` / `PMesh` / 非三角面 / 非规范 FVF ⇒ `D3DXERR_INVALIDDATA` + 点名（`REQ-01M8W453NH8RWMPANW5Y1J5J5E` §未做）。
- 帧树在 **guest 侧**：loader 只写 `frame+0x04`(matrix) / `+0x44`(container) / `+0x48`(sibling) / `+0x4C`(first child)，**不写** `+0x00 Name`（guest `CreateFrame` 自己 memcpy；`d3dx9_mesh.cpp:21-23`）。这与 `D3DXFRAME` 布局一致（本机 mingw `d3dx9anim.h:107-114`：`Name` 0x00、matrix 0x04..0x43、container 0x44、sibling 0x48、child 0x4C）⇒ `D3DXFrameFind` 可沿 guest 内存走。
- 真资产读数：`SAKURA1.X`（`DATA1.ALF` off=478262140 len=3678）→ `Line001` / 96 verts / 92 faces / stride 32 / **FVF 0x112**（有 NORMAL）/ 1 material / `sakura1.BMP`；`*ppAnimController=NULL`。

### 1.4 D3DX9 导入（19 条；`imports.md` §2 / 本文件只列 3D 面）

| 现状 | 导入 | 说明 |
|---|---|---|
| implemented | `D3DXCreateEffectFromResourceA`（`:2350`）· `D3DXLoadMeshHierarchyFromXInMemory`（`:1370`）· `D3DXCreateTexture` / `FromFileInMemory` / `LoadSurfaceFromSurface` · `D3DXCreateSprite` · 10 个矩阵/向量函数 | 其中 4 个 effect 资源走 pin；`.x` 走 loader |
| **trap** | `D3DXFrameFind`（`register_import_gaps.cpp:19`）· `D3DXComputeNormals`（`:18`） | 各 1 站点；本单 P1/P2 |
| **trap** | `d3d9!Direct3DCreate9Ex`（`register_import_gaps.cpp:17`） | 本单 P4（有证据排除） |

`D3DXCompileShader*` **不在导入表**；引擎唯一的 shader 入口是 `D3DXCreateEffectFromResourceA`（4 资源）——这是 §2 #10 的关键负向证据之一。

### 1.5 GPU 后端（fixed-function / shader / effect / .x / 蒙皮）

| 面 | 现状 | 落点 |
|---|---|---|
| 顶点 | CPU 变换 + 光照 + 裁剪；`transformVertex` / `applyLighting` / `clipHomogeneous` / `toScreen`；GPU 只做屏幕空间三角形 | `runtime/d3d9_pipeline.cpp` |
| 片元（fixed-function） | 6 个带纹理置换 + 1 个无纹理 `PSMain`（MSL + DXBC 双源） | `runtime/d3d9_gpu.cpp:127-147,282-325` |
| effect | `FxVSMain` + 5 个 PS（`FadePs20/FadePs10/SlideBlurPs20/ZoomBlurPs20/SnowPs10`）；按资源 id / (entry, profile) 查表；**未收录 ⇒ 启动硬等式红 / 运行期 `pipelineTrap`** | `d3d9_gpu.cpp:163-233,353-448`；`d3dx9_effect.cpp` |
| 透视校正 | 逐顶点 `invw` + 片元 `uv/invw`、`color/invw`（B 单已拆 `invw != 1` 整批拒） | `docs/03-emulator/gpu-perspective.md` |
| GPU 准入拒批（3D 相关） | `bit30 alpha test` · `bit31 FLAT` · `bit33 stage≥1` · `bit36 非 32bpp 纹理` · `bit37 寻址` · `bit38 过滤` · `bit44 effect 其余拒批`——**整批拒 + 具名位 + 0 像素** | `d3d9_pipeline.cpp:4209+` |
| `.x` | binary MSZip / binary 已实现；文本 / 蒙皮 / 动画拒绝 | §1.3 |
| 蒙皮 / 动画 | **未实现**（`ID3DXSkinInfo` / `ID3DXAnimationController` 无对象；`*ppAnimController=NULL`，游戏 4 个读点判空） | `REQ-01M8W453NH8RWMPANW5Y1J5J5E` §未做 |

### 1.6 汇总：今天 3D 面会 loud trap 的入口

1. **任何 `.x` mesh container 的渲染**：`sub_479A80` 在 `[container+0x54]==2` 时调设备 `+0x134`（§2 #3）⇒ 今天必停。
2. **任何走显式 ResetDevice 的路径**（设置/显示变更、**最大化窗口 / Alt+Enter**）：`+0x40` / `+0x0C`，随后 effect `+0x114/+0x118` ⇒ 停。
3. **`.x` 层级载入后的按名绑帧**：`D3DXFrameFind` ⇒ 停。
4. **无 NORMAL 的 `.x` mesh container**：`CloneMeshFVF`（异 FVF）先停，`D3DXComputeNormals` 根本到不了 ⇒ 停。
5. **F1 截图**：`+0x70 CreateRenderTarget` 已实现（2026-12-03 P3）。
6. **MF/WMV/MP4 影片**：`Direct3DCreate9Ex` ⇒ 停（已证明不属正常路径，§2 #7）。

---

## 2. 缺失接口 × 路径判定

> “在不在正常路径”按新裁决判：**在** ⇒ 实现；**未证明不在** ⇒ 默认实现；**证明不在** ⇒ 才允许不做，且证据写在这里。

| # | 接口 / 槽 | 调用点 EA | 场景 | 在正常路径？ | 证据 | 结论 |
|---:|---|---|---|---|---|---|
| 1 | `IDirect3DDevice9 +0x0C TestCooperativeLevel` | `0x498842` / `0x498A02` | 丢设备 / 复位轮询 | **在**（显式 Reset 协议；Present 丢设备链我们不会触发，见下） | `sub_498930` 里 `[ecx+0Ch]` + `cmp edi,88760869h`（DEVICENOTRESET）→ `+0x40`；`sub_498720` 同形。函数入口“ResetDevice 1./2.”串 `0x4987ED` / `0x4989CA` | **实现**：恒 `D3D_OK`（我们的设备不会真丢，偏差见 §3 P0） |
| 2 | `IDirect3DDevice9 +0x40 Reset` | `0x49881F` / `0x498878` / `0x498A3E` | 同上 + 设置/显示变更 | **在** | `sub_498720` 被 `sub_413DD0` 在 `0x4144EB` 调用（读 `display:LimitAero`/`display:VirtualFullScreen`/`display:ForceScreen` 后）；`sub_413DD0` 还被 `IAGEService` vtable `0x526B10`（`sub_4762A0` tail）、WndProc 的 **SC_MAXIMIZE(0xF030)** 与 **SC_KEYMENU(0xF100, lParam=0x0D，Alt+Enter 形态的全屏切换)** 分支（`0x4B9952/0x4B99A1/0x4B99AD`，即**最大化窗口 / Alt+Enter** 就会走 Reset）、脚本 opcode `0x2CF`（表项 `0x416EF2` → `sub_4263D0` → `0x426412`）调用 | **实现**（最小语义，见 §3 P0） |
| 3 | `IDirect3DDevice9 +0x134 SetSoftwareVertexProcessing` | `0x479B99`（`push 1`）/ `0x479D55`（`push 0`） | **每个 mesh container 的 3D 渲染**（设/清 SWVP） | **在** | `sub_479A80`：`cmp [esi+54h],2` → `[ecx+134h]`；`sub_47A0A0` 遍历帧树，`0x47A0B4` 调 `sub_479A80`；container `+0x54=2` 由 `0x47A2AC` 在 `CreateMeshContainer` 写 | **实现**：记状态 + `S_OK`（本线顶点处理恒为 CPU，偏差见 §3 P0） |
| 4 | `IDirect3DDevice9 +0x70 CreateRenderTarget` | `0x4B4C5F`（7 参数） | **F1 截图**（CaptureBuffer → BMP） | **不在主线进度路径，但是用户可见功能**（F1） | `sub_4B4B90`（错误串“CaptureBuffer エラー：レンダリングターゲットサーフェイス作…”）被 `sub_408790` 在 `0x408981` 调用；`sub_408790` 读 `system:SaveBMPPath`、写 BMP。入口：WndProc `0x4B92F0` 在 `0x4B93B3`（`cmp ebx,70h` = **VK_F1**）+ `[ecx+77804h]&1` 闸；另一入口是 `IAGEService` vtable 方法 `sub_476580`（tail；表项 `0x526B98`） | **实现**（P3；代价小、标准 API；若预算紧可降级为“已知偏差”，但证据要保留） |
| 5 | `ID3DXEffect +0x114 OnLostDevice` | `0x499CA1` | 设备丢失/复位**前**遍历 5 个 effect | **在**（Reset 协议） | `sub_499C30`：`lea esi,[ebx+0B590h]`、`edi=5`、`[ecx+114h]`；被 `sub_498720` `0x49873B` 与 `sub_498930` `0x49893F` 调用 | **实现**：状态级 no-op + `S_OK`（推翻 `d3dx9_effect.cpp:2205` 的“未取证”） |
| 6 | `ID3DXEffect +0x118 OnResetDevice` | `0x4A8657` | 复位**后**遍历同 5 个 effect | **在** | `sub_4A8620`：同数组、`[ecx+118h]`；被 `sub_498720` `0x4988AE` / `sub_498930` `0x498A74` 调用 | **实现**：no-op + `S_OK`（推翻 `:2206`） |
| 7 | `d3d9!Direct3DCreate9Ex` | `0x47C95F`（2 参数：`0x20`, `&out`） | **MF / DXVA2 影片后端**（硬件解码） | **不在**（有证据） | ① 唯一站点在 `sub_47C910`（`EnterCriticalSection` + `Direct3DCreate9Ex` → `CreateDeviceEx`(+0x50) → `DXVA2CreateDirect3DDeviceManager9` → `IDirect3DDeviceManager9::ResetDevice`(+0xC)）；② 只被 `sub_47FAA0` ← `sub_4803B0`（`MFStartup`）← `sub_488DC0`（影片 Init）调用；③ `sub_488DC0` 按 `[esi+43Ch]` 分路：**1 ⇒ MF**，而 `+0x43C` 只由 `sub_487A80` 写：文件名 `strstr("WMV")` / `strstr("MP4")` ⇒ 1，否则 0（`0x487A90` / `0x487A98` / `0x487AB8`）；④ 发行影片是 **MPEG-1 PS**（`REQ-01M6T07SC0XN81G1MZJYJXXGV9` §不做：名字含 WMV/MP4 才可达；ALF 影片 `MVS*.MPG` 等）；⑤ MF 侧 `MFCreate*` / `DXVA2Create*` 已按 `E_FAIL` no-op（`src/shims/mf_video.cpp:5-6`） | **不做**：保持 loud trap；改 SCOPE/需求口径为“MF/WMV/MP4 专用，发行资产不可达”。⚠ **别名 `Direct3DCreate9` 不够**：guest 随后调 **`+0x50 CreateDeviceEx`**（7 参数：Adapter=0 / HAL=1 / hFocusWindow=0x44 / BehaviorFlags=arg_0 / pPresentParams / pFullscreenMode=0 / ppDevice），而 `IDirect3D9` 只到 `+0x40`；本机 mingw `d3d9.h` 的 `IDirect3D9Ex` 在 `CreateDeviceEx` 前插了 3 个 `*Ex` 显示模式方法 ⇒ `CreateDeviceEx=+0x50`、`GetAdapterLUID=+0x54`。真做 = 22 槽 Ex 面 + `IDirect3DDevice9Ex`，而收益仅是“让 MF 路径干净失败”（影片仍解不了） |
| 8 | `d3dx9_43!D3DXFrameFind` | `0x479988`（2 参数：root, name） | `.x` 层级载入后**按名绑帧** | **在 `.x` 模型加载路径**；是否在主线战斗/迷宫路径【待核】 | `sub_47A140`（`D3DXLoadMeshHierarchyFromXInMemory` 站点 `0x47A16C`）→ 成功后立即 `sub_47A050`（`0x47A182`）→ `sub_4799A0`（`0x4799C7` 调 `sub_479980`）→ `D3DXFrameFind`；`sub_47A050` 从 `0x4A0640` 的调用链挂在脚本 opcode **0x329**（表项 `0x4171A4` → `sub_426EB0`）。`data/requirements/01M6GJMENJ8XEK4ZPTA768YBPW.md:60` 的 ADV `sn0000` 足迹：**`.x` 模型 0x329 = 0 次** ⇒ 主线可达性【待核】；用户 2026-12-03 已明确要求 `.x` 层级 ⇒ 默认实现 | **实现**（P1） |
| 9 | `d3dx9_43!D3DXComputeNormals` | `0x47A353`（2 参数：mesh, adjacency=0） | `.x` mesh container **缺 NORMAL** 时补法线 | **条件在**（FVF 无 `D3DFVF_NORMAL`）；发行的 `SAKURA1.X` FVF=0x112（有 NORMAL）⇒ 该资产不触发 | `sub_47A250`（CreateMeshContainer）：`GetFVF`（+0x18）`& 0x10` 为 0 ⇒ `GetFVF`（再取一次）|0x10 → `GetOptions`（+0x24）→ `CloneMeshFVF`（+0x2C，FVF 加宽）→ `D3DXComputeNormals(pMesh, 0)`。★ 这段的 push 是**外层参数先压栈**（MSVC 参数调度），不是 GetFVF 带 2 个参数；按最终栈形状解出 `CloneMeshFVF(options, fvf|NORMAL, device, &container->pMesh)`【已核，见 §6 #3】 | **实现**（P2）+ **`CloneMeshFVF` 的“加 NORMAL”加宽**（否则 guest 在 ComputeNormals 之前就 trap） |
| 10 | device `0x16C/0x170/0x1A8/0x1AC`（`Create/SetVertexShader`、`Create/SetPixelShader`） | **无** | — | **不在**（有证据） | ① `com.md` 的 2,648 个 vtable 站点里**没有**这些槽；② 本次对 `.text`（RVA 0x1000, 0x11B600 B）+ `poly`（RVA 0x1C3000, 0x800 B）做**字节级**扫描：`mov r32,[r/m+disp32]`（`8B /r`，mod=10）与 `call [r/m+disp32]`（`FF /2`，mod=10）在 `disp ∈ {0x16C,0x170,0x1A8,0x1AC}` 上 **0 命中**（正控：`0x134` 命中 `0x479B90/0x479D4C`，`0x114` 命中 `0x479ACE` 等已知站点）；`lea` 的同偏移命中（`0x49AC2A` 等）都是**对象字段**（16 dword 矩阵拷贝）或 CRT 折叠函数，不是 vtable 方法加载；③ 引擎无 `D3DXCompileShader*` 导入，唯一 shader 入口是 `D3DXCreateEffectFromResourceA` 的 **4 份固定资源**（已 pin、已预翻译）；④ 设备 shader 槽**不在** caps 硬等式里（`caps.md` §3） | **不做**：保留 loud trap；文档口径改成“设备 shader 槽不实现，因为唯一 shader 面走 effect 预翻译表；⛔ 不引入运行期字节码翻译器”。若将来某资产真的直接建 shader，必须**先证明字节码集合固定、可预提取**，再另开单 |
| 11 | `ID3DXEffect +0x110 GetDevice` | **无** | — | 未证明在 | 0 站点；引擎用全局 `dword_55DA00` 取设备，不用 effect 的 GetDevice | 保持 `fn=nullptr`（trap），不补 |
| 12 | `ID3DXMesh` 未实现槽（`0x30/50/54/58/5C/68/6C`） | **无直接证据**（`sub_479A80` 只调 `+0x0C DrawSubset`） | — | 未证明在 | 0 站点；`GenerateAdjacency` 的 trap 已有用例（`d3dx9/mesh-hierarchy · unsupported-slot`） | 保持 trap；**例外**：`0x2C CloneMeshFVF` 的“加 NORMAL”是 #9 的前置，必须在 P2 实现 |
| 13 | 其余 63 个 device missing 槽（71 − 4 有证据 − 4 shader） | 无 | — | 未证明在/不在 | `com.md` §4 反向结论：除 4 个有证据槽外，其余 0 个有【已核】调用点 | 不 blanket 实现；继续 loud trap（点名 iface+偏移）。真跑 3D 场景撞到 ⇒ 以现场 EA 另补 |

**“3D 战斗场景需要的其它槽”（按实际调用面）**：device 归因站点共 159（`com.md` §3），落在
`0x1C/0x44/0x48/0x68/0x6C/0x78/0x80/0x90/0x94/0xA4/0xA8/0xAC/0xB0/0xB8/0xBC/0xC0/0xC4/0xCC/0xD4/0xE4/0xE8/0xEC/
0x104/0x10C/0x114/0x144/0x148/0x14C/0x158/0x15C/0x160/0x164/0x168/0x190/0x1A0` 等槽——**除 #1–#4 外全部已实现**。
3D 模型渲染还调用 **`ID3DXMesh::DrawSubset`（+0x0C）**：`sub_479A80` 在 `0x479BF9` / `0x479CEF` / `0x479DF3`
三处 `mov edx,[ecx+0Ch]` + `push <attr>` + `call edx`（`[esi+50h]` / `[esi+24h]` 是 mesh 容器里的 mesh）——
**已实现**（`d3dx9_mesh.cpp` 的 `shimMeshDrawSubset`），不是缺口。
⇒ 3D 场景的 API 面缺口不是“一堆设备方法”，而是：**设备丢失 3 槽 + SWVP + effect 2 槽 + mesh 的 FrameFind/
ComputeNormals/CloneMesh 加宽 + （可选）CreateRenderTarget**；其余是 GPU 准入能力（bit30/31/33/36/37/38），
不是接口（§6 #5）。

---

## 3. 实施阶段

> 每阶段独立可构建 / 可单独回归；⛔ 不把“全量 ctest”当判据（AGENTS §18）。
> ★ 分档见 §0：**P0–P3 是真实接口实现**；**P4–P5 是“有证据排除”**（不写代码）。
> effect 的 4 份资源继续走**既有预翻译表**（200/201/202/203 → MSL/DXBC），P0–P3 **不新增**任何
> HLSL / shader 字节码翻译器；设备 shader 槽也不在这条路线里（§2 #10）。
> 判据优先用**合成 COM 调用 / 纯夹具**；需要 GPU 的标出来（无 GPU ⇒ SKIP 77，⛔ 不假绿）。
> 资产面：P0 的 effect 段用现有 `d3dx9-effect` 的 `LIFT_AGE_EXE`（CMake 注入；缺 ⇒ SKIP 77）；P1/P2/P3 不需要游戏资产；
> P3 的像素档可选 GPU。⛔ 本计划不新增 assets 档用例、不跑真游戏。

### P0 · 设备丢失最小语义 + `SetSoftwareVertexProcessing`（3D 渲染先不再必停）

**改哪些**

| 文件 | 改动 |
|---|---|
| `src/shims/d3d9.cpp` | 方法表加 `0x0C TestCooperativeLevel` / `0x40 Reset` / `0x134 SetSoftwareVertexProcessing`；新增 `shimTestCooperativeLevel`（`S_OK`）、`shimReset`（读 `D3DPRESENT_PARAMETERS` → `d3d9::resetDeviceState`）、`shimSetSoftwareVertexProcessing`（写状态 + `S_OK`） |
| `src/runtime/d3d9.h` | `DeviceInfo` 加 `bool software_vertex_processing`；新增 `resetDeviceState(...)` 声明；`kDeviceStateObjectOff` 注释更新 |
| `src/runtime/d3d9.cpp` | `kDvSoftwareVp = 64`，`kDvBytes 64 → 68`（`deviceStateOf` / `deviceInfoOfState` / `destroyDeviceState` 的 `committed` 判据同步）；`createDeviceState` 写 0；`resetDeviceState`：复用 `readPresentParams` 的校验口径（MSAA=0 / SwapEffect∈{1,3} / BackBufferCount≤1 / 格式与尺寸支持 / interval 白名单）→ 重建 backbuffer arena（尺寸/格式变时）→ `destroyForDevice` + `createForDevice`（重置状态 + 重建深度）→ 回写 `kDv*` |
| `src/shims/d3dx9_effect.cpp` | `effectMethods()` 的 `0x114/0x118` 从 `nullptr` 改为 `shimEffectOnLostDevice` / `shimEffectOnResetDevice`（`S_OK`；可加 `EffectInfo` 的 `lost/reset` 计数供诊断/夹具） |
| `tests/d3d9.cpp` | 新 case：`d3d9/device-lost-minimal`（0x0C/0x134/0x40 的返回与状态）、`d3d9/reset-recreates-target`（64×64 → Reset 32×32；`deviceInfo` 尺寸/arena 变化；旧 arena 回收；viewport 回默认；坏参数 ⇒ `INVALIDCALL` 且状态不变） |
| `tests/d3dx9_effect.cpp` | `d3dx9-effect/object-slots` 追加：`+0x114`、`+0x118` 从 guest 调 ⇒ `kOk`，随后 Begin/End 仍工作 |

**最小可用 vs 完整语义**

- **最小可用**：`TestCooperativeLevel` 恒 `S_OK`；`Reset` 校验参数 + 重建后缓冲/深度 + 重置流水线状态 + `S_OK`；
  `SetSoftwareVertexProcessing` 只记录；effect 两槽 no-op `S_OK`。
- **完整语义**（本单不做，写清偏差）：`D3DPOOL_DEFAULT` 资源在 Reset 时释放/由 app 重建；swap chain / 全屏模式 /
  cursor / gamma / `D3DERR_DEVICELOST` 状态机。理由：本线 Present 恒 `S_OK`（`d3d9::present`），设备**不会真丢**；
  Reset 只在显式设置/显示变更时由 guest 调。⇒ 我们“把 Reset 当成同设备重建后缓冲 + 清状态”，而把
  **所有资源当 managed**（不因 Reset 释放纹理/VB/IB）。这是显式偏差，⛔ 不写成“D3D9 等价”。
- **effect**：我们的 effect 状态没有任何 device-owned 资源（只记 guest 内存里的名字/参数/纹理 EA），
  所以 `OnLostDevice`/`OnResetDevice` 的**最小 no-op 就是忠实的**；若将来把 GPU pipeline/资源挂到 effect 上，必须回来实现释放/重建（§6 #7）。

**能红在哪（改前）**：`callMethod(device, 0x134, {1})` ⇒ `comUnsupported` trap（`cpu.running=false`，`stop_why=unimplemented COM vtable slot`）；
`0x0C` / `0x40` 同；`callMethod(effect, 0x114/0x118, {})` 同。⇒ 现有 `d3d9` / `d3dx9-effect` 一旦调用就红。

**风险**：`Reset` 的 `destroyForDevice + createForDevice` 会释放“设备替 guest 持的绑定引用”（纹理/流/索引/RT）；
假设 guest 自己持有资源的引用（正常 COM 用法成立）。若某资源只被设备引用，就会提前回收——写进 §6 #9 待核；
先按“最小 + 当 managed”实现，真跑 3D 设置切换时再核。实现次序上**先建新 arena/流水线、成功后再销毁旧的**；中途失败保持旧状态并回 `D3DERR_INVALIDCALL`（⛔ 不留半个设备）。

---

### P1 · `D3DXFrameFind`（真实接口实现）

**改哪些**

| 文件 | 改动 |
|---|---|
| `src/runtime/d3dx9_mesh.{h,cpp}` | 新增 `frameFind(X86&, root_ea, name_ea, &result, why)`：读 `frame+0x00 Name`（guest 字符串，限长 + committed 校验）、`strcmp`；递归顺序 = 本节点 → `+0x4C` 子树 → `+0x48` 兄弟；加深度/节点上限（环/畸形 ⇒ loud trap 或 `why`，二选一并写死） |
| `src/shims/d3dx9_mesh.cpp` | `registerD3DX9MeshShims` 里 `shims.add("d3dx9_43","D3DXFrameFind",Conv::Stdcall,2,&shimD3DXFrameFind)`；按 §1.3 的布局走 guest 内存 |
| `src/shims/register_import_gaps.cpp` | ⛔ **不手改**（文件头明写由 `pnpm tools lift sync --write` 生成）；实现后跑 `pnpm tools lift sync --write` + `pnpm tools lift check` 让 17-19 行少一条 |
| `tests/d3dx9_mesh.cpp` | 合成 `.x` 扩成 **root + child + sibling**；新 case `d3dx9/mesh-hierarchy · frame-find`：命中 root / 子 / 兄弟、未命中返回 0、空 name、重复名取先序第一个（口径待核，见 §6 #1） |

**最小可用 vs 完整语义**：最小 = 先序深度优先 + 精确 `strcmp`；完整 = 真 D3DX 的重复名次序 / 畸形树行为
（无公开实现可对拍，标【待核】）。**偏差**：节点/深度上限（防 guest 环）；超限 loud trap，⛔ 不静默返回 0。

**能红在哪（改前）**：`D3DXFrameFind` 是 `addUnimplemented` ⇒ 调用即 trap；新 case 在改前红在 `stop_why`。

---

### P2 · `D3DXComputeNormals` + `CloneMeshFVF` 的“加 NORMAL”加宽

**为什么必须带加宽**：§2 #9 的 guest 分支先 `CloneMeshFVF(options, fvf|NORMAL, device, &container->pMesh)`
再 `D3DXComputeNormals(pMesh, 0)`。当前 `shimMeshCloneMeshFVF` 对异 FVF **loud trap**（`d3dx9_mesh.cpp:896-901`）
⇒ 只实现 ComputeNormals 也到不了它。**这是本阶段真正的范围**。

**改哪些**

| 文件 | 改动 |
|---|---|
| `src/runtime/d3dx9_mesh.{h,cpp}` | ① FVF 布局解析（`D3DFVF_POSITION_MASK` / `NORMAL` / `TEXCOORD*`，stride 已知）；② 新 `computeNormals(cpu, state, adjacency_ea, why)`：读 VB/IB（`meshVertexBufferData/meshIndexBufferData`）、逐面算 `normalize(cross(p1-p0, p2-p0))`（LH + 默认 CW 前向；§6 #2 待核符号/平均权重）、按**顶点号**累加并归一化写回 `NORMAL` 分量；`pAdjacency != 0` ⇒ 当前**忽略**（写日志/记偏差）；③ 加宽克隆：`cloneMeshAddNormal(cpu, src_state, options, out_ea, why)`——dst FVF = src | `D3DFVF_NORMAL`，逐顶点按属性顺序拷贝、新 NORMAL 置 0，重建 VB/IB、属性表原样；④ `duplicateMeshState` 保持“同布局”不动（避免改既有语义） |
| `src/shims/d3dx9_mesh.cpp` | `shimMeshCloneMeshFVF`：`fvf == info.fvf` 走既有同布局；`fvf == (info.fvf | 0x10)` 且源无 NORMAL ⇒ 走加宽；**其它异 FVF 仍 trap**（点名 FVF）。新增 `shimD3DXComputeNormals` 并 `shims.add("d3dx9_43","D3DXComputeNormals",...)` |
| `src/shims/register_import_gaps.cpp` | 同上：由 `pnpm tools lift sync --write` 删 `D3DXComputeNormals` 行 |
| `tests/d3dx9_mesh.cpp` | ① 合成 **无 MeshNormals** 的 `.x`（FVF 0x102）；guest 走“GetFVF → CloneMeshFVF(0x112) → D3DXComputeNormals” ⇒ `LockVertexBuffer` 断言 stride 32、NORMAL 分量 = 期望（平面四边形，±Z 由绕序决定；§6 #2）；② 负控：不改 FVF 的克隆、以及 **ComputeNormals 直接作用在无 NORMAL 的 mesh** ⇒ 明确的失败码 + 点名 |

**最小可用 vs 完整语义**：最小 = 逐顶点“归一化面法线的平均”、忽略 adjacency、仅支持“加 NORMAL”；
完整 = adjacency / point reps / D3DX 的精确平均（是否面积加权）与绕序/翻面规则——无真 DLL 对拍 ⇒ 【待核】。

**能红在哪（改前）**：加宽克隆在 `fvf != info.fvf` 分支 trap；`D3DXComputeNormals` 是 `addUnimplemented` trap。
新 case 改前红在 trap 文本。

**风险**：① 绕序符号（法线朝里/朝外）；② 原 mesh 被 guest 覆盖（`ppCloneMesh=&container->pMesh`，且不 Release 旧对象）
⇒ 旧 mesh 对象泄漏一份（与 `REQ-01M8WX0B6CB2XCFN3RX3GSHRF3` 的 mesh 所有权遗留同族）；③ `SAKURA1.X` 不会走这条
（FVF 0x112），所以这条路径没有真资产读数，只有合成夹具。

---

### P3 · `CreateRenderTarget`（F1 截图路径；标准 API，代价小）

**改哪些**

| 文件 | 改动 |
|---|---|
| `src/shims/d3d9.cpp` | 方法表加 `0x70 CreateRenderTarget`；`shimCreateRenderTarget`：校验 `pSharedHandle==0`、`MultiSample==0`、格式 32bpp（21/22，与 `checkDeviceFormat` 的 RT 规则同源）、`Lockable` 允许；`createTextureState(..., levels=1, usage=D3DUSAGE_RENDERTARGET, format, pool)` → `createD3dxSurfaceObject(..., on_zero=destroyTextureState)`；写 `ppSurface` |
| `src/runtime/d3d9.cpp` | `createTextureState` 增加“**独立表面**”标记（`TextureInfo.standalone`）；**只有 `CreateRenderTarget` 标上**；`CreateOffscreenPlainSurface` **不标**（P2 复审修正：标了会让 `d3d9p/set-render-target-offscreen-refused` 变放行） |
| `src/runtime/d3d9_pipeline.cpp` | `setRenderTarget` 的 ownerless 判据：`owner==0 && is_texture_surface && !standalone` 才拒；standalone（CreateRenderTarget / CreateOffscreenPlainSurface 建的）⇒ 放行（绑定期靠对 surface 自身的 AddRef 保住状态块 + 像素块） |
| `tests/d3d9.cpp` | 新 case `d3d9/create-render-target`：`CreateRenderTarget(64,64,21,0,0,0,&out)` ⇒ S_OK；`SetRenderTarget(0,out)` ⇒ S_OK；`Clear(TARGET,0xFF112233)`；`GetRenderTargetData(out, offscreen)`；`LockRect` 读回像素 == 颜色；`SetRenderTarget(0,0)` 复原；负控：16bpp / MSAA≠0 ⇒ 失败码 |

**最小可用 vs 完整语义**：最小 = 32bpp RT + 绑定 + 清/读回；完整 = MSAA、shared handle、`Lockable` 语义、
默认池资源在 Reset 时失效——都不做（有明确拒绝/日志）。**偏差**：RT 表面当作“独立 managed 表面”，Reset 不释放它
（真机默认池会失效）；F1 截图在 Reset 后仍能工作，比真机更宽松。

**能红在哪（改前）**：`0x70` 是 `comUnsupported` trap。

---

### P4 · `Direct3DCreate9Ex`：**有证据排除**（不做）

- **证据链**：§2 #7。要点：唯一站点在 MF/DXVA2 影片初始化；通道 1 只由文件名含 `WMV`/`MP4` 触发
  （`0x487A80`）；发行影片 MPEG-1；MF 侧已 `E_FAIL`；真做要 22 槽 `IDirect3D9Ex` + `IDirect3DDevice9Ex`，
  收益仅是“让不可播放的影片干净失败”。
- **动作**：不改代码（保持 `addUnimplemented` trap）；把 `SCOPE.md` / `platform-effort.md` / 视频需求单的口径
  改成“MF/WMV/MP4 专用，发行资产不可达”；`register_import_gaps.cpp` 的 reason 由 `tools/lift.mjs` 的
  `MODULE_REASONS` 统一改（⛔ 不手改派生文件）。
- **可选（需用户拍板）**：把 trap 改成 `addStub` 返回 `D3DERR_NOTAVAILABLE(0x8876086A)`，让 WMV/MP4 路径
  **优雅失败**而不是停机器。默认**不做**（保持“未实现 = 响亮停”的政策；且发行资产不会走到）。
- **判据**：无 CTest；用“`rg` 唯一站点 + 分支证据”作为文档证据；若将来真的加入 WMV/MP4，另开单（MF/解码），
  不把它算成 3D 缺失。

---

### P5 · 设备 shader 槽：**有证据排除**（不做）

- **证据链**：§2 #10（字节级 0 命中 + 无 `D3DXCompileShader*` + 4 份固定 effect 资源 + caps 等式不含设备槽）。
- **动作**：不改代码（保持 trap）；改 `SCOPE.md` / `caps.md` / GPU 路线单口径：
  “设备 shader 槽不实现；唯一 shader 面是 effect 的**构建期预翻译表**；⛔ 不引入运行期 HLSL/字节码翻译器”。
- **若将来证明某资产直接建 shader**：先证明字节码集合固定 / 可预提取，再按“预翻译表”路线另开单；
  ⛔ 不要先写通用翻译器当兜底。
- **判据**：无 CTest；负向证据可复现（§4.4 的字节扫描）。

---

## 4. 测试策略

> 不跑真游戏（AGENTS §18）。优先**合成 COM 调用 / 纯夹具**；GPU 只在像素判据需要时用，无 GPU ⇒ SKIP 77。
> 档位口径按**注册位置**（AGENTS §12.4）：GPU 臂是顶层注册 + `SKIP_RETURN_CODE 77`，不是另开 `assets` 档；
> `d3dx9-effect` 的 game-PE 依赖由 CMake 注入、缺了 SKIP 77（既有事实，不改注册位置）。

### 4.1 pure（默认 `ctest`）

| CTest / check | 新增内容 | 红了意味着什么 |
|---|---|---|
| `d3d9` · `d3d9/device-lost-minimal` | `+0x0C` / `+0x134` / `+0x40` 的返回 + 状态 | 设备丢失最小语义退化成 trap / 状态没记 |
| `d3d9` · `d3d9/reset-recreates-target` | Reset 64→32、arena 换代、viewport 默认、坏参数不变 | Reset 没重建目标 / 静默接受坏参数 |
| `d3d9` · `d3d9/create-render-target` | RT 创建/绑定/Clear/GetRenderTargetData/LockRect | RT 路径只“返回成功”没真建像素 |
| `d3dx9-effect` · `d3dx9-effect/object-slots`（扩展） | `+0x114/+0x118` ⇒ S_OK 且 effect 仍可用。⚠ 该 CTest 需要 `LIFT_AGE_EXE`（CMake 注入；缺 ⇒ SKIP 77，⛔ 不假绿） | OnLost/OnReset 又变回 unsupported / no-op 破坏了状态 |
| `d3dx9/mesh-hierarchy` · `frame-find` | root/child/sibling/未命中/空 name/环上限 | FrameFind 走错布局 / 没递归 / 不校验 |
| `d3dx9/mesh-hierarchy` · `normals` + `clone-add-normal` | 无 NORMAL `.x` → 加宽克隆 → 法线逐 float | 加宽 stride/属性错位 / 法线算法错 / 绕序反了 |
| `d3dx9/x-parse`（既有） | 不改；无 NORMAL `.x` 的解析段可复用 | — |
| `d3d9-pipeline`（既有） | 不改；`SetRenderTarget` 的 standalone 放行由 `d3d9/create-render-target` 覆盖 | — |

### 4.2 GPU（无 GPU ⇒ SKIP 77；不新增 assets 依赖）

| CTest | 用途 |
|---|---|
| `d3d9-gpu` | 可加：RT 绑定 → 画一个三角形 → 读回像素（验证“真 RT”而非只清屏）；沿用隐藏窗口 + `SDL_VIDEODRIVER=dummy` |
| `d3d9-pipeline-gpu` | 可加：`SetRenderTarget(RT)` + 透视批（任意 `w`）→ 读回（确认 RT 与透视校正不互斥） |

### 4.3 assets / 真 run

- **不新增**：`D3DXComputeNormals` 的合成夹具已覆盖算法；`D3DXFrameFind` 的合成帧树已覆盖布局。
- 可选：`LIFT_D3DX_X_SAMPLE=<SAKURA1.X>` 的既有 `d3dx9/mesh-hierarchy · sample` 可顺手加一行
  `D3DXFrameFind(root, "Line001")`（真实资产名；不设 env ⇒ 整段跳过，⛔ 不让它成为用例存在前提）。
- 3D 战斗/迷宫场景的真可达性**不作判据**（AGENTS §18）；若将来要看，走 `LIFT_STRESS` 档的具名配方，
  只报读数，不进默认门禁。

### 4.4 负向证据的可复现

- 设备 shader 槽 0 调用：对 `.text`（RVA 0x1000 / 0x11B600 B）与 `poly`（RVA 0x1C3000 / 0x800 B）扫
  `8B /r`（mod=10）与 `FF /2`（mod=10）的 `disp32 ∈ {0x16C,0x170,0x1A8,0x1AC}` ⇒ 0；正控 `0x134` 命中
  `0x479B90/0x479D4C`，`0x114` 命中 `0x479ACE`。
- 关键现场：`node tools/disasm.mjs --at --ea 0x479A80 --lines 337`（SWVP）、`--ea 0x498720 --lines 130`
  （Reset 协议）、`--ea 0x47A250 --lines 60`（加宽+ComputeNormals）、`--ea 0x47C910 --lines 110`（D3D9Ex/MF）、
  `--ea 0x487A80 --lines 30`（WMV/MP4 通道）、`--ea 0x4B93B0 --lines 10`（F1 截图）。

---

## 5. 文档 / 需求单影响（只列，不改）

| 文件:行 | 现在的口径 | 要改成 |
|---|---|---|
| `apps/emulator-lift/SCOPE.md:24` | 3D 行：“D3DX effect / **完整 3D 战斗场景仍不做**；未取证槽 = loud trap” | 新裁决：**3D 默认实现**；排除项单列（`Direct3DCreate9Ex` = MF/WMV/MP4；设备 shader 槽 = 0 调用点/预翻译）；`.x` 文本/蒙皮/动画仍拒绝 |
| `SCOPE.md:40` | “3D 不做”与 Live2D 互斥的前提 | 改成“3D 默认做；Live2D 的 D3D 依赖不再是 3D 的开关” |
| `SCOPE.md:69-71` | §2 被跳过条款：“3D：D3D9 设备状态机 / D3DX effect / .x …；只保留 2D/ADV” | 收窄为“设备 shader 槽 / MF-WMV/MP4 / 文本 .x / Skin·Anim”；设备状态机与 mesh 缺口进实现单 |
| `data/requirements/01M7MNPGETP2CQJ3ACMCGEHKF5.md:33` | “未读到 `GetDevice/OnLostDevice/OnResetDevice`（⛔ 别按应该实现）” | `OnLostDevice`=`0x499CA1`、`OnResetDevice`=`0x4A8657`【已核】；`GetDevice` 仍 0 证据 |
| 同单 `:41` | “`Create/SetVertexShader(+0x16C/+0x170)` 与 `Create/SetPixelShader(**+0x194/+0x198**)`” | 槽号改成 **+0x1A8/+0x1AC**（`caps.md:144` 已对；0x194/0x198 是 `GetStreamSource/SetStreamSourceFreq`）；并写明“按字节扫描 0 调用证据 ⇒ 不实现，走 effect 预翻译” |
| 同单 `:44` / `:59-64` | “GPU 设备 VS 槽仍未实现 / P4 硬等式” | 保留硬等式；补一句“设备 shader 槽不在等式里（`caps.md` §3 末条），VS=1.0 由 CPU `SnowVS` 兑现” |
| `data/requirements/01M8W453NH8RWMPANW5Y1J5J5E.md:33-34` | “`D3DXFrameFind` / `D3DXComputeNormals` 仍是缺口（**本资产不会走到**）” | 拆出新子单：FrameFind 实现；ComputeNormals + `CloneMeshFVF` 加宽实现；保留“SAKURA1 不触发 ComputeNormals”的事实 |
| `docs/03-emulator/d3dx-effect.md:34` | “未取证的 `GetDevice/OnLostDevice/OnResetDevice` ⇒ comUnsupported” | `OnLost/OnReset` 已有 EA 并实现 no-op；`GetDevice` 仍无证据；补“effect 状态无 device-owned 资源 ⇒ no-op 的偏差理由” |
| `docs/03-emulator/d3dx-effect.md:58-64` | §6 未做（Release 到 0 / `*pPasses=1` 等） | 补一条“设备丢失回调已实现；若将来 effect 管 GPU 资源，必须回来做真释放/重建” |
| `docs/03-emulator/caps.md:28-29` / `:51-53` / `:137-139` | “设备 `Create/SetVertexShader` / `Create/SetPixelShader` 仍未实现 ⇒ 被调用即 `comUnsupported`；已声明能力边界” | 保留，但补**证据**：0 调用点（字节扫描）/ 唯一 shader 面 = 4 资源预翻译 / ⛔ 不引入运行期翻译器；并说明“不是缺口” |
| `docs/03-emulator/caps.md:144-146` | 设备 shader 槽位号“按本仓已证槽序**推**的；没有 SDK 头/二进制 vtable 反查” | 本机 mingw `d3d9.h` 已可逐条核对（`CreateVertexShader=0x16C` / `SetVertexShader=0x170` / `CreatePixelShader=0x1A8` / `SetPixelShader=0x1AC`）；可把【待核】降为【已核（公开头）】 |
| `docs/03-emulator/platform-effort.md:331` | “对 Direct3DCreate9Ex 的结果调 vtable **+80**，7 参形态” | 补正：`+80`（十进制）= **`+0x50` = `IDirect3D9Ex::CreateDeviceEx`**（Ex 头在它前面插了 3 个 `*Ex` 显示模式方法）；可把“未知方法”改成具名 |
| 同文件 `:356` | “DXVA2 … macOS 上没有；替换成 VideoToolbox/FFmpeg” | 补：该路径只由 WMV/MP4 文件名触发；发行影片 MPEG-1 ⇒ 不在本线正常路径（与视频需求单一致） |
| 同文件 `:584` / `:786` | “3D 不做”的可接受偏差行 / “3D 不做与 Live2D 互斥” | 标为**过期**，指向新裁决 |
| `data/requirements/01M6GJMENJ8XEK4ZPTA768YBPW.md:57` | “可接受：… 3D 不做（若主线允许）” | 标为过期（spike 的旧口径），指向新裁决 |
| `data/requirements/01M6KTYX5ZYENMPFHHNQTET254.md:63` | “`SCOPE.md` §1 目前是‘3D 不做 / 走 stub’” | 同上，改指针 |

**建议开单**（ID 由 `pnpm tools requirements new` 生成；父挂 `REQ-01M7JHSD5MWTB9N8WJC2Y2T69M`「shim 层 · 图形侧」）：

1. **伞单：3D 场景实现（设备丢失 + mesh 缺口 + 截图 RT）** —— 新裁决的落点；子单=P0–P3；`## 不做` 写 P4/P5 的排除证据。
2. 子单 P0：设备丢失最小语义 + `SetSoftwareVertexProcessing`（verify 指向 `d3d9` / `d3dx9-effect` 的新 check 名）。
3. 子单 P1：`D3DXFrameFind`（verify 指向 `d3dx9/mesh-hierarchy · frame-find`）。
4. 子单 P2：`D3DXComputeNormals` + `CloneMeshFVF` 加宽（verify 指向 `normals` / `clone-add-normal`）。
5. 子单 P3：`CreateRenderTarget`（F1 截图；verify 指向 `d3d9/create-render-target`）。
6. **裁决单（无代码）**：`Direct3DCreate9Ex` + 设备 shader 槽的**排除**；`done_reason` 写本节证据，
   `## 不做` 写“若将来加入 WMV/MP4 或直接 shader，另开单，⛔ 不先写翻译器”。

---

## 6. 风险 / 待核

1. **`D3DXFrameFind` 的重复名次序 / 畸形树行为**【待核】：本计划按“本节点 → 子 → 兄弟”先序；真 D3DX 未对拍。
   节点/深度上限是**我们的偏差**（防 guest 环），超限 loud trap。
2. **`D3DXComputeNormals` 的精确算法**【待核】：面法线是否先归一化再加权（面积加权？）、LH/CW 的符号、
   `pAdjacency` 的作用（point reps）。本计划 = 归一化面法线按顶点号等权平均 + 忽略 adjacency；用平面四边形夹具
   钉住符号（期望 ±Z 明确写进用例注释），⛔ 不声称与真 DLL 逐位一致。
3. **无 NORMAL `.x` 分支的调用形状**【已核】：`sub_47A250` 的 push 是外层参数先压栈（MSVC 参数调度）：
   `CloneMeshFVF(GetOptions(), GetFVF()|0x10, device, &container->pMesh)` 然后 `D3DXComputeNormals(*pMesh, 0)`；
   不是“GetFVF 带 2 参数”。副作用：旧 mesh 被覆盖不 Release ⇒ 每次这种载入泄漏一份 mesh 对象（与
   `REQ-01M8WX0B6CB2XCFN3RX3GSHRF3` 同族，⛔ 不在本单顺手改）。
4. **`.x` 在主线（战斗/迷宫）是否真的可达**【待核】：`data/requirements/01M6GJMENJ8XEK4ZPTA768YBPW.md:60` 的 ADV `sn0000` 足迹 `0x329 = 0`；
   但用户 2026-12-03 明确要求 `.x` 层级、且 `.x` 是“3D 模型”的唯一入口 ⇒ 默认实现；真可达性要靠一次 3D 场景 run。
5. **GPU 准入才是 3D 场景的更大未知**【待核】：`bit30 alpha test` / `bit31 FLAT` / `bit33 stage≥1` / `bit36 非 32bpp`
   / `bit37 寻址` / `bit38 过滤` 都是“整批拒 + 0 像素”。3D 场景（尤其植被/透明/多级纹理）是否命中，没有真场景读数。
   命中 ⇒ **另开 GPU 能力单**（不是 3D 接口缺失）；⛔ 不要用“先关掉拒批”当修复。
6. **`0x100/0x108/0x110/0x118/0x11C` 的既有命名/元数错位**【已核（源码+公开头）】：表里 `0x108` 是 `GetTexture`（2 参），
   真实是 `GetTextureStageState`（3 参）；`0x110`/`0x118`/`0x11C` 同样错一档，且 `0x100 GetTexture` 完全没声明。
   今天无 device 调用点 ⇒ 不红；但 3D 场景若调 `Get*` 会**栈错位**（thunk 按 `argc+1` 弹）。
   建议 P0 顺带修（新增 `0x100`、把 4 个槽改名/改元数），即使没有调用证据也先把表对齐（判据 = 逐槽参数个数）。
7. **effect 资源重载**：当前 `OnLost/OnReset` 是 no-op，因为 effect 状态没有 device-owned 资源；若以后把 GPU pipeline /
   纹理上传缓存挂到 effect 上，必须回来做“丢失时释放、复位时按 pin 重建 + 重新 apply 参数”。写进 P0 的边界注释。
8. **设备丢失状态机**：本线 `Present` 恒 `S_OK`（`runtime/d3d9.cpp` 的 `present`），`TestCooperativeLevel` 恒 `S_OK`
   ⇒ `DEVICELOST → Sleep(100) → 重试 ≤0x32` 的 loop 在 Present 路径上**永远不会发生**；Reset 只由显式
   `sub_413DD0`（设置/显示变更、窗口最大化 / Alt+Enter 全屏切换的 SC_MAXIMIZE/SC_KEYMENU 分支）触发。若将来支持独占全屏/焦点丢失，必须重审这条偏差。
9. **Reset 的资源语义**：本计划“当 managed”（不释放纹理/VB/IB），只重建后缓冲/深度 + 清状态；真机会释放
   `D3DPOOL_DEFAULT`。3D 场景若有 default-pool 纹理，重置后我们的对象仍活着（比真机宽松），不会 UAF；
   但若 guest 自己预期“失效”并重建，会多一份旧对象——【待核】，真跑设置切换时看。
10. **`CreateRenderTarget` 的 ownerless 面**：`setRenderTarget` 当前对“纹理表面但 owner==0”一律拒
    （`d3d9_pipeline.cpp` 的 owner 判据）。CreateRenderTarget 没有父纹理 ⇒ 必须**引入 standalone 标记**
    （或造一个内部 texture owner，二选一）。本计划选“standalone 标记 + SetRenderTarget 放行”，
    同时把 `CreateOffscreenPlainSurface` 也标上（它本来也是独立表面）。风险：放宽 owner 判据时要保留
    “GetSurfaceLevel 漏传 owner = 实现错误”的负控（现有用例）。
11. **`Direct3DCreate9Ex` 若将来要做**：先做 MF/解码（WMV/MP4）评估；只做 D3D9Ex 接口对“能看 WMV/MP4”没有收益。
    `+0x50 = CreateDeviceEx` **不是** `+0x48`（Ex 头插了 3 个显示模式方法）；别名 `Direct3DCreate9` 返回的对象 vtable 只到
    `+0x40`，guest 的 `+0x50` 会读到**表外**（野跳，⛔ 不是哨兵）；当前 `Direct3DCreate9Ex` 的 loud trap
    反而安全。真做只能做真 Ex 面。
12. **多线程 / winmm 交互**：winmm 回调链**不渲染、不碰纹理**（`docs/03-emulator/winmm/design.md:555-557`）；
    D3D9 的入口有归属判据 `HostServices::ownsCpu`（`runtime/d3d9.cpp:118-120`、`d3d9_pipeline.cpp:484-487`），
    feeder 的私有 `X86` 副本会被拒。⇒ P0–P3 的新 shim 必须继续走 `requireDevice` / `requireMachine`，
    ⛔ 不从音频/winmm 线程直接改设备/effect 状态；effect 状态目前没有互斥（只在主线程用），新增字段也不要让
    feeder 碰。
13. **caps 与实现集**：P1/P2/P3 不新增 shader 程序 ⇒ `required == implemented` 不变；⛔ 不要为了“让 3D 看起来支持”
    改 `fillCaps` 或把设备 shader 槽塞进等式（`caps.md` §3 末条）。
14. **`0x329`/`0x320` 的脚本可达性**：ADV 样本里 `.x`（0x329）=0、简单 mesh（0x320）=6（`data/requirements/01M6GJMENJ8XEK4ZPTA768YBPW.md:60`）；
    3D 战斗/迷宫用的是哪条（.x / 简单 mesh / 两者）没有真 run 读数 ⇒ 本计划的接口覆盖按“.x 模型路径 + 设备渲染
    路径”取；若实际只走 0x320（引擎自建 mesh），P1/P2 仍按“用户要求 + 接口合同”保留，但不把它们当 3D 场景的
    唯一前置。

---

### 附：本文件用到的关键 EA 索引

| EA | 是什么 |
|---|---|
| `0x498720` / `0x498930` | ResetDevice 1/2（显式 Reset 与丢设备处理；含 `+0x40` / `+0x0C` / effect 回调） |
| `0x499C30` / `0x4A8620` | 5 effect 的 `OnLostDevice(+0x114)` / `OnResetDevice(+0x118)` 循环 |
| `0x479A80` / `0x47A0A0` | 3D mesh container 的逐帧状态 + DrawSubset；`SetSoftwareVertexProcessing` 站点 |
| `0x47A250` | `CreateMeshContainer`：`GetFVF → CloneMeshFVF(加 NORMAL) → D3DXComputeNormals` |
| `0x47A140` / `0x47A050` / `0x4799A0` | `.x` 层级载入 → 按名绑帧 → `D3DXFrameFind` |
| `0x4A0640` / `0x426EB0` | 脚本 opcode 0x329 的 `.x` 载入入口 |
| `0x4B4B90` / `0x408790` / `0x4B93B3` | F1 截图：CreateRenderTarget → BMP（WndProc `cmp ebx,70h`） |
| `0x47C910` / `0x488DC0` / `0x487A80` | MF/DXVA2 设备链；影片 Init 的通道选择（WMV/MP4） |
| `0x413DD0` / `0x4144EB` | 设置/显示变更 → ResetDevice（`IAGEService` / WndProc / opcode 0x2CF） |
