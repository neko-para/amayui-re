# age-engine body codegen — S2c-FS 变更复审

日期：2026-12-21（Asia/Shanghai）· 复审：review-s2c-fs（独立，非实现者）
对象：`apps/age-engine/src/codegen/emit/{lower.cpp,render.cpp}`、`tests/body_emit_guard.cpp`、`.tmp/age-codegen/generated/` 21 件
**结论：放行，0 阻断**；必修清单为空；仅有非阻断的报告/守卫建议。

## 问题（按严重度）

| 严重度 | 文件:行 | 问题 | 判据/证据 | 建议 |
|---|---|---|---|---|
| 低（报告口径） | `.tmp/age-codegen/s2c-fs-report.md:73` | “语料中 739 条 FS 访问”把 **manual spot 数**写成语料 FS 指令总数 | `.lst` 实有 `large fs:0` **2,293** 条（706 read + 1,587 write）；产物只有 739 个 helper 调用（735 `fs_write32` + 4 `fs_read32`）；其余未成为 spot（既有结构 prologue/epilogue 跳过或整函数不发射） | 改成“739 个 `segment_override` spot / 739 次 FS helper 调用” |
| 低（守卫） | `tests/body_emit_guard.cpp:2484,2491-2511` | §23.4 可读作 FS/GS 都要覆盖“偏移/基址/索引、RMW”；现 `base+index*scale+disp` 与 RMW 只测 FS，GS 只测读/写宽度与 LEA | 逐读 `guard_s2c_fs_helpers`：宽度循环覆盖 fs/gs；base+index 与 RMW 只有 FS；GS 段选择已被宽度用例锁定 | 补 GS RMW / base+index 用例（共享路径，非阻断） |
| 低（守卫） | `tests/body_emit_guard.cpp:2553-2558` | 段寄存器 mov 只测寄存器目的（`mov r16, seg`）；语料残留 12 条是**内存目的** `mov [mem16], seg` | `manual.tsv:46417-46422`（6×`mov(m_abs16,seg)`，EA 0x4F0F7D…0x4F0FA0）、`:46499-46504`（6×`mov(m_ebp16,seg)`，EA 0x4F14AA…0x4F14CD）；objdump 为 `66 8C 15 …` / `66 8C 95 …` | 补 memory-dest 段寄存器 mov 用例，锁定 12 条残量（非阻断） |
| 提示（范围解释） | `src/codegen/emit/lower.cpp:1956-1958,2366-2368` | 非 FS/GS 段前缀的 `lea` 仍 `SegmentOverride` manual；x86 语义上 LEA 忽略**所有**段前缀，§23“lea 的段前缀按 x86 语义忽略段”未限定 FS/GS | 语料 0 条显式非默认段前缀 LEA（387 条 `ds:` 是默认段；`cs/es/ss/fs/gs:` LEA 0 条） | 若合同本意是全部段前缀，下一轮放宽 `is_lea` 门；本轮按 FS/GS 范围不阻断 |

## 实测变异（改源 → 重建 guard → 运行 → 从 `mutation-backup-s2c-fs/` 还原 → 校验哈希）

| 变异 | 改动点 | 结果 | 读数 |
|---|---|---|---|
| 实现者 1：FS 读宽度固定 32 | `lower.cpp:3176` | exit 1 | 4 failed（fs/gs read8、read16） |
| 实现者 2：RMW 只读不写 | `lower.cpp:3257-3258` | exit 1 | 8 failed（fs/gs write8/16/32、rmw add、rmw add flags） |
| 实现者 3：LEA 误加 `fs_read32` | `lower.cpp:4957` | exit 1 | 4 failed（fs/gs lea offset、no helper） |
| **新** 4：GS 误用 FS helper | `lower.cpp:344` | exit 1 | 6 failed（gs read/write 8/16/32 全部） |
| **新** 5：段写回丢失高 16 位 | `lower.cpp:3258` | exit 1 | 4 failed（fs/gs write32、rmw add、rmw add flags） |
| **新** 6：地址 index 漏乘 scale | `lower.cpp:3080` | exit 1 | 3 failed（fs base+index*scale+disp 等） |

还原后 `lower.cpp=b4bb9f7d…`、`render.cpp=c45ea217…`、`body_emit_guard.cpp=c7e180e3…` 与 S2c 报告一致；
重建后 `ctest -R '^age-engine-body-emit$'` **1/1 Passed**。实现者 3 个变异均逐条复现，失败条数一致。

## 必查项读数（均独立复跑/复核）

