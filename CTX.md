# CTX — 交接快照（2026-12-18 晚 · macOS arm64 · main）

> 本文件只记录当前交接状态；真源仍是 git、`docs/` 和 `apps/age-engine` 代码。上一版（2026-12-16，emulator-lift C1b 阶段）已整体替换。
> **用户当前优先级（2026-12-18）：下一步优先接入 WinMain 翻译。** 目标仍是按设计推进 01–12，但在 WinMain 可执行前先解决启动/调用链路。
> 本 CTX 写盘时工作树干净，HEAD 为 `cfcbf7a3`（06 EH window candidates）；本轮 docs 提交后以 `git log -1` 为准。

## 1. 当前状态

| 项 | 值 |
|---|---|
| 仓库 / 设备 | `/Users/nekosu/Documents/Projects/amayui-re`；macOS arm64、单树 `main` |
| 构建树 | `apps/age-engine/out`（唯一；CMake/Ninja/C++20；RelWithDebInfo） |
| 测试 | CTest 50 条（旧名称/资产门保留；具体名单以 `ctest -N` 为准） |
| 近期外部提交 | `05770cde chore: update clice config` 只改 `clice.toml`，不是 age-engine 实现 |
| 状态文档 | `apps/age-engine/IMPLEMENTATION_STATUS.md` 为粗粒度模块快照；不再逐提交/逐函数维护 |
| 产品可执行性 | **仍不能从 WinMain/PE entry 执行真实游戏**；现有真实函数都是 probe 夹具 |

## 2. 模块概览

- **01 装载 / 启动**：已有产品 `load_module`、PE 解析、固定基址映射和 Entry/Export 根（`0x4EDBDE` / `0x4B52F0`）；**无产品 startup/启动包装、IAT/AGERC、ModuleManifest/ModuleScope**，不执行 entry。
- **02 发现 / ABI / 函数表**：S2 直接 call/jmp（8012）、S3 address-taken（4338）、S6 `.lst` 候选（24490）；AOT closure 1332 roots 中 S2/S3/S6 覆盖 1307（25 个 indirect 无 `.lst` 线索），S2/S3/S6 是候选不是最终函数表。已有公共 ABI lowering、通用 ABI inference、共享 validator/CFG、最小 FunctionTable；**无产品 FunctionTable/ownership/invoker/root registration**。`LegacyShape` 等旧 per-shape wrapper 仍在，P6 未做。
- **03 解码 / IR / codegen**：共享 decode/IR/CFG/validator/emitter 已收敛；V1/V2/V3/P5 共 15 个真实 AGE 函数 probe 可生成。**无 call、guest 入口、05 FramePlan、完整 EH lowering/正常退出**；WinMain 不能翻译执行。
- **04 地址空间**：Arena/VA、StackRegion/StackDesc/访存 helper；无多堆、HandleTable、完整 checked helper、S7 集成。
- **05 栈 / 线程 / TLS**：已做 StackDesc、GuestThreadCtx/TEB、TLS/FLS 真值、macOS arm64 HostStackSwitch、ThreadManager（真实 OS 线程）、主线程 acquireMain、ThreadControl/ThreadWait；均为 host 侧测试。**无 guest CreateThread/ABI 调用、FLS 回调、PTD、host TEB、10 shim/11 CRT**。
- **06 EH / SEH4**：已做识别（544 handler stubs、75 try、39 SEH4 frames）、FuncInfo/TryBlockMap/HandlerType/UnwindMap 元数据、SEH4 scope、EH window/owner candidate（1400 windows；817 owners、544 stubs、39 SEH4）。**无 02 ownership proof、FunctionPlan、EH lowering/runtime、SEH4 T/E6、filter 执行、Host EH**；75 try 的入口/ABI/Plan 仍待接入。
- **07 异常/故障桥**：未开始。
- **08 RTTI / exception_ptr**：未开始。
- **09 FP**：仅窄 FP leaf probe；无 x87/SSE/fenv 子系统。
- **10 Win32 shim**：未开始；SDL3 尚未接入 vcpkg（shim 预期继续使用 SDL）。
- **11 CRT / STL**：未开始；无 CRT manifest/PTD/格式化/TLS 支撑。
- **12 构建 / 验证**：CMake/Ninja/Zydis、真实资产 probe；无 pin/manifest、产品生成管线、Stage0/Full gate。

