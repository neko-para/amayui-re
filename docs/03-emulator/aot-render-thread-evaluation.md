# AOT 渲染线程化（render-thread b）评估与裁决

> 需求单：`REQ-01M9G4P5HTZKBNAWW5BD21F9HC` 第 1 条（`data/requirements/01M9G4P5HTZKBNAWW5BD21F9HC.md`）。
> 评估日期 **2026-12-11** · win32 · RelWithDebInfo · `LIFT_AOT_SHAPE=split8-O2-lto-abi` · raster `sdl-gpu/direct3d12`。
> 本文只写**结论、口径、读数与复现命令**；设计与逐条同步点分析是一次性输入，已经折进下面的裁决。
> ⚠ 本轮读数在**机器明显劣化**的窗口里采（§4.1），绝对值不可与 2026-12-10 / `.tmp/click-spike` 的 ms 直接比。

## 0. 结论（先看这个）

| 条目 | 裁决 | 依据 |
|---|---|---|
| **render-thread b** | **第一版收窄设计作废；按需求 b 的全渲染线程继续（§0.1）** | 第一版只搬 `rasterFlush` 的纯 CPU `prep`（0.101% / 0.025% 整轮墙钟）——那不是需求 b 的目标；普通帧的 Present 链是 **16.100 vs 8.181 ms（+19.3 ms/帧）**，才是优化面。窗口 / swapchain 仍留主线程；渲染线程拥有 GPU 设备与命令流 + 跨帧流水线 |
| **window-level dispatch counters** | **已满足（0 行代码）** | `dispatch_window_calls` / `iter` / `lift_dyn` 早于本单落地（`005a02bd` / `232bb4bc`）；一次真 run 6/6 窗口都能读出三样且闭式成立（§3.3） |
| **`sample <pid> 8 1`** | **win32 不可用** | 本机 `Get-Command sample` 不存在（macOS 工具）；有 `wpr` / `logman` / `typeperf` / `tracerpt`。替代与口径见 §4.3 |
| **`836 ms / 10.4% wall` upper bound** | **不是独立读数，不可复现** | 它 = 起点读数里 no-profile 档 `boundary 222.264 + lift 613.684` 的算术和；而那 8 s 窗口的配方未入库（§4.2）。窗口实测 `boundary` 是 50.7–65.2 ms / 窗口（0.7–0.9% wall）、19.9–25.7 ns/iter |
| **`27 → 17–19 ms` 估计** | **尖峰帧上不成立；普通帧才是 Present 的目标** | 4 个尖峰帧的 `Present` 只有 **14.750 / 20.608 / <31.216 / 32.597 ms**（占帧墙钟 1.6–2.6%）；但普通帧的 `Present` 是 **16.100 vs 8.181 ms**（窗口 / headless，2.7 M 帧中位）⇒ 要优化的是后者（§0.1） |

**一句话（2026-12-11 订正后）**：SDL 3.4.18 把 swapchain / `SDL_RenderPresent` / 窗口事件泵钉在**窗口线程**，
但**不需要把窗口搬走**——渲染线程可以只拥有 GPU 设备与命令流；主线程 Present 只做 acquire / blit / submit
（实测 ~0.63 ms/帧），把 flush / 上传 / 录制交给渲染线程、按**跨帧流水线**呈现已完成的上一帧，才是需求 b 的形态。
尖峰帧的 guest 侧开销（§3.1）是另一件事，与本条不冲突。

### 0.1 2026-12-11 订正：第一版设计的判据对象错了（尖峰 ≠ Present 的目标帧）

第一版设计把"可搬部分"缩成 `rasterFlush` 的纯 CPU 预加工（顶点 NDC + staging memcpy），并用**整轮**墙钟判 5%；
这是错的 scope：

- 需求 b 的目标是**其余帧的 Present 链**（"主线程只提交、不等本帧完成"）；尖峰帧的 guest 侧开销是另一件事
  （`GetSurfaceLevel` / GDI 字体 → `REQ-01M9GG8D2881D6VDXWCXJBY077`）。
- 普通帧（2.6–2.95 M insns）实测：窗口臂 **70.088 ms** vs headless **50.816 ms**（+19.3 ms/帧）；
  其中 `Present` shim **16.100 vs 8.181 ms**（中位）⇒ 窗口呈现链 + flush / 上传是普通帧的主要可优化面。
- Phase 0 只量了 `prep`（NDC + memcpy）——那是**上传 / 录制之外**的一小段；`record`（CB acquire / 录 / 提交）
  是 3.32 ms/帧、`tb` 1.12 ms/帧；`swap_wait + present_submit` 只有 ~0.63 ms/帧（Present 的**窗口侧不贵**）。
