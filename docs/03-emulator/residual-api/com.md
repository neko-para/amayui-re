# 残留接口普查 · B 轴：COM / vtable 偏移

> 只读分析（2026-12-03，macOS arm64，HEAD `07f1f9a`）。未改任何产品 / 测试 / 文档 / 需求；未构建、未跑。
> 口径见 `docs/03-emulator/residual-api/context.md` §B。区分【已核】= 有 EA + 指令形状 + 参数个数三重证据；【待核】= 只有间接证据。
> 语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`（530,296 行）。
> PE sha256 = `1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`
> （= 该 `.lst` 头 8 行 `; Input SHA256 : 1937F086…`，与 `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE` 的 `sha256sum` 一致）。

---

## 0. 裁决

**host 支持面**（`ComRegistry::createObject` 实际存在的 30 个 iface，静态读源码）：

| 读数 | 值 |
|---|---:|
| iface 数 | **30** |
| vtable 槽总数（各 iface `max_offset/4+1` 之和） | **699** |
| 表里声明了 `ComMethod` 的槽 | **503** |
| 其中 `fn != nullptr`（真实现） | **482** |
| 其中 `fn == nullptr`（也是 loud trap） | **21** |
| `0..max_offset` 里**表里没有**的槽 ⇒ `comUnsupported` | **200** |
| **当前会 trap 的槽合计**（196 missing + 21 null） | **217** |

**guest 调用面**：`.lst` 全模块 `call reg` 3,028 个，其中 **2,648** 个是"`mov vt,[obj]; mov fn,[vt+off]; call fn`"形态 ⇒ 取出 73 个不同槽偏移。
按**对象来源**能归到 iface 的 **180** 个（device 159 + effect 21），其余 **2,468** 个**归不到 iface**（⛔ 不猜，见 §5）。

**被 guest 调用、且现在会 trap 的 (iface, off)——全部【已核】，共 10 个调用点**：

> **2026-12-03**：下表 6 个槽已全部实现（P0/P3）；**被调用 trap = 0**。下表保留原始取证；`comUnsupported` 计数见 §0。

| # | iface | off | 方法 | 调用点 | 证据 |
|---:|---|---:|---|---:|---|
| 1 | `IDirect3DDevice9` | **0x40** | `Reset` | **3** | EA `0x49881F` / `0x498878` / `0x498A3E`；`mov eax,[esi+410h]; mov edx,[ecx+40h]; push ebx; push eax; call edx`，紧接 `cmp edi,88760868h`（D3DERR_DEVICELOST） |
| 2 | `IDirect3DDevice9` | **0x0C** | `TestCooperativeLevel` | **2** | EA `0x498842` / `0x498A02`；0 参数（只 push this），同函数里与 0x40 成对出现（丢设备循环） |
| 3 | `IDirect3DDevice9` | **0x134** | `SetSoftwareVertexProcessing` | **2** | EA `0x479B99` / `0x479D55`；`push 1; push eax`（1 参数=TRUE），对象 = `ds:dword_55DA00` |
| 4 | `IDirect3DDevice9` | **0x70** | `CreateRenderTarget` | **1** | EA `0x4B4C5F`；7 参数（Width/Height/Format/MSAA/MSAAQ/Lockable/ppSurface），同函数 `+0x90`(6 参) / `+0x94`(2 参) 证明对象是 device |
| 5 | `ID3DXEffect` | **0x114** | `OnLostDevice` | **1** | EA `0x499CA1`；`lea esi,[ebx+0B590h]` + 循环 5 次 `mov eax,[esi]; mov edx,[ecx+114h]; push eax; call edx` |
| 6 | `ID3DXEffect` | **0x118** | `OnResetDevice` | **1** | EA `0x4A8657`；与 #5 同一 5 槽 effect 指针数组（`[ebx+0B590h]+4i`），0 参数 |

★ **#5 / #6 直接推翻源码里的"未取证"注记**：`apps/emulator-lift/src/shims/d3dx9_effect.cpp:2205-2206` 写的是
`// 未取证 ⇒ comUnsupported`，实际 guest 在"丢设备 / 复位设备"两个回调里**都会**遍历 5 个 effect 调它们。
⇒ 这两条不是"按应该会调补的"，是**确实被调到的**（EA 已核）。

