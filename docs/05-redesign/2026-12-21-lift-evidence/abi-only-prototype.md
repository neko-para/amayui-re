# ABI-only prototype report (2026-12-21)

## 1. Scope and seed

- Working tree: `E:\Projects\amayui-re` (`main`), baseline commit `6a889a405c5ded8a8022be10298708d25c9bf4f2` (cleanup changes in `.tmp/lift-cleanup/report.md` are uncommitted).
- Real input asset: `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE` (read-only; SHA-256 `1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`).
- **Seed**: `WinMain@16` at EA `0x004BA890` (diagnostic label only; the tool does not use names as ABI selectors).
- **Closure**: seed + depth-1 **direct call targets** recovered from the analyzer's call-site facts. No hand-written function list. The closure contains **53 functions** (seed plus 52 direct callees). Exact list is in Appendix A.
- This is a prototype sample, not the final corpus denominator. Seed/callee names and EAs are only diagnostics.

## 2. Flow demonstrated

`PE load -> S2 direct call/jmp discovery -> function extent recovery -> hull bytes from PE -> unified analyze_function (decode + instruction facts/CFG) -> AbiFacts projection -> generic ABI inference -> typed signature / ABI facts report`

Retained code used:

- `loader::load_pe_file` (`src/loader/pe_image.cpp`)
- `analysis::discover_direct_call_jmp_targets` (`src/analysis/function_discovery.cpp`)
- `codegen::recover_function_extent` (`src/codegen/function_extent.cpp`)
- `codegen::decode_instruction` / `codegen::analyze_function` (`src/codegen/decode.cpp`, `ir.cpp`, `cfg.cpp`, `validator.cpp`)
- `codegen::abi_facts_from_analysis` (`src/codegen/analysis_projection.cpp`)
- `abi::infer_generic_abi_from_facts(..., EcxRolePolicy::AutoFromFacts, ...)` (`src/abi/abi_inference.cpp`)

Implementation: `apps/age-engine/tests/abi_only_prototype.cpp`; CMake target `age_engine_abi_prototype`; asset-gated CTest `age-engine-abi-prototype` (seed `0x004BA890`).

Per function the tool does: extent with the rest of the closure as `other_function_entries`; copy only executable raw-backed range bytes into a hull (gaps zero and never decoded); analyze with the recovered normal ranges; project `AbiFacts`; infer body-only ABI with the facts-auto ECX role selector. If analysis fails, a linear decode fallback counts instructions/direct call targets only; it does not invent ABI facts.

Call-site reporting: each analyzer `CallSiteFact` is reported with target form (`Direct`/`Register`/`Memory`), candidate argument cluster (kind/source EA/stack offset), cleanup and caller-saved writes. For `Direct` targets inside the closure, the report binds the target's body-inferred typed signature or its failure diagnostic. Indirect/register/memory calls are marked `unresolved_indirect` and are **not** statically resolved. The prototype does not implement call-site-confirmed prototypes, FFI or arbitrary-argument dispatch.

## 3. Commands and readings

```powershell
cmake --build apps/age-engine/out --target age_engine_abi_prototype --parallel 4
# success: built apps/age-engine/out/bin/age_engine_abi_prototype.exe

apps/age-engine/out/bin/age_engine_abi_prototype.exe `
  corpus/assets/age/AGE.EXE__dumped.sectfix.EXE `
  0x004BA890 `
  --json .tmp/lift-abi-prototype/abi-report.json `
  > .tmp/lift-abi-prototype/prototype-stdout.txt
# exit code 0; stderr empty

ctest --test-dir apps/age-engine/out -R 'age-engine-(cli-version|contracts|abi-prototype)$' --output-on-failure
# 3/3 passed (age-engine-cli-version, age-engine-contracts, age-engine-abi-prototype)
```

Output files:

- Machine-readable: `.tmp/lift-abi-prototype/abi-report.json` (292,597 bytes)
- Human-readable: `.tmp/lift-abi-prototype/prototype-stdout.txt` (74,783 bytes, 559 lines)
- Stderr: empty (`prototype-stderr.txt`, 0 bytes)
- Build logs: `.tmp/lift-cleanup/build-prototype.log`, `build-all-retained.log`

Stage readings:

