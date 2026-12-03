# AGE.EXE 真机侧 `winmm!timeSetEvent` 取证报告

- 取证对象：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`
  （530,296 行；sha256 `7a7ba237ac22a9eb8469cace945530cdbe6a8230038a284e83118505e4b48a50`）
- 同一份 `AGERC.DLL.lst`（sha256 `c4d04f50…`）里 **没有** `timeSetEvent` / `timeKillEvent`：
  `grep -n -i "timeSetEvent\|timeKillEvent" AGERC.DLL.lst` ⇒ 0 条。
- 仓 HEAD：`667d33f`（取证时不改任何产品/文档/需求文件）。
- 纪律：锚一律是 **EA + `.lst` 指令原文**；`*.c` 只当一次派生视图（下文凡引用 `.c` 都标注“派生视图，非锚”）。
  **平台 API 的线程语义**无法由本 PE 自身证明，只引用微软公开文档并标注为“平台文档，不是本 PE 的证据”。
  第 6 节才用当前 emulator 的实现，**只作对比，不当中真机语义**。

---

## 0. 速览

| # | 问题 | 结论 |
|---|---|---|
| 1 | 谁调用 `timeSetEvent` | 唯一直接调用点 **0x4CFB61**（5 参 cdecl 包装 `sub_4CFB20`）；它的唯一调用者是 **0x4D5EC7**（`sub_4D5E50`，渲染器的 EOS 投递例程）。**one-shot**（`fuEvent=0`，XP+ 包装器再 or `0x100`）。 |
| 2 | `TimeProc` 是谁、干什么 | **0x4D5E40 `fptc`** → `sub_4D4200`（加锁、清 `m_EndOfStreamTimer`、调 vtable+0x60） → `sub_4D5E50`（重算剩余时间；<50 ms 就投递 EC_COMPLETE，否则再 arm 一个 one-shot）。链尾 = `sub_4D4270` 里的 `IMediaEventSink::Notify(1, 0, filter)`。 |
| 3 | 属于哪个子系统 | **影片播放（DirectShow/Media Foundation → D3D 纹理的 video renderer）**：`CMovieTextureRenderer` / `Movie` / `MovieIVideoWindow` / `CMovieToTexture`。定时器 = 该 renderer 的**延迟 EOS（EC_COMPLETE）投递**，不是逐帧调度。 |
| 4 | 线程语义 | winmm 的回调跑在 winmm 自己的线程（平台文档）；本 PE 侧证据：`fptc` 只把 `dwUser` 当 `this`（无 TLS/无全局），SEH 用本线程的 `fs:0` 链。同步 = 两把 CRITICAL_SECTION（`this+0x7C` / `this+0x94`），**没有** Interlocked/原子操作；`TIME_KILL_SYNCHRONOUS` 用来保证 `timeKillEvent` 不越过回调。 |
| 5 | 与 user32 `SetTimer` 的分工 | **两套都用**。user32：`SetTimer(hWnd,1,100,NULL)` @0x4B9BBB、`SetTimer(hWnd,2,10000,NULL)` @0x4BB50B；`WM_TIMER`（0x113）在 **0x4B99B7** 消费（`wParam==1` → `sub_4B9240`；`wParam==2` → `SetThreadExecutionState(3)`+`WM_ACTIVATEAPP`）。winmm 定时器与消息循环无关。 |
| 6 | 与当前 emulator 的差异 | 协作式/主线程/块边界/借主线程栈/回调前先移除 one-shot/`TIME_KILL_SYNCHRONOUS` 无意义/CS 同线程重入/lpTimerFunc 被忽略 —— 逐条见 §6，并标出哪些会影响语义。 |

---

## 1. 谁调用 `winmm!timeSetEvent`

### 1.1 直接调用点（全文件唯一）

```
.text:004CFB61 call    timeSetEvent
```
`grep -n "call    timeSetEvent"` 全 `.lst` 只有这 **1** 条（另有 IAT 声明 `0x51D438` 与导入表 `0x5C1024`）。

所在函数 `sub_4CFB20` 是一个 5 参包装器（IDA 签名 `MMRESULT __cdecl sub_4CFB20(UINT uDelay, UINT uResolution, LPTIMECALLBACK fptc, DWORD_PTR dwUser, UINT fuEvent)`）：

| EA | 指令原文 | 结论 |
|---|---|---|
| 0x4CFB23 | `cmp ds:byte_55E385, 0` | 版本探测只做一次（缓存字节） |
| 0x4CFB2C | `call sub_4CFAB0` | 探测 OS 版本 |
| 0x4CFB3D | `cmp ds:byte_55E384, 0` | 结果缓存在 `byte_55E384` |
| 0x4CFB46 | `or [ebp+fuEvent], 100h` | OS ≥ 5.1 时加 `TIME_KILL_SYNCHRONOUS` |
| 0x4CFB61 | `call timeSetEvent` | 原样转发 5 个参数 |

版本判据在 `sub_4CFAB0`：`GetVersionExA` 后
`.text:004CFAE4 cmp eax, 5` / `.text:004CFAEB cmp [ebp+VersionInformation.dwMinorVersion], 1`
⇒ **major>5 或 (major==5 且 minor≥1)**，即 Windows XP 及以上为真（0x4CFAB0 内 0x4CFAB0-0x4CFB13）。

### 1.2 谁调这个包装器

`disasm-fn callers sub_4CFB20` ⇒ **1 个：`sub_4D5E50` @0x4D5EC7**（“权威边”）。

```
.text:004D5EBF push    offset fptc     ; fptc
.text:004D5EC4 push    0Ah             ; uResolution
.text:004D5EC6 push    eax             ; uDelay
.text:004D5EC7 call    sub_4CFB20
.text:004D5ECC add     esp, 14h
.text:004D5ECF mov     [esi+0C0h], eax
```

`sub_4D5E50` 本身**没有直接调用者**（`callers` 返回 0），只通过 **vtable 槽 `0x5285DC`** 被调：

```
.data:005285DC dd offset sub_4D5E50      ; ??_7CMovieTextureRenderer@@6B@ + 0x60
```

该槽在本类内部有 4 个调用点（整段 0x4CF000-0x4D7000 里 `call [reg+60h]` 也只有这 4 处）：

| EA | 指令原文 | 位置（本报告 §3 的命名见下） |
|---|---|---|
| 0x4D3D2D | `call eax`（eax=`[edx+60h]`） | `EndOfStream`：`m_bStreaming` 且无 pending sample 时调 `SendEndOfStream` |
| 0x4D415B | `call edx`（edx=`[eax+60h]`） | `Receive`：`Render(m_pMediaSample)` 之后 `SendEndOfStream()` |
| 0x4D4251 | `call edx`（edx=`[eax+60h]`） | **定时器回调自身**（`sub_4D4200`） |
| 0x4D43A6 | `call edx`（edx=`[eax+60h]`） | `StartStreaming`：`m_pMediaSample==NULL` 时立即尝试投递 EOS |

### 1.3 五个实参的取值来源（调用点 0x4D5EC7 现场）

| 参数 | 取值来源（EA → 指令原文 → 结论） |
|---|---|
| `uDelay` | 0x4D5E6E `mov eax,[esi+18h]`（IReferenceClock）→ 0x4D5E85 `add edi,[esi+20h]` / 0x4D5E8B `adc ebx,[esi+24h]`（把 64 位 `[+0xB8/+0xBC]` 与 64 位 `[+0x20/+0x24]` 相加）→ 0x4D5E90 `call eax`（`[ecx+0Ch]` = `IReferenceClock::GetTime`）→ 0x4D5E95 `sub edi,[ebp+var_8]` / 0x4D5E9A `sbb ebx,[ebp+var_8+4]` → 0x4D5E98 `push 0` / 0x4D5E9D `push 2710h` / 0x4D5EA2 `push ebx` / 0x4D5EA3 `push edi` / 0x4D5EA4 `call __alldiv` ⇒ **`Delay = (m_tStart + m_SignalTime − clock->GetTime()) / 10000`（100 ns → ms，只取 EAX 低 32 位）** |
| 走向判定 | 0x4D5EAB `cmp eax, 32h` → `jge 0x4D5EBC`；否则落到 0x4D5EB2 `call sub_4D4270` ⇒ **Delay < 50 ms 不 arm，直接投递 EOS** |
| `uResolution` | 0x4D5EC4 `push 0Ah` ⇒ **10 ms（字面量）** |
| `fptc` | 0x4D5EBF `push offset fptc` ⇒ **0x4D5E40** |
| `dwUser` | 0x4D5EBE `push esi`，`esi` = `this`（0x4D5E50 入口 `mov esi,ecx`） |
| `fuEvent` | 0x4D5EBC `push 0` ⇒ bit0=0 = **TIME_ONESHOT**、bit1..=0 = **TIME_CALLBACK_FUNCTION**；到包装器再 `or 0x100`（0x4CFB46）⇒ 实参 **0x100** = `TIME_ONESHOT\|TIME_CALLBACK_FUNCTION\|TIME_KILL_SYNCHRONOUS` |

### 1.4 one-shot 还是 periodic

- **one-shot**：`fuEvent` bit0 = 0（0x4D5EBC `push 0`），包装器只会再 or `0x100`（0x4CFB46），**从不**置 bit0。
- 它**不是**自续约的周期定时器：`sub_4D4200` 一进来就把 `[this+0xC0]` 清 0（0x4D4244），再跑
  `SendEndOfStream`；正常路径下重算出的 Delay ≈ 0（<50）⇒ 直接 `Notify(EC_COMPLETE)`，**不会再 arm**。
  只有“定时器提前触发、剩余仍 ≥50 ms”这一条防御路径才会再 arm 下一个 one-shot（0x4D5EBC 分支）。

### 1.5 对应的 `timeKillEvent`

- 直接调用点 **0x4D432E**（`sub_4D4320`）：
  ```
  .text:004D4323 mov     eax, [esi+0C0h]
  .text:004D4329 test    eax, eax
  .text:004D432B jz      short loc_4D433E
  .text:004D432D push    eax             ; uTimerID
  .text:004D432E call    timeKillEvent
  .text:004D4334 mov     dword ptr [esi+0C0h], 0
  ```
- 调用者 2 个（`disasm-fn callers sub_4D4320`）：**0x4D5919**（接口方法，vtable `0x52853C+0x14`，SDK 对照名 `Pause`）与 **0x4D5EE4**（`ResetEndOfStream`：先 kill，再在锁内清 `[+0x70]/[+0x74]/[+0xB8]/[+0xBC]`）。

---

## 2. `TimeProc` 是谁、做什么

### 2.1 回调 EA

**`fptc` @ 0x4D5E40**（IDA 签名 `void __stdcall fptc(UINT uTimerID, UINT uMsg, char *dwUser, DWORD_PTR dw1, DWORD_PTR dw2)`）。
全二进制只有这一个 TimeProc（`timeSetEvent` 只有一处调用，见 §1.1）。

```
.text:004D5E40 push    ebp
.text:004D5E41 mov     ebp, esp
.text:004D5E43 mov     ecx, [ebp+dwUser]
.text:004D5E46 call    sub_4D4200
.text:004D5E4B pop     ebp
.text:004D5E4C retn    14h
```
⇒ **只做一件事：把 5 参回调的第 3 个参数（`dwUser` = 渲染器对象指针）当 `ecx`，转进 `sub_4D4200`。** 不使用 `uTimerID/uMsg/dw1/dw2`。

### 2.2 回调主体（EA → 原文 → 结论）

`sub_4D4200`（0x4D4200-0x4D426A）：

| EA | 指令原文 | 结论 |
|---|---|---|
| 0x4D4203 | `push    0FFFFFFFFh` / 0x4D4205 `push offset SEH_4D4400` / 0x4D421F `mov large fs:0, eax` | 装了 **SEH** 帧（本线程的 TEB `fs:0` 链） |
| 0x4D4231 | `call    EnterCriticalSection` | 进 `this+0x94` 的临界区（SDK 对照名 `m_RendererLock`） |
| 0x4D423C | `cmp     [esi+0C0h], eax`（eax=0） | 读 `m_EndOfStreamTimer` |
| 0x4D4244 | `mov     [esi+0C0h], eax` | **先把定时器 id 清 0**（在锁内） |
| 0x4D424C | `mov     edx, [eax+60h]` / 0x4D4251 `call edx` | 调 `this` vtable 的 **+0x60 槽 = `sub_4D5E50`** |
| 0x4D4253 | `call    LeaveCriticalSection` | 出临界区 |

`sub_4D5E50`（0x4D5E50-0x4D5EDF，即 `SendEndOfStream`）：

| EA | 指令原文 | 结论 |
|---|---|---|
| 0x4D5E59 | `cmp     dword ptr [esi+70h], 0` | `m_bEOS == 0` ⇒ 返回（没收到 EndOfStream 就什么都不做） |
| 0x4D5E5F | `cmp     dword ptr [esi+74h], 0` | `m_bEOSDelivered != 0` ⇒ 返回（只投递一次） |
| 0x4D5E65 | `cmp     dword ptr [esi+0C0h], 0` | `m_EndOfStreamTimer != 0` ⇒ 返回（已有定时器） |
| 0x4D5E6E | `mov     eax, [esi+18h]` / 0x4D5E71 `test eax,eax` / `jz 0x4D5EB2` | 没有 reference clock ⇒ 立即 `NotifyEndOfStream` |
| 0x4D5E85 | `add edi, [esi+20h]` / 0x4D5E8B `adc ebx, [esi+24h]` | `Signal = m_tStart + m_SignalTime` |
| 0x4D5E90 | `mov eax,[ecx+0Ch]` / `call eax` | `IReferenceClock::GetTime` |
| 0x4D5EA4 | `call __alldiv`（除数 0x2710） | `Delay = (Signal − now)/10000`（ms） |
| 0x4D5EAB | `cmp eax, 32h` / `jge 0x4D5EBC` | `Delay < 50` ⇒ 直接 `sub_4D4270` |
| 0x4D5EBC-0x4D5EC7 | 见 §1.3 | 否则 arm 一个 **one-shot** 定时器 |

`sub_4D4270`（0x4D4270-0x4D4315，即 `NotifyEndOfStream`）：

| EA | 指令原文 | 结论 |
|---|---|---|
| 0x4D429D | `call    EnterCriticalSection`（`this+0x94`） | 锁 |
| 0x4D42A7 | `cmp     dword ptr [esi+64h], 0` / `jz 0x4D42B4` | `m_bStreaming == 0` ⇒ 返回（不投递） |
| 0x4D42CE | `mov ecx,[esi+50h]` / 0x4D42DF `call sub_4D6D00` | 若 `[+0x50]`（SDK 对照名 `m_pPosition`）非空，调它的 `[vtable+0x2C]` |
| 0x4D42D1 | `mov     dword ptr [esi+0C0h], 0` | 再清一次定时器 id |
| 0x4D42EE | `mov     dword ptr [esi+74h], 1` | `m_bEOSDelivered = TRUE` |
| 0x4D42F5 | `call    sub_4D0390`（参数 `push 1` / `push 0` / `push this+0Ch`） | **`NotifyEvent(EC_COMPLETE=1, S_OK=0, (IBaseFilter*)this)`** |
| 0x4D42FD | `call    LeaveCriticalSection` | 解锁 |

`sub_4D0390` 是 `CBaseFilter::NotifyEvent` 的形态：`eax=[this+0x44]`（`m_pSink`），`edx=[eax]`，
`call [edx+0Ch]`（`IMediaEventSink::Notify`）；并且当事件码 == 1 时把第 3 参换成 `this+0xC`（filter 指针）：

```
.text:004D0393 mov     eax, [ecx+44h]
.text:004D039A mov     edx, [ebp+arg_0]
.text:004D039D cmp     edx, 1
.text:004D03A2 add     ecx, 0Ch            ; EC_COMPLETE ⇒ 用 filter 子对象作 param2
...
.text:004D03B3 mov     edx, [esi+0Ch]
.text:004D03B7 call    edx                 ; m_pSink->Notify(code, p1, p2)
```

旁证：同一 helper 在 `sub_4D4730` 的错误路径里被以 `(3, hr, 0)` 调用（0x4D47B1 之前
`push 0; push edi; push 3; call sub_4D0390`）——事件码 3 对应 `EC_ERRORABORT`。

### 2.3 行为清单（有没有阻塞 / 分配 / 加锁 / 重入、工作量）

| 项 | 事实 | 证据 |
|---|---|---|
| 调用的 API | `EnterCriticalSection` / `LeaveCriticalSection`；`IReferenceClock::GetTime`（COM）；`__alldiv`；`timeSetEvent`（包装器首调会 `GetVersionExA`）；`IMediaEventSink::Notify`（COM，进入 filter graph） | 0x4D4231、0x4D5E90、0x4D5EA4、0x4CFB61、0x4D0390 |
| 全局 | **0 个**（`disasm-fn globals fptc/sub_4D5E50` 都是 0；`sub_4D4200/sub_4D4270` 只读 `dword_559A68`，那是 /GS 栈 cookie；`sub_4CFB20` 只读写 `byte_55E384/55E385` 的 OS 版本缓存） | 工具输出 |
| 分配 | **没有**堆分配（`operator new` 只出现在本类别的构造/建 pin 路径，不在回调链上） | 整条链指令里无 `??2@YAPAXI@Z` |
| 阻塞 | 有：`EnterCriticalSection`（可能等）；`GetTime`/`Notify` 是 COM 调用（可进 filter graph、可拿图锁）；无 `Sleep`/文件/网络 | 同上 |
| 重入 | 可能：回调持 `m_RendererLock` 时 `Notify` 会进 graph；graph 可能再回调 renderer 的接口（同一线程，CS 可重入） | 0x4D4231 + 0x4D0390 |
| 工作量 | O(1)：几十条指令 + 1～2 次 COM 调用；**不做像素/解码工作**（不调 `DoRenderSample`，不碰纹理） | 链上无 `[vtable+0xA8]`/纹理 API |
| 是否“受限 signal 回调” | **形似而实不似**。MS 的 `TimeProc` 文档明确给了一份“回调里允许调用的系统函数”白名单（`PostMessage`、`timeGetSystemTime`、`timeGetTime`、`timeSetEvent`、`timeKillEvent`、`midiOutShortMsg`、`midiOutLongMsg`、`OutputDebugString`）。本回调调了 `EnterCriticalSection`、COM `GetTime`、`NotifyEvent` —— **都在白名单之外**。它只是“短 + 不渲染”，不能被当成 signal-handler 级别的受限回调来建模。 | 平台文档 + 上面的指令 |

---

## 3. 引擎用它做什么（哪个子系统）

### 3.1 归属：`CMovieTextureRenderer`（DirectShow BaseClasses 派生）+ 影片播放封装

- 安装 vtable 的构造点：
  ```
  .text:00487AFC mov     dword ptr [esi], offset ??_7CMovieTextureRenderer@@6B@ ; const CMovieTextureRenderer::`vftable'
  .text:00487B02 mov     dword ptr [esi+0Ch], offset ??_7CMovieTextureRenderer@@6B@_0
  .text:00487B09 mov     dword ptr [esi+10h], offset ??_7CMovieTextureRenderer@@6B@_1
  .text:00487B10 mov     dword ptr [esi+0E0h], offset ??_7CMovieTextureRenderer@@6B@_2
  .text:00487B1A mov     dword ptr [esi+0E4h], offset ??_7CMovieTextureRenderer@@6B@_3
  ```
  ⇒ 对象 **+0 = 0x52857C 主 vtable**，其 +0x60 槽 = **0x5285DC = sub_4D5E50**（§1.2）。
