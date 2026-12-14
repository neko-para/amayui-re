# AOT v13 S5 前置 A · 导入 thunk 形状（poly 段 jmp [IAT 槽]）的 shim 站点也要能走薄壳

- id: REQ-01M9RS451CP1XY2CZJ4BFABZE4
- type: req
- status: done
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- done_reason: S5 前置 A 达成（提交 42331739）：静态目标 ∈ import_thunk_eas 且其唯一 jmp [纯绝对 IAT 槽] 解析出的槽 ∈ shim_shell_slots ⇒ 走 emitProtoCallShell；清单逐槽 +5（GetFileSize / GetDriveTypeA / GetLogicalDrives / GetVolumeInformationA / MessageBoxA）；槽不在清单仍走旧路（不是 fail，否则别的根集会卡死生成）。读数：shim-post 56→0（26/28）、60→1（50）；[step] mode=0 直方图 Σ=0/0/1 == shim-post；静态 thunk 站点 1/1/5→0/0/0；三档指纹不变、shim-shell +56/+56/+59 逐位对账、esp-bad=0、shim-bytes 自洽；OFF 12/12；5/5。

## 背景（2026-12-14，迁移穷尽后的实测）

26/28/50 三档根集里**一共只有 6 个槽**有 D 体 `call [IAT 槽]` 站点（判据 = `absoluteSlotEa` 形状），
已全部迁到 `%ShimOut` 薄壳（`CreateFileA` / `wsprintfA` / `SetFilePointer` / `ReadFile` /
`GetFileAttributesA` / `GetClientRect`，提交见 `feat(lift): migrate the remaining four IAT-slot shim sites`）。
读数：`shim-post` 229→75（26 根）、3292→3138（28）、266→106（50）；`shim-shell` 对应上升；指纹不变。

**剩下的 `shim-post` 不含任何 IAT 槽站点**，只有两类，且都不是本清单能解决的：
① **经导入 thunk 的 shim 调用**（`j_GetFileSize_0` 之类：站点操作数是 poly 段 `jmp [IAT 槽]` thunk 的 EA，
   `absoluteSlotEa` 命不中）26/28 = 56、50 = 59；
② **未特化 guest 函数的调用** 26/28 = 19、50 = 47（28 另含 `sub_434D00` 3063，属 ⑤ 内联迭代）。

## 做什么

让 ① 也能走薄壳：给发射器一个"thunk 形状调用站点"的判据（`mov reg,[槽]` / `jmp [槽]` 的间接调用，
目标可由 poly 段 thunk 解析回 IAT 槽），命中后走与 `call [IAT 槽]` 相同的 `emitProtoCallShell` 形状。
⛔ 不放宽判据到"任何间接调用"；解析不出来**仍 `fail()`/HANDOFF**。

## 判据

- ①② 之外不再有 `shim-post`（26/28/50 三档的 `shim-post` 只剩 ②，即"未特化 guest 调用"）；
- 26/28/50 指纹不变；`shim-shell` 增量与站点次数逐位对账；`esp-bad=0`；
- OFF 12/12；`clock_fast` / `peek_fast` **结构性未动**（清单不含快速路径、两个 fast 叶子一行未改）。