- **基线**：用 `mutation-backup-s2b-x87-fix2/{lower,render}.cpp` 临时重建 gen 到 `.tmp/age-codegen/review-before`（已删）：
  `segment_override` **739 行 / 608 函数（735 `mov(m_fs32,r32)` + 4 `mov(r32,m_fs32)`）**、
  spots 56,971、rows 57,306、status 1251/3964/335、lowered **230,299**、decoded 343,303 —— 与报告完全一致。
- **产物**：`segment_override` **0**；残留 segment 类 **12** 行（6 `mov(m_abs16,seg)` + 6 `mov(m_ebp16,seg)`，form_unsupported/register class）；
  spots **56,232**、rows **56,567**、status **1252/3963/335**、lowered **231,038**、decoded 343,303。
  helper：735 `fs_write32` + 4 `fs_read32`，偏移全 `0x00000000u`；608 函数、14 个 part 文件；GS 调用 0。
- **21 件哈希**与报告逐条一致；重生成到 `.verify` 与 `generated/` **21/21 逐字节相同**（stdout 同），`.verify` 已删。
- **语法**：16 个 part 逐个 `c++ -std=c++20 -fsyntax-only` **16/16 exit 0**，stderr 0 字节。
- **禁词/状态**：生成 C++/头文件禁词扫描 0 命中；`functions_*.cpp`/`functions.hpp` 无 `fs_base/gs_base/segment` 等段状态变量、无 `vN`/`f_*`；
  `support.hpp` 12 个 FS/GS helper 齐全、inline、空 stub（55-99 行）。
- **范围**：`functions.hpp=12b79095…`、`incompatible.tsv=d38b844b…` 与 S2b 同哈希；
  `decode.cpp/ir.h/ir.cpp/validator.cpp` 哈希等于 S2a-2 基线（f399c31d…/13eed096…/46fd952e…/f80b7ac4…）；
  CMake 未触碰；相对 S2b 源只改 lower/render/guard；HEAD 仍 `75e5b935`，未 commit。
- **真实样本**（指令↔生成逐条核对）：
  - `004016C0`（.lst 004017CF `mov large fs:0, ecx`）：`ecx=rd32(frame_base()+0xfffffff4u); rt::fs_write32(0,ecx);` 一致。
  - `00413970`（.lst 00413DBE `mov ecx,[ebp+var_C]` / 00413DC1 fs 写）：偏移 0xfffffff4、写回一致。
  - `004530B0`（.lst 00453131/00453134）：同上，一致。
  - `004E7040`（collapsed，PE objdump 004E704A/004E707A 两读、004E7086 一写）：两 `fs_read32`、一 `fs_write32` 顺序/偏移一致。
  - `004E738B`（objdump 004E73BE 读、004E73CA/004E73E1 写）：一致。
  - `004F0F7D`/`004F14AA`（objdump `66 8C 15`/`66 8C 95`）：段寄存器源写内存，保持 manual 合理。

## 我认为对了的 3 件事

1. **识别边界**：只有 FS/GS 内存进入 `Kind::Segment`；非 FS/GS 前缀、LEA（FS/GS）、`[ebp]/[esp]` 段内存、段寄存器操作数
   都保持原 manual/原有类别；`has_mem` 门与冲突检测 fail-closed，未静默丢段前缀。
2. **降级机制**：经既有 `read_operand`/`write_memory` 统一接入，8/16/32 宽度、base+index*scale+disp、RMW 读→算→写
   与既有 flags 语义自然成立；样本与 PE 指令逐条吻合。
3. **support/守卫/确定性**：12 个空 inline stub 固定顺序、无重复；生成物无段状态/禁词；两跑 21 件同哈希；
   6 个变异（含 3 个新变异）全部红后还原，具名 CTest 绿。

## 是否放行 + 必修清单 + 下一步

- **放行**：是（0 阻断；实现满足 §23 的 FS/GS 机械类合同）。
- **必修清单**：无。**建议（非必修）**：修正报告第 73 行口径；补 GS RMW/base+index 与 memory-dest 段寄存器 mov 守卫；
  澄清非 FS/GS LEA 前缀是否需一并忽略。
- **下一步**：按 §23.6 接 SSE/MMX（约 1,092）→ 栈/帧类（`arg_address_taken`、`pop_without_push`、`push_cross_block`、
  `frame_slot_unknown`、`esp_relative`）→ 间接调用（仍待用户裁决）→ string/atomic/shift_variable；x87 段内存与 GS
  语料仍 0 条；12 条段寄存器 mov 残量 ≤20，保持 manual；ABI followups 另排期。