- 基类 vtable 同时存在：`??_7CBaseRenderer@@6B@`（0x52F47C）与 `??_7CBaseVideoRenderer@@6B@`（0x52F6A4），
  它们的 +0x60 槽同样指向 `sub_4D5E50`（0x52F4DC / 0x52F704）⇒ 这是基类方法，不是游戏子类重写。
- 写纹理的证据（同一 vtable 之后紧跟的字符串）：
  ```
  .data:00528640 aDorendersample_0 db '関数：DoRenderSample エラー：テクスチャのアンロックに失敗しました．%s'
  .data:00528688 aDorendersample   db '関数：DoRenderSample エラー：テクスチャのロックに失敗しました．%s'
  .data:005286D0 aSetmaskdataS_0   db '関数：SetMaskData エラー：マスクテクスチャのアンロックに失敗しました．%s'
  .data:00528778 aSetmediatypeFo   db '関数：SetMediaType エラー：サポート対象外のテクスチャフォーマットです． Format = 0x%x'
  ```
  ⇒ 该 renderer 是 **把解码帧写进 D3D 纹理**的 video renderer。
- 上层封装（引擎的 movie 模块，RTTI 名字 + 字符串）：
  - `??_7Movie@@6B@` @0x527CD8、`??_7MovieIVideoWindow@@6B@` @0x5281C4、`??_7CMovieToTexture@@6B@` @0x528818；
  - `0x528820`：`関数：Init エラー：Media Foundationの初期化に失敗しました…`；
  - `0x528910`：`IID_IMediaControl`；`0x528960`：`IID_IGraphBuilder`；`0x528870/0x5288C0`：`IID_IMediaEvent/IID_IMediaPosition`
    ⇒ DirectShow（+ Media Foundation）滤镜图封装。
  - `0x489712`：`関数：Open エラー：CMovieTextureの初期化に失敗しました．%s`；`0x48987F`：`関数：Open エラー：LoadMovieに失敗しました．`
