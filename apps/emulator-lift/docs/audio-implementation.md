# emulator-lift 音频实现（方案 C/D）— 设备模型 + 真 feeder 线程 / 泵回退

- 状态：**已落地并升级到方案 C**（2026-11-07）。当前路线：
  - `--audio=sdl` + 宿主时钟（窗口 / `--real-time`）⇒ **方案 C**：真宿主 feeder 线程
    （自己的 `X86` / 专用 guest 栈 / 私有 `BlockCache`/`Decoder`，直接执行 `sub_4B6C30`）
    + 独立 mixer 线程；引擎每槽 `CRITICAL_SECTION` 映射到宿主递归锁。
  - `--audio off` / 无 `--real-time` 的 `sdl` / `--audio-dump` 的**设备无关路径** ⇒ **方案 D 回退**：
    主线程块边界的泵（确定性；CTest 用）。
    ★ D **只**服务这几种情形：无 mixer 线程 / 确定性 dump / C 起不来时的降级；判据只有
    `thread_mode_ = Sdl && clock.realTime()`（见 `audio.cpp` 的 `begin()`）⇒
    **窗口 + `--audio sdl`（自动 real-time）永远是 C**，而**headless 的 `--audio sdl` 仍是 D**。
    ★ **`--audio virtual` 这一档已于 2026-11-22 整档移除**（它没有 feeder 线程、走主线程 D 泵，
    看起来像产品态音频 ⇒ 用户口径"保留还会影响判断"）。原用途的现在写法：确定性 dump =
    `--audio off --audio-dump <path>`；设备模型 / 通知次序用例 = 夹具钩子
    `AudioEngine::enableDeviceFreeMixForTest()`（⛔ 不是 CLI 值）。
    ⛔ `GetMessageA` 事件泵里从来**没有**第三条喂料路径
    （审计见 `.tmp/audio-token/feed-paths-audit.md` §2）。
- 代码落点：`src/runtime/audio.{h,cpp}` · `src/runtime/critical_sections.h` ·
  `src/runtime/sync_guest.h` · `src/shims/dsound.cpp` · `src/shims/kernel32_sync.cpp` ·
  `src/runtime/com.{h,cpp}` · `src/runtime/shims.{h,cpp}` · `src/runtime/machine.{h,cpp}` · `src/main.cpp`。
- 守卫：`tests/audio.cpp`（CTest `audio-device`，pure）。⛔ 不打开 SDL 设备。
- 本文只写**实现口径 / 实测 / 偏差**；引擎语义结论仍走 `AGENTS.md` §6 与 `data/spec/`。

---

## 0.0 2026-11-07 升级：为什么从 D 改成 C

用户实测 D 的两个问题：**SE 延迟 ~600 ms**（lead 要覆盖整个 fill）和**偶尔断裂**（主线程
Present / 长 shim 期间 mixer 不推进）。这两件事都不是"把线程体 native 化"能解决的 ——
D 本质上是**主线程协程**：decode 和 mix 都在主线程，fill 一停，音频就停。

C 把两条执行流拆开：

| 线程 | 职责 | 关键事实 |
|---|---|---|
| 主线程 | 游戏 VM / 脚本 / Present | 不再被 fill 阻塞；`pump()` 在 C 模式下无锁返回 |
| **feeder 线程** | 只跑 `sub_4B6C30`（guest 解码 + 写环） | 自己的 `X86`、专用 guest 栈（0x6FD00000..0x6FE00000）、私有块缓存/Decoder；`fs_base` 仍是主 TEB（偏差见 §5） |
| **mixer 线程** | 设备游标 / 混音 / SDL 输出 / 通知 | 每 ~5 ms 一次；主线程卡住也不断音频 |

同步边界 = **引擎自己的每槽 CS**：`EnterCriticalSection` 现在映射到宿主 per-EA 递归锁
（`CriticalSectionTable`），feeder 在真机上会阻塞的地方现在**真的阻塞**；`ComRegistry` /
`ShimRegistry` 的宿主表加锁；设备模型用 `AudioEngine::mutex_`。fill 期间 mixer / 主线程仍可运行，
环形缓冲的"读当前 1/4 圈、写刚放完 1/4 圈"保持不重叠。

实测（RelWithDebInfo，48k stereo BGM，`--native-overrides all`）：

```text
feeder fill：381–462 ms（产 0.5 s 音频；与主线程/mixer 并发）
thread lead：100 ms；SE 延迟 ≈ 100 ms
30 s 实时：fills=52  notify=52  underruns=0
dump：4–29 s 连续，RMS 4.5k–6.4k；lag2 相关 ≈ 0（不是 2 s 环）
```

⇒ D 的设备模型 / 通知 / 逐缓冲格式 / 混音代码**原样复用**；C 只换了"谁在什么线程执行
decode 与 mix"，并补了宿主锁层。下面的 §1–§4 仍准确描述设备模型；§2 的泵路径只在
virtual/无 real-time 时走。

---

## 0. 一句话（D 回退路径）

**设备是宿主的，PCM 是 guest 的，喂料是主线程在块边界上的一次嵌套 guest 调用。**

```
dsound shim (宿主)                     AudioEngine (宿主)                          guest
─────────────────                     ─────────────────────                       ─────
CreateSoundBuffer ───────────────► addBuffer(state,obj,data,bytes,WAVEFORMATEX)
SetNotificationPositions ────────► setNotify(4 × {offset,event})
Play / Stop / SetCurrentPosition ─► 设备状态机
                                       │
SDL 设备已消费字节 ────────────────► advanceDevice() ── 越过通知点 ──► pending 队列
                                       │                                   │
                                       │   dispatcher 块边界 ◄─────────────┘
                                       │        │
                                       │        └─ startNestedGuestCall(0x4B6C30,{quarter},ECX=stream)
                                       │                                   │
                                       │   guest sub_4B6C30 解码/写环 ◄────┘
                                       │        │
                                       │   continuation：--在飞 / LeaveCS / 恢复整份上下文
                                       │
混音（读 guest 环）◄────────────────  generateTo(played+lead) ──► SDL_PutAudioStreamData
```

