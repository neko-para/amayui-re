# CTX — 交接快照（2026-12-23 · macOS arm64 · main）

> 本文件只记录当前交接状态；真源仍是 git、`docs/` 与 `apps/age-engine` 源码。上一版（2026-12-23 Windows x64 `b2417d23` 快照）已整体替换。
> 代码基线：`00d9a87f`（`feat(age-engine): add host _itoa_s and suppress private xtoa_s`，共推进 9 笔业务提交，工作树干净，**未 push**）。

## 1. 当前状态

| 项 | 值 |
|---|---|
| 仓库 / 设备 | `/Users/nekosu/Documents/Projects/amayui-re`（`main`），macOS arm64，基线 `00d9a87f`。 |
| 构建树 | `apps/age-engine/out`（C++20；CMake/Ninja + Apple Clang + vcpkg `Zydis 4.1.1` / `libpng 1.6.59` / `zlib 1.3.2`；预设 `macos-arm64`；Windows 为 `windows-x64`）。不要新建 `out-*`。 |
| 当前实现（codegen） | 连续局部帧 `alignas(16) std::uint8_t frame_buf[D] = {};`（`clean && has_fixed_lea`，含全函数 structural 栈深保守上界、`__SEH_prolog4` `S+0x20`、x87 5 处消费点全覆盖、`__alloca_probe*` fail-closed）+ 编译期间接调用 ABI 收紧（关闭 `cand_edx`、`cand_ecx` 补 call-clobber 截断、静态识别 `vtable-in-ecx` 与 `com-this-on-stack`）+ F 类保存对扩展（E+A+B+C1+H2）+ DAG-only 等 arity pending slot 合并（Tarjan SCC 冻结循环、`pj_<B>_i` 逐边赋值、`origins` 纳入收敛判定与 fail-closed）+ 手写函数跳过生成机制（`EmitStatus::HostOverride` + `host_link_anchor.cpp`）。 |
| 当前实现（runtime / boot / shim） | 4 GiB 对齐 `MemoryArena`（新增 `range_readable`/`range_writable`）+ `arena_stack` + `dynamic_dispatch`（含 COM thunk 第三分支 `kComThunkBase=0x7E900000` + 28 参数 `SignatureTag` 静态守卫）+ `ComRegistry`（`runtime/com.{h,cpp}`）+ 宿主→guest 回调桥（`GuestFnLookup`/`resolve_guest_call`）+ mapped PE `.rsrc` 读取（`pe_resource.{h,cpp}`）+ `.x` 解析器（`d3dx9_x.{h,cpp}`，txt/bin/MSZip）+ **`shim/contracts/implemented.tsv` 已达成 310 / 310（100%）静态导入真 shim，`traps=0`**（18/18 DLL 全完结，11 个 COM 接口 / 182 条 COM 方法合同 / 338 个 COM thunk）+ 5 个 `host_override` 函数（`_memset`、`_memcpy`、`_memcpy_0`、`_itoa_s`、停生成 `xtoa_s`）。 |
| 冻结 / 手写输入 | `apps/age-engine/abi/`：`groups.tsv`（5,550 组）、`group-ranges.tsv`、`manual-overrides.tsv`、`host-overrides.tsv`（5 条）、`import-contracts.tsv`（310 槽）；`apps/age-engine/shim/contracts/`：`implemented.tsv`（310 条）、`dynamic_exports.tsv`（7 条）、`com_interfaces.tsv`（11 条）、`com_methods.tsv`（182 条）。 |
| 本地生成输出 | `apps/age-engine/generated/`：24 件（16 个 part + `functions.hpp` + `support.hpp` + `guest_dispatch_table.cpp` + `host_link_anchor.cpp` + 4 个 TSV），已 `.gitignore`，由 `bash apps/age-engine/scripts/regenerate.sh` 生成。 |
| 在跑 | 无。 |

## 2. 当前读数（2026-12-23，`00d9a87f`，macOS arm64，本地 `apps/age-engine/generated/`）

- **5,550 组**；`manifest.tsv` status：
  - `emitted_auto`：**3,345（60.27%）**（较 `b2417d23` 基线 3,292 净增 **+53**）
  - `emitted_local_manual`：**1,933（34.83%）**（较 1,992 净减 **−59**）
  - `manual_function`：**267（4.81%）**（较 266 +1）
  - `host_override`：**5（0.09%）**（`_memset`、`_memcpy`、`_memcpy_0`、`_itoa_s`、`xtoa_s`）