- 引擎侧入口（不是库内部）：`sub_4237B0`（EA 0x4237B0）是命令处理器形态
  （0x41BF50 取命令参数；失败抛 `Command_ShowMessage_Exception`），做
  `operator new(0x480)` → `sub_489040`（`CMovieToTexture` 构造）→ `sub_489230`（`Open`）：
  ```
  （`.c` 派生视图摘录，非锚；EA 见下方说明）
  v3 = operator new(0x480u);
  v4 = sub_489040(v3);
  sub_489230(*(...+378688), (char *)(this + 680092), v8, v15);
  ```
  `sub_489230` 是 `CMovieToTexture::Open`（0x489230-0x4898xx，659 行；错误字符串就在它体内）。
  另有 4 个引擎调用点同样调 `sub_489230`：0x4246B0 / 0x424DA0 / 0x424FA0 / 0x4255E0（`disasm-fn callers sub_489230`）。

### 3.2 定时器在这个子系统里的角色

结构性证据链（每条都是 EA → 原文）：

1. **EndOfStream 到达** → 设 `m_bEOS`：
   ```
   .text:004D3D03 cmp     dword ptr [esi+14h], 0      ; m_State == Stopped ⇒ 忽略
   .text:004D3D09 cmp     dword ptr [esi+6Ch], 0      ; m_pMediaSample
   .text:004D3D0D mov     dword ptr [esi+70h], 1      ; m_bEOS = TRUE
   .text:004D3D14 jnz     short loc_4D3D2F            ; 有 pending sample ⇒ 等它渲染
   .text:004D3D16 mov     eax, [esi+5Ch] / SetEvent    ; Ready()
   .text:004D3D20 cmp     dword ptr [esi+64h], 0      ; m_bStreaming
   .text:004D3D2D call    eax                         ; ⇒ SendEndOfStream
   ```