---

## 1. 设备模型

### 1.1 三条缓冲角色（实测，与 `.lst` 一致）

| 角色 | bytes | WAVEFORMATEX（实测） | 说明 |
|---|---|---|---|
| primary | 0 | 44.1k/2ch/16（`SetFormat` 后可变） | 不参与混音；保留返回码 |
| 静音垫 | 176400 | 44.1k/2ch/16 | 引擎 memset 0 后循环 Play；不参与可听输出 |
| 每槽流 | 176400 / 384000 | **44.1k/1ch/16 或 48k/2ch/16** | 真正的 BGM / SE / 语音；全部参与混音 |

★ 早先的评估（`docs/audio-feasibility.md` §2.1(4)）只看到"44.1k/16/2"那一处 `WAVEFORMATEX`；
本次实跑发现 Ogg BGM 会建 **48k stereo / 384000 B（2 s）**，SE 会建 **44.1k mono / 176400 B**。
⇒ 实现必须**逐缓冲**读格式并做采样率/声道转换，⛔ 不能全局写死 44.1k stereo。

### 1.2 游标与通知

- 宿主输出固定 **48k / S16 / 2ch**（`kSampleRate=48000`，`kBytesPerSec=192000`）。
- 每条缓冲记录 `initial_pos`（`SetCurrentPosition`）、`start_mixed`（开始播放时的全局输出字节）、
  `WAVEFORMATEX` 的 `avg_bytes`。某条缓冲的"已播源字节" =
  `(played_out_frames - start_out_frames) * avg_bytes / 48000`；`% bytes` 得 `GetCurrentPosition`。
- 通知点 `dwOffset` 是**该缓冲自己的字节**；越过时入队 `(obj, quarter)`，`quarter` = 数组下标（0..3）。
  **一次推进跨过多个点时必须按位置排序**再入队 —— 否则回绕 0 会排在 3/4 之前（实测错序：
  0,1,2,0,3…；修复后 0,1,2,3,0…）。
- 入队去重（同一 `(obj,quarter)` 未消费时不重复入队）：对应 auto-reset 事件的合并语义。

### 1.3 混音

- 逐缓冲线性插值重采样到 48k；mono 复制到 L/R；16-bit 与 8-bit 支持（实测只有 16-bit）。
- 音量 `1/100 dB → 10^(v/2000)`；pan `-10000..10000` 线性左右衰减；int32 累加后 clip 到 int16。
- 混音只读 guest 环的"正在播"区间；引擎在**刚放完**的 1/4 圈写，所以写区间永远在播放游标之后
  （1.5 s 以上）。D 里两者不会同时执行：fill 期间 `pump` 直接返回 Idle，⛔ 不混音。
- `--audio-dump` 与 `sdl` 可同时用（tee）；dump 是 48k/16/2 WAV。

### 1.4 lead（C = 100 ms；D 回退 = 600 ms）

- **C（真线程）**：mixer 独立运行，fill 不再阻塞混音 ⇒ 队列只需覆盖 mixer 5 ms 周期 + 抖动；
  当前 **lead = 100 ms**，SE 延迟 ≈ 100 ms。
- **D 回退**：fill 期间暂停混音，队列必须撑过整个 fill（~370 ms）+ 到下一通知点的 140 ms
  ⇒ **lead = 600 ms**。
- C 实测（RelWithDebInfo、`--native-overrides all`、48k stereo BGM）：
  ```text
  feeder fill 381–462 ms；30 s：fills=52 / notify=52 / underruns=0
  dump 4–29 s 连续，RMS 4.5k–6.4k，lag2 ≈ 0
  ```
- ⚠ **设备无关路径（原 `--audio=virtual`，该档已于 2026-11-22 移除）不能当实时吞吐判据**：虚拟时钟是"每条指令 100 ns"，一次 fill 的虚拟时间
  远大于它产出的 0.5 s 音频 ⇒ 虚拟档下泵会落后、dump 出现 2 s 环。这是**时钟档**的性质；
  实时验收必须用 `--real-time`/窗口 + `sdl`。

---

## 2. 喂料泵（native 控制流）

### 2.1 线程身份

| 事件 | 落点 | 行为 |
|---|---|---|
| `CreateThread(0x4B5AA0, Sound*, flags=4)` | `kernel32_sync.cpp` | 句柄照发；`AudioEngine::registerFeeder` 读 `Sound+0x514`（退出事件 #60）；**不执行线程体** |
| `ResumeThread(h)` | 同上 | 挂起计数 1→0；`resumeFeeder()` 置 runnable |
| `SetEvent(quit)` | `shimSetEvent` | `noteEventSet(h)` 识别 #60；下一个块边界退出（清 pending） |
| `WaitForSingleObject(h, 3000)` | `waitOne` | `isFeederHandle` ⇒ `joinFeeder()`，返回 `WAIT_OBJECT_0`；此后不再写 guest 环（防 UAF） |
| `GetCurrentThreadId`（fill 内） | fill 上下文 | `thread_id = feeder id`（0x1008），fill 结束恢复主线程 id |

其余 `CreateThread`（DirectShow 读文件）仍是伪线程，行为不变。

### 2.2 一次 fill 的 12 段 native + 1 段 guest

`sub_4B5AA0` 的循环体（`docs/thread-model-feasibility.md` §5.1 D.1）在泵里逐段重排：

1. 从 pending 取一条 `(obj, quarter)`；
2. `findSlot(obj)`：扫 `[Sound+0x654+4s]` 的 15 个 `SoundBuffer*`，匹配 `[stream+0x40C] == obj`；
3. CS = `Sound+0x690+24s`；若 `[CS+0x0C]` 是**别的**线程 ⇒ **defer**（保留队首，下个块边界再试）；
4. `guestEnterCriticalSectionAs(cs, 0x1008)`（写 guest 可见的 RecursionCount / OwningThread）；
5. `++[Sound+0x7F8+4s]`（在飞计数）；
6. `startNestedGuestCall(0x4B6C30, {quarter}, cleanup=0, ECX=stream)`；
7. 续延：`--在飞`；`guestLeaveCriticalSectionAs`；恢复整份上下文；`fills++`。

