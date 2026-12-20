# age-engine cleanup report (2026-12-21)

- Repo/working tree: `E:\Projects\amayui-re` (`main`), baseline commit `6a889a405c5ded8a8022be10298708d25c9bf4f2`.
- Scope: aggregate cleanup of `apps/age-engine` before the ABI-only prototype. No commit was made.
- Not touched: `apps/emulator-lift`, `AGENTS.md`, `data/requirements`, `corpus/**`, `docs/**`. `apps/age-engine/README.md` and `IMPLEMENTATION_STATUS.md` already had working-tree edits before this task and were left untouched; their old pipeline descriptions are now stale and should be rewritten separately.
- The old `apps/age-engine` tree contained 253 tracked files. After cleanup: 48 tracked files + 1 new untracked file (`tests/abi_only_prototype.cpp`), i.e. **205 files deleted**. Remaining code/headers/tests: 42 files, 15,310 lines, 696,789 bytes (measured 2026-12-21 with `Get-ChildItem` + `Measure-Object`). Exact lists are in `inventory-before.txt`, `inventory-remaining.txt`, and `inventory-deleted.txt` in this directory (also appended below).

## 1. Kept inventory and why

| Path | Kept because |
|---|---|
| `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `.gitignore`, `THIRD_PARTY_NOTICES.md` | Build/configure/dependency metadata for the retained targets; Zydis remains the only third-party dependency. |
| `include/age/contracts/{types,diagnostic,module,mode}.h` | Handwritten shared contracts used by the retained PE/ABI/analysis headers; `mode.h` is kept as part of the small shared contract surface and is covered by the contracts probe. |
| `src/core/version.{h,cpp}` | Minimal product entry (`age-engine --version`). |
| `src/loader/pe_image.{h,cpp}`, `src/loader/sha256.{h,cpp}` | Read-only PE32 metadata and raw code bytes. Required by function extent/discovery and by the ABI-only prototype. No mapping/arena/runtime is needed for ABI analysis. |
| `src/analysis/function_discovery.{h,cpp}` | S2 direct call/jmp target discovery (used by the prototype), plus S3 address-taken and S6 `.lst` candidate discovery. Reusable for later function discovery; no old compiler dependency. |
| `src/abi/abi_model.h` | Canonical ABI vocabulary (`GuestAbi`, params, locations, return, cleanup, writes). |
| `src/abi/abi_inference.{h,cpp}` | Generic body-only ABI inference over `AbiFacts` (`infer_guest_abi`, `infer_generic_abi_from_facts`, ECX role selection). Core reusable ABI piece. |
| `src/abi/function_table.{h,cpp}` | Retained minimal `FunctionTable` data table/ABI-id allocator. Not used by the prototype, but it is the ABI data model's table store and has no codegen/runtime dependency. |
| `src/codegen/decode.{h,cpp}`, `ir.{h,cpp}` | Zydis-backed x86-32 decoder and backend-neutral normalized instruction IR/instruction facts. Reusable decoder layer. |
| `src/codegen/cfg.{h,cpp}`, `validator.{h,cpp}`, `insn_effects.h`, `classify_result.h` | Shared CFG builder, unified analyzer, validated instruction effect facts. `analyze_function` is the retained analysis path; it produces instruction facts and machine facts but no ABI selection and no code generation. |
| `src/codegen/abi_facts.h`, `analysis_projection.{h,cpp}` | Canonical `AbiFacts` DTO and pure `FunctionAnalysis -> AbiFacts` projection. |
| `src/codegen/function_extent.{h,cpp}` | Structural function extent recovery over PE bytes; used to bound the seed/callees. |
| `src/codegen/result.{h,cpp}`, `emit_util.h` | Shared result/diagnostic mapping and small analyzer helpers required by `cfg.cpp`/`validator.cpp`. |
| `src/entry/main.cpp` | Minimal CLI entry (`--version` / `--help` only); no guest logic. |
| `tests/abi_only_prototype.cpp` | New ABI-only prototype executable (Stage 2). |
| `tests/contracts_compile.cpp` + 4 include TUs | Small compile-only check that the retained contracts headers remain self-contained. |

`src/codegen/validator.cpp` was edited to remove the hardcoded current-WinMain static vtable/object target resolution (`kKnown*`, `KnownVtableClass`, `KnownObjectKind`, `unified_prove_known_object`, `unified_match_known_vtable_call`, predecessor lists, and the call-site rewrite path; 22,319 characters removed). Consequences: indirect `call reg/mem` sites now stay `Register`/`Memory` and are reported as unresolved; no object/vtable target is inferred. Other generic analyzer workarounds that do not resolve static targets (e.g. fixed 8-bit stack-slot reads, legacy-prefix diagnostics) remain unchanged.

Comments in retained headers that named deleted modules (`result.h`, `validator.h`, `abi_facts.h`, `function_table.h`) were updated only to remove stale references; no retained API was changed for that.

## 2. Deleted inventory and why

| Deleted area | Count | Why deleted |
|---|---:|---|
| `src/codegen/` legacy files | 59 | Action IR and P1/P4/P3/A1/P5/P6/P7 pipeline (`action_*`, `pass_*`, `analysis_store.*`, `helper_catalog.*`, `analysis_*`); guest register/EFLAGS output model (`out_*`, `flags_plan.*`, lowering); static call-plan/vtable/object attribution (`call_plan*`, `function_identity.*`, `import_thunks.*`); function generation/validation (`function_codegen.*`, `function_validation.*`, `generation_*`); `operand_shape.*`, `frame_access_bridge.*`, `diagnostic_util.h`. All are out of scope for ABI-only and/or encode the rejected x86-state translation model. |
| `src/abi/` | 6 | `abi_lowering.*` (host lowering tied to generation) and `entry_ownership.*` / `entry_ownership_table.*` (static ownership/manifest machinery not needed by ABI-only; no consumer remains). |
| `src/build/` | 2 | `product_function_binding.*`: old product glue that orchestrated roots, ownership, unified analysis and ABI. The prototype now performs the small seed-specific flow directly; no registry/binding framework is retained. |
| `src/eh/` | 13 | C++ EH/SEH recognition, metadata, scopes, plans, emit-plan. Not needed for ABI detection; no runtime/EH consumer remains. |
| `src/threads/` | 17 | Thread manager, stack descriptors, host stack switch, TEB/TLS, frame plans, run-on-guest-stack. No guest execution is retained. |
| `src/crt/` | 2 | CRT route manifest/table. No CRT/runtime is retained. |
| `src/memory/` | 4 | Arena/VA manager. PE bytes are read directly; no guest memory mapping is required for ABI-only analysis. |
| `src/win32-shim/` | 11 | Shim model/catalog/runtime/time/kernel32 startup. No Win32 shim is used by the ABI-only prototype. |
| `src/loader/` | 8 | `module_roots.*`, `image_map.*`, `product_load.*`, `entry_invoker.*` (mapping/entry/guest-stack runtime not needed; PE parser and SHA-256 retained). |
| `src/core/` | 2 | `mem_helper.h`, `div_helper.h` were helpers for the removed generated-code/guest-runtime path. |
| `tests/` | 80 | Old probes/fixtures: Action pipeline, x86 register/flag expected-output tests, generation validation, EH, threads, arena, shim/CRT, old ABI/ownership probes. Kept only the contracts probe and the new ABI-only prototype. |
| `tools/` | 1 | `direct_call_probe_generator.cpp` (old probe generator). |

No file was merely commented out. Deleted paths are absent from the build; `age_engine_gen` was replaced by the narrower target `age_engine_analysis`.

## 3. Dependency rationale for the retained build

```text
age_engine_contracts  (INTERFACE: include/age/contracts)
        ^
