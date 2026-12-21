# age-engine body codegen — S2c-FS 报告

日期：2026-12-21（Asia/Shanghai）。范围：`.tmp/age-codegen/decisions.md` §23。
主输出：`.tmp/age-codegen/generated/`（21 件）；确定性第二跑 `.tmp/age-codegen/.verify/`，比对后已删除。
**未 commit**；未改 decode / IR / validator / ABI 数据 / CMake；只改 `src/codegen/emit/{lower.cpp,render.cpp}` 与 `tests/body_emit_guard.cpp`。

## 0. 结论

- FS/GS 段内存操作数已降为 `age::generated::rt::fs_read8/16/32`、`fs_write8/16/32`、
  `gs_read8/16/32`、`gs_write8/16/32` 空 inline stub 调用；生成 C++ 内没有段寄存器/段基址状态。
- 识别只用既有 `DecodedInsn.seg_override` / `MemOperand.segment`（未改 decode/IR/validator）。
- 全量 5,550 组：`segment_override` manual spot **739 行 / 608 函数 → 0**；
  739 条全部降为 helper 调用（735 `fs_write32` + 4 `fs_read32`），**没有新增任何 manual spot**
  （local spots 56,971 → 56,232，差 −739 全部来自 segment_override）。
- 既有 manual 类别保留：LEA 忽略 FS/GS 段前缀（只算偏移）；`[esp...]`/`[ebp...]` 为 base/index 的段内存
  仍按既有类别 manual；非 FS/GS 段前缀与段寄存器 `mov` 仍 manual。
- 具名 CTest `age-engine-body-emit` 1/1 Passed；21 件两次生成同哈希；16 part 逐个 `-fsyntax-only` 16/16；
  C++/头文件禁词扫描 0 命中；3 个守卫变异均实测红并已还原。

## 1. 改动文件

- `apps/age-engine/src/codegen/emit/lower.cpp`
  - 新增 `is_fsgs_segment` / `segment_helper_name`。
  - `MemPlan` 增加 `Kind::Segment` 与 `SegOverride segment`。
  - `check_instruction`：只放行 FS/GS 段前缀且存在内存操作数的情形；非 FS/GS 段前缀、无内存的
    FS/GS 前缀仍 `SegmentOverride`；段寄存器操作数仍按寄存器类拒绝。
  - `plan_memory`：
    - `lea` 忽略段前缀（走原 LEA 规则，不进入段 helper）；
    - FS/GS 非 LEA 内存走地址计算规则：`offset = base + index*scale + disp`，地址宽度 32，宽度 8/16/32；
    - base/index 为 ESP → `EspRelative`；index 为 EBP 或 EBP base+index → `FrameIndexed`；
      EBP base → `FrameSlotUnknown`（不新增 ESP/EBP 追踪、不调用 `frame_base`/`argN`）。
  - `read_operand` 段内存 → `rt::fs_read8/16/32(offset)` / `rt::gs_read8/16/32(offset)`。
  - `write_memory` 段内存 → `rt::fs_write8/16/32(offset, value)` / `rt::gs_write8/16/32(offset, value)`。
    因各 op 的 lowering 都经由 `read_operand`/`write_memory`，RMW（add/sub/and/or/xor/sbb/adc/inc/dec/neg/
    shift/imul/not 等）自然成为“读 → 按既有 op 语义计算 → 写”，flags 仍由既有 `store_info` 语义产出。
- `apps/age-engine/src/codegen/emit/render.cpp`
  - `support.hpp` 增加固定全集的 12 个 FS/GS 空 inline stub（`fs/gs × read/write × 8/16/32`）。
