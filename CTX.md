# CTX — 交接快照（2026-12-27 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`c79a7709`（`fix(age-engine): stop printing unforwarded registers in ___report_gsfailure`，未 push）。

## 1. 当前状态

- **`apps/age-engine` codegen / ABI（本轮主要推进）**：
  - `64f98061`：`lower.cpp` 新增 `is_lea_esp_ebp_neg()`，在 `structural_analysis()` 等 7 处与 `is_mov_esp_ebp()` 对齐；解除 `0x004E9F5D @ 0x004EA0C1`（`_strupr_s_l_stat`，`frame_modified` `40 → 19`，仅余 2 条 `__EH_epilog3_GS` 尾调用 `0x004EAB30` / `0x004EF131`）。
  - `d6a00db1`：修复 `tests/runtime_l0_guard.cpp:1558` 预存的 `guest_fn_004EE9D0`（`manual_047`）函数指针签名比较编译错误。
  - `8c1b43ab`：按 `apps/emulator-lift/src/gen/lift_gen_emit.cpp:8401-8416` 确定性常量表降级 `cpuid`（leaf `1` 返回 `edx=1`，禁用 MMX），解除唯一 `cpuid` 陷阱 `0x0043AC00 @ 0x0043AC37`。
  - `cf0528bd` / `72f5b7bc`：为 `0x004F21A6`（`__cftof2_l`、`manual_101`）补 `eax+ecx` usercall ABI；将 `0x004D78C0`（libogg `_packetout`、`libogg_packetout_004D78C0`）从 `manual_020` 拆出并补 `eax,esi` usercall ABI。
  - `46efcf8c`：扩展 `direct_caller_cleanup_call` / `CleanupSlot` 支持同块 `cdecl` `PendingRef::Kind::Phi` 清理槽 `pop`（直接发射 `r32 = pj_<block>_<slot>;`），解除 `0x00502E9A @ 0x0050344E`（`__output_s_l`）。
  - `5a37cce6` / `cac7e5ef`：将 `manual_024_call_esp`（`0x00408220`、`0x00488FD0`、`0x00498B60`）并入 `manual_024`（`callee_abi_unsupported` `57 → 38`）；将 `0x00491060`（`??_7Reg@@6B@` slot `+0x30`）拆入 `reg_vtable_00491060`（`ecx=1, retn 4`）。
  - `08ed1342`：`call_site_candidates` 补充 live-in `[ecx]` 虚表调用推断（排除 `push ecx` 与 `mov r, ecx; push r` 的 COM `__stdcall`），全仓 `resolve_fn<u32(u32 /*arg0*/)>` 从 `813 → 614`（-199），解除 `0x0048C840`（`NormalTexture::scalar deleting dtor`）。
  - `009c2bf6`：新增 `is_noreturn_block_end()` 剪枝 `pending-stack` 数据流与 `emit_pending_merge_edge` 中的死 fallthrough 边（`call_args_mismatch` `39 → 35`），解除 `0x00408440 @ 0x004084CD`。
  - `2a4811f8` / `2a446d0a` / `dadc8ab4` / `05d24b49`：`pair_shrink_wrapped_callee_saves()` 支持 `AutoOverride`、显式覆写按 `ov->stack_args` 弹出、等长汇合逐槽格交（`ShrinkSlot::operator==` 忽略 `!valid` 槽的 `push_index`/`reg`）；`simulate_pending_lost()` 清除显式覆写污点并按边出口检查。补齐 `sub_49E390` 全部 43 处间接调用，`guest_fn_0049E390` 转为 **`emitted_auto`（362/362，0 陷阱）**。
  - `0ba6240d` / `96ad157f` / `00da6e71`：`indirect-overrides.tsv` 补充 `0x00455D5C`、`0x004BA766`/`0x004BA795`/`0x004BA7EB`、`0x00489BB5` 及 5 处 `SHGetFolderPathA` 调用点（`0x004088F2`、`0x00408B52`、`0x00409B52`、`0x00435242`、`0x004901F4`）。
  - `ce0a2ce2`：在 `rt::addr32()` 中增加编译器逃逸与内存屏障（`asm volatile("" : : "r"(ptr) : "memory")`），修复 `clang-cl -O2` 对 `guest_fn_00459EA0` 的死存储消除误编译。
  - `6d3726cf`：`VARARGS` 调用点按 x86-32 栈序将变参紧排为 `alignas(16) std::uint32_t va_args_<N>[M]` 并传入 `rt::addr32(va_args_<N>)`（`compute_push_usage()` 标记全部待用槽），被调方直接读 `arg<min_fixed>`；修复 `guest_fn_00502E9A` 读取 `0x23D` 越界与 `guest_fn_004BA6B0` `L_004BA7D0` 丢参；同步将 `runtime_l0_guard.cpp` 的 `kDynamicShimEntryCount` 断言从 `12u` 更新为 `13u`。
  - `311162bf`：`Lowerer::save_search()` 增加无环安全且未耗尽预算的 `(block, depth)` 记忆化，解除 `0x004885C0 @ 0x00488729`。
  - `a2425ca6`：`structural_analysis()` 反向 epilogue 扫描支持跨越有界栈中性单入口/单出口菱形（传播 `interlude_live`，不将菱形标为 `structural`），4 个 `std::_Tree::erase`（`0x004A8AF0`、`0x004A8DD0`、`0x004A9020`、`0x004A9270`）全部转为 `emitted_auto`（0 陷阱）。
