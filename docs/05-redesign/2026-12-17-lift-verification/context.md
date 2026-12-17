# lift redesign — 待确认项核实（共用上下文）

日期：2026-12-17（Asia/Shanghai）。工作树：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`，无 `dev` worktree）。
本任务：**独立核实验证** `docs/05-redesign/` 里新 lift 技术方案审计留下的「仍待裁决/确认」项。
只读分析；每个 subagent 只写自己的报告到 `.tmp/redesign-verify/<slice>.md`（脚本/临时产物也放这个目录下自己的子目录）。

## ★ 平台口径（2026-12-17 用户更正，覆盖其它说法）

- **win x64 与 macOS arm64 同样重要；没有「优先 x64 / 优先 win64」的说法。**
- 任何 slice 的报告都要**同时覆盖两个宿主平台**的可行性/差异/后果；不得把 win64 运行实验当作唯一阻塞，也不得把 macOS 的结果当作 win64 的结论（反之亦然）。能在一端实测的就实测，另一端写清需要什么实验。
- 方案正文 §0 写的「宿主：x64」与审计里「win64 优先」的措辞按此口径理解/标注（报告里遇到就指明，不改方案正文）。

## ★ shim 口径（2026-12-17 用户更正）

- **所有 guest 可见的 Win32 接口都必须由 shim 实现，⛔ 不透传宿主系统**（两个宿主平台都是如此）。Windows 系统组件（DirectShow / Media Foundation / WinMM / User32 / GDI 等）**不会**因为宿主是 Windows 就自动成为 guest 可见语义的来源；guest 看到的行为由我们的 shim（以及目标程序自身代码）定义。
- 平台差异只发生在 **shim 内部**：同一套 guest 可见合同，win x64 与 macOS arm64 各自用宿主设施实现（例如宿主线程/信号/时钟/音频设备）；不能用「Windows 上直接用系统组件」来省掉 shim，也不能把两端语义不同当成理所当然。
- 「`无 #if WIN32`」之类的表述若出现在报告里，只能表示**源文件在两个平台都被编译**这一编译事实，**不表示**透传、不表示平台语义自动相同、也不表示不需要 shim。
- 之前报告里把「Windows 上新 host 复用系统 DirectShow/MF，从而系统线程真实存在」当作可用选项的写法作废：那属于透传，不在本仓口径内。

## ★ 后续用户口径/裁决（2026-12-17，核实后的补充）

- **RTTI**：相对闭环的逻辑，直接支持问题不大（不再作为大决策项）。
- **线程**：目前只考虑支持 **DirectSound 与 WinMM**（WinMM 是 shim 侧需要解决回调堆栈问题）；MF/ConcRT/计时器队列/UMS 等先不支持。仍要求真线程。
- **签名**：`.c` 和 `.lst` 都不完全可靠；需要自行分析语料，**以标准 x86 ABI 为准**设计分类/判定机制，语料呈现不一致再特判。
- **验收**：不再考虑 oracle；主要用存档跑已知测试路径；不需要也不可能做完全一致的状态比较。
- **IAT**：预期都是编译期已知的。
- **EFLAGS 跨函数**：按 CRT/标准库 helper 内部约定处理（手动标识判定）；不影响业务代码侧生成。
- **SEH/异常**：用户要求评估「支持完整语义」的实现成本（已另派 slice）。
- **后续实现落点/复用**：实现预计在 `apps/` 下的**新目录**；**绝大部分 shim 代码可考虑复用/复制 `apps/emulator-lift` 的现有实现**。设计可读现有代码作素材，但 ⛔ 不得因为「旧实现如此 / 依赖了某物」就推断新方案必须如此；每条复用需按新方案重新论证。

## 先读这些（背景；不是权威结论，要独立核）