### 2.3 整份上下文交换（D 的头号静默风险）

泵在**块边界**插入，主线程的 x87 栈可能正活着。fill 结束后 Ogg 解码器会把 x87/XMM 改成任意值；
只存 8 个 GPR 会让主线程后续浮点静默用错值。
保存/恢复：`r[8]` / `eip` / `eflags` / `seg[6]` / `fs_base` / `gs_base` / `X87State`（含 control/status/top/tag/
8×16 B 寄存器）/ `xmm[8][4]` / `shim.thread_id` / `shim.last_error`。

### 2.4 借 `[esp]` 当返回点（不改 `GuestCallStack`）

`startNestedGuestCall` 从 `[esp]` 取"返回地址"，而 `resume()` 在续延返回后会把 `eip` 设成它。
泵需要回到**块边界**（不是当前函数的调用者），所以：

1. 保存 `saved_esp = esp`、`saved_ret = [esp]`、`snapshot = 全上下文`；
2. 把 `[esp]` 临时写成 `snapshot.eip`；
3. `cleanup_bytes = 0` ⇒ `resume()` 最终设 `eip = snapshot.eip`、`esp = saved_esp`、`eax = snapshot.eax`；
4. 续延里恢复其余字段，并把 `*shim_result = snapshot.eax`；
5. dispatcher 在 `resume()` 之后调用 `audio_.afterGuestCall()`，把 `[esp] = saved_ret` 还回去。

`sub_4B6C30` 是 thiscall + 1 个栈参数 ⇒ `cleanup_bytes = 0`；它的 `retn 4` 自己弹掉参数。
若铺帧失败：恢复 `[esp]` / 上下文 / 在飞计数 / CS，并让 `pump()` 返回 Error（dispatcher 停机器）。

### 2.5 单执行流纪律

- `pump()` 在 `cpu.calls->active()` / `in_fill_` / `timer_firing` 时**直接返回 Idle**；
- dispatcher 在嵌套 guest 调用期间**不 pump 窗口消息、不触发 winmm 定时器**（`nested_guest_active`）：
  否则 WndProc / 定时器会插进 fill 的 x87 活值中间，或读 guest 环正在写的区间；
- 混音只在块边界、fill 之外进行。

---

## 3. DirectSound shim 的改动

| 方法 | 之前 | 现在 |
|---|---|---|
| `QI(IDirectSoundNotify)` | 建一个**无状态**对象 | 建 notify 状态块（owner = buffer 状态 EA），`SetNotificationPositions` 能找回 buffer |
| `SetNotificationPositions` | 恒 `DS_OK`、不读参数 | 校验 count ≤ 4 / 参数已提交；存 4×`{offset,event}`；`audio->setNotify(owner, offsets)` |
| `Play` / `Stop` / `SetCurrentPosition` | 只写 guest 状态 | 同时驱动 `AudioEngine` 状态机 |
| `SetVolume` / `SetPan` | 只记 guest 字段 | 同时更新混音增益（guest 字段仍是权威） |
| `Unlock` | 游标 = 累计 PCM 字节 | 有音频引擎时**不覆盖**设备游标 |
| `GetCurrentPosition` | 返回累计 Unlock 字节 | 有引擎时返回 `audio->playedCursor(state)`（%bytes） |
| `createBufferObject` / `Duplicate` / `Release` | 只分配/回收 guest 块 | 同时 `addBuffer` / `removeBuffer`；`Release` 先让引擎忘掉该流再 free |
| `Release(Notify)` | 会被当成设备打错账本 | 只释放 notify 接口状态块；**位置留在 buffer**（真 DS 语义，⛔ 不 clearNotify） |

`audioFormatOf(Wfx)` 把 `WAVEFORMATEX` 的 `samples/channels/bits/block_align/avg_bytes` 交给引擎；
没有 fmt 的 primary 给 44.1k/16/2 占位（bytes=0，不混音）。

---

## 4. 实测验收（2026-11-07）

### 4.1 实时（能听到）

**C（真线程，当前默认）**：

```text
out\emulator-lift.exe --game-dir <install> --appdata <fresh> --skip-logo \
  --native-overrides all --present headless --real-time --audio sdl \
  --audio-dump .tmp/audio-thread-final/title.wav --time-limit 30
```

```text
[audio] feeder=host-thread（方案 C）；lead=19200 B（100 ms）
fills=52  notify=52  deferred=0  dropped=0  underruns=0
played=5,794,560 B (30.2 s)   mixed=5,813,760 B (30.3 s)
feeder fill 墙钟：381–462 ms（与主线程/mixer 并发）
dump：4–29 s 连续；RMS 4.5k–6.4k；lag2 相关 ≈ 0（不是 2 s 环）
```

**D 回退（`--audio off --audio-dump` 的设备无关路径 / 无 `--real-time` 的 `sdl`）**：

```text
fills=30  notify=30  underruns=0；fill 344–425 ms；lead 600 ms；SE 延迟 ≈ 600 ms
```

### 4.2 虚拟（确定性 / dump）—— ⚠ 原命令已不可用

```text
--audio virtual --audio-dump ... --max-insns 400000000
filled=21–23（虚拟时钟下泵会落后；dump 出现 2 s 环）
```

★ `virtual` 档 **2026-11-22 移除** ⇒ 上面那条命令现在会 exit 2；等价读法 = `--audio off
--audio-dump ...`（摘要 `mode=off device=none`）。**读数保留**（它们是当时的实测值）。

⇒ 这是虚拟时钟的性质（见 §1.4），**不是**实时输出的结论。CTest 用虚拟档只验证设备模型 /
通知次序 / 逐字节混音，不验证"实时吞吐"。