- `apps/age-engine/tests/body_emit_guard.cpp`
  - 更新既有 census 用例：FS `mov` 不再断言为 manual；改用 CS 前缀覆盖非 FS/GS 的 `SegmentOverride`
    （`mov(r32,m_seg32)`）。
  - `guard_support_header`：断言 12 个 FS/GS helper 存在、inline、空 stub 形状。
  - 新增 `guard_s2c_fs_helpers`：FS/GS 读写各宽度、base+index*scale+disp、绝对偏移、RMW（含 flags 消费者）、
    LEA 忽略段、ESP/EBP 段内存 manual、段寄存器 `mov` manual；生成文本纳入既有禁词扫描。
- 未改：`emit.h`、`tables.*`、`body_emit_gen.cpp`、`CMakeLists.txt`、ABI 数据/overrides/组数据、
  `validator.cpp`、decode/IR。

## 2. 计数前后

before = S2b-x87 产物（`generated/`，已核）；after = 本次 `generated/`。

| 指标 | 前 | 后 | 变化 |
|---|---:|---:|---:|
| status emitted_auto | 1,251 | 1,252 | +1 |
| status emitted_local_manual | 3,964 | 3,963 | −1 |
| status manual_function | 335 | 335 | 0 |
| local spots（manual_spots_local） | 56,971 | 56,232 | −739 |
| manual rows（含 whole） | 57,306 | 56,567 | −739 |
| decoded insns | 343,303 | 343,303 | 0 |
| lowered insns | 230,299 | 231,038 | +739 |
| reason `segment_override` rows | 739 | 0 | −739 |
| reason `segment_override` 函数数 | 608 | 0 | −608 |

> status 只 +1：608 个函数去掉段 spot 后多数仍有其它局部 manual spot；函数级 status 不逐条反映 spot 减少。

### FS/GS 形态（全量 5,550 输出，`manual.tsv` 口径）

| 段 | 形态（前） | 前计数 | 后 helper 调用 | 后计数 |
|---|---|---:|---|---:|
| FS | `mov(m_fs32,r32)` | 735 | `rt::fs_write32(offset, value)` | 735 |
| FS | `mov(r32,m_fs32)` | 4 | `rt::fs_read32(offset)` | 4 |
| GS | — | 0 | — | 0 |

- 语料中 739 条 FS 访问偏移全为 `0x00000000u`（`fs:[0]`）；helper 调用总数 739，
  分布在 608 个函数、14 个 part 文件。
- 通用支持已实现 GPR 段内存的 8/16/32 位读写与 base/index/scale/disp（合成守卫覆盖）；
  语料本身只出现 32 位 FS `mov`。

## 3. 生成样例

- 写 FS（`functions_00.cpp`，`guest_fn_004016C0`）：

  ```cpp
  ecx = rt::rd32(rt::frame_base() + 0xfffffff4u);
  rt::fs_write32(0x00000000u, ecx);
  ```

- 读 FS（`functions_12.cpp`，`guest_fn_004E7040`）：

  ```cpp
  esi = rt::fs_read32(0x00000000u);
  rt::rd32(...) / rt::wr32(...) 等既有 helper 保持不变
  ```

- 合成 RMW（守卫用例 `s2c fs rmw add`，`add fs:[eax], eax`）：

  ```cpp
  rt::fs_write32(eax, (rt::fs_read32(eax) + eax));
  ```

  带 flags 消费者（`add fs:[eax], ecx; jz ...`）：

  ```cpp
  std::uint32_t t0 = (rt::fs_read32(eax) + ecx);
  rt::fs_write32(eax, t0);
  if (t0 == 0x00000000u) {
  ```

- 合成 LEA（`lea eax, fs:[eax+ecx*4+0x10]`）：只生成
  `eax = eax + (ecx * 0x00000004u) + 0x00000010u;`，不调用任何 `rt::fs_*`。

## 4. 守卫与变异

`guard_s2c_fs_helpers` 实际断言：

- FS/GS × 读/写 × 8/16/32 的 helper 名与宽度；
- base+index*scale+disp 偏移表达式（`rt::fs_read32(eax + (ecx * 0x00000004u) + 0x00000010u)`）
  与无 base/index 的绝对偏移；
