# 残留接口普查（合并）：PE 导入 + 动态 GetProcAddress + COM 偏移

> 2026-12-03 · macOS arm64 · HEAD `07f1f9a` · AGE.EXE sha `1937f086…d3b134` · `.lst` sha `7a7ba237…`
> 两轴细节：`imports.md`（698 行）· `com.md`（383 行）。只读分析，未改产品/测试/文档/需求。
>
> ★ **2026-12-03 用户更正（已回填）**：`CreateProcessA` 是**显式放弃**的（壳自身解压 / 自替换启动路径），
> 不是残留缺口。核对后同一结论适用于**全部 9 条 unimplemented trap**：它们都是 `SCOPE.md` 的显式硬错误
> （自替换 / 线程队列 / 3D 簇）。本报告 §0/§2 原先的 "P0 高危 trap" 措辞已改为 "SCOPE 显式 hard trap"。

## 0. 结论

- **PE 导入：310 条，`bind()` 裸缺口 = 0**（全部有 host 登记；`register_import_gaps.cpp` 只剩 `Direct3DCreate9Ex` 1 条）。
- **当前是 stub / trap 的导入 = 50 条**：43 `addStub`（返回假值 + 日志）+ 7 `addUnimplemented`（loud trap；P1/P2 已实现 `D3DXFrameFind`/`D3DXComputeNormals`）。
  **52 条全部有静态引用**（不是死条目）。
- **会 loud trap 的导入 = 9 条，但全部是 SCOPE 显式硬错误，不是残留缺口**：
  `CreateProcessA`（自替换 / 壳启动路径；`SCOPE.md:29` + `kernel32_process.cpp:1108`）、
  `CreateTimerQueue/CreateTimerQueueTimer/DeleteTimerQueueTimer`（伪线程 / 定时器队列）、
  `ExitThread` / `FreeLibraryAndExitThread`（伪线程）、
  `Direct3DCreate9Ex`（3D 簇，`register_import_gaps.cpp`；`D3DXComputeNormals`/`D3DXFrameFind` 已于 2026-12-03 实现）。
  ⇒ **导入轴没有"意外漏实现"**；本报告不再把它们列为待办。
- **动态 `GetProcAddress`：31 站 / 25 个可解名**。9 个是"XP 缺席表"（有意）；**7 个静默回落 0，而真机会成功**
  （`oleaut32!LoadTypeLib` / `LoadRegTypeLib`、`user32!MessageBoxW` / `GetActiveWindow` / `GetLastActivePopup` /
  `GetUserObjectInformationW` / `GetProcessWindowStation`）。后 5 个只影响异常/致命错误报告路径。
- **COM：30 个 iface / 699 槽**；表里声明 503（`fn!=null` 482 / `fn==null` 21），**`comUnsupported` = 217 槽**。
  guest 实际调用面的 6 槽 / 10 站点已于 2026-12-03 全部实现（P0/P3）；**被调用 trap = 0**。
  **不要按 SDK 名单补**剩余的 217 槽。

## 1. 现在会 loud trap 的 COM 槽（被 guest 实际调用）

| 优先级 | iface | off | 方法 | 站点 | EA / 证据 |
|---:|---|---:|---|---:|---|
| **P0** | `IDirect3DDevice9` | `0x40` | `Reset` | 3 | `0x49881F` / `0x498878` / `0x498A3E`；丢设备恢复链（`DEVICELOST` → `Sleep(100)` 重试 ≤0x32 → `Reset`） |
| **P0** | `IDirect3DDevice9` | `0x0C` | `TestCooperativeLevel` | 2 | `0x498842` / `0x498A02`；同一条丢设备链，0 参数 |
| **P1** | `ID3DXEffect` | `0x114` | `OnLostDevice` | 1 | `0x499CA1`；5 个 effect 指针数组 `[ebx+0B590h]+4i` |
| **P1** | `ID3DXEffect` | `0x118` | `OnResetDevice` | 1 | `0x4A8657`；同数组，0 参数 |
| **P2** | `IDirect3DDevice9` | `0x134` | `SetSoftwareVertexProcessing` | 2 | `0x479B99` / `0x479D55`；1 参数 TRUE，对象 `ds:dword_55DA00` |
| **P2** | `IDirect3DDevice9` | `0x70` | `CreateRenderTarget` | 1 | `0x4B4C5F`；7 参数，同函数 `+0x90`/`+0x94` 证明是 device |