### 4.3 守卫

`ctest --test-dir apps/emulator-lift/out -R audio-device`：

- 48k stereo：通知 0,1,2,3,0 次序；`Stop` 冻结当前游标；`SetCurrentPosition` 重排；
  `removeBuffer` 清 pending（COM `Release → destroyBufferBlocks → removeBuffer` 是同一入口）；
- **Stop 之后不 seek 直接 Play**（`audio-device/stop-then-play-without-seek`，对外行为判据）：
  冻结在 96000 ⇒ 从 96000 继续 ⇒ 只有 `q1`、**不许有 `q0`**；删掉 `stop()` 的 `dropPending`
  ⇒ 旧 `q1`（旧代次）+ 新 `q1`（新代次）⇒ `pending().size() == 2` ⇒ 红；
  （`stop-drops-stale-fill` 里那句 `pending().empty()` 是**内部机制**断言 —— 删 `dropPending`
  时它红，但对外次序不变，因为下一步 `setPosition(0)` 也会 drop；所以两者都要有）；
- **一次 2.5 s 的大推进**：1/4、1/2、3/4、回绕 0 必须在同一个 `fireCrossings` 里按位置排序
  （删掉 sort ⇒ 该用例红）；
- dump 前 0.5 s 与 guest 环斜坡**逐字节**相等；
- 44.1k mono：重采样到 48k，L==R；第 1000 个输出帧等于线性插值期望值（不是只查第 0 帧）；
- 喂料身份：register/resume/quit/join；
- 泵的整份上下文：fake `sub_4B6C30` 改掉全部 GPR / EFLAGS（`add eax,1`）/ x87（`fld1`）/
  XMM（`movd`）⇒ 返回后逐字段复原；**铺帧后立刻**断言 CS owner=0x1008、RecursionCount=1、
  在飞=1；返回后 CS/在飞成对归零；`[esp]` 还回原返回地址。

---

## 5. 明确偏差 / 未做

1. **guest 的 61 个位置通知事件不 SetEvent**：喂料线程已 native 化，没有 guest 等待它们；
   引擎也不在别处等。`SetNotificationPositions` 仍保存 `hEventNotify`，但投递走宿主 pending 队列。
   若将来有 guest 代码轮询这些事件，需要补"同时 SetEvent + 消费"。
2. **join**：C 模式是 `SetEvent(quit)` + 真 `std::thread::join()`（join 前 `releaseAll` 主线程 CS）；
   D 回退仍是"直接置 exited / 清 pending / 返回 WAIT_OBJECT_0"。
3. **不是通用并行**：C 只给音频开了 feeder + mixer 两条宿主线程；有自己的 `X86` / guest 栈 /
   私有块缓存，但 **`fs_base` / TLS 仍用主线程的**，也没有 x86 TSO 全局软模拟。并发正确性只依赖
   引擎自己的每槽 CS 协议 + 环形缓冲"读当前圈 / 写刚放完圈"不重叠；游戏 VM/脚本的**调度**仍主线程。
   winmm 回调用同一套单令牌 + 每槽 CS；TSO/原子性未建模，回调链受 §1.7 的四重限制。
   ⛔ 若把更多 guest 代码放线程，才需要完整 TSO / 每线程 TEB-TLS。
4. **SE 延迟 ≈ lead**：C = **100 ms**；D 回退 = 600 ms。C 的 mixer 独立，fill 慢不再直接变成 SE 延迟。
5. **重采样是线性插值**：48k→48k 直通；44.1k→48k 有轻微高频损失。引擎不检查宿主格式，
   但 PCM 不是逐位等于真机（真机由 DS 混音器重采样）。
6. **满音量/pan 近似**：`10^(v/2000)` + 线性 pan，未做 DS 的精确 pan law / 扬声器几何。
7. **fill 吞吐是硬约束**：RelWithDebInfo 下 370 ms / 0.5 s；更慢的宿主或 Debug 构建会 underrun。
   ⛔ 不要用 Debug 跑音频（用户口径：Debug boot > 30 s）。
8. **TITLE BGM 已实测**；hover SE 走同一条 `Play → notify → fill → 混音` 路径，但"鼠标悬停触发
   哪个槽"属于输入/脚本路径，本次未做自动化点击验收。
9. **非 LOOPING 的 `Play` 仍按循环处理**：引擎所有流式 `Play` 都是 `DSBPLAY_LOOPING=1`
   （`.lst` 0x4B756F / 0x4B75CB / 0x4B5FB3），所以这条没有实际影响；`looping` 已存但混音器
   没有按它截断。若将来有非循环流，需要补"到 bytes 停止 + GetStatus 更新"。
10. **同一 `Machine` 只支持一次音频 run**：`begin()` 发现上一轮的 `feeder_` / `buffers_` 还在
    ⇒ 明确返回错误（`Machine::run` 打 `[audio] begin 失败`），⛔ 不静默清空设备模型。需要第二次
    run 就新建 `Machine`。
11. **fill 中结束会回滚**：`--time-limit` / `--max-insns` / 停止正好落在 `sub_4B6C30` 中间时，
    `AudioEngine::abortFill()` 会还 `[esp]`、以 feeder 身份 LeaveCS、`--在飞`、恢复上下文、
    丢掉 audio 帧；`r.ea` 仍是停在 fill 内的真实 EIP（诊断用）。日志有一行 Warn。
12. **Lock 的窗口被收紧**：`offset >= bytes` / `dwBytes > bytes` / `DSBLOCK_ENTIREBUFFER`
    + `offset != 0` 都返回 `DSERR_INVALIDPARAM`；`Unlock` 同时校验 p2/n2。引擎只锁 1/4 圈，
    不受影响；这是防 guest 误用导致越界写。
13. **音量 / pan 先钳位再混音**：`SetVolume` 钳到 `[-10000, 0]`，`SetPan` 钳到 `[-10000, 10000]`；
    累加器用 int64（防多个满增益流把 int32 撑溢出）。DS 的精确 pan law 仍未做。