| Stage | Reading |
|---|---|
| PE load | 8 sections, 310 imports, 1 export; image base `0x00400000`, entry RVA `0x000EDBDE` |
| S2 discovery | ok; 8012 candidates; 395,548 instructions decoded; 18 decode failures; 20,106 direct call sites; 7,716 direct jmp sites; 27,815 accepted edges; 7 rejected edges |
| Seed closure | 53 functions (seed + 52 depth-1 direct call targets) |

## 4. Seed ABI result (body-only inferred)

Seed `0x004BA890`:

- Extent: **complete**, 2 ranges `[0x004BA890, 0x004BB564)` and `[0x004BB58A, 0x004BB616)`; 905 reachable instructions; no gaps; no tail targets.
- Analysis: **ok**, 905 instructions.
- ABI inference: **ok** (body-only inferred; no call-site confirmation).

| ABI field | Reading |
|---|---|
| Typed signature (metadata rendering) | `int32_t guest_fn_004BA890(int32_t p0, int32_t p1, int32_t p2) /* body-inferred; cleanup=Callee, ret_imm=16 */` |
| Params | 3 × `I32` (4 bytes), all stack locations; `stack_off = 0, 8, 12` (read EBP slots `[ebp+8]`, `[ebp+16]`, `[ebp+20]`; holes preserved) |
| `this` | `this_unused = yes`; no ECX parameter |
| Return | `I32`, `{EAX}`, 32 bits |
| Cleanup | owner `Callee`, `ret_imm_bytes = 16`, `unique_ret = yes`, `normal_ret_count = 1` |
| Writes | `{EAX, ECX, EDX}` |
| Facts | `entry_live_in = {}`, `exit_writes = {EAX,ECX,EDX}`, `stack_base_model = EbpFrame`, `frame_unknown = no`; 3 stack-arg reads; 1 normal return; saved/restored `{EBX,ESI,EDI}`; 93 memory reads, 13 memory writes; flags read `0x000008C0`, written `0x000008C1`; 145 call sites (99 direct, 28 register, 18 memory) |

The seed result matches the previously observed real-AGE shape (3 read stack params, I32/EAX, callee cleanup 16, one normal return, this unused, writes EAX/ECX/EDX). That is a consistency observation, not product acceptance.

## 5. Closure summary and call-site bindings

| Reading | Value |
|---|---:|
| Functions in closure | 53 |
| Extent ok | 53 |
| Extent complete | 39 |
| Analysis ok | 28 |
| ABI ok (body-inferred) | 24 |
| Total decoded/analyzed instructions | 7,313 |
| Call sites (all closure functions) | 349 |
| Direct call sites | 262 |
| Indirect/register/memory call sites (unresolved) | 87 (46 register + 41 memory) |
| Direct call sites whose in-closure target ABI failed | 54 (29 unique target EAs) |
| Direct call sites targeting outside the depth-1 closure | 139 |

Seed call-site target bindings (145 total): 57 `body_inferred_signature`, 42 `target_abi_failed`, 46 `unresolved_indirect`. Direct call-site argument clusters are analyzer observations only; they are not promoted to confirmed typed-call arguments.

Full per-function ABI/facts/call-site facts are in `abi-report.json`.

## 6. Explicit failures / unsupported forms

Function-level failures (also in JSON `failures`; `call_site_target_abi_failed` entries are the call sites that point at these failed targets):

- **Extent incomplete (14)**: `0x004BC2A2` and 13 import-thunk-shaped direct targets `0x005C331E`, `0x005C3324`, `0x005C3330`, `0x005C33EA`, `0x005C341A`, `0x005C3420`, `0x005C34D4`, `0x005C34DA`, `0x005C34E0`, `0x005C34E6`, `0x005C35BB`, `0x005C365D`, `0x005C3663`; each has one `IndirectJmp` gap (the body is an indirect jmp).
- **Analysis failed (25)**:
  - `gen.op_unclassified` (5): `0x0040AEE0`, `0x0040ED40`, `0x00412290`, `0x00417800`, `0x00499290`.
  - frameless frame prologue: push neither call argument nor callee-saved save (2): `0x004350B0`, `0x00476190`.
  - legacy prefixes outside the unified table (2): `0x00478200`, `0x004E73EB`.
  - frame epilogue `only ret may follow pop ebp` (1): `0x004E8A4D`.
  - instruction form outside the unified table (1): `0x004BA310`.
  - indirect jmp form outside the accepted tail-jmp set (14): `0x004BC2A2` plus the 13 import-thunk-shaped targets above.