age_engine_core       (version + PE parser + SHA-256)
        ^
age_engine_analysis   (decoder/IR + CFG/analyzer + extent + AbiFacts projection
                       + canonical ABI model/inference/FunctionTable)
        ^
age_engine_abi_prototype (tests/abi_only_prototype.cpp)
age-engine               (src/entry/main.cpp -> core only)
age_engine_contracts_probe
```

- `Zydis::Zydis` is still PRIVATE to `age_engine_analysis` (only `decode.cpp` includes Zydis headers).
- No retained source includes the deleted Action/output/EH/thread/memory/shim/CRT headers. A scan for removed module headers/paths found only historical prose comments in retained headers (since corrected); no code references remain.
- The ABI-only flow needs only raw PE bytes, instruction decode/facts, function extent/analysis, `AbiFacts` and the ABI model/inference. It does not need arena mapping, guest threads, EH plans, shims, CRT route or any generated function body.
- `function_discovery`/`function_extent` link to `age_engine_core` only through PE types; the prototype links both `age_engine_analysis` and `age_engine_core` explicitly.

## 4. Build and targeted test readings (2026-12-21, win32, existing `apps/age-engine/out`)

Build tree reused: `apps/age-engine/out` (Ninja, clang-cl, RelWithDebInfo as configured). No new build tree was created and no full test suite was run.

Commands and readings:

```powershell
cmake --build apps/age-engine/out --target age_engine_abi_prototype --parallel 4
# -> built bin/age_engine_abi_prototype.exe (link succeeded)