★ #1 是最要紧的：**丢设备恢复链**一旦走到就停机器。★ #3/#4 推翻了
`src/shims/d3dx9_effect.cpp:2205-2206` 的"未取证"注记：guest 在丢设备/复位回调里确实遍历 5 个 effect 调它们。
★ 反向：223 个 trap 槽里 217 个**没有调用证据**（`CreateTexture 0x5C`、`StretchRect 0x88`、全部 shader 槽…）；
按 SDK 名单补会补错（`0x5C` 的 4 个站点参数个数是 3/4/4/5，与 `CreateTexture` 8 push 全不符）。

## 2. SCOPE 显式 hard trap 的导入（9 条；**不是残留缺口**）

| # | `module!name` | IAT | 站点 | 证据 | 备注 |
|---:|---|---|---:|---|---|
| 1 | `KERNEL32.dll!CreateProcessA` | `0x51D1C8` | 3 | `kernel32_process.cpp:1108` | **SCOPE 显式放弃**：壳自身解压 / 自替换 / 重启路径；执行源已是拆壳后 exe ⇒ 不实现 |
| 2-4 | `CreateTimerQueue` / `CreateTimerQueueTimer` / `DeleteTimerQueueTimer` | — | 3 | 同文件 | AOT 定时器队列；本轮 winmm 改造可能改变可达性 |
| 5 | `KERNEL32.dll!ExitThread` | `0x51D25C` | 1 | `kernel32_sync.cpp:1554` | 伪线程不执行 start routine |
| 6 | `KERNEL32.dll!FreeLibraryAndExitThread` | `0x51D240` | 1 | `kernel32_sync.cpp:1556` | CRT 卸载并退出线程 |
| 7 | `d3d9.dll!Direct3DCreate9Ex` | `0x51D490` | 1 | `register_import_gaps.cpp:17` | M3 D3D9 簇 |
| 8 | `d3dx9_43.dll!D3DXComputeNormals` | `0x51D4B4` | 1 | `register_import_gaps.cpp:18` | M3 D3DX 簇 |
| 9 | `d3dx9_43.dll!D3DXFrameFind` | `0x51D4AC` | 1 | `register_import_gaps.cpp:19` | M3 D3DX 簇 |
| — | `IMM32.dll!ImmAssociateContext` | `0x51D080` | 1 | `shell32.cpp:150/167` | **stub**，但 `hIMC!=0` 分支条件 trap；唯一站点是 `hIMC==0` |

## 3. 43 条 stub（不 trap，但返回假值）

全部有调用点。P1 优先（调用多）：`mciSendCommandA`(8)、`PropVariantClear`(8)、`RegQueryValueExA`(6)、
`mciGetErrorStringA`(6)、`SysStringLen`(5)、`joyGetPosEx`(5)。完整排序见 `imports.md` §3。
这些多数是 SCOPE 显式偏差（音频 no-op / 摇杆永久不做 / AGERC 假 thunk），**不是"漏了"**；
但 `PropVariantClear` / `SysStringLen` / `RegQueryValueExA` 是否应真做，需要按使用场景另判。

## 4. 7 个动态导入静默回落（不是 trap，真机会成功）

`oleaut32!LoadTypeLib` / `LoadRegTypeLib`（OLE 类型库；引擎会走 `GetLastError` 失败分支，语义影响待核）+
`user32!MessageBoxW` / `GetActiveWindow` / `GetLastActivePopup` / `GetUserObjectInformationW` /
`GetProcessWindowStation`（后 5 个集中在 `0x507Fxx-0x5082xx`，异常/致命错误报告用；返回 0 只让报告降级）。

## 5. 建议的后续（未开单，等裁决）

**导入轴：没有待补的 trap**（9 条都是 SCOPE 显式；43 条 stub 也是显式 no-op / 延后）。
真正可行动的只剩：

1. **P0 单**：`IDirect3DDevice9` 的 `+0x0C` / `+0x40`（丢设备恢复链）；判据 = 一个"丢设备 → TestCooperativeLevel →
   Reset → OnLostDevice/OnResetDevice"的合成 CTest（不跑真游戏）。
2. **P1 单**：`ID3DXEffect` `+0x114/+0x118`（与 GPU 路线 `REQ-01M7MNPGETP2CQJ3ACMCGEHKF5` 的"未读到"矛盾，先改那张单的口径）。
3. **P2 单**：`+0x134` / `+0x70`；等有实际画面/路径证据再做。
4. **动态导入单**：7 个名字补最小 shim（`LoadTypeLib` 返回 0 + 127 还是失败？先取证调用者的失败分支）。
5. ⛔ 不要按"SDK 全表"补 223 个 COM 槽；⛔ 不要把 `CreateProcessA` / 线程队列 / 3D 簇的 trap 当缺口。