2. **Receive 记下最后一个样本的结束时间**：
   ```
   .text:004D5DAD mov     eax, [esi+78h]              ; m_pInputPin
   .text:004D5DB0 mov     ecx, [eax+0C0h]             ; SampleProps()->tStop 低 32 位
   .text:004D5DB6 mov     [esi+0B8h], ecx              ; m_SignalTime 低
   .text:004D5DBC mov     edx, [eax+0C4h] / .text:004D5DC5 mov     [esi+0BCh], edx ; 高 32 位
   ```
   （`pin+0xC0` 的来源：0x4D14AD-0x4D14B6 `IMediaSample::GetTime(&pin+0xB8, &pin+0xC0)`，第 2 个 out 参数是 stop time。）
3. **SendEndOfStream 等到 ta 再投递 EC_COMPLETE**（§2.2 的表）。
4. **投递物就是 EC_COMPLETE**：0x4D4270 → 0x4D0390 → `m_pSink->Notify(1, 0, filter)`。

⇒ **引擎用这个 winmm 定时器做的事：给 DirectShow 滤镜图延迟投递“影片放完了”（EC_COMPLETE），
时机 = 最后一个样本的停止时间（`m_tStart + m_SignalTime`），最多等到 `Delay` 毫秒后。
它不是逐帧渲染的 tick，也不是音乐/动画时钟。**