★ **最要紧的一条是 #1 `Reset`**：它落在**丢设备恢复路径**上（`0x498720` / `0x498930` 里
`cmp edi,88760868h`(DEVICELOST) → `Sleep(100)` → 重试 ≤ 0x32 次，`88760869h`(DEVICENOTRESET) → `Reset(pPresentParams)`）。
今天这条链一旦真的走到就 loud trap 停机器。

---

## 1. 方法 + 复现命令

### 1.1 host 支持面（静态读源码，不需要构建）

```bash
cd <repo>/apps/emulator-lift
# 所有方法表定义点（30 张表）
rg -n "^const std::vector<ComMethod>&? ?&?\w+Methods\(\) \{" src/
# 所有 createObject 调用点（23 处，对应 30 个 iface —— 同表被多个 iface 复用）
rg -n "createObject\(" src/shims src/runtime
# 显式哨兵 / 常量
rg -n "kLastDeviceSlotOffset|kMaxVtableSlots" src/
```

解析口径（`src/runtime/com.cpp`）：
- `slots = max_offset / 4u + 1u`（`com.cpp:250`），`slots > kMaxVtableSlots(1024)` 拒绝（`com.cpp:34,251`）；
- 逐槽找 `ComMethod`，**没有** ⇒ `want.fn = nullptr`，注册名 `<iface>::unsupported+0xNN`（`com.cpp:299-307`）；
- `const bool trap = !has_method || !want.fn;`（`com.cpp:101`）⇒ thunk = `comUnsupported`；
- ⇒ **"表里没写" 与 "写了但 fn==nullptr" 在运行期完全等价**，都是 `comUnsupported` loud trap（`com.h:18-19,93`）。

我把 30 张表逐条解析成 `(iface, offset, name, argc, fn)` 的脚本（只读，跑在 `/tmp`，不入库）：

```python
# 逐行取 method 表 body，去 // 注释，按顶层 {...} 切条目，再 split(',') 拿 offset/name/conv/argc/fn
# 命名常量 kLastDeviceSlotOffset 解析成 0x1D8
# missing = {o for o in range(0, max_offset+1, 4)} - present
```
（脚本 `/tmp/comtab.py` + `/tmp/comres.py`；输出 `/tmp/comres.json`。）

### 1.2 guest 调用面（扫 `.lst`，不需要 IDA）

```bash
cd <repo>
# 全模块 call reg 总数（本语料 3,028）
rg -c "call\s+e(ax|bx|cx|dx|si|di)\b" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
# 反例：真正的 call [reg+off] 只有 9 条，且都在 CRT/ATL 区（与 call-sites-iat.md §2 的旁证一致）
rg -n "call\s+dword ptr \[" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
```

我的扫描器（`/tmp/scan4.py`，只读）做三件事：
1. `call reg` ⇒ 回找 `reg` 的**最近一次写**（遇 `call` 清 eax/ecx/edx、遇 `cdq`/`mul`/`popad` 等视为 clobber，窗口 40 条）；
2. 该写必须是 `mov reg, [base+disp]` ⇒ 记 `(slot_off = disp)`；
3. 再往上追两层：`mov base,[objreg]` ⇒ `mov objreg, <root>`，得到对象来源 `root`（`ds:dword_XXXX` / `[esi+410h]` / `[ebp+arg_0]` / `clobber:call` …）。

**这一步是归因的全部依据**：`root` 相同 + 槽集合自洽 + 参数个数对得上 ⇒ 判 iface（见 §4 逐条）。
不是靠"偏移像谁"猜的 —— 反例见 §5.1（`0x5C` 有 4 个站点，按"偏移像 device->CreateTexture"猜就会全错）。

### 1.3 交叉核对（把源码注释里的 EA 锚当验收集）

`src/shims/*.cpp` 的方法表条目行里带取证 EA（`// ★ 0x4A51DF` 之类）。我用脚本把这一批
`(iface, off, EA)` 抽出来（`/tmp/anchors.py`，27 条 30 个 EA），要求扫描器在**该 EA** 上看到**同一个 off**：

```bash
cd <repo>/apps/emulator-lift
python3 - <<'EOF'   # 见 /tmp/anchors.py：\{(0x..),"Name"... 行尾的 0x4xxxxx
EOF
```

**30 / 30 全部命中且偏移一致**（device 9 · texture 2 · sprite 6 · effect 13）。
⇒ 扫描器的"回找最近一次写"在真站点上不产生假偏移，可以据此做统计。

### 1.4 参数个数交叉（决定性判据）

同一脚本再数 call 前连续 `push` / `sub esp,N` 的槽数（`/tmp/pushcnt.py`）。它与方法表的 `argc+1` 应当相等：