- 整轮墙钟被 4 个尖峰帧（5.57 s / 26.0 s）稀释 ⇒ "run 级 `prep/wall`" 不能回答"普通帧能省多少"。

⇒ 正确的设计与判据：**渲染线程拥有 GPU 设备与命令流**（窗口 / swapchain / 事件仍在主线程——SDL 的窗口线程约束），
主线程把每帧的 draw / upload / target 命令交给渲染线程后继续跑 guest；Present 只做 acquire / blit / submit，
按跨帧流水线呈现**已完成的上一帧**；测量 / 截图 / dump / freeze / readback / 退出时强制同步。
A/B 判据落在**普通帧与 8 s 窗口**（不是尖峰帧），语义指纹仍须逐位相同（含"呈现延迟"的显式口径）。

## 1. 裁决所依据的 SDL 合同（本机 vcpkg 的 3.4.18 头/源码）

| 调用 | 线程规则 | 依据（原文） |
|---|---|---|
| `SDL_Init(SDL_INIT_VIDEO)` / `SDL_CreateWindow` | video 线程（= `SDL_IsMainThread()`；Apple 更硬） | `SDL_gpu.h` / `SDL_video.h` 的 "main thread" 文档块；SDL 源码 `src/SDL.c` 的 `SDL_VideoThreadID` |
| `SDL_PumpEvents` | 主线程 | `src/events/SDL_events.c` 的 `SDL_assert(SDL_IsMainThread())` |
| `SDL_ClaimWindowForGPUDevice` | **建窗线程** | `SDL_gpu.h` 的 "same thread that created the window" |
| `SDL_AcquireGPUSwapchainTexture` / `SDL_WaitAndAcquireGPUSwapchainTexture` | **建窗线程** | `SDL_gpu.h`："MUST NOT … any thread other than the one that created the window" |
| 一条 `SDL_GPUCommandBuffer` | 获取它的线程 acquire / record / submit / cancel | `SDL_gpu.h` 的 command buffer 文档块 |
| `SDL_RenderPresent` / `SDL_UpdateTexture` / `SDL_RenderReadPixels` | 主线程（renderer 回退路径） | `SDL_render.h` 的对应文档块 |

⇒ **Present-only 拆分（a）不可行**；但需求单的 b（全渲染线程 + 跨帧流水线）**不要求把窗口搬走**：
窗口 / swapchain / 事件泵 / `SDL_RenderPresent` 仍在主线程；渲染线程拥有 **GPU 设备与命令流**（离屏 target 的
录像 / 录制 / 提交与上传），主线程只把每帧命令交出去后继续 guest，Present 只做 acquire / blit / submit
（实测 ~0.63 ms/帧），按跨帧流水线呈现**已完成的上一帧**。第一版设计把 b 误缩成"只搬纯 CPU 预加工"，
已作废（§0.1）。

## 2. 口径（怎么比、比什么）

- 二进制：`amayui-cli.exe`（`sha256 6F2D22E3…C6D1`，冷基线 `00997fff`；Phase 0 版 `6F7B5066…9DF6`）。
  两次都是 RelWithDebInfo / `LIFT_INSTRUMENT=ON` / windows-x64。
- 场景与命令（cwd = `apps/emulator-lift`；完整逐字命令与 `runN.meta` 见本轮 `.tmp` 产物，下面给形状）：

  ```powershell
  # C1：SAVE23 → FIELD 点击（4 插件；窗口臂）
  .\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
    --game-dir ..\..\links\install --appdata <本树 .tmp 的私有副本> `
    --present window --present-hidden --skip-logo --audio off --time-limit 180 --log-level info `
    --plugin-profile --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud `
    --profile --profile-slow-frames 50
  # C2：同 C1，只把 --present window --present-hidden 换成 --present headless（对照臂）
  # C3：FELLOW 6 窗口（窗口计数验证）
  .\amayui-cli.exe ... --present window --present-hidden --skip-logo --audio off --time-limit 180 --log-level info `
    --plugin scenario-fellow-switch --plugin hud --profile
  ```
- 尖峰帧按 **insns 签名**点名（不按行序）：Δinsns ≈ 96.60 / 97.18 / 202.94 / 84.65 M。
- `--profile` 会膨胀读数（本轮没有 no-profile 臂）；不同 run 之间**不**作 5% 判据。
- Phase 0（`LIFT_RENDER_PROF=1`）是 **run 级累加**，不是逐帧：它只回答"可搬的 CPU 段占整轮多少"，
  ⛔ 不用它推单帧结论。