- RMW：读→计算→写的完整形状；带 jz 消费者时结果只物化一次、写回结果、jz 消费 add 产生的 ZF 条件；
- LEA 忽略段前缀、不出现 `rt::fs_`/`rt::gs_`；
- ESP base → `EspRelative`、EBP base → `FrameSlotUnknown`、EBP index → `FrameIndexed` 且不产生 helper；
- 段寄存器 `mov ax, fs` 仍 `FormUnsupported` manual；
- support.hpp 12 个 helper inline 且为空 stub；生成文本纳入既有关键词扫描。

变异实测（每次改源 → 重建 guard → 运行 → 从 `mutation-backup-s2c-fs/` 还原并校验哈希）：

| 变异 | 结果 | 失败读数 |
|---|---|---|
| FS 读宽度写错：`read_operand` 段分支宽度固定 32 | exit 1 | 4 failed（fs/gs read8、read16） |
| RMW 只读不写：`write_memory` 段分支不发出写调用 | exit 1 | 8 failed（fs/gs write8/16/32、rmw add、rmw add flags） |
| LEA 误把段基当读：`Op::Lea` 用 `rt::fs_read32(...)` | exit 1 | 4 failed（fs/gs lea offset + no helper） |

还原后源哈希与变异前一致：

- `lower.cpp = b4bb9f7d339fdd4a3c4ec994bcdd1052c25a352a00a0074ff6ed12219cf1b3c7`
- `render.cpp = c45ea2176b6eb154a0d5531453144825eda4834c613ae2da76dd0ea34d53f2d0`
- `body_emit_guard.cpp = c7e180e363cc65feb108ac315506ae91a599c70f4ae5c239833566ba8653511b`

最终重建后 `age_engine_body_emit_guard` 输出 `age-engine-body-emit guard: all checks passed`。

## 5. 验收命令与结果

```bash
cmake --build apps/age-engine/out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4
ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure
# 1/1 Passed

.tmp/age-codegen/regenerate.sh
apps/age-engine/out/bin/age_engine_body_emit_gen \
  corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  .tmp/age-abi-all/groups.tsv \
  .tmp/age-codegen/.verify \
  .tmp/age-abi-all/manual-overrides.tsv \
  .tmp/age-abi-all/group-ranges.tsv
# stdout 与第一跑逐行相同；21 件逐字节相同；.verify 已删除

for f in .tmp/age-codegen/generated/functions_*.cpp; do
  c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/generated "$f"
done
# 16/16 exit 0，stderr 0 字节
```

stdout（`generated` 与 `.verify` 相同）：

```
input_rows=5550
status_emitted_auto=1252
status_emitted_local_manual=3963
status_manual_function=335
manual_spots_local=56232
manual_rows=56567
output_parts=16
incompatible_calls=7728
whole_reason_decode_failed=2
whole_reason_frame_modified=98
whole_reason_frame_register_read=215
whole_reason_unsupported_control_flow=20
```

- 16 part + `functions.hpp` + `support.hpp` C++/头文件禁词扫描（`cf/zf/sf/of/pf/af/eflags/fenv/fldcw/
  fnstcw/mxcsr/st0..st7/trampoline/asm/vN/r_e*/f_*` 等）**0 命中**；
  `manual.tsv` 的 detail 文本含既有 `ZF=...` 等字段，不属于生成 C++ 文本，未改口径。
- `support.hpp` 中 FS/GS helper 定义 12/12；实际调用的 helper 名全部有定义。

21 件哈希（`generated` 与 `.verify` 相同）：