| 站点 | 观测 push | 表里的 argc+1 |
|---|---:|---:|
| `[esi+90h]+0x68`（CreateVertexBuffer） | 7 | 7 ✓ |
| `[X+410h]+0x78`（UpdateSurface） | 5 | 5 ✓ |
| `[X+410h]+0x80`（GetRenderTargetData） | 3 | 3 ✓ |
| `[esi+90h]+0x190`（SetStreamSource） | 5 | 5 ✓ |
| `[esi+90h]+0x148`（DrawIndexedPrimitive） | 7 | 7 ✓ |
| `[ebx+0B590h]+0x104`（CommitChanges） | 1 | 1 ✓ |
| `[ebx+0B590h]+0x10C`（End） | 1 | 1 ✓ |
| `dword_55DA00+0x134`（SetSoftwareVertexProcessing） | 2 | 2 ✓（**missing 槽**） |
| `[esi+410h]+0x40`（Reset） | 2 | 2 ✓（**missing 槽**） |
| `[ecx+410h]+0x70`（CreateRenderTarget） | 8 | 7 ✓（**missing 槽**） |

**参数个数是这里唯一能证伪"偏移巧合"的手段** —— 例如 §5.1 的 `0x5C`（push=3/4/4/5）就不是 CreateTexture（该是 8）。

---

## 2. iface 支持面

30 个 iface 全部来自 `createObject(...)` 的实际调用点。`missing` / `null` 两列就是**会 trap** 的槽。