14. **TLS / TEB 不切换**：C 有独立 feeder 线程和 `X86`，但 `fs_base` 仍指向主线程 TEB；
    fill 里 `TlsSetValue` 会写进程级 TLS 数组，`fs:[0]` SEH 用主线程链。Ogg 解码不依赖它们
    （prefill 已在主线程跑同一函数）；这是 C 的窄边界，不是"每线程 TEB/TLS"的通用实现。
15. **notify 接口 Release 不清位置**：位置属于 buffer（真 DS 语义）；`Release(IDirectSoundNotify)`
    只释放接口状态块，AudioEngine 里的 4 个 offset 保留到 buffer `removeBuffer`。⛔ 不要改回
    "Release notify ⇒ clearNotify"，那会让正常 COM 用法直接静音。
16. **引擎在 Stop 之后不排空位置通知**（emulator 用三层补偿；残留偏差见后半段）：
    `sub_4B73E0` / `sub_4B6B60` 全文没有 drain（音频段唯一的等待是 `0x4B6522` 的关机 join），
    而引擎假设"喂料线程越过通知点后 **µs 级**就被消费掉"。让窗口存在的机制是"fill 期间主线程
    **跳过槽 CS**"：`0x4B73E8` 取 `[stream+0x2478]`（= `&Sound.inflight[slot]`；该指针由
    `sub_4B6A60` 在 `0x4B6B30` 存进 stream，数组本身只在 `sub_4B5B50` 的 `0x4B5C28`
    memset 一次 = `0x3C` 字节 / 15 个 dword）→ `0x4B73F5 InterlockedDecrement` →
    `0x4B73FD jns 0x4B7413`；`sub_4B6B60` 同形（`0x4B6B6D` / `0x4B6B75`）。`jns` 的语义是
    **"这次 `--` 之后计数 ≥ 0 就跳过 `EnterCriticalSection`"**；出口侧的 `++` 只在**真进过 CS**
    时才执行（`0x4B75F2` 看 `[ebp+var_4]`；`sub_4B6B60` 的两条出口 `0x4B6BDC` / `0x4B6C02`
    看 `ebx`）。

    `sub_4B6B60`（一条流的 Stop）全文有 **5 个调用点**，按"入口是否已在槽 CS 里 / 这次 `--`
    落在哪个值"分两类：

    | 调用点 | 谁 | 入口在槽 CS 里？ | 这次 `--` 落在 | 与正在跑的那一刀 fill |
    |---|---|---|---|---|
    | `0x418532` | `sub_418520`（P2 定位） | 否（该函数不取槽 CS） | `sub_4B6B60` 自己的 `--`：1→0 | **跳过 CS ⇒ 并发** ✗ |
    | `0x4B6118` | `sub_4B60C0`（dsStop） | 否 | 同上：1→0 | **跳过 CS ⇒ 并发** ✗ |
    | `0x4B7185` | `sub_4B7170`（Release 路径） | 否（该函数与它的两个调用点 `0x4B71D7` / `0x4B76B6` 都不取槽 CS） | 同上：1→0 | **跳过 CS ⇒ 并发** ✗（更上层调用者是否持 CS **未证**） |
    | `0x4B6C58` | fill 自己（`sub_4B6C30` 的 EOF 自停：`0x4B6C49` 判 `[stream+0x2458]==0`） | **是**（同一线程；fill 由调用方在 CS 里跑，在飞 = 1） | `sub_4B6B60` 的 `--`：1→0 | 跳过 CS **正确**（同线程递归）；但出口 `++` 也被跳过 ⇒ 该槽计数白掉 1 |
    | `0x4B742F` | `sub_4B73E0`（P1 重启块） | 它自己先 `--`（`0x4B73F5`：1→0）⇒ **跳过它自己的 CS** | `sub_4B6B60` 的 `--`：0→−1 | 不跳 ⇒ **进 CS 并阻塞到 fill 结束** ⇒ 串行化 ✓ |

    （跳过 CS 只对**同线程递归**是正确的；另一条线程在跑 fill 时跳过去就是真并发。）

    ★ **计数模型只在偏置 0 时才是"空闲 = 0 / fill 中 = 1"**：跳过 CS 的那一次 `--` **不配平**
    —— 出口侧的 `++` 只在进过 CS 时执行（上面的 EA），而数组只在 `0x4B5C28` memset 一次。
    ⇒ 只要在 fill 在飞时进来过一次（上表任一行：跳过 CS 的那次 `--` 没有 `++` 配平），该槽的
    计数就**永久 −1**（下一次 `--` 从 −1 再减）：此后每次 `--` 都 < 0 ⇒ **必进 CS** ⇒ 那些
    "跳过 CS"的调用点也全被串行化。⇒ 这个窗口是**一次性**的：第一次重叠之后它**自愈**，
    代价是该槽计数再回不到 0/1、`jns` 的"跳过"语义从此失效（所以⛔ 不能把"计数 = 0 / 1"
    当成设备模型的不变量）。在偏置 0 的那一段里：空闲进来 ⇒ 0→−1 ⇒ 不跳 ⇒ 进 CS（P1 正常
    起播整段持 CS）；fill 中进来 ⇒ 1→0 ⇒ 跳过 CS（上表前 3 行就落在这里）。

    真机上这个窗口是 µs/ms；emulator 单刀 fill **380–460 ms** 把偏置 0 的那一次放大成
    "常态可见"。补偿分三层：
    1. **排队**（还没被 pop）的条目：`stop()` / `setPosition()` 直接 `dropPending(obj)` 丢掉；
       同一 `state_ea` 换 obj 时 `addBuffer()` 先丢**旧** obj 的排队条目、再丢新 obj 的；
       `removeBuffer()` 也先 erase + `dropPending(obj)` —— 它挡在 `destroyBufferBlocks` 的
       `heap->free` **之前**（见第 3 层的同一套有界等待）；
    2. **已 pop、还没跑**（还在令牌/CS 上打转）：`Buffer::generation` 代次校验 —— `stop()` 的
       `++generation` 让它在 `feederEvent` 拿到槽 CS、重验完槽之后自查代次 ⇒ **不跑**；
    3. **正在跑**（`runFeederGuest` 已开始，380–460 ms）：`stop()` / `setPosition()` 置完
       `playing=false` / `++generation` / `dropPending` 之后，若 `filling_obj_ == obj` 就
       **有界等它跑完**（上限 3000 ms，超时 Warn + 计数、照常返回）—— 这是真机次序
       （Stop 在那一刀之后生效）。死锁判据：`filling_obj_ == obj` ⇒ 那一刀正持有槽 CS ⇒
       主线程不可能同时持有它 ⇒ 等是安全的；反之"已 pop 未跑"不置该标志，由第 2 层接住。
       ⛔ 等待期间不持 `mutex_`、不持令牌（fill 的每个 shim 要令牌，收尾还要 `mutex_`）；
       等完必须重新 `find()`（`buffers_` 是 vector），**并重校验 `obj` 身份**
       （`state_ea` 可能已被复用给另一条 obj ⇒ 否则会把旧 obj 的 frozen 游标写进新 Buffer）。
    ⛔ 不要改成"在 `stop()` 里等 feeder 把队列排空"：feeder 要那把槽 CS，而 P1 的 Stop 正持着
    它 ⇒ 必然等到超时 / 死锁。
    计数：`stale`（第 2 层作废的条目）、`fill_waits` / `fill_wait_timeouts`（第 3 层真的等过 /
    超时）、`fill_overlapped`（旧名 `fill_raced`；金丝雀：**有 Stop / 重定位与这一刀在时间上
    重叠**）。★ `fill_overlapped` **不是错误计数**：`stop()` 是"先 `++generation` 再等"，
    被第 3 层正常等住的那一次也会 +1 ⇒ 生产里可以是 > 0；它混了三种**良性**成因 ——
    ① fill 里的 EOF 自停（`0x4B6C58`）、② `removeBuffer`（Release 把这条流删了）、
    ③ 同一 state 重建（`addBuffer` 的 `++generation`）。"没兜住"的判据是
    `fill_wait_timeouts > 0`。⛔ 只记账，不回滚已写进环的字节。

    **残留偏差**：在 `sub_418520` 那条定位路径上（`0x41855F` 置 `[+0x245C]=1` ⇒ dsbPlay 跳过
    restart 块 ⇒ 那一刀里 `0x4B748E` 也不会执行），被丢掉的那一刀会让解码器**少推进一个
    quarter** ⇒ BGM 的起始内容比请求位置**早 ≤ 0.5 s**。它只出现在 seek 路径、不污染环。

    P1（`sub_4B73E0`）那一侧要分开说：
    - **预填不止 `q=1,2,3`**：第一段是 `0x4B74B4` 的循环（`0x4B74AF` 的 `edi=1` …
      `cmp edi,4`），之后 `0x4B74D0-0x4B7507` 还有**第二条补齐循环**（`[+0x246C] != 0` 时，
      从 `[+0x2468]+1` 继续调 `sub_4B6C30`）。**q0 由 offset-0 的通知补** —— 这一点没变。
    - **"P1 随后 reset 解码器"未证**：能观测到的只有 `0x4B748E` 调 `[stream+0x247C]` 的
      vtable `+0x14`（该块的前置是 `[+0x245C]==0 && [+0x2464]==0`，`0x4B7415` / `0x4B7420`）。
      它至少有两种读法，**并列、都未证**：
      · **A（本文件早先的写法）**：它重置/归位解码器相位 ⇒ 那一刀被作废只影响 q0 那一圈，
        下一次 dsbPlay 归位；
      · **B（`docs/thread-model-feasibility.md` §D.1 的「解码器」一行，:398）**：`+0x14` 是
        **"前进（重复点）"**、不是 reset ⇒ "抹掉相位"不成立，上面那条偏差的影响面要重新评估。
      ⛔ 不要为了这条去改 `thread-model-feasibility.md`（那是既有结论，锚在 `0x4B6ED0–0x4B6F09` /
      `0x4B6F4F–0x4B6F70` 的观察上）；也⛔ 不要凭记忆补第三种说法。

