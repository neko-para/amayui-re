# AGE.EXE 全部 5,550 函数组 ABI 骨架实现报告

日期：2026-12-21（Asia/Shanghai）  
范围：`game/entry` 3,813 + `collapsed/library` 1,737 = **5,550 组**。  
结论：**5,550 个 skeleton 定义、5,550 行 manifest、0 unsupported**。

## 1. 数量与分组

| 口径 | 总数 | game/entry | library/collapsed |
|---|---:|---:|---:|
| 函数组 | **5,550** | **3,813** | **1,737** |
| IDA proc | 3,813 | 3,813 | 0 |
| collapsed FUNCTION owner | 1,676 | 0 | 1,676 |
| label-only region | 61 | 0 | 61 |
| skeleton 定义 | **5,550** | 3,813 | 1,737 |
| manifest 数据行 | **5,550** | 3,813 | 1,737 |
| 自动生成 `auto_body` | 4,713 | 3,160 | 1,553 |
| 人工签名覆盖（含 handler） | 837 函数 / 87 签名组 | 653 / 46 组 | 184 / 41 组 |
| unsupported | **0** | 0 | 0 |

说明：人工函数 837 = handler 组 544 + game 人工签名 109 + library 人工签名 184。
人工签名组 87 = handler 1 + game 45 + library 41（不含 handler 为 86 组）。`manual_group` 786 行、`manual_func` 51 行。

## 2. collapsed / CHUNK / label-only 复现

### 2.1 collapsed owner

- `.lst` 中 `COLLAPSED` 条目 **1,805**：`FUNCTION` 1,683、`CHUNK OF FUNCTION` 122。
- 去重后 collapsed owner 名称 1,680；其中 4 个 owner 名称同时是已存在的 proc（4 个 CHUNK），归并到对应 proc、不另立组。
- 最终 **collapsed owner 组 = 1,676**（library）。
- **122 个 CHUNK 全部归并 owner，不作为独立函数组**：4 个归入 proc，118 个归入 collapsed owner；没有 `kind=chunk` 组行。
- collapsed 侧 RANGE 记录 **1,801**；比 1,676 组多出的 125 条来自 118 个 CHUNK + 7 个重复 FUNCTION 名称的多入口/重复条目，均已按 owner 合并。
- 每个 collapsed 组的主 EA 取该 owner 的 FUNCTION 条目的最小 EA；body scan 使用 owner 的 collapsed entries（FUNCTION+CHUNK）与 expanded chunk 指令的范围并集（本批 library collapsed owner 的 expanded chunk 指令为 0；4 个 proc owner 的 collapsed CHUNK 已记入 sidecar）。
- 额外处理了一个 IDA 显示名别名：`.lst` 在 `0x005198D0` 的 chunk comment 写 `CHUNK FOR WinMain(x,x,x,x)`，chunk 内含 `_WinMain@16_SEH`，owner proc 符号是 `_WinMain@16`；把该 expanded chunk 的 **24** 条指令归到 `_WinMain@16`，否则会漏掉 owner。依据是 `.lst` 的 chunk comment 与 `_WinMain@16_SEH` label。

### 2.2 label-only

- 从 restored `census_raw.json` 取 `.text` 中 `origin=label/None` 的 **705** 条指令。
- CFG 分段得到 **62** 个组件；按组件入口 label 名合并：
  - 有入口 label 的组件按 label 名合并（39 个唯一入口名；其中两个组件都归到 `locret_4EC897`，合并为一个区域）；
  - 没有入口 label 的 22 个组件各自保留为独立区域。
- 因此 label-only 区域 **61**，与 corpus-shape 的 61 对齐；sidecar 中 label INSN 记录 **705**。
- 未把 `.data` 的 948 个 label entry 计入函数；它们不是 label-only 代码区域。

## 3. 冻结数据与数据路径