## 3. 已确认的设计/裁决

1. **ABI 与 body 能力正交**：ABI 是分析与边界 lowering；body 语义由共享 decode/IR/CFG/validator/emitter。能力统计只作复杂度/覆盖率 metric，不做 profile/调度。
2. **单 ECX 等价类**：单参数 fastcall 与无栈参 thiscall 行为相同，归同一 ABI；单 ECX 与 2 栈 thiscall/2 栈 stdcall 仍区分。
3. **ABI 不按名字/EA/字节枚举**，真实函数来源只作 probe seed/证据；AOT 历史仅用于验证/对照，不按已知 EA/`.c` 特判。
4. **base-first / mutable base**：生成函数首参 `std::uint8_t* base`；读 helper 接受 const base，写 helper 接受 mutable base；无全局 base。
5. **不做 pin/SHA/manifest/强制校验**（开发期；分发阶段再议）；不跑全量 CTest，只跑改动面具名用例；不更新 `IMPLEMENTATION_STATUS` 的逐提交细节。
6. **AOT 对照口径**：旧 `closure.txt` 是分量 root 列表，不是全函数/entries 表；当前仓库没有可直接比对的 AOT 全函数表。S2/S3/S6 与 closure 的差集已记录；25 个 indirect 未发现，23 个 ida 手工根可由 `.lst` 线索解释，不能把 `.lst` 当独立机器证据。
7. **WinMain 目标**：目标 `WinMain` 候选 EA `0x4BA890`（`_WinMain@16`，旧 AOT/U 例外/语料线索，需 02/06 复核）；PE entry 为 `0x4EDBDE`（`start`）。当前 03 不执行 entry/WinMain；WinMain 的 ABI、SEH、调用/被调用关系仍未在新引擎中闭环。

## 4. WinMain 接入的阻塞与下一步

**阻塞**（按当前代码）：

- 03：缺 **call（guest→guest/host）**、WinMain/entry 代码生成、SEH/C++ EH lowering、完整正常帧/退出语义。
- 02：缺 **产品 FunctionTable/ownership/ABI/root registration/invoker**；WinMain/entry 的 ABI 需由证据推导，不能只用 `.c`/名字。
- 06：已有识别/元数据/SEH4/窗口候选，但缺 **ownership proof、FunctionPlan、EH lowering/runtime**。
- 10/11：Win32 shim 与 CRT（WinMain 入口环境、参数/PEB/CRT 初始化）未开始。
- 01：已有产品装载/映射/根，但无 startup/启动包装/启动参数链。

**下一步（优先 WinMain）**：

1. 先做 WinMain 接入的最小证据链：01 Entry/Export + 02 发现候选 + 06 EH window/SEH 元数据，确认 `0x4EDBDE` 到 WinMain 的调用/归属关系及 WinMain ABI/SEH 合同（不按 `.c`/EA 补猜）。
2. 再补 02 产品 FunctionTable/ownership/ABI（含 WinMain/entry）与 03 call/入口 lowering；06 的 EH lowering 与 10/11 接入随后。
3. 在 WinMain 可调用前，不冒充 WinMain/产品可执行；当前只能继续做装载/发现/EH/线程 host-probe。

## 5. 构建 / 验证

```bash
cd /Users/nekosu/Documents/Projects/amayui-re/apps/age-engine
cmake --build --preset macos-arm64
ctest --test-dir out -N
ctest --test-dir out -R '<改动面具名>' --output-on-failure
```

- 只在改动系统相关处跑具名测试；不跑全量 CTest；不跑 pin/强制校验。
- 新目标：先看 `apps/age-engine/README.md`、`IMPLEMENTATION_STATUS.md` 与 `source` 注释；临时报告在 `.tmp/age-engine/`。
- 代码提交前需独立复审/父级抽检；不 commit 未复审代码；不 push。

## 6. 交接口令

- 当前用户优先级：**WinMain 翻译接入**。
- 当前不能执行 WinMain/PE entry；不要以“产品已启动”或“06/05 已完成”表述。
- 当前没有 AOT 全函数/entries 表；只有 `apps/emulator-lift/aot/closure.txt` 的 root 列表可作对照。
- 下一步应先解决 WinMain 证据链与 02/03 的产品调用/FunctionTable，不是继续增加 probe-only 函数。
- 外部 `clice.toml` 提交 `05770cde` 与 age-engine 实现无关。
