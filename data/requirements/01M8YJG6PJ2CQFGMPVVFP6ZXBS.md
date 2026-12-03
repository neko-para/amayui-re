# 🐞S2 AOT 派发表缺 3 个 bb_exit 目标（00479050/0048004C/00485447）⇒ 存档 018 → SC2060 点击后 decode-error

- id: REQ-01M8YJG6PJ2CQFGMPVVFP6ZXBS
- type: bug
- status: done
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- repro: apps/emulator-lift/scripts/plugins/routes/scenario-save18-sc2060.ts#SAVE18
- severity: S2
- tags: [emulator-lift, aot, closure]

## 一句话

存档 018（雪景档）→ SC2060 → 点击推进时，AOT 臂在 `EA 00479050` 响亮停：

```
⛔ 停在一个派发表里没有的 EA：EA 00479050 既不在派发表里（closure 缺这一行？）也不是 shim 桩 EA ⇒ 响亮停
```

（当时表 35,222 项，exit 2。）它与 `REQ-01M7HR6N2D971KV88J1JR6TPG7`（00513B90）同属"派发表缺目标"这一类，
但根因**不在 closure 根清单**，而在"块边界 leader 被丢"。

## 根因（2026-12-04 取证）

- `0x479050` 是 `sub_479010` 的**循环头**：指令边界（`0x47904D` `8D 49 00` 之后），唯一入边是 `0x47908D` 的
  `jl short 0x479050`（条件跳转回边）；PE 全文件 dword 引用 **0 命中** ⇒ 不是 vtable / 跳表 / 数据，guest 跑的是合法代码。
- `lift_gen` 的 `dropLeadersInsideBlocks` 把"落在已发射块字节区间内"的派生 leader **一律丢弃**；旧 `bb_47904D` 覆盖到
  `0x479060` ⇒ 派发块里没有 `0x479050`，emitter 发成 `bb_exit_479050: ret i32 4690000`，运行期 lookup miss。
- **不是单点**：IR 里 199 个 `bb_exit_<EA>` 中 3 个不在派发表：`0x00479050` / `0x0048004C` / `0x00485447`（都不是数据引用）。

## 修法

- `isDefiniteCfgBoundary()`：`CallRet` / `Call` / `Jcc` / `Jmp` = **确定 CFG 边** ⇒ `dropLeadersInsideBlocks` 不再丢它们，
  让 `buildBlocks` 在 `next == ea` 处断块；`DataPtr` / `StoreImm` / `JumpTabItem` 的"重叠即丢"一字未改。
  ⇒ 3 个 EA 变成**同分量块**（**0 新派发表项**），不是往 `aot/closure.txt` 补根。
- `--verify-split` 新增判据 5：每个 `bb_exit_<EA>` 的 EA 必须 ∈ 派发表 ∪ shim 桩页 ∪ 宿主钩子 EA，否则 exit 1 点名；
  `split=1` 与 `split>1` 两条路径都判。

## 判据 / 读数（2026-12-04 · win32 · `LIFT_AOT_CORE_DLL=ON`）

- 修复前：无头 route `scenario-save18-sc2060` ⇒ `stop : decode-error @ eip=00479050`，exit 2；
  `--until 0x00479050` ⇒ `stop : until-ea`，exit 0（到达证明）。
- 修复后：同一 route（8 拍点击，前 7 拍被"跳过文字"吞掉）⇒ `stop : plugin-exit @ eip=00498B60`，exit 0，
  frames=119，表 35,224，`table misses=0`，无"停在一个派发表里没有的 EA"。
- `bb_exit` 196 个与派发表**差集为空**；旧产物上 `--verify-split` 点名 3 个 EA 并 exit 1。
- 表 +2（`0x00440018` / `0x0044001C`）来自同一判据保住的旧 inside-block 洞；`.ll` +0.049%。
- 反证：还原 drop 判据 ⇒ `--verify-split` 红 + route 复现崩点；还原后源文件 sha256 逐字节相同。

## 未做

- `0x00440018` / `0x0044001C` 是同一判据的副作用，未逐条取证它们是否会被执行。
- 常量 `ret i32 <EA>`（非 `bb_exit_`）里另有 6 个表外目标，逐条查 `.lst` 全是 `call __CxxThrowException` 的返回 EA
  （noreturn 死路径）⇒ 不算漏；"覆盖整类"的措辞只对 `bb_exit_` 这一类成立。
- 没有重跑 census（解释器已退役，仓库无 census 记录文件）。
