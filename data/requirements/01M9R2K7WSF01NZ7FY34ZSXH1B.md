# AOT v13 S4 · 同步回调（stdcall + 桩页哨兵 + GuestCallStack 登记）+ 退役 resume 调度

- id: REQ-01M9R2K7WSF01NZ7FY34ZSXH1B
- type: req
- status: doing
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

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
- Quit / SAVE10 **指纹**（⛔ SAVE10 不作 A/B，它结尾有 8 s `t.delay`）+ boot-240 指纹。

## 前置（S1 复审的待核：扩壳到 take_control 站点前必须裁决）

`take_control && eip == ret_ea ⇒ Normal` 这一支**不弹参** ⇒ 它的 `%ShimOut.esp` **不满足**
`sp + 4 + stdcall_bytes`。S1 的壳只挂非 take_control 的槽（`CreateFileA`）所以今天不触发；
S4 的回调本身就是 take_control 生产者 ⇒ 必须先把这条裁决掉：给 `ShimOutcome` 加"esp 是否已调整"的位，
或把断言拆两档（⛔ 不许留着一个会对合法路径误报的断言）。
（S2 已从构造上消掉：`cleanup` 唯一计算点 = `prepareLocked`，`take_control` 那一支 `cleanup = 0`。）

## 进度（2026-12-14）

- **S4a 已交付**（提交 `2287fe57`）：`@lift_call_guest_sync`（运行期 `@lookup_entry` kind 判据 + 桩页发号哨兵 +
  真调 `@g_<callee>`）+ `GuestCallStack::pushSyncFrame` + `pumpSeh` 的"最内层登记边界槽"判据 +
  唯一生产者 `DispatchMessageA → WndProc`；续接 `cs_cont_*` 加 64 步上界。
  **接缝 = 链接期符号**（⛔ ctor/函数指针/全局 hook 全删）：缺接缝 ⇒ ON 构建启动 `exit 2` 并打名，
  ⛔ 不再"跑绿 + `sync-call=0`"。
  读数：SAVE10 `sync-call=42 ok=42 stop=0`、续延 **111→69**（差额 42）；26/28 根指纹不变；OFF 12/12；4/4。
- **S4b ①② 已交付**（`798449bd`）：`pumpSeh` 边界判据提成 `sehBoundaryOf` + `CTest seh-boundary`（79 checks）。

## S4b 拆分与父级裁决（2026-12-14 · 只读审计 `.tmp/v13-s4b/plan.md`）

- **批1 ③+⑦**（`popSyncFrame` 改 `bool + err` + 调用方响亮停；`guest_call.cpp` 补尾 LF）——
  不需要裁决（`assert` 在 `RelWithDebInfo` = `-DNDEBUG` 是死码）。守卫 = `seh-boundary/pop-non-sync-is-loud`。
- **批2 ⑥a**（删死回调泵 + 只被它引用的 12 个 runtime + 读数三列，**必须一次原子提交**）——
  审计读数：源 = 1 `define` / 0 `call`；生成物 = `call` 0 / `define` 1；`nm` = `T` + 10 `U`（-O2 无 DCE）
  ⇒ 分两次提交必链接红。守卫 = `tools/test/aot-arm-shape.test.mjs` 的禁用词表。
- **批3 ⑤+④**（status 3 协议 + `cs_lost` 文案分档）—— **父级裁决 ⑤-1（延后 pop）**：依据 = 设计 §13.3.4
  的 P0-4（保留 `GuestCallStack` 帧登记 + 栈上边界槽；`pumpSeh` 找最内层登记边界槽），**不是新裁决**；
  逃出后回调再 `ret` 到哨兵 ⇒ 按异常族响亮停（⛔ 不重建帧）。④ 并入同一张 `sync-call` 夹具，不单独立守卫（诊断）。
- **⑥b 已移出本单**：退役前提（"全部回调走同步调用"）**不满足** —— 旧路生产者 **12 处**未迁移
  （WndProc 的 5 个旧路入口 + 字体 `0x45EAC0` 被 `fs:` 拒 + DDraw / dshow / mesh / winmm 自有帧 /
  `EnumSystemLocalesA`）⇒ 新单 `REQ-01M9SD822EK0PFE2X08YWET57S`（父 = v13 父单）；本单只收 ⑥a。
- **⑧ 父级裁决 = 保持"启动响亮停"**：它是**响亮**的（`exit 2` + 点名），不满足 §10 三问的"静默"项；
  不加构建期 gate、不做"真链接红"（139 个测试 target 无共同 helper）。折算成设计 §13.3.4 的一句取舍。
- **⑨ 不配守卫**：工具侧 `writeFileSync` 必刷 mtime（`mutate-check.mjs`），只剩手工 A/B 的书面纪律。

## 审计订正（⛔ 不要照抄旧数）

- 链 `amayui-runtime` 的测试 target 是 **139**（不是 157）。
- **64 步上界只删了 ⑤ 的**：同步调用自己的 `cs_cont_hdr` 仍有 `icmp uge i32 …, 64`（`emitProtoCallGuestSync`）。
- "唯一生产者 DispatchMessageA"是 **shim 入口级**：同一个 WndProc 还有 5 个旧路入口（见 ⑥b 新单）。

## 未做

- ⑥b（见上，已另立单）。
- ⑧ 的取舍只落文档，没有可红的用例。