| iface | max_offset | 槽数 | 声明数 | supported offsets（hex） | missing（⇒comUnsupported） | fn==nullptr |
|---|---|---|---|---:|---|---|
| `IDirect3D9` | 0x040 | 17 | 9 | 0 4 8 10 18 1C 20 28 40 | C 14 24 2C 30 34 38 3C | — |
| `IDirect3DDevice9` | 0x1D8 | 119 | 48 | 0 4 8 1C 44 48 50 68 6C 78 80 90 94 A4 A8 AC B0 B4 B8 BC C0 C4 CC D4 E4 E8 EC 104 108 10C 110 114 118 11C 12C 130 144 148 14C 150 158 15C 160 164 168 190 1A0 1D8 | C 10 14 18 20 24 28 2C 30 34 38 3C 40 4C 54 58 5C 60 64 70 74 7C 84 88 8C 98 9C A0 C8 D0 D8 DC E0 F0 F4 F8 FC 100 120 124 128 134 138 13C 140 154 16C 170 174 178 17C 180 184 188 18C 194 198 19C 1A4 1A8 1AC 1B0 1B4 1B8 1BC 1C0 1C4 1C8 1CC 1D0 1D4 | 1D8 |
| `IDirect3DStateBlock9` | 0x018 | 7 | 7 | 0 4 8 C 10 14 18 | — | 18 |
| `IDirect3DVertexDeclaration9` | 0x010 | 5 | 5 | 0 4 8 C 10 | — | — |
| `IDirect3DVertexBuffer9` | 0x034 | 14 | 8 | 0 4 8 C 28 2C 30 34 | 10 14 18 1C 20 24 | — |
| `IDirect3DIndexBuffer9` | 0x034 | 14 | 8 | 0 4 8 C 28 2C 30 34 | 10 14 18 1C 20 24 | — |
| `IDirect3DTexture9` | 0x054 | 22 | 11 | 0 4 8 C 28 34 44 48 4C 50 54 | 10 14 18 1C 20 24 2C 30 38 3C 40 | 54 |
| `IDirect3DSurface9` | 0x040 | 17 | 9 | 0 4 8 C 28 30 34 38 40 | 10 14 18 1C 20 24 2C 3C | 40 |
| `ID3DXSprite` | 0x034 | 14 | 14 | 0 4 8 C 10 14 18 1C 20 24 28 2C 30 34 | — | 18 1C |
| `ID3DXEffect` | 0x118 | 71 | 16 | 0 4 8 78 88 98 D0 E8 FC 100 104 108 10C 110 114 118 | C 10 14 18 1C 20 24 28 2C 30 34 38 3C 40 44 48 4C 50 54 58 5C 60 64 68 6C 70 74 7C 80 84 8C 90 94 9C A0 A4 A8 AC B0 B4 B8 BC C0 C4 C8 CC D4 D8 DC E0 E4 EC F0 F4 F8 | 110 114 118 |
| `ID3DXMesh` | 0x074 | 30 | 30 | 0 4 8 C 10 14 18 1C 20 24 28 2C 30 34 38 3C 40 44 48 4C 50 54 58 5C 60 64 68 6C 70 74 | — | 30 50 54 58 5C 68 6C 74 |
| `IDirectDraw2` | 0x05C | 24 | 9 | 0 4 8 18 20 30 50 54 5C | C 10 14 1C 24 28 2C 34 38 3C 40 44 48 4C 58 | — |
| `IDirectDrawSurface3` | 0x080 | 33 | 13 | 0 4 8 14 1C 2C 38 44 58 64 68 74 80 | C 10 18 20 24 28 30 34 3C 40 48 4C 50 54 5C 60 6C 70 78 7C | — |
| `IDirectSound8` | 0x028 | 11 | 11 | 0 4 8 C 10 14 18 1C 20 24 28 | — | 24 28 |
| `IDirectSoundBuffer8` | 0x05C | 24 | 24 | 0 4 8 C 10 14 18 1C 20 24 28 2C 30 34 38 3C 40 44 48 4C 50 54 58 5C | — | 28 54 58 5C |
| `IDirectSoundNotify` | 0x00C | 4 | 4 | 0 4 8 C | — | — |
| `IGraphBuilder` | 0x044 | 18 | 18 | 0 4 8 C 10 14 18 1C 20 24 28 2C 30 34 38 3C 40 44 | — | — |
| `IMediaControl` | 0x038 | 15 | 15 | 0 4 8 C 10 14 18 1C 20 24 28 2C 30 34 38 | — | — |
| `IMediaEvent` | 0x03C | 16 | 16 | 0 4 8 C 10 14 18 1C 20 24 28 2C 30 34 38 3C | — | — |
| `IMediaSeeking` | 0x04C | 20 | 20 | 0 4 8 C 10 14 18 1C 20 24 28 2C 30 34 38 3C 40 44 48 4C | — | — |
| `IMediaPosition` | 0x044 | 18 | 18 | 0 4 8 C 10 14 18 1C 20 24 28 2C 30 34 38 3C 40 44 | — | — |
| `IVideoWindow` | 0x0B4 | 46 | 46 | 0 4 8 C … B0 B4（全填） | — | — |
| `IBasicAudio` | 0x028 | 11 | 11 | 0 4 8 C … 24 28（全填） | — | — |
| `IBasicVideo` | 0x0A8 | 43 | 43 | 0 4 8 C … A4 A8（全填） | — | — |
| `IAMMultiMediaStream` | 0x048 | 19 | 19 | 0 4 8 C … 44 48（全填） | — | — |
| `IMultiMediaStream` | 0x02C | 12 | 12 | 0 4 8 C … 28 2C（全填） | — | — |
| `IPin` | 0x044 | 18 | 18 | 0 4 8 C … 40 44（全填） | — | — |
| `IMemAllocator` | 0x020 | 9 | 9 | 0 4 8 C … 1C 20（全填） | — | — |
| `IMediaSample` | 0x050 | 21 | 21 | 0 4 8 C … 4C 50（全填） | — | — |
| `IReferenceClock` | 0x018 | 7 | 7 | 0 4 8 C 10 14 18 | — | — |

### 2.1 方法表出处（`文件:行`）

| iface | 表 | 行 |
|---|---|---|
| `IDirect3D9` / `IDirect3DVertexBuffer9` / `IDirect3DIndexBuffer9` / `IDirect3DDevice9` | `device9Methods` 等 6 张 | `shims/d3d9.cpp:1892` `:1910` `:1924` `:1980` |
| `IDirect3DStateBlock9` / `IDirect3DVertexDeclaration9` | — | `shims/d3d9.cpp:1286` `:1486` |
| `IDirect3DTexture9` / `IDirect3DSurface9` / `ID3DXSprite` | — | `shims/d3dx9.cpp:872` `:856` `:1617` |
| `ID3DXEffect` | `effectMethods` | `shims/d3dx9_effect.cpp:2189` |
| `ID3DXMesh` | `meshMethods` | `shims/d3dx9_mesh.cpp:1110` |
| `IDirectDraw2` / `IDirectDrawSurface3` | — | `shims/ddraw.cpp:850` `:865` |
| `IDirectSound8` / `IDirectSoundNotify` / `IDirectSoundBuffer8` | — | `shims/dsound.cpp:1418` `:1435` `:1445` |
| dshow 10 个角色（Graph/Control/Event/Seeking/Position/Video/BasicAudio/BasicVideo/Stream/Child） | `methodsFor` → `graphMethods` … | `shims/quartz_video.cpp:629`；`roleName` `:288`；表 `:327`–`:601` |
| `IPin` / `IMemAllocator` / `IMediaSample` / `IReferenceClock` | — | `runtime/dshow/objects.cpp:631` `:655` `:670` `:752` |