---

## 4. 真机线程语义

### 4.1 在哪个线程跑

- **平台文档**：微软 `timeSetEvent` 页首句 “The multimedia timer runs in its own thread.”；`TimeProc` 页给出了回调里允许调用的系统函数白名单。⇒ 回调在 **winmm 的多媒体定时器线程**上执行，不是主线程/消息线程。（**这是平台文档，不是本 PE 的证据**；本 PE 只能证明回调没依赖“主线程”的任何东西。）
- 本 PE 侧能证明的：`fptc` 是普通 `__stdcall`，唯一的上下文入口是 `dwUser`
  （0x4D5EBE `push esi` / 0x4D5E43 `mov ecx,[ebp+dwUser]`），**不读 TLS、不读任何引擎全局**
  （`disasm-fn globals` = 0）；`sub_4D4200` 的 SEH 用的是本线程 `fs:0` 链（0x4D4205/0x4D421F）。
  ⇒ 回调的栈与通用寄存器都是**定时器线程自己的**；被打断的主线程栈/寄存器由 OS 上下文切换保住，
  两边只通过 `this` 指向的对象与两把临界区交互。

### 4.2 引擎有没有同步

- **两把 CRITICAL_SECTION**（都在 renderer 对象里）：
  - `this+0x7C`：`PrepareReceive` 先拿（0x4D5C91 `call EnterCriticalSection`），`Pause` 等接口方法也拿
    （`sub_4D5860` 0x4D5890，`this=接口子对象+0xC` 时 `[edi+70h]` = renderer+0x7C）；
  - `this+0x94`：`TimerCallback`（0x4D4231）、`SendEndOfStream` 的调用方 `StartStreaming`（0x4D4371）、
    `NotifyEndOfStream`（0x4D429D）都拿；`PrepareReceive` 第二把也是它（0x4D5D33）。
- **定时器 id 的读写都在锁内**：回调 0x4D4244 清 0（锁内）；`NotifyEndOfStream` 0x4D42D1 清 0（锁内）；
  `ResetEndOfStream` 在 kill 之后才进锁清字段（0x4D5EE4 → 0x4D5EF0 起）。
- **没有原子操作**：整条链没有 `Interlocked*`/`lock` 前缀；同步完全靠 CS。
- **`TIME_KILL_SYNCHRONOUS`**：包装器在 XP+ 自动加（0x4CFB46），保证 `timeKillEvent`（0x4D432E）
  返回后回调不会再跑 —— 这是 `sub_4D4320` “kill 完立即把 `[+0xC0]` 置 0”能安全的前提。
- 另外还有 `timeBeginPeriod(1)` / `timeEndPeriod(1)`：`StartStreaming` 0x4D438C / `StopStreaming` 0x4D4453
  （流式期间把系统定时器精度提到 1 ms，配合 `uResolution=10`）。

### 4.3 事实层面能看到的风险（不下结论）

- `Pause` 路径在持 `+0x7C` 时调 `timeKillEvent`（0x4D5919），而回调持的是 `+0x94` —— 不同锁；
  配合 `TIME_KILL_SYNCHRONOUS` 时 `Pause` 会等回调退出。回调里再 `Notify` 进 graph（可能拿图锁），
  这条链是否与 graph 的其它锁形成环，本次**未取证**（没有运行期证据）。

---

## 5. 与 user32 `SetTimer` / `WM_TIMER` / 消息循环的分工

### 5.1 两套都用（不是二选一）

**user32 定时器（引擎自己的窗口/UI 层）只有 2 个 `call SetTimer`**
（`grep -n "call    SetTimer"` 共 2 条；全文件没有 `call ds:SetTimer` / `call ds:KillTimer`）：