## 3. 读数

### 3.1 尖峰帧：钱不在 `Present`

同一二进制、同一次 run（C1；单位 ms）：

| 签名 | insns | `n` | 帧墙钟 | 其中 `shim` | 其中 `Present` shim | 最大 shim 项（摘） |
|---|---|---:|---:|---:|---:|---|
| A | 96,592,846 | 110 | **949.295** | 787.596 | **14.750** | `GetSurfaceLevel` 205.774/502、`Surface9::Release` 204.650/502、`SelectObject` 104.619/259 |
| B | 97,176,531 | 116 | **1152.779** | 976.446 | **20.608** | `GetSurfaceLevel` 286.960/602、`Release` 279.815/602、`SelectObject` 112.978/259 |
| C | 202,934,623 | 122 | **2208.905** | 1926.756 | 未进 top-8（第 8 行 31.216） | `GetSurfaceLevel` / `Release` 同族（约 410–1014 ms/帧） |
| D | 84,645,007 | 130 | **1262.258** | 1059.039 | **32.597** | `GetSurfaceLevel` 310.288/602、`Release` 307.854/602、`SelectObject` 122.872/259 |

- `Present` 占各自帧墙钟 **1.6–2.6%**；即使把它整段变 0，也到不了 5%。
- 同一签名帧 C1 vs C2（headless）的 wall 差是 `−36.6 / +62.1 / +20.0 / +261.4 ms`（符号不一致）⇒ **单对不可判**。
  唯一干净的是 GPU 提交数：窗口臂稳态 `submits=3 (flush=1 upload=1 present=1)` vs headless `1 (flush=1)`，
  逐帧差恒为 `+1 upload +1 present`。

### 3.2 Phase 0：只覆盖 `prep`（不是 Present 链全貌）

`LIFT_RENDER_PROF=1` 的 run 收口一行（`[gpu-timing]`；单位 us）：

```text
# P1（C1 / SAVE23 窗口主臂；run wall 26,037.4 ms · frames=175 · flushes=1982）
prep=26339 tail_prep=1237 record=581377 tb=195241 swap_wait=50482 present_submit=61087 readback_wait=844 readback_copy=1786 renderer_present=0 flushes=1982 frames=175
# P2（C3 / FELLOW 6 窗口；run wall 92.0 s · frames=199 · flushes=599）
prep=23096 tail_prep=1834 record=378686 tb=177974 swap_wait=55907 present_submit=64662 readback_wait=404 readback_copy=1659 renderer_present=0 flushes=599 frames=199
```

| 比值 | P1（SAVE23） | P2（FELLOW） |
|---|---:|---:|
| `prep / run_wall` | **0.10116%** | **0.02510%** |
| `record / run_wall` | 2.23285% | 0.41158% |
| `(prep+record) / run_wall` | 2.33401% | 0.43668% |
| `tail_prep / prep` | 4.6965% | 7.9408% |

- **这组数的用途**（2026-12-11 订正）：`prep/wall < 5%` 只能否掉"只搬预加工"这个收窄设计；**不能**用来判
  Present 链值不值得做（§0.1）。Present 链的 go/no-go = 普通帧与 8 s 窗口的 A/B（§1.4 的命令、≥3 对、取中位）。
- 上界式：把**全 run 的 `prep`** 全算到**最小的**尖峰帧（940.373 ms）也只有 **2.80%**。
- `record` 的 2.23% / 0.41% **不是纯 CPU 录制**：它含 `SDL_AcquireGPUCommandBuffer` 与
  `SDL_SubmitGPUCommandBuffer` 两处 `GuestToken::YieldGuard` 的让出/取回等待（墙钟口径）。把录制改成
  "按 draw 增量"要改合批/段结构（每条 draw 的顶点要先到 GPU 缓冲），属于设计稿里默认不做的 Phase 1c。
- `tb`（transfer buffer create/map/unmap）在 P1 是 195 ms（0.75%），P2 是 178 ms（0.19%）——同样不是主项。

### 3.3 窗口计数：6/6 可读且自洽

C3 打出 6 个 `=== profile window: … ===`（`s1-to-avaro … s3-to-fia`），每个都有：

- `wall … iter=<N>`（窗口内**精确**迭代数 = trampoline 区间数；`C ≤ iter` 差 3–4）；
- `lift_dyn : <K> 次`（窗口内精确尾调用计数）；
- `--profile` 时紧随 `window-dispatch-top: … / <C> 次派发`（窗口内**精确**派发数，`dispatch_calls` 差分）。