⚠ dshow 的 `videoWindowMethods`（46 槽）与 `basicVideoMethods`（43 槽）是**全填**的，但它们的 `fn` 全是
`&videoDispatch`（同一个转发入口）⇒ **"槽已填" ≠ "方法已实现"**（`videoDispatch` 内部还可能回 E_NOTIMPL）。
本表回答的是"会不会 `comUnsupported` trap"，不是"语义对不对"。

---

## 3. guest 调用偏移分布

2,648 个 vtable 形态站点，73 个不同槽偏移。归因列来自 §1.2 的对象来源追踪；`其余` = 归不到 iface（§5）。

| off | 调用点 | 归到 device | 归到 effect | 其余（未知 iface） |
|---:|---:|---:|---:|---:|
| 0x000 | 304 | 1 | | 303 |
| 0x004 | 509 | | | 509 |
| 0x008 | 477 | 1 | | 476 |
| 0x00C | 152 | 2 | | 150 |
| 0x010 | 85 | | | 85 |
| 0x014 | 103 | | | 103 |
| 0x018 | 70 | | | 70 |
| 0x01C | 58 | 2 | | 56 |
| 0x020 | 76 | | | 76 |
| 0x024 | 47 | 1（待核） | | 46 |
| 0x028 | 33 | | | 33 |
| 0x02C | 45 | | | 45 |
| 0x030 | 61 | | | 61 |
| 0x034 | 46 | | | 46 |
| 0x038 | 36 | | | 36 |
| 0x03C | 15 | | | 15 |
| 0x040 | 15 | **3** | | 12 |
| 0x044 | 14 | 1 | | 13 |
| 0x048 | 30 | 1 | | 29 |
| 0x04C | 27 | | | 27 |
| 0x050 | 20 | | | 20 |
| 0x054 | 14 | | | 14 |
| 0x058 | 5 | | | 5 |
| 0x05C | 4 | | | 4 |
| 0x060 | 6 | | | 6 |
| 0x064 | 11 | | | 11 |
| 0x068 | 12 | 6 | | 6 |
| 0x06C | 12 | 1 | | 11 |
| 0x070 | 10 | **1** | | 9 |
| 0x074 | 3 | | | 3 |
| 0x078 | 15 | 7 | 3 | 5 |
| 0x07C | 4 | | | 4 |
| 0x080 | 16 | 6 | | 10 |
| 0x084 | 8 | | | 8 |
| 0x088 | 6 | | | 6 |
| 0x08C | 6 | | | 6 |
| 0x090 | 12 | 7 | | 5 |
| 0x094 | 7 | 1 | | 6 |
| 0x098 | 2 | | | 2 |
| 0x09C | 2 | | | 2 |
| 0x0A0 | 3 | | | 3 |
| 0x0A4 | 1 | 1 | | 0 |
| 0x0A8 | 2 | 1 | | 1 |
| 0x0AC | 2 | 1 | | 1 |
| 0x0B0 | 11 | 6 | | 5 |
| 0x0B4 | 3 | | | 3 |
| 0x0BC | 5 | 4 | | 1 |
| 0x0C0 | 1 | | | 1 |
| 0x0C4 | 4 | 2 | | 2 |
| 0x0CC | 2 | 1 | | 1 |
| 0x0D0 | 4 | | 3 | 1 |
| 0x0D4 | 3 | 1 | | 2 |
| 0x0E4 | 85 | 30 | | 55 |
| 0x0E8 | 4 | | 3 | 1 |
| 0x0EC | 1 | | | 1 |
| 0x0FC | 3 | | 2 | 1 |
| 0x100 | 3 | | 2 | 1 |
| 0x104 | 9 | 5 | 2 | 2 |
| 0x108 | 3 | | 2 | 1 |
| 0x10C | 68 | 42 | 2 | 24 |
| 0x114 | 27 | 12 | **1**（循环站点） | 14 |
| 0x118 | 1 | | **1**（循环站点） | 0 |
| 0x134 | 2 | **2** | | 0 |
| 0x144 | 2 | | | 2 |
| 0x148 | 2 | 2 | | 0 |
| 0x14C | 3 | | | 3 |
| 0x158 | 1 | 1 | | 0 |
| 0x15C | 1 | 1 | | 0 |
| 0x164 | 4 | | | 4 |
| 0x190 | 6 | 5 | | 1 |
| 0x1A0 | 2 | 1 | | 1 |
| 0x410 | 1 | | | 1（非 vtable，§5.2） |
| 0xA537C | 1 | | | 1（非 vtable，§5.2） |