| EA | 指令原文 | 位置 / 参数 |
|---|---|---|
| 0x4B9BBB | `call    SetTimer` | 在 WndProc `sub_4B92F0` 的 **WM_MOUSEMOVE（0x200）** 分支里：`push 0`（lpTimerFunc）/ `push 64h`（100 ms）/ `push 1`（id）/ `push esi`（hWnd）；arm 前 0x4B9BA9 `call timeGetTime` 把时刻存 `dword_55E1D8` |
| 0x4BB50B | `call    SetTimer` | 在 `_WinMain@16` 里、进主循环之前：`push ebx`（0） / `push 2710h`（10000 ms） / `push 2`（id） / `push [ebp+hWnd]` |

配套 `KillTimer`：0x4B9BD0（鼠标移回 y≥2）、0x4B92D4（100 ms 处理器自己）、0x4B981E（id 1，退出路径）、0x4B9674（id 2，销毁路径）。

**winmm 定时器（movie renderer 内部）**：§1-§3 的那一条；它**不经过**窗口消息循环。

### 5.2 `WM_TIMER` 的消费点

WndProc `sub_4B92F0`（0x4BA973 由 WinMain 写入 `WNDCLASSEX.lpfnWndProc`
`mov [ebp+var_37C.lpfnWndProc], offset sub_4B92F0`）先按 Msg 分段：

```
.text:004B984A cmp     eax, 200h
.text:004B984F ja      loc_4B9C1A            ; >0x200 走第三张表
.text:004B985B add     eax, 0FFFFFEEFh       ; Msg − 0x111
.text:004B9860 cmp     eax, 8
.text:004B9869 jmp     ds:jpt_4B9869[eax*4]
```

`WM_TIMER = 0x113`；`0x113 − 0x111 = 2` ⇒ `jpt_4B9869[2]` = **`loc_4B99B7`**（`disasm-at cases` 输出同）。

```
.text:004B99B7 ; jumptable 004B9869 case 275
.text:004B99B7 cmp     ebx, 1               ; wParam == 1
.text:004B99BD call    sub_4B9240           ; 100 ms 处理器
.text:004B99CA cmp     ebx, 2               ; wParam == 2
.text:004B99D3 mov     eax, ds:dword_55E1C4 ; SetThreadExecutionState 指针（WinMain 0x4BB45C 由 GetProcAddress 装入）
.text:004B99DC push    3
.text:004B99DE call    eax                  ; SetThreadExecutionState(ES_CONTINUOUS|ES_DISPLAY_REQUIRED)
.text:004B99E5 test    dword ptr [eax+0AAB44h], 1000000h   ; ForceScreen 位
.text:004B9A02 call    GetForegroundWindow
.text:004B9A17 call    SendMessageA(hwnd, 1Ch /*WM_ACTIVATEAPP*/, 1, 0)
```

`sub_4B9240`（100 ms 处理器）读 `[engine+0x5EC88]` 作为超时、`timeGetTime() - dword_55E1D8`
作为已等待时间，排除左右键按下、`[engine+0xA40D8] != 0`、`dword_55E1B4(-1,hWnd,0) != 0`，
然后 `sub_477080(engine+0x408, 1)` + `sub_408620(engine)` + `KillTimer(hWnd,1)`。

### 5.3 消息循环

- 主循环 = `sub_412290`（`disasm-fn callers` ⇒ 只有 `_WinMain@16` 在 0x4BB517 调它）：
  `0x41237D call PeekMessageA` → `0x412391 call GetMessageA` → `0x4123D0 call TranslateMessage` →
  `0x4123DD call DispatchMessageA`。
- ⇒ `SetTimer(hWnd, …)` 产生的 `WM_TIMER` 由 DispatchMessageA 送进 `sub_4B92F0`，在 0x4B99B7 消费。
- winmm 的 `TimeProc` 与这条队列**无关**：它在 winmm 线程上被调（§4），即使主线程正阻塞在
  `GetMessage` 里也会跑。

---

## 6. 与当前 emulator 的差异（只列事实）

### 6.1 `fireDueTimer` / `pumpSyntheticEas`（`apps/emulator-lift/src/aot/aot_run.cpp`）

- `fireDueTimer`（:279-344）在**块边界**由主循环调用（:960 条件：
  `!timers.empty() && !calls_.active() && !timer_firing && !callback.active && !seh_.busy()`）。
- **借主线程栈**铺帧（:311-341）：
  `base = cpu_.esp()`，`esp = base - 24`，
  `[base-24] = kTimerCallbackReturnEa`，`[base-20] = id`，`[base-16] = 0 (uMsg)`，
  `[base-12] = user`，`[base-8] = 0 (dw1)`，`[base-4] = 0 (dw2)`。
- **保存/恢复全部通用寄存器 + eflags**：触发前存（:323-333），`pumpSyntheticEas` 在
  `kTimerCallbackReturnEa` 处恢复 `esp/eip/eax/ebx/ecx/edx/esi/edi/ebp/eflags`（:186-199）。
- **一次只触发一个**；oneshot **在触发前先 erase**（:296-297）——回调里 `timeKillEvent` 自己的 id 会
  `MMSYSERR_INVALPARAM(11)`（`kernel32_time.cpp:303-316`）。
- 到期判定 `clock_.now100ns()`，但每 `kCheckStride = 4096` 条 guest 指令才重采一次（aot_run.cpp:55/962-966）。
- SEH 展开有“不许跨过 timer 帧”的边界：`seh_guest_boundary_ = timer_saved_esp - 24`（:236-239），
  跨过即 `UnhandledException` 停（:252-265）。

### 6.2 `kernel32_time.cpp`（winmm shim）

- `timeSetEvent`（:259-301）：`due = now + delay*10000`；`oneshot = (event & 1) == 0`；
  `period_ms = delay`；`resolution` 只存不用；**`delay==0` 或 `proc==0` 返回 0**（:268）。