- group 表：`.tmp/age-abi-all/groups.tsv`（5,550 数据行 + 表头；`ea name kind static_insns parent owner`）
- 范围 sidecar：`.tmp/age-abi-all/group-ranges.tsv`（`RANGE` 1,805 + `INSN` 9,209）
- 人工签名：`.tmp/age-abi-all/manual-overrides.tsv`（handler + 86 个 manual 签名组）
- 最终输出：`.tmp/age-abi-all/out/{skeleton.cpp,manifest.tsv,unsupported.txt}`
- 恢复的只读输入：`.tmp/age-abi-all/inputs/{census_raw.json,collapsed_ranges.tsv}`
  - 原 `.tmp/redesign-verify` 在本轮期间消失；从本机 Trash 的 `redesign-verify/instruction-census/census_raw.json` 和 `redesign-verify/abi-signature/collapsed_ranges.tsv` 恢复到上述 inputs 目录（只读输入，未改语料）。
- 生成脚本：`.tmp/age-abi-all/build_groups.py`、`.tmp/age-abi-all/build_overrides.py`
- 关键哈希：
  - `skeleton.cpp`：`eb4384ee5fa2ed08ae4b258ca8f1761b837678639c40abedbbfcda24866cb8a1`
  - `manifest.tsv`：`e40ff19454f29044462a1256f3081754c0998ffa7f2e0e621148556db9e8a2d5`
  - `unsupported.txt`：`e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`（空文件）
  - `groups.tsv`：`25a907ba124343ccd1205f17d47a8a8e9998ccd9cc8a6964134f2430f11b8df5`
  - `group-ranges.tsv`：`2c893c3019903a0597d36c6103cf9262c39095f1ac09f724bc8bf295397e41e2`
  - `manual-overrides.tsv`：`09c5f7fab04f163dade32747f0f896599e5d08ea30a7d2f6d991a11b0e014658`

## 4. 自动 / 人工分类

### 4.1 自动规则（本批）

沿用并落地既有决策：栈参数 + ECX/EDX（及人工 usercall 寄存器）；no-stack frameless 自动；direct tail 继承（含 this 调整与栈参数转发）；`sub [esp+arg_0],imm; jmp target` 的 ESP-tail 继承；FP/wide 栈参数用 `uint32_t`/`uint64_t` 占位并标 `width/type_unconfirmed`；extent 不完整时按事实 best-effort 并标 `extent_incomplete`。没有新增 points-to、通用 ESP 追踪或自动多寄存器识别。

### 4.2 人工范围

- handler 组：544（game，签名组 1）。
- game 人工签名：109 函数 / 45 组。类别（成员计数，存在重叠，去重后 109）：
  - facts56 人工：42
  - other-register：22
  - frameless ESP/omit-frame：20
  - frameless 无证据 extent/control：9
  - 旧 indirect tail thunk：10
  - eh_partial：8
  - unsupported control flow：5
- library 人工签名：184 函数 / 41 组：
  - frameless ESP：147
  - other_reg_params：15
  - unsupported_control_flow：14
  - ret_imm_conflict：6
  - decode_failed：2
- 人工预算：
  - **签名组 87（含 handler）< 100**；
  - 但**人工函数 837（含 handler 544）**；非 handler 人工函数 293（game 109 + library 184）。
  - 若父级把“人工记录”按函数而非签名组计数，则超过原先约 96 的目标；这是加入 library 后的实际分类。未为了数字留下 unsupported，也未加入新的复杂识别；library 侧按签名/unknown 归并。需要父级裁决是否接受函数级 293（以及含 handler 的 837）。

### 4.3 unknown 标记

- 人工签名中不能从事实可靠确定的部分保留 unknown 标记：library 的 `regs_unconfirmed`、`esp_stack_unconfirmed`、`ret_imm_conflict`、`decode_failed`、`control_flow_unknown`；game 的 `abi_evidence_missing`、`frame_unconfirmed`、`esp_stack_unconfirmed` 等。
- 为压缩签名组，人工组按“作用域 + 基础 ABI 签名”合并时，`UNKNOWN` 取组内并集；因此少数函数会带保守的额外 unknown 标记，manifest / skeleton 注释中可见。

## 5. 测试与验证

只跑了具名用例，未跑全量 CTest：

```text
age-engine-cli-version       passed
age-engine-contracts         passed
age-engine-abi-liveness      passed
age-engine-body-abi          passed
age-engine-group-corpus      passed
age-engine-abi-prototype     passed
```