**归因与证据（EA）**：

| iface | 依据的 root | 站点数 | 代表性证据 |
|---|---|---:|---|
| `IDirect3DDevice9` | `ds:dword_55DA00` | 24 | `0x479AB8 mov edx,[ecx+114h]` + `push 2; push 6; push 0` = SetSamplerState；同函数 `+0x1C/+0xB0/+0xC4/+0xE4/+0x104/+0x10C/+0x134` 全套 device 形状 |
| `IDirect3DDevice9` | `[esi+90h]` | 80 | `0x4C23F5 +0x68`(7 push) / `0x4C2564 +0x190`(5 push) / `0x4C25AB +0x148`(7 push) / `0x4C1BF2 +0x158`（源码锚） |
| `IDirect3DDevice9` | `[X+410h]`（eax/ecx/edx/esi/edi） | 53 | `0x4A360C +0x190`（源码锚 `…d3d9.cpp:2028`）/ `0x4A479D +0x78` / `0x4A05D8 +0x80` / `0x4A778B +0x94` / `0x4A51DF +0x48` |
| `ID3DXEffect` | `[ebx+0B590h]` / `[ebx+0B59Ch]` | 19 | `0x4B3D21 +0xE8`(2 push) / `0x4B3D3E +0x78`(3) / `0x4B3DAC +0xFC`(3) / `0x4B3DE1 +0x104`(1) / `0x4B3E28 +0x10C`(1)；槽集合恰为 {0x78,0xD0,0xE8,0xFC,0x100,0x104,0x108,0x10C} |
| `ID3DXEffect` | `[ebx+0B590h]+4i` 的循环元素（`mov eax,[esi]`） | 2 | `0x499CA1 +0x114`（OnLostDevice）/ `0x4A8657 +0x118`（OnResetDevice），循环 `edi=5` |

**DDraw / DSound / dshow / D3DXSprite·Texture·Surface·Mesh：本轮 0 个【已核】调用点。**
不是"它们没被调用"——是**我这一轮没有把它们的站点用三重证据钉住**（⛔ 不拿偏移相似度冒充）。
可用的负向证据只有一条：`DirectDrawCreate` / `DirectSoundCreate` 在本语料里是**字符串 + `GetProcAddress` 动态解析**
（`.data:00521B10 'DirectDrawCreate'`、`.data:0052CEA0 'DirectSoundCreate'`），不在 IAT 里 —— A 轴负责。

---

## 4. 交叉表：被调用且现在会 trap 的 (iface, off)

按"guest 调用点计数 × 现在会 trap"排序。10 个站点 / 6 个槽：

| 优先级 | iface | off | 方法 | 调用点 | 现状 | 证据 EA（call） | 断了会怎样 |
|---:|---|---:|---|---:|---|---|---|
| **P0** | `IDirect3DDevice9` | 0x40 | `Reset` | 3 | **comUnsupported**（missing） | `0x49881F` `0x498878` `0x498A3E` | 丢设备恢复链**直接停机器**（`cmp edi,88760868h` 之后唯一的出口） |
| **P0** | `IDirect3DDevice9` | 0x0C | `TestCooperativeLevel` | 2 | **comUnsupported**（missing） | `0x498842` `0x498A02` | 同上：丢设备轮询的第一步 |
| **P1** | `ID3DXEffect` | 0x114 | `OnLostDevice` | 1 | **unimplemented**（`fn=nullptr`，`d3dx9_effect.cpp:2205`） | `0x499CA1` | 丢设备回调里遍历 5 个 effect ⇒ 必停 |
| **P1** | `ID3DXEffect` | 0x118 | `OnResetDevice` | 1 | **unimplemented**（`fn=nullptr`，`d3dx9_effect.cpp:2206`） | `0x4A8657` | 复位设备回调里遍历 5 个 effect ⇒ 必停 |
| **P2** | `IDirect3DDevice9` | 0x134 | `SetSoftwareVertexProcessing` | 2 | **comUnsupported**（missing） | `0x479B99` `0x479D55` | 设备初始化/复位时设 SWVP=TRUE |
| **P2** | `IDirect3DDevice9` | 0x70 | `CreateRenderTarget` | 1 | **comUnsupported**（missing） | `0x4B4C5F` | 建渲染目标纹理的辅助函数（与 `+0x90` 同函数） |
| 待核 | `IDirect3DDevice9` | 0x24 | `GetCreationParameters`? | 1 | 存疑 | `0x488463` | 0 参数形状与 SDK 的 1 参数不符 ⇒ 见 §5.3 |