- `TIME_CALLBACK_EVENT_SET/PULSE` 不支持 ⇒ 返回 0（:279-287）；`TIME_KILL_SYNCHRONOUS` 只接受、无效果
  （:249 注释）；`timeBeginPeriod/timeEndPeriod` 恒返回 0、什么也不改（:235-245）。
- `timeKillEvent` 从表里删 id；未知 id 返回 11（:303-316）。
- 该文件自己的口径：`timeSetEvent` 是“协作式”的，dispatcher 在块边界按虚拟/墙钟触发；**唯一差别**
  写成“回调不会抢占一条 basic block”（:29-33、`x86.h:106-115`）。

### 6.3 user32 / WM_TIMER shim

- `shimSetTimer` 只把 `hwnd/id/elapse` 传给 `WindowManager::setTimer`（`user32_window.cpp:815-819`），
  **第 4 个参数 `lpTimerFunc` 被忽略**（本作两个定时器都传 NULL，所以无影响）。
- `WindowManager::pumpTimers`（`host_window.cpp:268-292`）在主线程、只在队列读点被调
  （`shimPeekMessageA` :573、`shimWaitMessage` :791、`WindowManager::get` :198、input 的读点）；
  投递 `WM_TIMER = 0x113`（:14），周期 timer 用 `due = now + elapse` 重新排（:288）。
- `EnterCriticalSection` 的模型（`kernel32_sync.cpp:302-365`）：按 `cpu.shim.thread_id` 记 owner；
  **同一线程 => 重入（RecursionCount++），不阻塞**。

### 6.4 哪些差异会影响语义

| # | 差异（事实） | 会不会影响语义 |
|---|---|---|
| 1 | 真机：独立 winmm 线程、可在任意指令处插入；emulator：主线程、块边界、且嵌套 guest 调用/SEH 期间不触发 | **会**：回调能看到的主线程状态、投递延迟、与其它事件的相对顺序都不同 |
| 2 | 真机：回调线程 `EnterCriticalSection` 撞上主线程持锁 ⇒ **阻塞**；emulator：同一 `thread_id` ⇒ **重入**并继续跑 | **会**（最实质的一条）：本回调正是靠 `m_RendererLock` 与主线程互斥；emulator 里它可能在主线程“临界区中间”读到 `m_bEOS/m_SignalTime/m_pMediaSample` 的中间态 |
| 3 | 真机：回调栈 = winmm 线程自己的栈；emulator：铺在主线程栈顶下方 24 字节、与主线程共用同一 guest 栈 | **会**：深回调可能耗尽主线程栈；SEH 展开被显式拒绝跨过该帧（`pumpSeh`），真机可以 |
| 4 | 真机：回调入口寄存器 = winmm 线程的值；emulator：= 被打断线程的当前寄存器（未初始化/未清零） | 对本作无可见影响（编译出的 `__stdcall` 序言不依赖入参寄存器），但事实不同 |
| 5 | emulator 在触发前移除 one-shot；真机在 kill 前 id 仍有效 | 本作回调不 kill 自己 ⇒ 无影响；若将来有回调 kill 自己，返回值会不同 |
| 6 | `TIME_KILL_SYNCHRONOUS` 在 emulator 里无效果 | 本作把它当“kill 返回即安全”的前提（0x4D4320）；单线程下无并发 ⇒ 暂时无可见差异，但这条保证**没有被建模** |
| 7 | 分辨率/`timeBeginPeriod`：真机 `timeBeginPeriod(1)` + `uResolution=10`；emulator 全忽略，只看 due + 块边界 + 4096 条采样 | **会**（时序粒度）：投递可能比真机晚一个块/最多约 4096 条指令；墙钟 ⇒ 不承诺可复现 |
| 8 | `SetTimer` 的 `lpTimerFunc` 被 emulator 忽略；`WM_TIMER` 只在消息队列读点同步 pump | 对本作无影响（两个定时器都传 NULL）；若将来有用 TIMERPROC 的代码则**行为缺失** |

---

## 7. 这次没能证明的事

1. **`m_tStart` / `m_SignalTime` 的字段名与语义**：二进制里没有符号；本报告用的是“SDK BaseClasses 源码对照”
   （`SendEndOfStream`: `Signal = m_tStart + m_SignalTime`、`m_SignalTime = m_pInputPin->SampleProps()->tStop`）。
   二进制能证明的是 `[+0xB8/+0xBC] + [+0x20/+0x24] − GetTime()` 这条算术和 `[+0xB8]` 从 `pin+0xC0` 拷贝；
   **“这两个字段的语义名字”不是二进制证据**。
2. **`dword_55E1B4(-1,hWnd,0)` 是什么**、`sub_408620` / `sub_477080` 的语义（即 100 ms 定时器触发后
   到底做了什么）：只证明到调用点，没跟进去定性。同样，`[engine+0x5EC88]` 这个超时的含义未取证。
3. **100 ms 定时器的触发语义**：本文件 `call SetTimer` 只有 2 处（0x4B9BBB / 0x4BB50B），
   没有 `call ds:SetTimer`（grep 0 条）⇒ 就“谁 arm 它”而言已穷举；但**为什么**要等鼠标停在
   顶边（y<2）后才轮询、超时后 `sub_408620` 到底做什么，未取证（见第 2 条）。
4. **真机运行期的线程 id / 实际触发时刻 / 与主线程的交错**：这些是运行期事实，静态 PE 里没有。
   §4 的“winmm 自己的线程”来自平台文档，不是本 PE 的证据。
5. **`TIME_KILL_SYNCHRONOUS` 在目标机上是否真的生效**：本 PE 只按 `GetVersionExA` 决定是否 or 该位；
   实际行为未在真机验证。