闭式 `wall = lift + boundary + shim + partial + instrument + unaccounted` 6/6 成立（偏差 ≤0.001 ms）；
`boundary` = **50.7–65.2 ms / 窗口（0.7–0.9% wall）**，`19.9–25.7 ns/iter`（本场景窗口 = 2.53–2.55 M iter）。
⇒ 这是替换"200–400 ms 派发/蹦床"那类估计的机械读数（§4.2）。

## 4. 与起点读数的对账 / 不可得项

### 4.1 机器状态（为什么绝对值不可跨日比）

同一 96.6 M 帧：`final` 245.5–260.2 ms、`.tmp/click-spike` 366–432 ms、本轮 **949.295 ms**
（比 click-spike 慢 2.2–2.6×）。同期 `GetSurfaceLevel` ≈ 410 µs/次、`gdi32!SelectObject` ≈ 404 µs/次
（正常量级 ~10 µs），采样时 `LoadPercentage=25`、后台有 Chrome / QQ / Battle.net。⇒ 本文只用
**同一次 run 内的配对**与逐帧签名；跨 run 的 ms 只作方向指示。

### 4.2 `836 ms / 10.4% wall` 与"200–400 ms"

- `836.0 = 222.264 + 613.684`（起点读数里 no-profile 档的 `boundary + lift`），`10.4% ⇒ wall ≈ 8.04 s`。
  它**不是**某条已入库的 run 读数；那条 8 s 窗口的配方未入库，无法逐字复现（不是失配，而是**没有可复现对象**）。
- 同一份起点读数里的 `dispatch/trampoline 200–400 ms`、`helpers 95–120 ms` 也没有推导命令；
  本轮 6 个 FELLOW 窗口的 `boundary` 是 50.7–65.2 ms / 窗口（0.7–0.9%），`boundary/iter` 19.9–25.7 ns ⇒
  这些估计**高估**了派发/蹦床的份额（或与当时的窗口配方不同口径）。
- 结论：**不要**把 836 ms 当"已测 upper bound"引用；要引用就给窗口表里的 `boundary` 与 `boundary/iter`（带日期与场景）。

### 4.3 `sample` 与替代

- `sample <pid> 8 1` 是 macOS 工具；本机（win32）**不存在**。`wpr` / `logman` / `typeperf` / `tracerpt` 在场，
  但 `wpr` 的 CPU 采样 trace 需要管理员权限与符号解析（WPA / `xperf`），未在本轮执行。
- 可用的"开关读数"已经能给出 lift/guest/boundary 的拆分（§3.3）：窗口 profile 的 `lift` / `boundary` /
  `shim` / `iter` 加 `--profile` 的 `boundary/iter`。若要与 `sample` 对账，优先级：
  ① 在 mac 上跑 `sample`（`docs/measurement` 的同一口径）；② 在 win32 用 `wpr -start CPU`（管理员）+ WPA 取栈。
- 若两者矛盾：先查"窗口配方/采样窗口是否同一条"与"`--profile` 是否同开"，再改代码（延续需求单的口径）。

## 5. 保留的读数工具（Phase 0，env 门控）

`LIFT_RENDER_PROF=1` ⇒ run 收口**一行** `[gpu-timing]`（缺省不设 ⇒ 一个字节都不多、一次取时都不做）：

```text
[gpu-timing] prep=…us tail_prep=…us record=…us tb=…us swap_wait=…us present_submit=…us readback_wait=…us readback_copy=…us renderer_present=…us flushes=… frames=…
```

口径见 `apps/emulator-lift/src/host/gpu_raster.h` 的 `GpuRasterTimings` 注释；它是**读数**，
⛔ 不进任何 CTest 的期望值（AGENTS.md §12.6），⛔ 不是行为断言。保留理由：下一次"渲染链哪一段贵"
不必再写一遍插桩；它不改变缺省行为。

## 6. 复现 / 怎么查

```powershell
# 0) 口径与命令模板：本轮读数的逐字命令在 .tmp/aot-efficiency/measure{,-phase0}/README.md
#    （.tmp 是本地工作区、不入库；本文数字都可从这两份 README 的 Select-String 命令逐字查到。）

# 1) Phase 0 读数（窗口臂 / headless 对照）
$env:LIFT_RENDER_PROF='1'
.\out\amayui-cli.exe ... --present window --present-hidden --skip-logo --audio off --log-level info `
  --plugin-profile --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud `
  --profile --profile-slow-frames 50
# 看：[gpu-timing] 一行 + frame-ms 的 4 个签名尖峰

# 2) 窗口计数（6 个窗口）
.\out\amayui-cli.exe ... --present window --present-hidden --skip-logo --audio off --log-level info `
  --plugin scenario-fellow-switch --plugin hud --profile