1. `docs/05-redesign/README.md` — 目录说明。
2. `docs/05-redesign/2026-12-17-lift-technical-plan.md` — 新方案（x64 宿主上按 C++ 可见语义执行；生成 = 低层 C++）。
3. `docs/05-redesign/2026-12-17-lift-plan-audit.md` — 审计；**本次要核的待确认项在 §5.2（和 §3.2）**。
4. 需要时看审计附件：
   - `docs/05-redesign/2026-12-17-lift-plan-audit/review-r1-plan.md`（设计评审）
   - `.../review-r2-eh-threads.md`（EH/SEH、线程/TLS、CRT/分配器）
   - `.../review-r3-instructions.md`（指令清点）
   - `.../review-r4-calls.md`（函数边界、调用/取址、shim/COM）
   - `.../prototype/<area>/REPORT.md`（5 个原型报告；原型源码未入库）

## 目标二进制与语料（唯一真源）

- 目标执行源：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`
  （sha256 `1937F08628EFCEBBF4CDCF8FBB0C066A83B4C579CD9925CA7B441DE343D3B134`，PE32 x86）。
- 语料（只读）：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.{lst,c}`、`AGERC.DLL.{lst,c}`。
  注意 `.lst` 展开视图**不完整**（`; [N BYTES: COLLAPSED FUNCTION ...]`）：需要那些指令时按 EA 从 PE 字节重解码。
- AGERC 本轮明确**延后独立研究**（审计 §5.1），除「它与 AGE 启动/装载的关系」外不要展开 AGERC 语义研究。
- 锚点锚 **EA**（不是 `.lst` 行号，也不是 `.c` 行号）；每条结论带 EA + 可复跑命令/读数。
- 标签口径：`[已核]` = 本次独立读到/机械验证；`[推断]` = 从已核事实推出但未直接观测；`[待核]` = 没核到。
  区分「文档/审计说」与「本次独立复核」。

## 工具与环境

- `node tools/disasm.mjs --help`（定位/切片/字节/switch 表）；`node tools/disasm-fn.mjs --describe`（`show`/`callers`/`callees`/`impact`/`data` 等，带诚实项：间接调用只计数、collapsed 区间无指令）；`node tools/lift.mjs`（覆盖清单）。
- 语料 `--bytes` 可按 EA 从 PE 取原始字节（会核对 sha256）。
- 没有 Python 的 capstone/pefile 模块；但系统有 libcapstone：`/opt/homebrew/lib/libcapstone.dylib` + `/opt/homebrew/include/capstone`。
  可在 `.tmp/redesign-verify/<slice>/` 里写一次性 Python ctypes 或 C/C++ 小工具（链接 `-lcapstone`）做 PE 字节重解码。
  一次性脚本不入库。
- 仓库里已有大量相关文档/代码（见各 slice 的提示）；它们是证据来源，但**不能替代本次独立核对**。

## 输出（写进 `.tmp/redesign-verify/<slice>.md`）

固定结构：

```markdown
# <slice> — 核实报告（2026-12-17）

## 0. 结论摘要（先看这个）
| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| ... | 已核/反证/仍待核 + 一句话 | EA / 命令 / 读数 |

## 1. 逐项核实
### 1.1 <问题>
- 事实/读数（带命令与输出）
- 与审计文档的异同（如有）
- 对方案的含意（不改方案正文；只写"需要写进方案/需要裁决"）

## 2. 仍未核 / 需要别的设备或运行期验证的
...

## 3. 复跑命令与读数清单
...

## 4. 边界与未做
（没有改任何 tracked 文件；没有构建/跑全量测试/commit；只读了哪些文件；一次性脚本在哪）
```

## 硬约束

- **只读**仓库 tracked 文件（`git status --porcelain` 结束时必须和开始一致，除你那份 `.tmp` 报告）；不改 `corpus/**`、`data/**`、`docs/**`、`apps/**`、`tools/**`。
- 不构建产品、不跑全量测试（`pnpm test` / `ctest`）、不 commit、不启动子代理（槽位有限；如碰到必须拆的活，写进报告的「未做」）。
- 不编造读数、不把静态可达当运行期可达、不把"未发现调用"说成"不存在"（间接调用/取址/collapsed 都是下界）。
- 需要产品取舍的（支持范围、保留/放弃某行为、abort 边界）只给事实+选项+影响，不要自己裁决。