| 文件 | sha256 |
|---|---|
| functions.hpp | `12b790950dbecf4aa562349ce5ae556e06888bff84ac3bd46785046705223c9b` |
| support.hpp | `b747db13ade3efd14cf0b87160504158ee69fd5f06125e02a14942b28396642b` |
| manifest.tsv | `830ec66aecc0e56b7a95d1f7d97e22b1bf5cbd224a3298f7c988c1d936ce06b1` |
| manual.tsv | `23e5c59538d8bfc9ecf83f3c836832381ca89b9dcb96e07e9f001d60f6827619` |
| incompatible.tsv | `d38b844b7a5274ee37e2828903951f83b644a6cd35c2fae1af515f216a6d5042` |
| functions_00.cpp | `446e12948c90b63cb49d7aad8684126c47885f017324d9778a1b819e260a04ec` |
| functions_01.cpp | `931982a6433e5dc25ccea5648205cb804e6096a5f1967ed386a4fe0e7470d0cb` |
| functions_02.cpp | `c76340cbd6dc0f9d1a20a235b2a65e55fe91488dd18cbb1f6999a727fdd9a54c` |
| functions_03.cpp | `af578ae8ecce47c410b1215f438d4880fa30c9b4ad8fbe5bf45490ce5ca48f48` |
| functions_04.cpp | `11d49d8f5bd93ef41feb2fb7eb19cd2dafc354a294ede80c1fdf1a761991a172` |
| functions_05.cpp | `3c300c3d64a37d73fe1803291f55bc7a6a03b6c54390b14749b5baa33a64a383` |
| functions_06.cpp | `d3ac5e688fa0398143084be52d106166136cdb596b7031a0efac91ac49f0d8c0` |
| functions_07.cpp | `e37e2ef95024b9b48a50def8e82ba09a01f6295bb5703b19bf82e5dd2971f2cc` |
| functions_08.cpp | `5fa3d3c3133f2c204e732da72befa1f12eebee93ba9c039a88e65bd4243f1b94` |
| functions_09.cpp | `e5de51667e40bbd090576a18a8d74d6dd8e291a67c00eabe77a7010dffe5898a` |
| functions_10.cpp | `f856d6fb2218298f4dea1faaaade25e6f40b44fc64585f83898248607a743f89` |
| functions_11.cpp | `5f50fe668852fad80e060064b0561890587416239a4630a6bdb0b1b65fdd5457` |
| functions_12.cpp | `c611f2da33d09cc1e5c0ca9a6d79125e1f7df94c21e17c06d21e0678de5cae84` |
| functions_13.cpp | `480f5dfbb79b55dee392cfc144dc9477f49374bacff5f99c510fc13d020c6c55` |
| functions_14.cpp | `81199eec3436db3fbb816fb78deec971594dce96bcdec5a84e1063ed16d3a6c8` |
| functions_15.cpp | `d1119d79060ab35c8ead3b4a4ca45abf97f30e1910b5dd377fd8f377c4fbc257` |

## 6. 剩余 manual / 没做 / 待裁决

- 剩余 `segment_override`：**0 行**；`manual.tsv` 中 `m_fs/m_gs/m_seg` 形态 **0 行**。
- 剩余与段相关的 manual：**segment 类 12 行**（`form_unsupported`，detail `register class`）：
  6 `mov(m_ebp16,seg)` + 6 `mov(m_abs16,seg)`（段寄存器源/目的的非普通内存 move，按合同保持 manual）。
- x87 段内存：语料 0 条；x87 路径仍按 §21 保持 `SegmentOverride` manual，本阶段未扩到 x87。
- 栈基址段内存（ESP/EBP base 或 EBP index）：语料 0 条；本次按既有类别 manual，
  且不新增 ESP/EBP 追踪（合成守卫覆盖）。
- **没做**：FS/GS 运行期 base/内存语义本体（按合同为空 stub，后置）；GS 语料 0 条（仅合成守卫验证）；
  RMW 段内存语料 0 条（合成守卫验证）；间接调用契约（S2c）仍待用户裁决；
  SSE/MMX、string/atomic 等后续类未动。
- 未 commit；未改 decode/IR/validator/ABI 数据/CMake；未新增手动规则/识别启发式。
