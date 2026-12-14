# AOT v13 S5 · 删对照物（五分类 / ⑤ / 64 / pd_cont_*）并重测 50/64/105 根

- id: REQ-01M9R2K8N6WDR7M2577GY3MGVA
- type: req
- status: done
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- done_reason: S5 达成：① S5a（e760fd96）删掉 @lift_shim_post 五分类整套（adapter 两个 define + ⑤ 迭代 + 64 上界 + 独占 runtime 面/计数/汇总列；rg 94→11 行，11 行逐条可解释：5 行死泵的 _stop 引用 + 6 行 Win32 同名导入）；② S5b（b13cc0a1）删掉 pd_cont_* 真续接整族（in_frame 判据 / 9 个块 / 64 上界 / pd_cont_ok 铸 status 0），两个 HANDOFF 入口合成同一实现 ⇒ status 0 只剩 dabiCommitAndReturn 的真 ret 站点；零引用的 cont_ok/cont_fallback 计数一起删，有活引用的保留并点名。读数：26/28/50/64/105 五档指纹逐位不变（exit 0 / stopped @ 00498AE4 / frames 240 / arena 108595152/108595152/21 / misses 0）；shim-shell 564/3627/573、esp-bad=0、shim-bytes=80×shell；ON 五次构建全绿、OFF 12/12、5/5；rg pd_cont_ → 0。★ 纠正：105 根在 S5b 之前就已绿（重建 HEAD 基线 specialized=79/105、exit 0、cont-ok=54）——不是本批功劳，之前的 host WRITE fault 0x08800000 在 S0–S5a 之间消失。回调那套退役（泵 / _is_cont / _cont_resume / _shim_post_stop / callback_match / kContinuationEa 语义）不在本单，属 S4b ⑥。

## 做什么

删对照物：`@lift_shim_post` / `_slow` 五分类、⑤ 迭代与 64 上界、调用点的 `mode 0`、`pd_cont_*`、
`sp_resume`/`pd_cont_ok` 铸造 status 0。

## 判据

- `rg` 零命中 + 生成物里 `%st` 不在调用点出现；
- 50 / 64 / **105** 根如实重测（105 现在红：host WRITE fault `0x08800000`；重测后若仍红，另开缺陷单）；
- 20 根 ON/OFF 的墙钟 A/B（≥3 对、中位数、只用量有界的 run）——**只作归因**，⛔ 不当收口判据。

## 已知前置（扩壳前必须处理）

- `take_control && eip == ret_ea ⇒ Normal` 的 esp 口径（见 S4 的"前置"）；
- `status 3` 现在仍翻成 `HANDOFF`（临时沿用旧 `pd_sp_esc_`，是 S1 的显式偏离）⇒ 改成"立即 `@seh_pump`"是 S5 的动作；
- 为 `shim-shell` 造一条**常驻**守卫（会红）是可选项：ON 构建的 26 根不在默认门禁里，今天用 S1 节点的
  `done_reason`（含对抗实验读数）当凭据。

## 迁移清单的全局性（S5 必须显式决定）

迁移清单是**全局**的（`gen/lift_iat.h` 的构建期常量）。S5 清空清单改"全量槽"时，必须**逐槽显式决定**，
⛔ 不许把"清单空了"当成"全迁完了"——那会让未迁移的槽静默退回旧路径而没人知道。

## 迁移穷尽后的状态（2026-12-14）

- 26/28/50 三档里"有 `call [IAT 槽]` 站点"的 **6 个槽全部已迁**（`CreateFileA` / `wsprintfA` /
  `SetFilePointer` / `ReadFile` / `GetFileAttributesA` / `GetClientRect`）。
  读数：`shim-post` 229→75（26 根）、3292→3138（28）、266→106（50）；指纹不变；`esp-bad=0`。
- ⛔ **S5 不能靠"清空/扩大迁移清单"把 `shim-post` 归零**。剩下的 `shim-post` 只有两类，都不在清单面上：
  - **前置 A**（已开单）：经**导入 thunk**（poly 段 `jmp [IAT 槽]`）的 shim 调用，26/28 = 56、50 = 59；
  - **前置 B**（本单第 1 条裁决）：**未特化 guest 函数的调用** 26/28 = 19、50 = 47（28 另含 `sub_434D00` 3063，
    属 ⑤ 内联迭代）⇒ 按 §13.9 的裁决 (c)：**非 D-ABI callee ⇒ 直接 `HANDOFF`**，不再经五分类。
- 删五分类的判据加一条：**上两类归零之后**才允许删；否则那 75/3138/106 次会静默退回旧路径。
- ⚠ 方法纠正两条（写死）：① `LIFT_AOT_SHIM_TRACE` 对 **D 体站点是盲的**，站点面必须用
  `LIFT_PROTO_DABI_TRACE=1` 的 `[step] mode=0` 直方图（Σ mode0 与 `shim-post` 逐位对账）；
  ② `clock_fast` / `peek_fast` 是**跑次抖动**计数（同二进制 3 趟 131682–132091 / 43894–44031）
  ⇒ ⛔ 不能拿"两次 run 相等"当判据；"快速路径未动"是**结构性**事实。
