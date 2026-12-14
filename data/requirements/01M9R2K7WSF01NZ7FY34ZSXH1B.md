# AOT v13 S4 · 同步回调（stdcall + 桩页哨兵 + GuestCallStack 登记）+ 退役 resume 调度

- id: REQ-01M9R2K7WSF01NZ7FY34ZSXH1B
- type: req
- status: done
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- verify: apps/emulator-lift/tests/sync_call.cpp#sync-call/seh-escape-keeps-boundary

## 做什么

1. 新增 `@lift_call_guest_sync(host, mem, callee, ret_sentinel, argc, args)`：在**当前 guest 栈**上按 §3.4
   压参数 + **桩页发号**的哨兵返回地址，真调用 `@g_<EA>` thunk（`%ret_ea = 哨兵`）；
2. 回调登记进 `GuestCallStack` 的**帧表 + 栈上边界槽**（`pumpSeh` 靠它证明展开不跨宿主帧）；
3. 退役 resume 调度那半边：`kContinuationEa` 的"下一个该跑谁"语义 / `@lift_proto_callback_pump` /
   `lift_proto_callback_{is_cont,cont_ok,cont_fallback}` / ④"回调活动 ⇒ 整帧交回宿主"。

## 判据

- Win32 回调是 **stdcall**（`ret n` 由 guest 弹参）；壳⛔ 不清栈（否则双清）；
- 回调里再进 shim 可重入；shim 体的单字段状态（`shim.last_error` / `shim.callback`）要有重入夹具；
- 退出路径（`WM_CLOSE` 不返回）走"异常族上行"：`1`（STOP）/ `3`（SEH），⛔ 不当正常返回；
- Quit / SAVE10 **指纹**（⛔ SAVE10 不作 A/B）+ boot-240 指纹。

## 前置（已消解）

`take_control && eip == ret_ea ⇒ Normal` 不弹参 ⇒ `%ShimOut.esp` 不满足 `sp+4+stdcall_bytes`。
**S2 已从构造上消掉**：`cleanup` 唯一计算点 = `prepareLocked`，`take_control` 那一支 `cleanup = 0`。

## 交付（三条提交 + S4a；均经**非实现者**复审 accept-with-notes）

| 批 | 提交 | 内容 | 守卫 |
|---|---|---|---|
| S4a | `2287fe57` | `@lift_call_guest_sync` + `pushSyncFrame` + `pumpSeh` 的"最内层登记边界槽"判据 + 生产者 `DispatchMessageA → WndProc`；接缝 = 链接期符号（缺 ⇒ ON 启动 `exit 2` 点名） | — |
| S4b ①② | `798449bd` | `sehBoundaryOf` 纯函数 | CTest `seh-boundary` |
| 1 | `a45d0d05` | ③ `popSyncFrame` → `bool+err` + 调用方响亮停（`assert` 在 `-DNDEBUG` 是死码）；⑦ 尾 LF | `seh-boundary/pop-non-sync-is-loud`（变异：静默版 ⇒ 4 处红） |
| 2 | `60a47452` | ⑥a 删死回调泵 + 12 runtime + 读数三列（**原子**；`nm` 证明 -O2 无 DCE ⇒ 分两次必链接红） | `aot-arm-shape.test.mjs` 禁词（变异：加回 declare ⇒ 红） |
| 3 | `d223d8a8` | ⑤-1 status 3 延后 pop（`retainSyncFrameForSeh` + `pumpSyntheticEas` 收口后 pop）+ 发射器 `cs_seh_cur`；④ `lift_proto_sync_lost` 三条成因文案 | 新 CTest `sync-call`（89 checks；变异：无条件 pop ⇒ 9 处红） |

## ON 档读数（2026-12-14 · macOS arm64 · HEAD `d223d8a8`；权威日志 `.tmp/v13-on/report.md`）

- boot-240 **26 / 50 / 105 根全绿**：`specialized` = **24/2 · 45/5 · 79/26**，停点 `00498AE4`、`frames=240`、
  arena `108595152/108595152/21`、`misses=0` —— **与 OFF-240 基线逐项相同**，且 `specialized` 与 win32 历史逐档相同。
- SAVE10（105 根 **+ 并集 `0x004B92F0`**，见 `REQ-01M9R2KAWEN3VTFCGQVV3RPWQZ`）：**`sync-call=42 ok=42 stop=0`**、
  续延 **69**（对齐 S4a 的 `111→69`），停点 `00498AE4` 正常。⚠ 前提：appdata 里要有 `SAVE/SAVE10.DAT`
  （裸 `mktemp -d` 会让 route 不生效、退化成标题空转的 11 次 WM_TIMER 派发）。
- 裸 105 根（**不带并集**）跑 SAVE10 ⇒ 第一次 `DispatchMessageA` **响亮停并点名 `0x004B92F0`** —— 设计如此。
- OFF 还原：`out/aot/*` **27/27 逐字节相同**，cache 两个 DABI 键为空。

## 父级裁决

**⑤-1（延后 pop）**，依据设计 §13.3.4 的 P0-4（保留帧登记 + 边界槽）；**⑧ = 保持"启动响亮停"**
（它是响亮的，不满足 §10 三问的"静默"项；139 个测试 target 无共同 helper ⇒ 不做真链接红）；**⑨ 不配守卫**。
**⑥b 已移出本单** → `REQ-01M9SD822EK0PFE2X08YWET57S`（旧路生产者 12 处未迁移）。

## 未做（诚实边界）

- **无守卫的判据**（复审实测变异仍绿）：`AotHost::pumpSyntheticEas` 的延后 pop 接线、IR 边 `cs_seh_cur`（status 3→0）、
  lost 的 cause↔文案映射、retain 失败分支、caller 响亮停（`guestSyncAvailable()` 让夹具到不了）。
- **嵌套 retain**（WndProc 里再 `DispatchMessageA`）：静态 BFS 未命中，记录为风险；`hasRetainedSehFrame` 不校验
  "是不是本次帧" ⇒ 真嵌套时外层可能标错帧。重开条件 = ON 真跑出现模态 `DispatchMessageA`。
- 两处读数口径未跟上（`run_app.cpp` / `guest_state.h` 仍写"非 0 上行"，未含 retain/pop 失败）。