- **`apps/age-engine` Win32 shim / runtime 同步（对照 `emulator-lift`）**：
  - `391951d0` / `9114a10a`：`cli/main.cpp` 增加 `boot_entry` 异常捕获与 `SetUnhandledExceptionFilter`；`kernel32!RaiseException` 增加 `Command_ShowMessage_Exception`（`0x00544098`）消息与主机栈 RVA 诊断。
  - `2d024cab`：Win32 `-A` 路径统一在斜杠归一化前做 `CP932 → UTF-8`，再经 `std::u8string` 构造 `std::filesystem::path`；`vfs.cpp` 修复 `target /= path_from_utf8(segments[rest])`。
  - `5eca929e`：实现 `gdi32::EnumFontFamiliesExA`（复用 `guest_fn_lookup()` 桥 + 16 个 CP932 字体名、回显 `lfCharSet`、`FontType=4`）。
  - `c4d870f8`（Batch 2a）：同步 `shell32!SHGetFolderPathA`（写入 `dynamic_exports.tsv`，共 13 个动态导出）、`kernel32!EnumSystemLocalesA`、`user32!ScreenToClient`/`ClientToScreen`、`kernel32!GetTempFileNameA`（`uUnique != 0` 不建文件）、`kernel32!SetStdHandle`/`GetStdHandle`。
  - `c319a8fe`（Batch 1）：新增 `quartz_dshow.{h,cpp}` 并在 `ole32!CoCreateInstance` 接线 DirectShow / `AMMultiMediaStream` COM 层（10 个接口 / 218 个方法，`CLSID_FilterGraph`、`CLSID_FilterGraphNoThread`、`CLSID_AMMultiMediaStream`，`CLSID_MemoryAllocator` 返回 `CLASS_E_CLASSNOTAVAILABLE`）。
  - `4b394834`（Batch 2b）：`WaitForSingleObject` / `WaitForMultipleObjects` 支持 Semaphore（`HandleTag::Mutex`）并修复 `ReleaseSemaphore` 唤醒顺序与重复句柄计数。
  - `5660dd90`：实现 `winmm!mmioOpenA` 借用 `CreateFileA` `HANDLE` 模式（`adwInfo[0]`，全 6 条 `kernel32_fs_sys.cpp` `FileState` 路径补齐 `io_mutex` 加锁，`mmioClose` 不关闭原句柄）。

  - `25d40ba4` / `c79a7709`：`host-overrides.tsv` + `crt_image.cpp` 新增 `0x004E73EB`（`__security_check_cookie`）与 `0x004F0F4F`（`___report_gsfailure`，仅打印 `ecx`/`expected`，不打印占位 `0` 寄存器）；`manual_rows` 降至 `1,088`、`host_override` `117`、`emitted_local_manual` `239`、`manual_function` `0`。

## 2. 当前读数（`c79a7709`，5,550 组）

- `age_engine_body_emit_gen.exe`：
  - `emitted_auto`：**5,194**（起始 `5,156`，+38）
  - `emitted_local_manual`：**239**（起始 `279`，-40）
  - `host_override`：**117**
  - `manual_rows`：**1,088**（起始 `1,226`，-138）
  - `manual_function`：**0**
  - `incompatible_calls`：**155**
  - `indirect_calls`：**5,670**（`indirect_auto_override=140`）
  - `gen_win32_shims.py --check`：`8 files byte-identical`、`com_interfaces=26`、`com_methods=452`、`com_thunks=607`
- 具名测试（各改动提交前实测通过）：`age-engine-body-emit`、`age-engine-host-fns`、`age-engine-runtime-l0`。

## 3. 启动实跑进度（`age_engine_cli --appdata .tmp/cli-run --present hidden`）