6. **影片在实际游戏流程里由哪段脚本/哪条命令播放**：只证明引擎有命令处理器（`sub_4237B0` 等 5 处）
   会 new + Open 一个 `CMovieToTexture`，以及 `sound:Movie` / `set:DependMovieSound` 等字符串；
   没有跑真机确认触发点。
7. **`DoRenderSample` 的逐条实现**（怎么锁/解锁纹理、怎么拷贝像素）：只看到错误字符串与 vtable 结构，
   没有逐条读它。
8. **方法名**（`sub_4D4000`=Receive / `sub_4D5C60`=PrepareReceive / `sub_4D3D00`=EndOfStream /
   `sub_4D5E50`=SendEndOfStream / `sub_4D4270`=NotifyEndOfStream / `sub_4D4200`=TimerCallback /
   `sub_4D5860`=Pause / `sub_4D5980`=Run / `sub_4D5EE0`=ResetEndOfStream）：**行为**是从二进制读的、
   有 EA 锚；但**名字**来自 SDK BaseClasses 对照，不是本 PE 的符号表。
9. **回调里 `Notify` 的重入路径**（graph 会不会在同一线程再回调 renderer、会不会与 `Pause` 形成锁环）：
   未取证。

---

## 附录 A：EA 索引

| EA | 是什么 | 本报告章节 |
|---|---|---|
| 0x4CFAB0 | OS 版本探测（≥5.1） | §1.1 |
| 0x4CFB20 | `timeSetEvent` 的 5 参包装器（加 `TIME_KILL_SYNCHRONOUS`） | §1.1 |
| 0x4CFB61 | `call timeSetEvent`（全文件唯一） | §1.1 |
| 0x4D5E40 | `fptc`（TimeProc） | §2.1 |
| 0x4D4200 | 回调主体：锁 + 清 timer id + 调 vtable+0x60 | §2.2 |
| 0x4D5E50 | `SendEndOfStream`（vtable+0x60）：算 Delay / arm one-shot / 立即投递 | §1.3/§2.2 |
| 0x4D4270 | `NotifyEndOfStream`：`NotifyEvent(EC_COMPLETE, 0, filter)` | §2.2 |
| 0x4D4320 | `timeKillEvent` 包装 | §1.5 |
| 0x4D5EE0 | `ResetEndOfStream`（kill + 清 4 个字段） | §1.5 |
| 0x4D3D00 | `EndOfStream`（设 `m_bEOS`，可触发 SendEndOfStream） | §3.2 |
| 0x4D5C60 | `PrepareReceive`（把 sample stop time 写进 `m_SignalTime`） | §3.2 |
| 0x487AFC | 安装 `CMovieTextureRenderer` 五个 vtable | §3.1 |
| 0x5285DC | vtable 槽 = `sub_4D5E50` | §1.2 |
| 0x52857C / 0x5284E0 | `CMovieTextureRenderer` 主 vtable / 子对象 vtable | §3.1 |
| 0x4237B0 | 引擎命令处理器：new `CMovieToTexture` + Open | §3.1 |
| 0x489230 | `CMovieToTexture::Open`（含 CMovieTexture 初始化错误串） | §3.1 |
| 0x4B9BBB | `SetTimer(hWnd,1,100,NULL)`（WM_MOUSEMOVE） | §5.1 |
| 0x4BB50B | `SetTimer(hWnd,2,10000,NULL)`（WinMain） | §5.1 |
| 0x4B99B7 | `WM_TIMER` 消费点（case 275） | §5.2 |
| 0x4B9240 | 100 ms 处理器 | §5.2 |
| 0x412290 | 主消息循环（Peek/Get/Translate/Dispatch） | §5.3 |
| 0x4BA973 | `lpfnWndProc = sub_4B92F0` | §5.2 |

## 附录 B：复现命令

```bash
pnpm tools disasm-at at --ea 0x4D5EC7 --lines 30       # timeSetEvent 调用的 5 个实参
pnpm tools disasm-at at --ea 0x4CFB61 --lines 20       # 包装器 / TIME_KILL_SYNCHRONOUS
pnpm tools disasm-at at --ea 0x4D5E40 --lines 20       # fptc
pnpm tools disasm-at at --ea 0x4D4200 --lines 30       # TimerCallback
pnpm tools disasm-at at --ea 0x4D5E50 --lines 50       # SendEndOfStream
pnpm tools disasm-at at --ea 0x4D4270 --lines 40       # NotifyEndOfStream
pnpm tools disasm-fn callers sub_4CFB20                # 唯一的 timeSetEvent 调用者
pnpm tools disasm-fn callers sub_4D5E50                # 0 个直接调用者（只有 vtable 取址）
pnpm tools disasm-fn callers sub_4D4320                # timeKillEvent 的两个调用者
pnpm tools disasm-fn globals fptc                      # 0 个全局
pnpm tools disasm-at cases --ea 0x4B92F0               # WndProc 的三张跳转表（含 case 275）
pnpm tools disasm-at at --ea 0x4B99B7 --lines 40       # WM_TIMER 消费点
pnpm tools disasm-fn callers sub_489230                # 引擎侧 5 个 CMovieToTexture::Open 调用点
```

外部参考（**不是本 PE 的证据**，只用于确认平台 API 语义与库的方法名）：
- [timeSetEvent function](https://learn.microsoft.com/en-us/previous-versions//dd757634(v=vs.85))（“The multimedia timer runs in its own thread.”）
- [TimeProc callback function](https://learn.microsoft.com/en-us/previous-versions//dd757631(v=vs.85))（回调内允许调用的系统函数白名单）
- DirectShow BaseClasses `renbase.cpp`（`SendEndOfStream` / `TimerCallback` / `NotifyEndOfStream` /
  `EndOfStream` / `ResetEndOfStream`）——仅用于把上面读出的指令形状对上方法名。