---

## 5b. 段级 native override 在 feeder 里的读数口径（`bov` vs `ov`）

★ **2026-12-04：native override 能力已整体删除**（`src/runtime/native_*` 全部不存在；`--native-overrides`
是未知参数；`ov` / `bov` 读数也已删）。本节与全文的 `--native-overrides` 命令、读数都是**历史口径**。

★ 段级 override（`NativeBlockTable`）的语义、闸门与真字节判据**不在这里**：见
`src/runtime/native_pcm.cpp` 的头注（PCM 段 `0x48D767 → 0x48D89A`，REQ-01M75W6BB3PY3MF42ZTS23KTBS）
与 `src/runtime/native_overrides.h`。这一节只写**怎么读**。

**为什么 feeder 不能直接查主表**：`X86::native_blocks` 只是**快照来源**（`Machine::wire()` 装配）。
`NativeBlockOverride` 的 `hits / declines / fallbacks / disabled` 全是非原子裸字段 ⇒ 两条执行流共享
= 数据竞争；更糟的是 feeder 的一次 `Declined` 会把 `disabled = true`，**永久停用主线程**那一项。
⇒ `AudioEngine::setupFeederContext()` 按 `feeder_ok` 过滤后拷一份私有表 `audio_block_overrides_`，
feeder 的 dispatch 只查这一份。`feeder_ok` 是**编译期 opt-in**（`kKnownBlocks`），与
`--native-overrides` 装不装主表无关（`all` 仍然包含它）。两个执行流**各自停用**。

**`LIFT_AUDIO_TRACE=1` 的 fill 行**（**只有 feeder 线程**打这一行；主线程泵打的是另一行
`[audio] fill slot=… ret=… state=… wrote=…`，没有 `ov`/`bov`）：