- **ABI inference failed (4)**:
  - `facts_ret_imm_bytes` (callee `ret 4` but inferred stack-argument bytes 0): `0x004350E0`.
  - `facts_tail_jump` (generic policy does not infer tail-jump/forwarder ABIs): `0x00454920`, `0x0048E620`, `0x0048E720`.
- **Indirect call sites (87)**: reported as `Register`/`Memory` with `target_abi = unresolved_indirect`; no object/vtable/points-to target resolution and no FFI fallback. This is the intended explicit fail-closed behavior after removing the old hardcoded WinMain vtable resolution.

The 13 `0x005C33xx` targets are direct call targets of the seed and are import-thunk-shaped; they are kept in the closure and fail explicitly rather than being silently dropped or treated as ordinary functions. A future function-discovery step should identify import/thunk tails separately.

## 7. Confirmation that no function bodies / x86-state C++ were generated

- The prototype emits only metadata and human/JSON report text. Its JSON records `generated_function_bodies: 0` and `x86_state_cxx_emitted: false`; more importantly, no emitter/codegen source is retained or linked (`age_engine_analysis` has only decoder/IR/CFG/analyzer/extent/ABI sources; no Action IR, `out_model`, `out_writer`, lowering, `pass_pipeline`, `function_codegen`, flags-plan or call-plan files).
- `age-engine` (the product entry) links only `age_engine_core`; no retained executable links an emitter.
- No x86 register-file, EFLAGS, FENV/x87/SSE state C++ is produced. The only C++ text generated by the prototype is diagnostic signature formatting (e.g. `int32_t guest_fn_004BA890(...)`), not a function body.
- The old hardcoded current-WinMain static vtable/object attribution was removed from `validator.cpp` before this run; all former indirect call sites now remain indirect facts (87 unresolved sites in the closure).

## 8. Limits of this prototype

1. ABI is **body-only inferred** from `AbiFacts`; it is not call-site-confirmed and not the final ABI acceptance.
2. Call-site argument clusters are candidate analyzer facts and are not final typed-call arguments; no call-site signature compatibility checker is implemented.
3. Indirect/register/memory call targets are deliberately not resolved; no object/vtable model, no FFI/arbitrary-arg dispatch.
4. Function discovery uses only the seed's direct call closure. Tail-jump-only, address-taken and vtable targets are not followed at this stage.
5. The analyzer still fails closed on real forms (op_unclassified, legacy prefixes, some frameless frames, indirect jmp tails, tail-jump ABI policy, ret_imm/stack-arg mismatch). These failures are reported, not worked around with x86 state.
6. No true C++ semantics emitter, flags→C++ conditions, x87/SSE/fenv/rounding/carry/overflow intrinsic-or-soft handling, typed dynamic vtable/function-pointer dispatch, host-stack/LEA/address analysis, EH/SEH, shim or runtime exists in the cleaned tree.
7. `ret_imm` inference cross-checks the inferred stack-argument area; functions with callee cleanup but no observed stack-argument reads fail explicitly (`0x004350E0`).

## 9. Next steps

1. Use the retained decoder/extent/analyzer/`AbiFacts`/ABI inference as inputs to a new true-C++ semantic emitter (not the deleted Action/out pipeline).
2. Add call-site confirmation/typed-signature checks over the analyzer facts, keeping indirect calls as dynamic typed dispatch or fail-closed, without FFI.
3. Classify import/thunk tails and tail-jump returns explicitly so they do not pollute the ABI seed closure.
4. Only then expand the seed to the P0 target set and report automatic/local-manual shares without a fixed percentage gate.

## Appendix A — exact closure entries (53)

```text
0x00401AA0, 0x00401AF0, 0x00401B40, 0x00408050, 0x004084E0, 0x0040AEE0, 0x0040B3B0, 0x0040ED40, 0x00412290, 0x00414AC0, 0x00415640, 0x00417800, 0x00418940, 0x004350B0, 0x004350E0, 0x00453870, 0x00454700, 0x00454710, 0x00454770, 0x00454920, 0x00476190, 0x00478200, 0x0048E600, 0x0048E620, 0x0048E630, 0x0048E720, 0x0048E730, 0x00496AB0, 0x00499290, 0x004B8D00, 0x004B8FC0, 0x004BA310, 0x004BA6B0, 0x004BA890, 0x004BC2A2, 0x004E73EB, 0x004E7D0D, 0x004E8A19, 0x004E8A4D, 0x004EA11D, 0x005C331E, 0x005C3324, 0x005C3330, 0x005C33EA, 0x005C341A, 0x005C3420, 0x005C34D4, 0x005C34DA, 0x005C34E0, 0x005C34E6, 0x005C35BB, 0x005C365D, 0x005C3663
```