★ **不刷屏的部分**：`IUnknown` 的 0/4/8 共 1,290 个站点 —— 30 个 iface 全部实现了（0/4/8 都在每张表里），
不属于残留。device 的 `0xE4 SetRenderState`（30 站点）、`0x10C SetTextureStageState`（42）、
`0x114 SetSamplerState`（12）、`0x190 SetStreamSource`（5）也都是**已实现**。

★ **反向结论**（同样是本次读数）：`IDirect3DDevice9` 的 71 个 missing 槽里，**只有 4 个**（`0x0C` / `0x40` / `0x70` / `0x134`）
确有【已核】调用点（第 5 个候选 `0x24` 参数形状不符，进 §5.3 待核）。其余 67 个（`CreateTexture 0x5C`、`CreateDepthStencilSurface 0x74`、
`StretchRect 0x88`、`ColorFill 0x8C`、`GetRenderTarget 0x98`、`SetDepthStencilSurface 0x9C`、全部 shader 槽…）
**没有证据被调用** —— 不要按 SDK 名单去补。

---

## 5. 越界 / 未知 iface / 待核

### 5.1 偏移相似度会骗人：`0x5C` 的 4 个站点

`0x5C` 在 `IDirect3DDevice9` 是 `CreateTexture`（7 参数 / 8 push），在 `IDirectDrawSurface3` 是 `Initialize`。
但实测 4 个站点的参数个数是 3 / 4 / 4 / 5，**哪个都对不上**：

| EA | 形状 | push | 结论 |
|---|---|---:|---|
| `0x43AF7B` | `mov eax,[esi+408h]` → `[ecx+5Ch]`，3 个 out 指针 + this | 4 | 未知 iface（game 对象字段 +408h） |
| `0x440A9F` | 同上，`[esi+408h]`，3 个 out 参数（`var_80=0x10000000`） | 4 | 未知 iface |
| `0x47B97C` | `[[arg_0+28h]]+5Ch`，2 参数 | 5/3 | 见 §5.4 的"转发壳"家族 |
| `0x4D3E1E` | 返回 `0x80040228`(VFW_E_*) 的 dshow 内部代码，3 参数 + `ecx=this` | 3 | 未知 iface（guest 侧 DirectShow 基类） |

⇒ **`0x5C` 一律记"未知 iface"**，⛔ 不记成 device / ddraw 的残留。

### 5.2 越界（`off > max_offset`）—— 2 条，且**都不真是 COM 越界**

| EA | 指令 | 判定 |
|---|---|---|
| `0x49763A` | `mov esi,ecx; mov eax,[esi+410h]; call eax` | 不是 vtable：`+0x410` 是**对象字段里的函数指针**。真 vtable 形态必须是两层（`[obj]` 再 `[vt+off]`）。本条的 0x410 是单层 ⇒ §3 里那行 0x410 是扫描器的假阳性（保留以便复核） |
| `0x428A71` | `mov esi,ecx; mov eax,[esi+0A537Ch]; call eax` | 同上，字段/表查，非 vtable |

⇒ **本语料里没有观测到"guest 读了 vtable 之外"的真实越界**。最深的合法槽是 device `0x1D8`（哨兵，`fn=nullptr`）。

### 5.3 待核

1. **device `0x24` @ `0x488463`**（【待核】）：`mov eax,[esi+410h]; mov edx,[ecx+24h]; push eax; call edx`
   —— 0 参数。SDK 的 `0x24` 是 `GetCreationParameters(D3DDEVICEDESCRIPTION*, PRESENT_PARAMETERS*)`（2 参数）。
   要么 `[esi+410h]` 在这里不是 device（同一字段偏移在不同 `esi` 上指向不同结构，本仓多处如此），
   要么这是别的方法。**不列进 §4**。
