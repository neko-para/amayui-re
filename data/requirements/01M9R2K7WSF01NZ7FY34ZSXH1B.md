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

## 进度（2026-12-14）

- **S4a 已交付**（提交 `2287fe57`）：`@lift_call_guest_sync`（运行期 `@lookup_entry` kind 判据 + 桩页发号哨兵 +
  真调 `@g_<callee>`）+ `GuestCallStack::pushSyncFrame` + `pumpSeh` 的"最内层登记边界槽"判据 +
  唯一生产者 `DispatchMessageA → WndProc`；续接 `cs_cont_*` 加 64 步上界。
  **接缝 = 链接期符号**（⛔ ctor/函数指针/全局 hook 全删）：缺接缝 ⇒ ON 构建启动 `exit 2` 并打名，
  ⛔ 不再"跑绿 + `sync-call=0`"（复审实验 C 复现）。
  读数：SAVE10 `sync-call=42 ok=42 stop=0`、续延 **111→69**（差额 42）；26/28 根指纹不变；OFF 12/12；4/4。
- **S4b 待做**（复审 S4a 给的 9 条，⛔ 不许在 S4a 里顺手做）：
  ① 新原语在 CTest 面 **0 覆盖**（含"回调里再进 shim"与 `shim.last_error`/`shim.callback` 重入夹具）；
  ② dynamic SEH 两条 run 计数都是 0（`pumpSeh` 新分支**没被执行过**）⇒ 需要一条真 raise 的路由；
  ③ `popSyncFrame` 的静默 no-op 改断言；④ `cs_lost` 文案把"入口不可派发"与"回调体内旧路生产者 / HANDOFF miss"分档；
  ⑤ status 3 逃出同步调用时的哨兵 / ESP / 边界协议；⑥ 旧路径退役（`kContinuationEa` 的"下一个该跑谁"语义 /
  `@lift_proto_callback_pump` / `@lift_proto_callback_*` / ④ 分支）；
  ⑦ `guest_call.cpp` 末尾缺换行；⑧ 接缝"链接红"这一档的取舍（157 个测试 target 没有共同 helper ⇒ 今天落在
  "启动响亮停"；若要坚持链接红需另立单）；⑨ 变异实验的 mtime 坑（`Copy-Item` 保留旧 mtime ⇒ Ninja 不重编 ⇒ 假读数）。
- ⚠ 另 6 个生产者仍未迁移（字体 / DDraw / dshow / mesh / winmm / EnumSystemLocalesA）；字体回调 `0x0045EAC0`
  被 D-ABI 拒（`fs:` @0x45EACA），其余在 boot-240 / SAVE10 里没触发。