# 看：=== profile window: … === 的 iter= / lift_dyn : N 次 / window-dispatch-top: … / C 次派发

# 3) 尖峰归属（不靠猜）
#    在 --profile 的 slow-frame / shim 表里看 top-N；尖峰的 Present 只占 1.6–2.6%

# 4) 设计与证据底稿（入库版，不要重做普查）
#    docs/03-emulator/render-thread/README.md
#      ├─ sdl-threading.md      SDL 3.4.18 线程硬约束
#      ├─ render-path.md        渲染入口 / 18 条同步点 / GPU 句柄归属
#      ├─ design-v1.md          v1 命令协议 / 失败收尾 / 实验设计（拓扑已订正）
#      ├─ design-review-v1.md   独立复审（D3D12 提交顺序等）
#      ├─ counters.md           窗口计数审计（第 2 条已满足）
#      ├─ impl-phase0.md        Phase 0 实现（LIFT_RENDER_PROF）
#      ├─ review-phase0.md      变更复审
#      └─ measure-{baseline,phase0}.md  两次真 run 的命令与读数
```

## 7. 边界与未做

- **render-thread b 已于 2026-12-11 尝试并否决**（见 §8）：Present-commit / 槽环 / N−1 / 帧内增量提交都没有
  可重叠窗口；产品代码回退 HEAD、probe/槽环拆除。⛔ 不要再按 §0.1 继续实现。
- ⛔ 没做：`sample` 的 win32 替代 trace（`wpr` 需管理员）；没有用 6 个转场窗口冒充那 8 s 窗口。
- ⛔ 没做：把尖峰主项（`GetSurfaceLevel` / `Surface9::Release` / GDI 字体）当成本单的修法——它们属
  `shim 层 · 图形侧`；且本轮机器状态劣化，先要在干净机器上复核（见需求单的派生事项）。
- 若将来要重开 render-thread：先按本文 §3.2 的同一命令重测 `prep/wall`；`prep` 仍 <5% 就不做，
  `record` 要重开必须同时给出"改合批/段结构后像素不变"的具名用例与 A/B（≥3 对）。

## 8. 2026-12-11 追加：flush 分布测量与最终裁决（不落地）

> 触发：用户质疑"Present 才 commit"的方向；要求先测提交节点到 Present 的分布。平台 **macOS arm64**，
> HEAD `ea0107a2`，RelWithDebInfo，2 次独立 run，**无** `--profile` / `LIFT_RENDER_PROF`。
> 逐帧读数与复现命令：`render-thread/flush-dist.md`（临时 `LIFT_FLUSH_DIST=1` 插桩，测完 `git restore`）。

- field 每帧只有 **1 个非空 `rasterFlush`**，含该帧 **100% draws**；入口 pos 中位 **.73**、自身耗时中位 **11.6 ms**，
  所以提交末尾 pos 中位 **.97**、`≥0.9` 占 **98.9–99.5%**。`rasterPrepare` 99.997% 同 target early-return，
  steady field **0 次**换 target。
- 入口到 Present 的中位窗口 **13.08 ms**，但该 flush 自身 **11.59 ms** ⇒ 真正可重叠的余量中位 **≈1.5 ms**（≈6% 帧；
  快帧更小），且这 11.6 ms 含 acquire/submit/GPU 等待，worker 未必能全接走。
- ⇒ **没有可预见的 ≥5% 稳定重叠窗口**：不是"Present 才 commit"的实现问题，而是 draws 本来就集中在 Present 前的
  那一次 flush 里；换 commit 位置（每个组边界 / 每批）也改变不了这个余量。
- 旧方向 A/B（3 对，普通帧中位）：off 25.060 ms；thread（`LIFT_RENDER_THREAD=1`）26.450 ms（**+5.55%**，3/3 同向）；
  pipeline 24.761 ms（**−1.19%**，2/3）。⇒ 按需求单 <5% 回滚。
- 处置：产品代码回退 HEAD；`render_thread_present_lag` / probe / 槽环 / `LIFT_RENDER_PIPELINE` 全部拆除；
  需求单 `REQ-01M9G4P5HTZKBNAWW5BD21F9HC` = **dropped**（理由：无重叠窗口 + A/B <5%）。
- 重开条件：出现"draws 不再集中在 Present 前"的帧形状；否则不要重做。