cmake --build apps/age-engine/out --target age-engine age_engine_contracts_probe --parallel 4
# -> built bin/age-engine.exe and bin/age_engine_contracts_probe.exe

ctest --test-dir apps/age-engine/out -R 'age-engine-(cli-version|contracts|abi-prototype)$' --output-on-failure
# -> 3/3 passed: age-engine-cli-version, age-engine-contracts, age-engine-abi-prototype
#    Total Test time 0.34 sec
```

- Reconfigure happened automatically via the build after `CMakeLists.txt` changed; `out/CTestTestfile.cmake` now registers only the three tests above (`age-engine-abi-prototype` is asset-gated and points at the real AGE asset with seed `0x004BA890`).
- Build output contains only the pre-existing clang-cl warnings `unknown argument ignored ... '-ffp-contract=off'` / `'-fno-fast-math'` (the CMake file adds both `/fp:precise` and GNU flags for clang-cl); there were no errors after the cleanup. Build logs: `build-prototype.log`, `build-entry-contracts.log`, `build-all-retained.log`; CTest log: `ctest-targeted.log`.
- `out/bin` still contains stale binaries from previous targets (gitignored generated artifacts). The retained CMake target list is clean; stale binaries are not referenced by CTest and were left in place rather than deleting the shared build tree.
- Anchor check before deleting CTest names: `rg -n "age-engine-(03|02|06|10|11|05|01|loader|abi|arena|va|mem|image|codegen|v3|v5)|age_engine_" data/requirements --glob '*.md' --glob '*.json'` returned no matches (exit 1). No requirement/anchor update was made, and `data/requirements` was not modified.

## 5. What remains reusable

- x86-32 decode and normalized instruction facts (`decode`, `ir`, `insn_effects`, `classify_result`) and the unified CFG/analyzer (`cfg`, `validator`, `analysis_projection`).
- `AbiFacts` and generic ABI inference (`abi_facts.h`, `abi_inference.*`), canonical ABI model, and minimal `FunctionTable`.
- Function extent recovery and S2/S3/S6 discovery.
- Read-only PE metadata parsing and SHA-256.
- Contract headers and minimal entry.

## 6. Gaps / follow-ups (not implemented here)

- No true C++ semantics emitter exists after cleanup. Flags→C++ conditions, x87/SSE/fenv/rounding/carry/overflow intrinsic-or-soft recognition, typed calls, manual typed vtable/function-pointer dispatch, host-stack/LEA/address analysis and a complete function loop must be built in the new direction.
- EH/SEH, shims, CRT, threads, guest memory/arena and runtime were deleted rather than ported; if needed later they must be copied/adapted from the permitted source tree under the new contract.
- `apps/age-engine/README.md` and `IMPLEMENTATION_STATUS.md` still describe the removed pipeline (they had pre-existing worktree edits and were not touched by this cleanup).
- The analyzer still fails closed on several real-AGE forms (see the prototype report for the observed list); this is expected for an ABI-only prototype and must not be hidden by an x86-state fallback.

## Appendix A — exact remaining paths

```text
apps/age-engine/.gitignore
apps/age-engine/CMakeLists.txt
apps/age-engine/CMakePresets.json
apps/age-engine/IMPLEMENTATION_STATUS.md
apps/age-engine/include/age/contracts/diagnostic.h
apps/age-engine/include/age/contracts/mode.h
apps/age-engine/include/age/contracts/module.h
apps/age-engine/include/age/contracts/types.h
apps/age-engine/README.md
apps/age-engine/src/abi/abi_inference.cpp
apps/age-engine/src/abi/abi_inference.h
apps/age-engine/src/abi/abi_model.h
apps/age-engine/src/abi/function_table.cpp
apps/age-engine/src/abi/function_table.h
apps/age-engine/src/analysis/function_discovery.cpp
apps/age-engine/src/analysis/function_discovery.h
apps/age-engine/src/codegen/abi_facts.h
apps/age-engine/src/codegen/analysis_projection.cpp
apps/age-engine/src/codegen/analysis_projection.h
apps/age-engine/src/codegen/cfg.cpp
apps/age-engine/src/codegen/cfg.h
apps/age-engine/src/codegen/classify_result.h
apps/age-engine/src/codegen/decode.cpp
apps/age-engine/src/codegen/decode.h
apps/age-engine/src/codegen/emit_util.h
apps/age-engine/src/codegen/function_extent.cpp
apps/age-engine/src/codegen/function_extent.h
apps/age-engine/src/codegen/insn_effects.h
apps/age-engine/src/codegen/ir.cpp
apps/age-engine/src/codegen/ir.h
apps/age-engine/src/codegen/result.cpp
apps/age-engine/src/codegen/result.h
apps/age-engine/src/codegen/validator.cpp
apps/age-engine/src/codegen/validator.h
apps/age-engine/src/core/version.cpp
apps/age-engine/src/core/version.h
apps/age-engine/src/entry/main.cpp
apps/age-engine/src/loader/pe_image.cpp
apps/age-engine/src/loader/pe_image.h
apps/age-engine/src/loader/sha256.cpp
apps/age-engine/src/loader/sha256.h
apps/age-engine/tests/abi_only_prototype.cpp
apps/age-engine/tests/contracts_compile.cpp
apps/age-engine/tests/contracts_diagnostic_include.cpp
apps/age-engine/tests/contracts_mode_include.cpp
apps/age-engine/tests/contracts_module_include.cpp
apps/age-engine/tests/contracts_types_include.cpp
apps/age-engine/THIRD_PARTY_NOTICES.md
apps/age-engine/vcpkg.json
```

## Appendix B — exact deleted paths

```text
apps/age-engine/src/abi/abi_lowering.cpp
apps/age-engine/src/abi/abi_lowering.h
apps/age-engine/src/abi/entry_ownership_table.cpp
apps/age-engine/src/abi/entry_ownership_table.h
apps/age-engine/src/abi/entry_ownership.cpp
apps/age-engine/src/abi/entry_ownership.h
apps/age-engine/src/build/product_function_binding.cpp
apps/age-engine/src/build/product_function_binding.h
apps/age-engine/src/codegen/action_analysis.cpp
apps/age-engine/src/codegen/action_analysis.h
apps/age-engine/src/codegen/action_call_resolution.cpp
apps/age-engine/src/codegen/action_call_resolution.h
apps/age-engine/src/codegen/action_cpp_lowering.cpp
apps/age-engine/src/codegen/action_cpp_lowering.h
apps/age-engine/src/codegen/action_effect_validation.cpp
apps/age-engine/src/codegen/action_effect_validation.h
apps/age-engine/src/codegen/action_extract.cpp
apps/age-engine/src/codegen/action_extract.h
apps/age-engine/src/codegen/action_helper_selection.cpp
apps/age-engine/src/codegen/action_helper_selection.h
apps/age-engine/src/codegen/action_ir.cpp
apps/age-engine/src/codegen/action_ir.h
apps/age-engine/src/codegen/action_lowering_binding.cpp
apps/age-engine/src/codegen/action_lowering_binding.h
apps/age-engine/src/codegen/action_lowering_flags.cpp
apps/age-engine/src/codegen/action_lowering_flags.h
apps/age-engine/src/codegen/action_lowering_inputs.cpp
apps/age-engine/src/codegen/action_lowering_inputs.h
apps/age-engine/src/codegen/action_lowering.cpp
apps/age-engine/src/codegen/action_lowering.h
apps/age-engine/src/codegen/action_pass_util.h
apps/age-engine/src/codegen/action_plan_binding.cpp
apps/age-engine/src/codegen/action_plan_binding.h
apps/age-engine/src/codegen/analysis_store.cpp
apps/age-engine/src/codegen/analysis_store.h
apps/age-engine/src/codegen/call_plan_resolver.cpp
apps/age-engine/src/codegen/call_plan_resolver.h
apps/age-engine/src/codegen/call_plan.h
apps/age-engine/src/codegen/diagnostic_util.h
apps/age-engine/src/codegen/flags_plan.cpp
apps/age-engine/src/codegen/flags_plan.h
apps/age-engine/src/codegen/frame_access_bridge.cpp
apps/age-engine/src/codegen/frame_access_bridge.h
apps/age-engine/src/codegen/function_codegen.cpp
apps/age-engine/src/codegen/function_codegen.h
apps/age-engine/src/codegen/function_identity.cpp
apps/age-engine/src/codegen/function_identity.h
apps/age-engine/src/codegen/function_validation.cpp
apps/age-engine/src/codegen/function_validation.h
apps/age-engine/src/codegen/generation_entry.cpp
apps/age-engine/src/codegen/generation_entry.h
apps/age-engine/src/codegen/generation_validation.cpp
apps/age-engine/src/codegen/generation_validation.h
apps/age-engine/src/codegen/helper_catalog.cpp
apps/age-engine/src/codegen/helper_catalog.h
apps/age-engine/src/codegen/import_thunks.cpp
apps/age-engine/src/codegen/import_thunks.h
apps/age-engine/src/codegen/operand_shape.cpp
apps/age-engine/src/codegen/operand_shape.h
apps/age-engine/src/codegen/out_builder.cpp
apps/age-engine/src/codegen/out_builder.h
apps/age-engine/src/codegen/out_model.h
apps/age-engine/src/codegen/out_writer.cpp
apps/age-engine/src/codegen/out_writer.h
apps/age-engine/src/codegen/pass_pipeline.cpp
apps/age-engine/src/codegen/pass_pipeline.h
apps/age-engine/src/codegen/pass_types.h
apps/age-engine/src/core/div_helper.h
apps/age-engine/src/core/mem_helper.h
apps/age-engine/src/crt/crt_route.cpp
apps/age-engine/src/crt/crt_route.h
apps/age-engine/src/eh/eh_emit_plan.cpp
apps/age-engine/src/eh/eh_emit_plan.h
apps/age-engine/src/eh/eh_metadata.cpp
apps/age-engine/src/eh/eh_metadata.h
apps/age-engine/src/eh/eh_plan_code.cpp
apps/age-engine/src/eh/eh_plans.cpp
apps/age-engine/src/eh/eh_plans.h
apps/age-engine/src/eh/eh_recognition.cpp
apps/age-engine/src/eh/eh_recognition.h
apps/age-engine/src/eh/eh_seh4_scopes.cpp
apps/age-engine/src/eh/eh_seh4_scopes.h
apps/age-engine/src/eh/eh_windows.cpp
apps/age-engine/src/eh/eh_windows.h
apps/age-engine/src/loader/entry_invoker.cpp
apps/age-engine/src/loader/entry_invoker.h
apps/age-engine/src/loader/image_map.cpp
apps/age-engine/src/loader/image_map.h
apps/age-engine/src/loader/module_roots.cpp
apps/age-engine/src/loader/module_roots.h
apps/age-engine/src/loader/product_load.cpp
apps/age-engine/src/loader/product_load.h
apps/age-engine/src/memory/arena.cpp
apps/age-engine/src/memory/arena.h
apps/age-engine/src/memory/va_manager.cpp
apps/age-engine/src/memory/va_manager.h
apps/age-engine/src/threads/frame_plan.cpp
apps/age-engine/src/threads/frame_plan.h
apps/age-engine/src/threads/guest_thread_ctx.cpp
apps/age-engine/src/threads/guest_thread_ctx.h
apps/age-engine/src/threads/host_stack_switch_arm64.S
apps/age-engine/src/threads/host_stack_switch_win64.S
apps/age-engine/src/threads/host_stack_switch.cpp
apps/age-engine/src/threads/host_stack_switch.h
apps/age-engine/src/threads/host_teb_win64.h
apps/age-engine/src/threads/run_guest_stack.cpp
apps/age-engine/src/threads/run_guest_stack.h
apps/age-engine/src/threads/stack_desc.cpp
apps/age-engine/src/threads/stack_desc.h
apps/age-engine/src/threads/thread_manager.cpp
apps/age-engine/src/threads/thread_manager.h
apps/age-engine/src/threads/thread_wait.cpp
apps/age-engine/src/threads/thread_wait.h
apps/age-engine/src/win32-shim/guest_mem.cpp
apps/age-engine/src/win32-shim/guest_mem.h
apps/age-engine/src/win32-shim/kernel32_startup_catalog.cpp
apps/age-engine/src/win32-shim/kernel32_startup_catalog.h
apps/age-engine/src/win32-shim/kernel32_startup.cpp
apps/age-engine/src/win32-shim/kernel32_startup.h
apps/age-engine/src/win32-shim/shim_model.h
apps/age-engine/src/win32-shim/shim_runtime.cpp
apps/age-engine/src/win32-shim/shim_runtime.h
apps/age-engine/src/win32-shim/time_service.cpp
apps/age-engine/src/win32-shim/time_service.h
apps/age-engine/tests/abi_inference_probe.cpp
apps/age-engine/tests/abi_root_registration_probe.cpp
apps/age-engine/tests/abi_stack_arg_holes_probe.cpp
apps/age-engine/tests/abi_table_probe.cpp
apps/age-engine/tests/action_ir_probe.cpp
apps/age-engine/tests/action_pipeline_harness.h
apps/age-engine/tests/address_taken_roots_probe.cpp
apps/age-engine/tests/arena_e1_probe.cpp
apps/age-engine/tests/cfg_emitter_characterization_probe.cpp
apps/age-engine/tests/cfg_emitter_output_patterns_probe.cpp
apps/age-engine/tests/codegen_decode_probe.cpp
apps/age-engine/tests/crt_route_probe.cpp
apps/age-engine/tests/direct_call_abi_hole_probe.cpp
apps/age-engine/tests/direct_call_codegen_probe.cpp
apps/age-engine/tests/direct_call_facts_probe.cpp
apps/age-engine/tests/direct_call_roots_probe.cpp
apps/age-engine/tests/direct_call_run_probe.cpp
apps/age-engine/tests/eh_emit_plan_probe.cpp
apps/age-engine/tests/eh_frame_facts_probe.cpp
apps/age-engine/tests/eh_metadata_probe.cpp
apps/age-engine/tests/eh_plans_code_probe.cpp
apps/age-engine/tests/eh_plans_probe.cpp
apps/age-engine/tests/eh_recognition_probe.cpp
apps/age-engine/tests/eh_seh4_scopes_probe.cpp
apps/age-engine/tests/eh_windows_probe.cpp
apps/age-engine/tests/entry_invoker_adapter.cpp
apps/age-engine/tests/entry_invoker_adapter.h
apps/age-engine/tests/entry_invoker_fixture.cpp
apps/age-engine/tests/entry_invoker_fixture.h
apps/age-engine/tests/entry_invoker_probe.cpp
apps/age-engine/tests/entry_ownership_probe.cpp
apps/age-engine/tests/entry_ownership_table_probe.cpp
apps/age-engine/tests/facts_projection_probe.cpp
apps/age-engine/tests/frame_plan_probe.cpp
apps/age-engine/tests/frameless_this_probe.cpp
apps/age-engine/tests/function_extent_probe.cpp
apps/age-engine/tests/general_write_probe.cpp
apps/age-engine/tests/generate_function_contract_probe.cpp
apps/age-engine/tests/generation_validation_probe.cpp
apps/age-engine/tests/guest_thread_ctx_probe.cpp
apps/age-engine/tests/host_stack_switch_probe_arm64.S
apps/age-engine/tests/host_stack_switch_probe_win64.S
apps/age-engine/tests/host_stack_switch_probe.cpp
apps/age-engine/tests/image_map_probe.cpp
apps/age-engine/tests/image_map_real_probe.cpp
apps/age-engine/tests/kernel32_startup_probe.cpp
apps/age-engine/tests/lst_candidates_probe.cpp
apps/age-engine/tests/m1a_flags_lowering_probe.cpp
apps/age-engine/tests/m1a_sparse_probe.cpp
apps/age-engine/tests/m1a_static_probe.cpp
apps/age-engine/tests/m1b_lowering_probe.cpp
apps/age-engine/tests/m1b_plan_call_probe.cpp
apps/age-engine/tests/m1b_regression_probe.cpp
apps/age-engine/tests/m1b_static_probe.cpp
apps/age-engine/tests/m2_availability_probe.cpp
apps/age-engine/tests/main_thread_probe.cpp
apps/age-engine/tests/mem_helper_probe.cpp
apps/age-engine/tests/module_roots_probe.cpp
apps/age-engine/tests/multi_range_probe.cpp
apps/age-engine/tests/out_model_probe.cpp
apps/age-engine/tests/pass_data_probe.cpp
apps/age-engine/tests/pe_l0a_probe.cpp
apps/age-engine/tests/product_function_binding_probe.cpp
apps/age-engine/tests/product_load_probe.cpp
apps/age-engine/tests/run_on_guest_stack_fixture.cpp
apps/age-engine/tests/run_on_guest_stack_fixture.h
apps/age-engine/tests/run_on_guest_stack_probe.cpp
apps/age-engine/tests/shim_catalog_probe.cpp
apps/age-engine/tests/stack_region_probe.cpp
apps/age-engine/tests/thread_manager_probe.cpp
apps/age-engine/tests/thread_wait_probe.cpp
apps/age-engine/tests/tls_fls_data_probe.cpp
apps/age-engine/tests/unified_analyzer_probe.cpp
apps/age-engine/tests/unified_generator_fixture.h
apps/age-engine/tests/v3_cfg_codegen_probe.cpp
apps/age-engine/tests/v3_cfg_sar_fixture.cpp
apps/age-engine/tests/v3_cfg_sar_fixture.h
apps/age-engine/tests/v3_cfg_sar_probe.cpp
apps/age-engine/tests/v5_shared_semantics_probe.cpp
apps/age-engine/tests/va_manager_probe.cpp
apps/age-engine/tools/direct_call_probe_generator.cpp
```