```text
[audio] feeder fill slot=… quarter=… obj=… bytes=… 2450=… 2458=… 2470=… late_q=… \
  wait=… pre=… guest=<ms> shimtok=… shimblk=… total=<ms> ms ov=<函数级 hits> bov=<段级 hits> bovd=<declines> bovf=<fallbacks>
```

- `ov=` = **函数级**私有表的 `hits` 汇总（只含 `audio_overrides_`）。★ **含快照**：`audio_overrides_`
  是 `*cpu_->native_overrides` 的**整表拷贝**（连 `NativeOverride::hits` 一起）⇒ feeder 起跑前主线程
  已经跑出来的命中也在里面，⛔ 不要读成"feeder 自己跑了这么多 ftol2"。`bov` 没有这个问题：私有块表
  是 `add()` 新建的、`hits` 从 0 起。
- `bov=` / `bovd=` / `bovf=` = **段级**私有表的 `hits` / `declines` / `fallbacks` 汇总
  （**累计**值；实测 `bov` **每刀约 48–55**（ch=2，随 ch / 每 quarter 的解码包数变）⇒ ⛔ 不是
  "每样本一次"，也⛔ 不是"每刀 = ch"）。
- `guest=` = 这一刀 `runFeederGuest()` 的墙钟（含 shim 取令牌的等待），是**性能读数**，不是判据。
- 段级计数只在 feeder 线程上写、也在同一条线程（fill 收尾）上读 ⇒ 天然无竞争；
  ⛔ 不要让主线程去读 `audio_block_overrides_`。

**两个假绿陷阱（报数前必须排除）**：

1. **量错臂**：`openSdl()` 失败 ⇒ `mode_` 落回 `Off`（`audio.cpp`；`virtual` 档 2026-11-22 移除）
   ⇒ `enabled()` 为假、**根本不跑混音**（不是"退回主线程泵"）；而 `--audio off --audio-dump` 那条
   设备无关路径走的是**主线程泵**，泵走**主线程 dispatcher** ⇒ 段级在那一臂**本来**就生效。
   ⇒ 报数前必须贴启动行的 `feeder=host-thread` 与摘要行的 `device=ok`（`--verbose` 才有启动行；
   缺省 `warn` 会把它滤掉）。`tests/feeder_seg_e2e.cpp` 把这条做成了机械判据：缺任一条 ⇒ **SKIP 77**。
2. **`ov=` 会下降**：PCM 段把每样本一次的 `__ftol2_sse` **函数级**命中吃掉了 ⇒ `ov=` 从 7 位数掉到
   6 位数是**正常**的（同一次构建、同一条命令实测：`ov` 1,892,533 → 114,494，见下面的 A/B）。
   反过来"`ov` 没降 ⇒ 段没生效"也是错的。
   ⇒ **段级只看 `bov=`，函数级只看 `ov=`**。⛔ 不要用 `ov=` 判段级。

**同口径 A/B（同一次构建、同一条命令，唯一差异是 `--native-overrides` 里的 `-sub_48D610`）**
（2026-11-12，macOS arm64，RelWithDebInfo；★ 当时命令行里还有 `--raster gpu` —— **该 flag 已删**，
今天照敲会 `exit 2`（未知参数）；光栅只有 GPU 一条实现，下面给的就是今天真能跑的等价命令）：

```bash
# ⚠ **历史命令（2026-11-16 起跑不了）**：`--interaction-graph` 已退役；而这条 A/B 同时要
#   `--native-overrides`（解释器专有）与真音频（AOT 臂只实现 `--audio off`）⇒ 今天没有等价跑法。
#   读数保留作历史；配方本体已随 `.plan` 整体退役（历史见 git 的 `scripts/recipes/`）。
# 段级臂（`--raster gpu` 已删：光栅只有 GPU 一条实现，去掉该 flag 即等价）
LIFT_AUDIO_TRACE=1 ./out/emulator-lift --verbose --appdata <fresh> --game-dir ../../links/install \
  --present window --present-hidden --native-overrides all --skip-logo --audio sdl \
  --interaction-graph ../../graphs/se-eof.graph
# 基线臂：唯一差异 = --native-overrides all,-sub_48D610
```

两臂都是 `feeder=host-thread` + `device=ok`、都是 54 刀 `fills=54 / fill_bytes=4875000`；段级臂
`bov` 86 → 2660、`bovd/bovf` 恒 0；`ov` 1,892,533 → 114,494（ftol2 的函数级命中被段吃掉，见陷阱 2）；
`guest=` 的逐刀均值 84.38 ms → 78.78 ms（逐刀噪声很大，⛔ 别拿单刀比）。
★ **收益随 raster / 负载，⛔ 不能当普遍结论**：复审实测 **CPU raster** 下 paired median 只有 0.02 ms
（33/62 刀更快）、量不出收益；**GPU raster** 才复现（base 慢 39/54 刀，paired median +12.29 ms、
总和 +18.6%）。⇒ "CPU raster 的 `guest=` 不可作吞吐判据"。
⛔ 这些是读数（会随工况变、进文档不进 test）；test 只断言关系（见 `tests/feeder_seg_e2e.cpp` 文件头）。

**pump 臂（阴性对照）**：`--audio off` / `--audio-dump` 走主线程 dispatcher ⇒ 段级在**改动前就能生效**，
所以它只能证明"输出没变"：原 `--audio virtual --sound --audio-dump`（virtual 档 2026-11-22 移除；
等价 = `--audio off --sound --audio-dump`）的 WAV 在 `all` 与 `all,-sub_48D610`
两臂**逐字节相同**（同 sha256、同 5,717,772 B）。★ 这一臂**没有** `bov` 读数通道 —— 泵打的是另一行
`[audio] fill slot=… ret=… state=… wrote=…`（不含 `ov`/`bov`）；`audio_block_overrides_` 只在
`setupFeederContext()` 里填，泵路径根本不走那段 ⇒ `bov` 由构造恒 0。要证明段在这一臂**真的被用**，
看 `--profile` 的 `native-ovr:` 明细（实测 `sub_48D610 … 段级 hits=2682 declines=0 fallbacks=0`）。