- `manual.tsv`：**22,221** 数据行（较 `b2417d23` 23,689 净减 **−1,468**）；其中 `push_cross_block` **447**（较 1,146 净减 **−699**）；`rt::addr32(&local_...)` **0**（590 个函数已迁至 `frame_buf`）。
- `indirect_calls.tsv`：`edx=1` **0**（1,051 → 0），`ecx=1` 1,015（2,028 → 1,015）。
- WinAPI shim（`implemented.tsv`）：**310 / 310（100%）** 真实现、`traps=0`；`gen_win32_shims.py --check` 8 files byte-identical，`--selftest` 227 checks 通过。
- 具名 CTest（macOS arm64）：`age-engine-body-abi`、`age-engine-group-corpus`、`age-engine-body-emit`、`age-engine-d3d9-com`、`age-engine-host-fns`、`age-engine-runtime-l0` **6/6 Passed**。

## 3. 标准 CRT 启动实跑进度（`age_engine_boot`）

- **已跑通**：`0x004EDBDE (start)` → `__security_init_cookie (0x005044C4)` → `___tmainCRTStartup (0x004EDA71)` → `__mtinit (0x004F0CE5)` → `__initptd (0x004F0A01)` → `__init_pointers (0x004EE0FD)` → **`__ioinit (0x00504233)` 已完全通过并返回 `eax=0`**（原 `STARTUPINFOW` 越界覆盖宿主返回地址崩溃已根治）。
- **当前新停点**：`0x004F0AB5`（`__getptd_noexit`）内 `0x004F0AC7` 的 `call`（既有 `call_args_mismatch` local manual spot）。
- **待 Windows 验证**：`apps/age-engine/CMakeLists.txt` 中的 Windows `/GS-` 临时绕过暂未移除，待 Windows 实跑验证通过后评估移除。

## 4. 构建 / 验证 / 重生成（macOS arm64 / Windows x64 换 `windows-x64`）

```bash
# 配置与增量构建
cd apps/age-engine
cmake --preset macos-arm64
cmake --build out --target age_engine_body_abi_guard age_engine_body_emit_gen age_engine_body_emit_guard age_engine_group_corpus_guard age_engine_runtime_l0_guard age_engine_d3d9_com_guard age_engine_host_fns_guard age_engine_boot --parallel 8

# 具名测试（只跑改动面）
ctest --test-dir out -R '^(age-engine-body-abi|age-engine-body-emit|age-engine-group-corpus|age-engine-runtime-l0|age-engine-d3d9-com|age-engine-host-fns)$' --output-on-failure

# WinAPI / COM shim 校验（仓库根目录）
python3 apps/age-engine/scripts/gen_win32_shims.py --check
python3 apps/age-engine/scripts/gen_win32_shims.py --selftest

# 重生成本地 24 件到 apps/age-engine/generated/
bash apps/age-engine/scripts/regenerate.sh

# 标准 CRT 启动试跑
./apps/age-engine/out/bin/age_engine_boot corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
```

## 5. 下一步建议

1. **高杠杆 `cmath` + `__CI*` + `__ftol2*` ABI 补齐与 host 替换**：在 `manual-overrides.tsv` 补齐 `_floor`/`_frexp`/`_ldexp` 等 `double` 返回与 `__CI*` 的 `st0` ABI，并用 host `<cmath>` 替换（`__ftol2*` 显式范围检查向零截断），预计直接解开 **726+ 行** x87 栈高连坐。
2. **高杠杆 codegen 优化**：① 直接调用门允许 `pending > slots`（~3,171 行）；② SEH funclet 尾部 `jmp ___CxxFrameHandler3` 结构化（2,140 行）；③ Callee-cleanup 用 `ret_imm / 4` 补全最小栈槽数（~513 行，含 `_WinMain@16` 33 行）。
3. **继续沿 `age_engine_boot` 推进 CRT 启动链**：解决 `0x004F0AB5` 停点并向 `__cinit` / `_WinMain@16` 推进；Windows 侧实跑验证后评估移除 `/GS-`。
