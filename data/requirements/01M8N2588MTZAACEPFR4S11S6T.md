# 🐞 guest memory fault @ 0x41C062（local-ptr 槽被解引用为 0xAAB9437C）

- id: REQ-01M8N2588MTZAACEPFR4S11S6T
- type: bug
- status: doing
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- repro: docs/03-emulator/guest-fault-report.md#4
- tags: [bug, guest-fault, script-vm]

## 现象（2026-11-30 + 2026-12-02 三次）

- 11-30：`fault ea 0xAAB9437C`，`eip=0x422D0C`（block `lift_cc_00422D0C`）。
- 12-02 ALLMAP：`script=ALLMAP.BIN` `pos=0x48A4` / opcode `0x1F9`，`fault ea 0x390F54DC`，`eip=0x422CDC`。
- 12-02 FELLOW：`script=FELLOW.BIN` `pos=0xAC50` / opcode `0x5A`，`fault ea 0x6CFD11D8`，`eip=0x42C895`。
- 三次同一读值指令：`sub_41BF50` case 12 `0x41C062 mov eax,[edx]`；`edx` = `pool[slot]`（local-ptr 池）。

## 已核（2026-12-02 复核）

- 池格由 `0x61 lookup-array`（`sub_42CB00` → `sub_418CC0` case 12）刚写入：
  `pool[op1] = 取址(op2) + 4×读整(op3)`；紧接着解引用。⇒ 不是颜色，不是操作数类型判错；是**下标野值**。
- 全局 int 池基址由 `sub_414AC0` 用 `_rand()%30` 选 `(0x30+rand%30)<<24` + `VirtualAlloc(MEM_RESERVE|MEM_COMMIT)`
  （`_srand(timeGetTime()/100)`）⇒ **基址每次运行可变**；`fault ea` 不能当"同一 bug"的身份。
- **模型缺陷（已修，`483d418`）**：`shimVirtualAlloc` 的显式 `MEM_RESERVE` 只查 guest 的 `vaRanges`，
  `commitZeroedUncommitted` 对已提交页直接成功 ⇒ 随机槽 `0x30..0x37`（8/30）落在 arena
  `0x28000000..0x38000000` 时会**别名** arena，表值可被写坏。现在显式 RESERVE 碰到已提交页 ⇒
  `ERROR_INVALID_ADDRESS(487)`；引擎的 `_rand` 重试循环（`.lst loc_4151D2`）负责换槽。
  回归：`apps/emulator-lift/tests/shims_core.cpp#virtual-commit-hint-needs-reserve`。
- 越界本身：`0x61` 不检查越界；spec 的 `RES-ARRAY-LOOKUP-OOB` 已把后果**明确舍弃**（依赖宿主布局）。
  未提交页 fault 是诊断护栏；⛔ 不给 `0x41C062` 加"读不到就跳过"的兜底。
- 地址值不是可观察语义（Win32 只承诺有效 / 对齐 / 已提交；`address-space.md` §4.1）。
- 不是 M1/M2′/M4 的回归（该链零 shim、`eip` 不在桩页）。

## 待补

- 用修后的 `out-user` / 复制的 appdata 复现：若仍触发，保留 `[engine+0x5D800]`、`取址(op2)`、`读整(op3)`
  三个现场值，判下标来源（guest 数据 / 更早分叉）。
- 若不再触发，说明 alias 是根因；收口本单，把"`0x61` 越界 UB"留作 spec 已舍弃项。
- `c3` 引用池 raw 地址跨运行可移植性未收口（`RES-ARRAY-ADDR-LAYOUT`），另案，不混进本单。

## 已补诊断（`7898d1f`）

fault 报告追加：host 异常上下文（VEH `ContextRecord`）、脚本 name/id/slot/pos、local-ptr 池
（`value == fault ea` 标 `<- fault`）。零稳态成本、fault 路径零分配、读前 `committed()`。
CTest `fault-diag`（56 checks）。读法见 `docs/03-emulator/guest-fault-report.md`。