## Appendix B — function-level failure rows (from `abi-report.json`)

```text
0x0040AEE0 analysis analyze/gen.op_unclassified[gen_instruction]: [0x0040b105] decoded instruction is not in the normalized op table
0x0040ED40 analysis analyze/gen.op_unclassified[gen_instruction]: [0x0040eed4] decoded instruction is not in the normalized op table
0x00412290 analysis analyze/gen.op_unclassified[gen_instruction]: [0x004122e5] decoded instruction is not in the normalized op table
0x00417800 analysis analyze/gen.op_unclassified[gen_instruction]: [0x00417836] decoded instruction is not in the normalized op table
0x004350B0 analysis analyze/gen.form_unsupported[frame_prologue]: [0x004350c6] push is neither a call argument nor a callee-saved save in a frameless function
0x004350E0 abi analyze/gen.abi_missing[facts_ret_imm_bytes]: Callee cleanup ret_imm 4 does not equal the stack-argument bytes 0 (max read end minus the [ebp+8] arg0 offset; the ABI cleanup is derived from the inferred stack-argument area, not guessed)
0x00454920 abi analyze/gen.abi_missing[facts_tail_jump]: AbiEvidence.normal_returns contains a tail jump; the generic CFG policy does not infer tail-jump/forwarder ABIs
0x00476190 analysis analyze/gen.form_unsupported[frame_prologue]: [0x004761a3] push is neither a call argument nor a callee-saved save in a frameless function
0x00478200 analysis analyze/gen.form_unsupported[gen_instruction]: [0x00478222] legacy prefixes other than the fs segment override on fs:[0] moves, the 16-bit register test, and the rep prefix on stosd are outside the unified table
0x0048E620 abi analyze/gen.abi_missing[facts_tail_jump]: AbiEvidence.normal_returns contains a tail jump; the generic CFG policy does not infer tail-jump/forwarder ABIs
0x0048E720 abi analyze/gen.abi_missing[facts_tail_jump]: AbiEvidence.normal_returns contains a tail jump; the generic CFG policy does not infer tail-jump/forwarder ABIs
0x00499290 analysis analyze/gen.op_unclassified[gen_instruction]: [0x004994b9] decoded instruction is not in the normalized op table
0x004BA310 analysis analyze/gen.form_unsupported[gen_instruction]: [0x004ba348] instruction form is outside the unified table
0x004BC2A2 extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x004BC2A2
0x004BC2A2 analysis analyze/gen.form_unsupported[gen_instruction]: [0x004bc2a2] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x004E73EB analysis analyze/gen.form_unsupported[gen_instruction]: [0x004e73f3] legacy prefixes other than the fs segment override on fs:[0] moves, the 16-bit register test, and the rep prefix on stosd are outside the unified table
0x004E8A4D analysis analyze/gen.form_unsupported[frame_epilogue]: [0x004e8a53] only ret may follow pop ebp
0x005C331E extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C331E
0x005C331E analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c331e] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C3324 extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C3324
0x005C3324 analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c3324] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C3330 extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C3330
0x005C3330 analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c3330] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C33EA extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C33EA
0x005C33EA analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c33ea] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C341A extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C341A
0x005C341A analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c341a] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C3420 extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C3420
0x005C3420 analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c3420] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C34D4 extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C34D4
0x005C34D4 analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c34d4] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C34DA extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C34DA
0x005C34DA analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c34da] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C34E0 extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C34E0
0x005C34E0 analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c34e0] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C34E6 extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C34E6
0x005C34E6 analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c34e6] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C35BB extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C35BB
0x005C35BB analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c35bb] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C365D extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C365D
0x005C365D analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c365d] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
0x005C3663 extent_incomplete extent incomplete; gaps=1; IndirectJmp@0x005C3663
0x005C3663 analysis analyze/gen.form_unsupported[gen_instruction]: [0x005c3663] only a direct near jmp or an indirect-register tail jmp is accepted; other indirect jmp forms are outside the table
```