新增/更新：

- `apps/age-engine/tests/body_abi_guard.cpp`
  - 更新 FP/wide 栈参数、frameless、extent 行为断言；
  - 新增 no-stack frameless 自动、direct tail 继承 + 栈转发、ESP tail 模式；
  - 新增 collapsed owner 多 range（入口 range 第一、低地址 chunk 仍解码）合成用例；
  - 新增 manual `REGS` / `UNKNOWN` / usercall 渲染用例。
- `apps/age-engine/tests/group_corpus_guard.cpp`（CTest `age-engine-group-corpus`，asset-gated）
  - 校验 5,550 / 3,813 / 1,676 / 61；
  - 校验无 `kind=chunk` 组、collapsed RANGE 1,801、label INSN 705；
  - 校验 RANGE 不以独立组 EA 开头、至少一个 collapsed owner 合并多个 range；
  - 具体检查 `_memcpy` owner（FUNCTION + 2 个 CHUNK：`0x4F111F`、`0x4F113F`）的 3 个 range 都归到 `0x4E74B0`，chunk 不单独成组。
- `apps/age-engine/CMakeLists.txt`：注册上述 group guard（仅当 `.tmp/age-abi-all` 两份冻结数据存在时）。
- 两跑确定性：第一次写 `.tmp/age-abi-all/out/`，第二次写临时 `out2/`；三份输出字节相同（哈希见 §3）。`out2/` 已删除，只保留 `out/`。
- 语法检查：`clang++ -std=c++20 -fsyntax-only .tmp/age-abi-all/out/skeleton.cpp` 通过。
- 未运行全量 CTest；未 commit；本轮未改 `docs/`、`CTX.md`、`corpus/**`、`data/**`、`README.md` 或 `IMPLEMENTATION_STATUS.md`（工作树中这些文件的修改是此前轮次遗留）。

## 6. 需要父级裁决 / 限制

1. **instruction 口径**：group 表按“CHUNK/expanded chunks 归 owner”得到 static_insns 合计 **359,158**，game 297,651 / library 61,507。corpus-shape 报告写 359,160（game 289,147 / library 70,013），差 2 条是 2026-12-17 census parser 的 poly 行差异；而 game/library 的 8,504 条 expanded chunk 归属口径不同（本表归 owner，报告口径把大部分 chunk 放到 library）。组数 3,813/1,737 一致。请确认后续以 owner 归属的 static_insns 为真源，还是改回 corpus-shape 的指令分列口径。
2. **proc body scan 与 chunk**：为保持原有 3,813 结果，proc 组 body scan 仍走既有 extent 路径；sidecar 已将 expanded/collapsed chunk 归到 proc owner（含 `_WinMain@16` 的 24 条），但 generator 未把 proc 的 sidecar chunk 合并进 ABI 扫描。collapsed/label 组则使用 owner 合并 ranges。若要求 proc 也把全部 chunk 合入 body scan，会改变部分 game ABI，需要单独裁决。
3. **人工预算**：签名组 87 < 100，但人工函数 837（含 handler）/非 handler 293，超过按函数计的 96 目标；library 占 184。请裁决接受函数级扩张，还是要求继续按签名/自动规则压缩。
4. **label-only 61 的复现规则**：原 corpus-shape 脚本不在可用目录（`.tmp/lift-corpus-shape` 未找到）；本报告用“62 个 CFG 组件按入口 label 名合并、无 label 组件各自保留”的规则得到 61、705 条指令。若父级保存的 61 区域列表使用不同切分，需要以该列表复核。
5. **unknown 合并**：签名组内 `UNKNOWN` 是并集；若父级要求逐函数精确 unknown，需要让 override 格式支持 member 级 unknown，或增加更多签名组。
6. **数据恢复**：`.tmp/redesign-verify` 在本轮消失，输入从 Trash 恢复；该目录若还有其他未恢复的数据，需要父级确认是否影响复现。当前 group 表和报告只依赖 `census_raw.json`、`collapsed_ranges.tsv` 与既有 procs/old facts。