---

## 6. 怎么查 / 怎么改

- **听不到**：先看 `[audio] mode=...` 与 `SDL 音频设备：...`；设备打不开 ⇒ **没有音频输出**
  （不跑混音，摘要 `mode=off device=none muted=1`；原"退回 virtual"的行为已于 2026-11-22 删除）。
  再看 `fills` / `underruns`：`fills=0` ⇒ 没进喂料（`CreateThread` 没命中 0x4B5AA0 或音频 Off）。
- **有爆音/断续**：先看 `[audio] feeder=...`。
  - `host-thread`：mixer 独立；`underruns` 来自 mixer 线程本身（SDL 设备/主线程不再直接相关）。
    看 `LIFT_AUDIO_TRACE=1` 的 feeder fill 墙钟；若持续 >500ms，feeder 会落后（BGM 圈重复）。
    检查是否有新的长 shim 持锁（`ComRegistry`/`ShimRegistry` 已改成 fn 锁外执行）。
  - `主线程泵`：fill > lead ⇒ 增大 `kLeadBytes` 或优化解码。
  ⛔ 不要先怀疑混音；先用 `underruns` / fill 墙钟定位。
- **线程**：C 模式三条线程 = 主线程 / feeder / mixer；没有 `--real-time` 的 `sdl` 或
  `--audio-dump` 的设备无关路径会走单线程泵（日志 `feeder=主线程泵`）。
- **音调不对**：检查该缓冲的 `WAVEFORMATEX` 是否被 `audioFormatOf` 正确带进 `AudioFormat`；
  特别是 48k stereo 与 44.1k mono。
- **通知错序**：`fireCrossings` 必须先收集 `(pos,quarter)` 再排序；⛔ 不要按 quarter 循环直接入队。
- **summary 里 `stale` / `slot_miss` / `fill_*` 怎么读**：
  - `stale > 0` = 有位置通知被 Stop / SetCurrentPosition 的代次校验作废了（第 2 层；`stop()`
    之后紧跟重定位的正常路径就会产生，它意味着**有一刀 fill 没有跑**，见 §5 第 16 条的残留偏差）。
    ⛔ **不要反推**：`stale == 0` **不**等于"没有作废发生" —— D 模式是 eager drop（`dropPending`
    直接丢、不计 `stale`），P1 restart 块之后 `0x4B748E` 那一步（见 §5 第 16 条，**未证**）也可能
    让那一刀不经过这一层。
  - `fill_waits` / `fill_wait_timeouts` = 第 3 层"等正在跑的那一刀"的次数 / 超时次数。
    ★ 会等的**不只** `stop()` / `setPosition()`：`removeBuffer()`（这条等待挡在
    `destroyBufferBlocks` 的 `heap->free` 之前）与**同一 `state_ea` 换 obj 的 `addBuffer()`**
    也会等；两处都以 `isFeederThread()` 早退（feeder 自己调进来不自等）。
    `fill_waits` **只在真重叠时计**（`filling_obj_ == obj` 那一刻），
    ⛔ 不是"每首歌的 Stop/重定位次数"：没有 fill 在跑时这些函数立即返回、**不计**。
    `fill_wait_timeouts > 0` 说明 3 s 内那一刀都没跑完 —— 要么有 fill 卡住
    （看 `LIFT_AUDIO_TRACE=1` 的 fill 墙钟），要么有新的长 shim 持锁；此时 Stop/重定位可能与
    fill 并发，BGM 相位可能只对到上一圈。
  - `fill_wait_ms` / `fill_wait_max_ms` = 与 `fill_waits` **同一集合**（只统计真的等过的那几次）
    的**累计 / 单次最大**墙钟（毫秒）⇒ `fill_waits > 0` 时 `fill_wait_ms / fill_waits` 可除。
    口径 = **只量"等谓词成立"那一段**（`pending_cv_` 的 `wait_for`）：`t1` 取在重取 `mutex_`
    **之前** ⇒ **不含**等混音器（`mixStep` 跨 `generateTo`）的时间，⛔ 不要当"调用方总卡顿"读。
    `fill_wait_max_ms ≈ fill_max_ms` ⇒ 停一次几乎等满一整刀；`fill_wait_max_ms ≈ 3000` ⇒ 超时
    （应与 `fill_wait_timeouts > 0` 同增）。读数本身不是断言，实测见
    `docs/03-emulator/observations.md` 的 `OBS-20261112-03`。
  - `fill_overlapped`（旧名 `fill_raced`）= **有 Stop / 重定位与这一刀在时间上重叠**的金丝雀。
    ⛔ 它不是错误计数：`stop()` 先 `++generation` 再等 ⇒ 被第 3 层正常等住的那次也会 +1；
    而且它混了三种**良性**成因 —— EOF 自停（`0x4B6C58`）、`removeBuffer`（Release 删了这条流）、
    同一 state 重建（`addBuffer`）。判据是"**它增长时 `fill_wait_timeouts` 有没有一起长**"：
    一起长 ⇒ 那一次 re-anchor 与 fill 真的并发（要查卡住的 fill）；只有它长 ⇒ 正常（第 3 层
    等住了，或上面三种良性成因之一）。
  - `slot_miss > 0` = feeder 的 `obj → 槽` 反演失败（引擎正在换槽），那刀 fill 被丢掉且
    **不会自愈**；持续增长要查音频布局是否漂（`Sound+0x654` / `[stream+0x40C]`）。
  - `play_on_playing > 0` = 引擎对已在播的缓冲又 `Play` 了（真 DS：DS_OK、继续播、不重锚）。
- **改设备模型**：`tests/audio.cpp` 的 48k 斜坡 / 44.1k mono 两个用例是机械判据；先让它们红/绿。