- 已越过：`0x004E9F5D`、`MakeSureDirectoryPathExists` / `vfs.cpp:250`、`0x00476010`、`0x004BA6B0`、`0x0043AC00`（`cpuid`）、`0x004F21A6`（`__cftof2_l`）、`0x00502E9A`（`__output_s_l`）、`0x00498CC0 @ 0x004991BF`、`0x00489B80`、`0x0048C840`、`0x00491060`、`sub_45F6C0`/`sub_40C120`（`EnumFontFamiliesExA`）、`0x00408440`、`sub_49E390`（D3D9 43 处调用）、`SHGetFolderPathA`、`guest_fn_00488DC0`（DirectShow `CoCreateInstance`）、`0x004885C0`、`0x004A8AF0`（`_Tree::erase`）、`sub_4B4F60`/`guest_fn_004BBEF0`（`mmioOpenA`）、`0x004D78C0`（libogg `_packetout`）。
- **当前停点**（进入真实 Ogg Vorbis 音频解码后）：
  ```text
  This Ogg bitstream does not contain Vorbis audio data.
  age-engine dynamic dispatch abort: target=0x004BECD0 expected_sig=0x000000000000150D got_sig=0x0000000000000105 module=guest_fn name=- reason=signature mismatch
  ```
  （`expected_sig=0x150D` = `u32(u32, u32, u32)` vs `got_sig=0x105` = `u32(u32)`。）

## 4. 剩余待办（tail-jmp 边界设计评估、shim 普查与后续）

1. **★ 待统一评估设计的 `tail jmp` 边界问题（`body_emit_gen.cpp` `proc_entries` 过滤）**：
   - `apps/age-engine/tests/body_emit_gen.cpp:986-987` 与 `:1178-1181` 在 `input.kind == "proc"` 时只把 `proc_entries`（排除 `collapsed`/`label`）传给 `recover_function_extent` 和 `choose_tail_target`。
   - **实测案例 1**：`0x004E73EB`（`__security_check_cookie`，`proc`）沿 `jmp 0x004F0F4F` 吞掉了 `collapsed` 的 `___report_gsfailure`（57 条指令、18 处陷阱）；目前先用 `host_override` 止血（`25d40ba4`）。
   - **实测案例 2**：`0x004B5500`（`sub_4B5500`，`proc`，`functions_10.cpp:1570-1723`）沿 `0x004B5545 jmp 0x004E82C0` 吞掉了 `collapsed` 且已是 `host_override` 的 `__ftol2_sse`（`0x004E82C0`）及其分支目标 `__ftol2`（`0x004E82F6`），20 个 `manual_trap` 中 **17 个**来自这两个宿主函数。
   - **直接全改成 `all_entries` 的副作用**：曾实测会导致 2 条指令的 Concurrency thunk `0x0051208B`（尾调 `0x00512091`）变为 `status_manual_function=1`（`frameless_extent_no_evidence`），邻居 `0x005120AB` 变为 `emitted_local_manual`。
   - **候选方向**：① 仅把 `host_overrides` EA 永远加入 `other_function_entries`（零回归，解决 `0x004B5500` 等吞掉宿主函数的问题）；② 统一设计 `proc → collapsed` tail-jmp 的边界与 thunk/ABI 推导策略，彻底解决两类问题。
2. **当前启动阻塞**：排查 `target=0x004BECD0 expected_sig=0x150D got_sig=0x105` 与前一行 `This Ogg bitstream does not contain Vorbis audio data.`（确认是 `0x004BECD0` ABI 漏参、调用点误推，还是 `mmioRead`/`read_file_handle_at` 数据偏移/Ogg 解码问题）。
3. **待同步的 `emulator-lift` shim（来自本轮 4 面并行普查）**：
   - High：`user32!DispatchMessageA`/`SendMessageA`/`CreateWindowExA`/`ShowWindow`/`SetTimer`（派发 guest `WndProc` 与定时器泵）、`winmm!timeSetEvent`/`timeKillEvent`、`d3dx9_43!ID3DXMesh::DrawSubset`、`ddraw!DirectDrawCreate` + `IDirectDrawSurface3::*`、`kernel32!RaiseException`/`RtlUnwind`（guest SEH 分发）。
   - Medium/Low：`gdi32!TextOutA`、`user32!DestroyWindow`/`UpdateWindow`/`WaitMessage`/`MsgWaitForMultipleObjects`/`MessageBoxA`、`kernel32!GetFileTime`/`SetFileTime`/`SetCurrentDirectoryA`/`DuplicateHandle`/`CreateThread`、`oleaut32!LoadTypeLib`/`LoadRegTypeLib`、`user32!MessageBoxW`/`GetActiveWindow`/`GetLastActivePopup`/`GetProcessWindowStation`/`GetUserObjectInformationW`。
4. **非阻塞代码债**：`kernel32_locale_misc.cpp:376` 残留的 `path_from_text`（未转 CP932）、`write_find_data` UTF-8 → CP932 返回方向、`fs_path_from_utf8` 空 `string_view` 保护、`body_abi.cpp:3310` 全局 `resolution.eax = body.eax_param` 影响面核查、`mmioRead` 逐字节循环读取性能。