2. **`IDirect3DDevice9` 0x108 / 0x110 / 0x118 / 0x11C 的名字错位**（【待核】，只影响命名/语义，不影响 trap）：
   `d3d9.cpp:2011-2016` 写的是 `0x108 GetTexture` / `0x110 GetTextureStageState` / `0x118 GetSamplerState` /
   `0x11C ValidateDevice`，但 D3D9 的槽序是 `#64 GetTexture(0x100)` `#65 SetTexture(0x104)` `#66 GetTextureStageState(0x108)`
   `#67 SetTextureStageState(0x10C)` `#68 GetSamplerState(0x110)` `#69 SetSamplerState(0x114)` `#70 ValidateDevice(0x118)`
   `#71 SetPaletteEntries(0x11C)`。表里行尾的 `// #66` `// #68` `// #70` `// #71` 索引号是对的，**名字**多错了一位。
   影响面：`0x108` 有 3 个站点但**没有一个是 device**（2 个是 effect `EndPass`），`0x110/0x118/0x11C` 无 device 站点
   ⇒ 今天没有观测到错绑。仍需人裁。
3. **`.rdata` 不在 `.lst` 里**（`cut -d: -f1 … | sort | uniq -c` 只有 `.text` 406,227 / `.data` 76,038 / `seg002` /
   `.idata` / `poly`）⇒ **vtable 数据本身不可读**，所以"某个 wrapper 类的 vtable 指向哪 30 个函数"无法从语料证明，
   只能靠"每个 wrapper 的槽号 + 参数形状"间接推。

### 5.4 待核：30 个"转发壳"（`0x47B660`–`0x47BAB0`，槽 0x0C–0x80）

- 30 个 4 行函数，**每个恰好转发一个槽**，槽号连续 `0x0C,0x10,…,0x80`；
- 统一签名 `__stdcall (int this, int, int)`（都 push 2 个参数 + this），实现都是
  `mov eax,[ebx/arg_0+28h]; mov ecx,[eax]; push …; call [ecx+off]`；
- `.text` 里**零个 `call sub_47Bxxx`**、`.data` 里也查不到 `off_47B…` 引用 ⇒ 只能从 vtable 到达（§5.3 第 3 条）。

**槽区间 0x0C–0x80（30 个）与 `IDirectDrawSurface3` 的 33 槽（IUnknown 3 + 30）完全同形**，且
host 的 `IDirectDrawSurface3` 正好在这 30 槽里有 **20 个 missing**（`C 10 18 20 24 28 30 34 3C 40 48 4C 50 54 5C 60 6C 70 78 7C`）。
⇒ **【待核】**：若这个转发壳真的被实例化并调用，会成片撞 `comUnsupported`。
**但它是否可达未能证明**（缺 `.rdata`），⛔ 不写进 §4，也不当成"已存在的 bug"。

### 5.5 未知 iface：2,468 个站点（93.2%）

按 root 的形态分三类，**都不猜**：

| root 形态 | 站点数 | 为什么归不出 |
|---|---:|---|
| `[ebp+arg_0]` / `[ebp+arg_4]` / `[ebp+var_*`（栈局部/参数） | ~1,000 | 对象由**调用方**传入，跨函数才能定；单函数静态分析不可判 |
| `[reg]` / `clobber:call` / `clobber:cdq` / `None` | ~800 | 来源链断在 `call` 返回值或 `cdq` 之后，回找窗口内没有可用的 `mov` |
| `[esi+XXXh]` / `[eax+XXXh]` 等**对象字段** | ~670 | 字段偏移是 game 自己的 `this` 布局，不是 SDK vtable；`[esi+410h]` 在 A 函数是 device、在 B 函数是别的对象（§5.3-1 就是反例） |

★ 这一档里**一定藏着 DDraw / DSound / dshow / sprite / texture / surface 的真实调用点**。
要继续收，唯一可判的路子是把 `[esi+XXXh]` 这类字段**按函数逐个反查到"谁写这个字段"**
（例如 `dword_55DA00` 是这么定下来的：`0x479A80` 里同一 root 的 8 个槽全是 device 形状）。
本轮没做，原因是它需要每个候选字段都做一遍函数级取证，代价远高于本轮预算。

### 5.6 一句话总结

- **会 trap 且确有调用：6 个槽 / 10 个站点**（P0 是 `Reset` + `TestCooperativeLevel`）。
- **会 trap 但无调用证据：217 个槽**（223 − 6，不要按 SDK 名单补）。
- **归不到 iface 的 2,468 个站点**是这轮的真实盲区，⛔ 不要把它读成"没有问题"。
