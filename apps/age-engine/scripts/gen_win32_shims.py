#!/usr/bin/env python3
"""Generate the age-engine Win32 shim skeleton.

Inputs:
  apps/age-engine/abi/import-contracts.tsv              310-slot frozen import contracts
  apps/age-engine/shim/contracts/win32-overrides.tsv    metadata for non-ok slots

Outputs (deterministic, LF, sorted by slot EA, no timestamps/absolute paths):
  apps/age-engine/shim/generated/win32_shims.hpp
  apps/age-engine/shim/generated/win32_shim_catalog.inc
  apps/age-engine/shim/generated/manifest.tsv

Usage:
  python apps/age-engine/scripts/gen_win32_shims.py --write
  python apps/age-engine/scripts/gen_win32_shims.py --check
  python apps/age-engine/scripts/gen_win32_shims.py --selftest

Design:
  * An `ok` slot gets a two-layer skeleton:
      - machine boundary `age::generated::rt::shim_<ApiName>` (flat uint32_t
        parameters and return; calls current_thread() and forwards);
      - semantic declaration
        `age::runtime::win32::<dll>::<ApiName>(ThreadCtx&, ...)`.
  * Non-ok slots, and any slot explicitly marked `manual_trap`, get a loud trap
    placeholder that prints a diagnostic and aborts.  It never returns 0.
  * Both layers use flat uint32_t words; the original WinAPI prototype is kept
    as a comment above each wrapper (the generator does not invent C types).
  * Names come from the import key (ordinals -> ordinal_NNNN).  Sanitized
    duplicates get the slot EA appended; the result is unique and deterministic.
"""

from __future__ import annotations

import argparse
import re
import sys
import tempfile
from collections import Counter
from dataclasses import dataclass
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_CONTRACTS = REPO_ROOT / "apps" / "age-engine" / "abi" / "import-contracts.tsv"
DEFAULT_OVERRIDES = (
    REPO_ROOT / "apps" / "age-engine" / "shim" / "contracts" / "win32-overrides.tsv"
)
DEFAULT_OUT_DIR = REPO_ROOT / "apps" / "age-engine" / "shim" / "generated"

CONTRACT_COLUMNS = (
    "slot_ea",
    "dll",
    "import_key",
    "listing_name",
    "proto_conv",
    "proto_nargs",
    "varargs",
    "stack_slots",
    "status",
    "prototype",
)
OVERRIDE_COLUMNS = (
    "slot_ea",
    "dll",
    "import_key",
    "contract_status",
    "disposition",
    "reason",
)
OUTPUT_NAMES = ("win32_shims.hpp", "win32_shim_catalog.inc", "manifest.tsv")

STATUSES = frozenset(
    {
        "ok",
        "no_prototype",
        "parse_error",
        "label_mismatch",
        "varargs",
        "non_stdcall",
        "wide_or_aggregate",
        "too_many_args",
    }
)
ALLOWED_DISPOSITIONS = frozenset({"manual_trap"})

CPP_KEYWORDS = frozenset(
    """
    alignas alignof and and_eq asm auto bitand bitor bool break case catch char
    char8_t char16_t char32_t class compl concept const consteval constexpr
    constinit const_cast continue co_await co_return co_yield decltype default
    delete do double dynamic_cast else enum explicit export extern false float
    for friend goto if inline int long mutable namespace new noexcept not not_eq
    nullptr operator or or_eq private protected public register reinterpret_cast
    requires return short signed sizeof static static_assert static_cast struct
    switch template this thread_local throw true try typedef typeid typename
    union unsigned using virtual void volatile wchar_t while xor xor_eq
    """.split()
)

PROTOTYPE_RE = re.compile(
    r"^(?P<ret>.*?)\s*\(\s*(?P<conv>__[A-Za-z_][A-Za-z0-9_]*)"
    r"(?P<attrs>(?:\s+[A-Za-z_][A-Za-z0-9_]*)*)\s*\*\s*"
    r"(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*\)\s*\((?P<params>.*)\)\s*$"
)


class ContractError(ValueError):
    """A malformed input table or an inconsistent override."""


@dataclass(frozen=True)
class PrototypeInfo:
    return_type: str
    convention: str
    decl_name: str
    params: tuple[str, ...]


@dataclass(frozen=True)
class ContractRow:
    slot_ea: int
    dll: str
    import_key: str
    listing_name: str
    proto_conv: str
    proto_nargs: int | None
    varargs: int | None
    stack_slots: int | None
    status: str
    prototype: str
    proto: PrototypeInfo | None


@dataclass(frozen=True)
class OverrideRow:
    slot_ea: int
    dll: str
    import_key: str
    contract_status: str
    disposition: str
    reason: str


@dataclass(frozen=True)
class ShimEntry:
    slot_ea: int
    dll: str
    dll_ns: str
    import_key: str
    listing_name: str
    contract_status: str
    disposition: str
    reason: str
    cpp_name: str
    prototype: str
    is_trap: bool
    params: tuple[str, ...]
    return_type: str
    decl_name: str


# ---------------------------------------------------------------------------
# Parsing
# ---------------------------------------------------------------------------


def _parse_tsv(text: str, columns: tuple[str, ...], label: str) -> list[dict[str, str]]:
    if text.startswith("\ufeff"):
        text = text[1:]
    header: tuple[str, ...] | None = None
    rows: list[dict[str, str]] = []
    for lineno, raw in enumerate(text.splitlines(), 1):
        if not raw.strip() or raw.lstrip().startswith("#"):
            continue
        fields = raw.split("\t")
        if header is None:
            header = tuple(fields)
            if header != columns:
                raise ContractError("%s:%d: unexpected header: %r" % (label, lineno, fields))
            continue
        if len(fields) != len(columns):
            raise ContractError(
                "%s:%d: expected %d columns, got %d"
                % (label, lineno, len(columns), len(fields))
            )
        rows.append(dict(zip(columns, fields)))
    if header is None:
        raise ContractError("%s: missing header" % label)
    return rows


def _parse_slot(value: str, label: str) -> int:
    try:
        slot = int(value, 16)
    except ValueError:
        raise ContractError("%s: invalid slot_ea %r" % (label, value)) from None
    if slot < 0 or slot > 0xFFFFFFFF:
        raise ContractError("%s: slot_ea out of range %r" % (label, value))
    return slot


def _opt_int(value: str, label: str) -> int | None:
    if value == "-":
        return None
    try:
        parsed = int(value, 10)
    except ValueError:
        raise ContractError("%s: expected integer or '-', got %r" % (label, value)) from None
    if parsed < 0:
        raise ContractError("%s: negative value %r" % (label, value))
    return parsed


def _split_params(text: str) -> tuple[str, ...]:
    text = text.strip()
    if text == "" or text == "void":
        return ()
    params: list[str] = []
    start = 0
    depth = 0
    for index, char in enumerate(text):
        if char in "([{":
            depth += 1
        elif char in ")]}":
            depth -= 1
            if depth < 0:
                raise ContractError("prototype: unbalanced parameter delimiters")
        elif char == "," and depth == 0:
            param = text[start:index].strip()
            if not param:
                raise ContractError("prototype: empty parameter")
            params.append(param)
            start = index + 1
    if depth != 0:
        raise ContractError("prototype: unbalanced parameter delimiters")
    last = text[start:].strip()
    if not last:
        raise ContractError("prototype: trailing comma")
    params.append(last)
    if any(param == "void" for param in params):
        raise ContractError("prototype: void mixed with parameters")
    return tuple(params)


def parse_prototype(text: str) -> PrototypeInfo:
    match = PROTOTYPE_RE.match(text)
    if match is None:
        raise ContractError("prototype: cannot parse %r" % text)
    return PrototypeInfo(
        return_type=match.group("ret").strip(),
        convention=match.group("conv"),
        decl_name=match.group("name"),
        params=_split_params(match.group("params")),
    )


def parse_contracts(text: str) -> list[ContractRow]:
    raw_rows = _parse_tsv(text, CONTRACT_COLUMNS, "import-contracts")
    rows: list[ContractRow] = []
    seen: set[int] = set()
    for index, raw in enumerate(raw_rows, 2):
        label = "import-contracts row %d" % index
        slot = _parse_slot(raw["slot_ea"], label)
        if slot in seen:
            raise ContractError("%s: duplicate slot_ea 0x%08X" % (label, slot))
        seen.add(slot)
        status = raw["status"]
        if status not in STATUSES:
            raise ContractError("%s: unknown status %r" % (label, status))
        proto_nargs = _opt_int(raw["proto_nargs"], label + " proto_nargs")
        varargs = _opt_int(raw["varargs"], label + " varargs")
        stack_slots = _opt_int(raw["stack_slots"], label + " stack_slots")
        prototype = raw["prototype"]
        if any(char in prototype for char in "\t\r\n"):
            raise ContractError("%s: prototype contains a control delimiter" % label)
        proto: PrototypeInfo | None = None
        if status == "ok":
            if raw["proto_conv"] != "__stdcall":
                raise ContractError("%s: ok slot must be __stdcall" % label)
            if varargs != 0:
                raise ContractError("%s: ok slot must not be varargs" % label)
            if proto_nargs is None or stack_slots is None:
                raise ContractError("%s: ok slot needs numeric proto_nargs/stack_slots" % label)
            if stack_slots != proto_nargs:
                raise ContractError("%s: ok slot stack_slots != proto_nargs" % label)
            try:
                proto = parse_prototype(prototype)
            except ContractError as error:
                raise ContractError("slot 0x%08X: %s" % (slot, error)) from None
            if proto.convention != "__stdcall":
                raise ContractError("%s: ok slot prototype convention mismatch" % label)
            if len(proto.params) != proto_nargs:
                raise ContractError(
                    "%s: ok slot prototype has %d params, proto_nargs=%d"
                    % (label, len(proto.params), proto_nargs)
                )
            import_key = raw["import_key"]
            if import_key.startswith("#"):
                if not re.fullmatch(r"#[0-9]+", import_key):
                    raise ContractError("%s: bad ordinal import_key %r" % (label, import_key))
                expected_name = raw["listing_name"]
            else:
                expected_name = import_key
            if expected_name not in ("", "-") and proto.decl_name != expected_name:
                raise ContractError(
                    "%s: prototype declaration %r does not match %r"
                    % (label, proto.decl_name, expected_name)
                )
        rows.append(
            ContractRow(
                slot_ea=slot,
                dll=raw["dll"],
                import_key=raw["import_key"],
                listing_name=raw["listing_name"],
                proto_conv=raw["proto_conv"],
                proto_nargs=proto_nargs,
                varargs=varargs,
                stack_slots=stack_slots,
                status=status,
                prototype=prototype,
                proto=proto,
            )
        )
    rows.sort(key=lambda row: row.slot_ea)
    return rows


def parse_overrides(text: str) -> dict[int, OverrideRow]:
    raw_rows = _parse_tsv(text, OVERRIDE_COLUMNS, "win32-overrides")
    result: dict[int, OverrideRow] = {}
    for index, raw in enumerate(raw_rows, 2):
        label = "win32-overrides row %d" % index
        slot = _parse_slot(raw["slot_ea"], label)
        if slot in result:
            raise ContractError("%s: duplicate slot_ea 0x%08X" % (label, slot))
        disposition = raw["disposition"]
        if disposition not in ALLOWED_DISPOSITIONS:
            raise ContractError("%s: unknown disposition %r" % (label, disposition))
        reason = raw["reason"].strip()
        if not reason:
            raise ContractError("%s: empty reason" % label)
        if any(char in reason for char in "\t\r\n"):
            raise ContractError("%s: reason contains a control delimiter" % label)
        result[slot] = OverrideRow(
            slot_ea=slot,
            dll=raw["dll"],
            import_key=raw["import_key"],
            contract_status=raw["contract_status"],
            disposition=disposition,
            reason=reason,
        )
    return result


# ---------------------------------------------------------------------------
# Naming
# ---------------------------------------------------------------------------


def sanitize_identifier(raw: str, fallback: str) -> str:
    text = re.sub(r"[^A-Za-z0-9_]", "_", raw)
    if not text:
        text = fallback
    if text[0].isdigit():
        text = "_" + text
    if text in CPP_KEYWORDS:
        text += "_"
    return text


def base_api_name(import_key: str) -> str:
    if import_key.startswith("#"):
        return "ordinal_%04d" % int(import_key[1:])
    return sanitize_identifier(import_key, "api")


def dll_namespace(dll: str) -> str:
    stem = dll
    if stem.lower().endswith(".dll"):
        stem = stem[:-4]
    return sanitize_identifier(stem.lower(), "dll")


def assign_cpp_names(rows: list[ContractRow]) -> dict[int, str]:
    bases = {row.slot_ea: base_api_name(row.import_key) for row in rows}
    counts = Counter(bases.values())
    used: set[str] = set()
    result: dict[int, str] = {}
    for row in sorted(rows, key=lambda item: item.slot_ea):
        base = bases[row.slot_ea]
        candidate = "%s_%08x" % (base, row.slot_ea) if counts[base] > 1 else base
        while candidate in used:
            candidate += "_%08x" % row.slot_ea
        used.add(candidate)
        result[row.slot_ea] = candidate
    return result


def _dll_namespaces(rows: list[ContractRow]) -> dict[str, str]:
    namespaces: dict[str, str] = {}
    owners: dict[str, str] = {}
    for row in rows:
        namespace = dll_namespace(row.dll)
        owner = owners.get(namespace)
        if owner is not None and owner.lower() != row.dll.lower():
            raise ContractError(
                "DLL namespaces collide: %r and %r -> %r" % (owner, row.dll, namespace)
            )
        owners[namespace] = row.dll
        namespaces[row.dll] = namespace
    return namespaces


# ---------------------------------------------------------------------------
# Plan + render
# ---------------------------------------------------------------------------


def build_plan(
    contracts: list[ContractRow], overrides: dict[int, OverrideRow]
) -> list[ShimEntry]:
    by_slot = {row.slot_ea: row for row in contracts}
    for slot, override in overrides.items():
        row = by_slot.get(slot)
        if row is None:
            raise ContractError("override references unknown slot 0x%08X" % slot)
        if override.dll != row.dll:
            raise ContractError("override slot 0x%08X: dll mismatch" % slot)
        if override.import_key != row.import_key:
            raise ContractError("override slot 0x%08X: import_key mismatch" % slot)
        if override.contract_status != row.status:
            raise ContractError("override slot 0x%08X: contract_status mismatch" % slot)
    namespaces = _dll_namespaces(contracts)
    names = assign_cpp_names(contracts)
    entries: list[ShimEntry] = []
    for row in sorted(contracts, key=lambda item: item.slot_ea):
        override = overrides.get(row.slot_ea)
        if override is not None:
            is_trap = True
            disposition = override.disposition
            reason = override.reason
        elif row.status == "ok":
            is_trap = False
            disposition = "semantic"
            reason = ""
        else:
            is_trap = True
            disposition = "auto_trap"
            reason = "contract status=%s; no manual override" % row.status
        proto = row.proto
        entries.append(
            ShimEntry(
                slot_ea=row.slot_ea,
                dll=row.dll,
                dll_ns=namespaces[row.dll],
                import_key=row.import_key,
                listing_name=row.listing_name,
                contract_status=row.status,
                disposition=disposition,
                reason=reason,
                cpp_name=names[row.slot_ea],
                prototype=row.prototype,
                is_trap=is_trap,
                params=proto.params if proto is not None else (),
                return_type=proto.return_type if proto is not None else "",
                decl_name=proto.decl_name if proto is not None else "",
            )
        )
    return entries


def cpp_string(text: str) -> str:
    pieces = ['"']
    for char in text:
        if char == "\\":
            pieces.append("\\\\")
        elif char == '"':
            pieces.append('\\"')
        elif char == "\n":
            pieces.append("\\n")
        elif char == "\r":
            pieces.append("\\r")
        elif char == "\t":
            pieces.append("\\t")
        elif 32 <= ord(char) <= 126:
            pieces.append(char)
        else:
            pieces.append("\\%03o" % (ord(char) & 0xFF))
    pieces.append('"')
    return "".join(pieces)


def render_header(entries: list[ShimEntry]) -> str:
    lines: list[str] = [
        "// Generated by apps/age-engine/scripts/gen_win32_shims.py --write.",
        "// DO NOT EDIT. Re-run the generator; --check verifies byte identity.",
        "//",
        "// Inputs (repo-relative):",
        "//   apps/age-engine/abi/import-contracts.tsv",
        "//   apps/age-engine/shim/contracts/win32-overrides.tsv",
        "//",
        "// Two layers:",
        "//   age::runtime::win32::<dll>::<ApiName>(ThreadCtx&, uint32_t...)  semantic layer",
        "//   age::generated::rt::shim_<ApiName>(uint32_t...)                 machine boundary",
        "// Both layers are flat uint32_t; the original WinAPI prototype is kept in",
        "// the comment above each wrapper. Machine wrappers bind the calling guest",
        "// thread through age::runtime::current_thread(); an unbound thread aborts.",
        "// Non-ok or manual_trap slots are loud traps: they print a diagnostic and",
        "// abort, never return 0.",
        "#pragma once",
        "",
        "#include <cstdint>",
        "#include <cstdio>",
        "#include <cstdlib>",
        "",
        '#include "../../src/runtime/os_state.h"',
        "",
        "namespace age::generated::rt {",
        "namespace detail {",
        "",
        "[[noreturn]] inline void trap_win32_shim(std::uint32_t slot_ea, const char* dll,",
        "                                         const char* import_key, const char* symbol,",
        "                                         const char* contract_status,",
        "                                         const char* disposition,",
        "                                         const char* reason) {",
        "    std::fprintf(stderr,",
        '                 "age-engine win32 shim trap: slot=0x%08X dll=%s import=%s symbol=%s "',
        '                 "contract=%s disposition=%s reason=%s\\n",',
        "                 static_cast<unsigned int>(slot_ea), dll, import_key, symbol,",
        "                 contract_status, disposition, reason);",
        "    std::fflush(stderr);",
        "    std::abort();",
        "}",
        "",
        "}  // namespace detail",
        "}  // namespace age::generated::rt",
        "",
        "// ---- semantic layer declarations (one namespace per DLL) ----",
        "",
    ]
    by_dll: dict[str, list[ShimEntry]] = {}
    for entry in entries:
        if not entry.is_trap:
            by_dll.setdefault(entry.dll_ns, []).append(entry)
    for namespace in sorted(by_dll):
        group = by_dll[namespace]
        lines.append("// %s -> age::runtime::win32::%s" % (group[0].dll, namespace))
        lines.append("namespace age::runtime::win32::%s {" % namespace)
        lines.append("")
        for entry in group:
            lines.append(
                "// slot=0x%08X import=%s decl=%s"
                % (entry.slot_ea, entry.import_key, entry.decl_name)
            )
            lines.append("// WinAPI: %s" % entry.prototype)
            params = ["ThreadCtx& thread"]
            params.extend(
                "std::uint32_t arg%d" % index for index in range(len(entry.params))
            )
            lines.append("std::uint32_t %s(%s);" % (entry.cpp_name, ", ".join(params)))
            lines.append("")
        lines.append("}  // namespace age::runtime::win32::%s" % namespace)
        lines.append("")
    lines.extend(
        [
            "// ---- machine boundary (flat uint32_t words, sorted by slot EA) ----",
            "",
            "namespace age::generated::rt {",
            "",
        ]
    )
    for entry in entries:
        lines.append(
            "// slot=0x%08X dll=%s import=%s contract=%s disposition=%s"
            % (
                entry.slot_ea,
                entry.dll,
                entry.import_key,
                entry.contract_status,
                entry.disposition,
            )
        )
        if entry.prototype:
            lines.append("// WinAPI: %s" % entry.prototype)
        else:
            lines.append("// WinAPI: (no prototype in import-contracts.tsv)")
        if entry.is_trap:
            lines.append("// TRAP reason: %s" % entry.reason)
            lines.append("[[noreturn]] inline std::uint32_t shim_%s(...) {" % entry.cpp_name)
            call_args = ", ".join(
                [
                    "0x%08Xu" % entry.slot_ea,
                    cpp_string(entry.dll),
                    cpp_string(entry.import_key),
                    cpp_string(entry.cpp_name),
                    cpp_string(entry.contract_status),
                    cpp_string(entry.disposition),
                    cpp_string(entry.reason),
                ]
            )
            lines.append(
                "    ::age::generated::rt::detail::trap_win32_shim(%s);" % call_args
            )
            lines.append("}")
        else:
            params = ", ".join(
                "std::uint32_t arg%d" % index for index in range(len(entry.params))
            )
            lines.append("inline std::uint32_t shim_%s(%s) {" % (entry.cpp_name, params))
            call_args = ["::age::runtime::current_thread()"]
            call_args.extend("arg%d" % index for index in range(len(entry.params)))
            lines.append(
                "    return ::age::runtime::win32::%s::%s(%s);"
                % (entry.dll_ns, entry.cpp_name, ", ".join(call_args))
            )
            lines.append("}")
        lines.append("")
    lines.append("}  // namespace age::generated::rt")
    return "\n".join(lines) + "\n"


def render_catalog(entries: list[ShimEntry]) -> str:
    lines: list[str] = [
        "// Generated by apps/age-engine/scripts/gen_win32_shims.py --write.",
        "// DO NOT EDIT. X-macro catalog of every PE import slot, sorted by slot EA.",
        "//",
        "// Usage:",
        "//   #define AGE_WIN32_SHIM(slot_ea, dll_ns, import_key, cpp_name, kind, reason) ...",
        '//   #include "win32_shim_catalog.inc"',
        "//   #undef AGE_WIN32_SHIM",
        "//",
        "// slot_ea    uint32_t literal: PE IAT slot EA",
        "// dll_ns     identifier of the semantic-layer DLL namespace",
        '// import_key string literal: PE import name, or "#N" for an ordinal',
        "// cpp_name   C++ identifier; machine symbol is age::generated::rt::shim_<cpp_name>",
        "// kind       AGE_WIN32_SHIM_SEMANTIC or AGE_WIN32_SHIM_TRAP",
        '// reason     string literal: "" for semantic, trap reason otherwise',
        "",
    ]
    for entry in entries:
        kind = "AGE_WIN32_SHIM_TRAP" if entry.is_trap else "AGE_WIN32_SHIM_SEMANTIC"
        reason = cpp_string(entry.reason if entry.is_trap else "")
        lines.append(
            "AGE_WIN32_SHIM(0x%08Xu, %s, %s, %s, %s, %s)"
            % (
                entry.slot_ea,
                entry.dll_ns,
                cpp_string(entry.import_key),
                entry.cpp_name,
                kind,
                reason,
            )
        )
    return "\n".join(lines) + "\n"


def render_manifest(entries: list[ShimEntry]) -> str:
    columns = (
        "slot_ea",
        "dll",
        "dll_ns",
        "import_key",
        "listing_name",
        "contract_status",
        "disposition",
        "cpp_name",
        "machine_symbol",
        "semantic_symbol",
        "prototype",
        "reason",
    )
    lines: list[str] = [
        "# age-win32-shim-manifest v1",
        "# generated by apps/age-engine/scripts/gen_win32_shims.py --write; do not edit.",
        "# columns: " + "\t".join(columns),
        "\t".join(columns),
    ]
    for entry in entries:
        machine_symbol = "age::generated::rt::shim_%s" % entry.cpp_name
        semantic_symbol = (
            "-"
            if entry.is_trap
            else "age::runtime::win32::%s::%s" % (entry.dll_ns, entry.cpp_name)
        )
        fields = (
            "0x%08X" % entry.slot_ea,
            entry.dll,
            entry.dll_ns,
            entry.import_key,
            entry.listing_name or "-",
            entry.contract_status,
            entry.disposition,
            entry.cpp_name,
            machine_symbol,
            semantic_symbol,
            entry.prototype or "-",
            entry.reason if entry.is_trap else "-",
        )
        lines.append("\t".join(fields))
    return "\n".join(lines) + "\n"


def compute_stats(entries: list[ShimEntry], override_count: int) -> dict[str, object]:
    status_counts = Counter(entry.contract_status for entry in entries)
    statuses = ",".join(
        "%s:%d" % (status, count)
        for status, count in sorted(status_counts.items())
        if status != "ok"
    )
    return {
        "slots": len(entries),
        "ok": status_counts.get("ok", 0),
        "non_ok": len(entries) - status_counts.get("ok", 0),
        "semantic": sum(1 for entry in entries if not entry.is_trap),
        "traps": sum(1 for entry in entries if entry.is_trap),
        "manual_trap": sum(1 for entry in entries if entry.disposition == "manual_trap"),
        "auto_trap": sum(1 for entry in entries if entry.disposition == "auto_trap"),
        "overrides": override_count,
        "dlls": len({entry.dll for entry in entries}),
        "non_ok_statuses": statuses or "-",
    }


def generate(contracts_text: str, overrides_text: str) -> tuple[dict[str, str], dict[str, object]]:
    contracts = parse_contracts(contracts_text)
    overrides = parse_overrides(overrides_text)
    entries = build_plan(contracts, overrides)
    outputs = {
        "win32_shims.hpp": render_header(entries),
        "win32_shim_catalog.inc": render_catalog(entries),
        "manifest.tsv": render_manifest(entries),
    }
    for name, text in outputs.items():
        if "\r" in text:
            raise ContractError("internal error: CR byte in generated %s" % name)
    return outputs, compute_stats(entries, len(overrides))


def stats_line(stats: dict[str, object]) -> str:
    return (
        "slots={slots} ok={ok} non_ok={non_ok} semantic={semantic} traps={traps} "
        "manual_trap={manual_trap} auto_trap={auto_trap} overrides={overrides} "
        "dlls={dlls} non_ok_statuses={non_ok_statuses}"
    ).format(**stats)


def write_outputs(out_dir: Path, outputs: dict[str, str]) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    for name in OUTPUT_NAMES:
        (out_dir / name).write_bytes(outputs[name].encode("utf-8"))


def check_outputs(out_dir: Path, outputs: dict[str, str]) -> list[str]:
    problems: list[str] = []
    for name in OUTPUT_NAMES:
        path = out_dir / name
        if not path.is_file():
            problems.append("missing: %s" % name)
            continue
        actual = path.read_bytes()
        expected = outputs[name].encode("utf-8")
        if actual != expected:
            problems.append(
                "differs: %s (actual %d bytes, expected %d bytes)"
                % (name, len(actual), len(expected))
            )
    return problems


# ---------------------------------------------------------------------------
# Selftest
# ---------------------------------------------------------------------------


def selftest() -> int:
    checks = 0

    def expect(condition: object, label: str) -> None:
        nonlocal checks
        checks += 1
        if not condition:
            raise AssertionError("selftest failed: " + label)

    def expect_raises(function, label: str) -> None:
        nonlocal checks
        checks += 1
        try:
            function()
        except ContractError:
            return
        raise AssertionError("selftest failed (expected ContractError): " + label)

    def contract_row(
        slot: int,
        dll: str,
        import_key: str,
        listing_name: str,
        conv: str,
        nargs: object,
        varargs: object,
        stack_slots: object,
        status: str,
        prototype: str,
    ) -> str:
        return "\t".join(
            [
                "0x%08X" % slot,
                dll,
                import_key,
                listing_name,
                conv,
                str(nargs),
                str(varargs),
                str(stack_slots),
                status,
                prototype,
            ]
        )

    # Primitive helpers.
    expect(sanitize_identifier("A-B", "x") == "A_B", "sanitize replaces punctuation")
    expect(sanitize_identifier("1Foo", "x") == "_1Foo", "sanitize prefixes leading digit")
    expect(sanitize_identifier("delete", "x") == "delete_", "sanitize escapes keyword")
    expect(sanitize_identifier("", "fallback") == "fallback", "sanitize empty fallback")
    expect(base_api_name("#8") == "ordinal_0008", "ordinal naming")
    expect(dll_namespace("KERNEL32.dll") == "kernel32", "dll namespace kernel32")
    expect(dll_namespace("MFPlat.DLL") == "mfplat", "dll namespace mfplat")
    expect(cpp_string('a"b\\c') == '"a\\"b\\\\c"', "cpp string escaping")

    # Prototype shapes.
    info = parse_prototype("int (__stdcall *Foo)(int a, const char *b)")
    expect(info.return_type == "int" and info.decl_name == "Foo", "prototype ret/name")
    expect(len(info.params) == 2, "prototype two params")
    info = parse_prototype("void (__stdcall __noreturn *ExitProcess)(UINT uExitCode)")
    expect(info.decl_name == "ExitProcess" and len(info.params) == 1, "__noreturn attr")
    info = parse_prototype("int (__stdcall *EnumFoo)(int (*cb)(int, int), void *ctx)")
    expect(len(info.params) == 2, "nested function-pointer comma protected")
    info = parse_prototype("void (__stdcall *Zero)()")
    expect(info.params == (), "() is zero params")
    info = parse_prototype("void (__stdcall *ZeroVoid)(void)")
    expect(info.params == (), "(void) is zero params")
    expect_raises(lambda: parse_prototype("int (__stdcall *Bad)(int,)"), "trailing comma")
    expect_raises(lambda: parse_prototype("int (__stdcall *Bad)(int,,)"), "empty param")
    expect_raises(lambda: parse_prototype("int (__stdcall *Bad)(void, int)"), "void mixed")
    expect_raises(lambda: parse_prototype("int (__stdcall *Bad)(int"), "unclosed param list")

    # Synthetic contracts covering ok, ordinal, attrs, nested parens, collisions,
    # and the three non-ok statuses present in the real table.
    rows = [
        contract_row(
            0x1000,
            "KERNEL32.dll",
            "GetLastError",
            "GetLastError",
            "__stdcall",
            0,
            0,
            0,
            "ok",
            "DWORD (__stdcall *GetLastError)()",
        ),
        contract_row(
            0x1004,
            "KERNEL32.dll",
            "Foo",
            "Foo",
            "__stdcall",
            2,
            0,
            2,
            "ok",
            "int (__stdcall *Foo)(int a, const char *b)",
        ),
        contract_row(
            0x1008,
            "KERNEL32.dll",
            "ExitProcess",
            "ExitProcess",
            "__stdcall",
            1,
            0,
            1,
            "ok",
            "void (__stdcall __noreturn *ExitProcess)(UINT uExitCode)",
        ),
        contract_row(
            0x100C,
            "OLEAUT32.dll",
            "#8",
            "VariantInit",
            "__stdcall",
            1,
            0,
            1,
            "ok",
            "void (__stdcall *VariantInit)(VARIANTARG *pvarg)",
        ),
        contract_row(
            0x1010,
            "d3dx9_43.dll",
            "D3DXThing",
            "D3DXThing",
            "-",
            "-",
            "-",
            "-",
            "no_prototype",
            "",
        ),
        contract_row(
            0x1014,
            "USER32.dll",
            "wsprintfA",
            "wsprintfA",
            "-",
            2,
            1,
            "-",
            "varargs",
            "int (*wsprintfA)(_DWORD, const char *, ...)",
        ),
        contract_row(
            0x1018,
            "KERNEL32.dll",
            "SetFilePointerEx",
            "SetFilePointerEx",
            "__stdcall",
            4,
            0,
            "-",
            "wide_or_aggregate",
            "BOOL (__stdcall *SetFilePointerEx)(HANDLE hFile, LARGE_INTEGER liDistanceToMove, PLARGE_INTEGER lpNewFilePointer, DWORD dwMoveMethod)",
        ),
        contract_row(
            0x101C,
            "OTHER.dll",
            "Foo",
            "Foo",
            "__stdcall",
            1,
            0,
            1,
            "ok",
            "int (__stdcall *Foo)(int x)",
        ),
        contract_row(
            0x1020,
            "USER32.dll",
            "EnumFoo",
            "EnumFoo",
            "__stdcall",
            2,
            0,
            2,
            "ok",
            "int (__stdcall *EnumFoo)(int (*cb)(int, int), void *ctx)",
        ),
    ]
    contracts_text = "\n".join(
        ["# synthetic contracts", "\t".join(CONTRACT_COLUMNS)] + rows
    ) + "\n"
    override_text = "\n".join(
        [
            "# synthetic overrides",
            "\t".join(OVERRIDE_COLUMNS),
            "0x00001010\td3dx9_43.dll\tD3DXThing\tno_prototype\tmanual_trap\tno prototype: manual trap placeholder",
        ]
    ) + "\n"

    outputs, stats = generate(contracts_text, override_text)
    expect(set(outputs) == set(OUTPUT_NAMES), "all output names present")
    expect(stats["slots"] == 9 and stats["ok"] == 6 and stats["non_ok"] == 3, "slot stats")
    expect(stats["semantic"] == 6 and stats["traps"] == 3, "semantic/trap stats")
    expect(stats["manual_trap"] == 1 and stats["auto_trap"] == 2, "trap disposition stats")
    expect(stats["dlls"] == 5, "dll stats")
    for name, text in outputs.items():
        expect(text.endswith("\n"), name + " ends with LF")
        expect("\r" not in text, name + " has no CR")
        expect(re.search(r"[A-Za-z]:[\\/]", text) is None, name + " has no absolute path")
        expect(re.search(r"20[0-9]{2}-[0-9]{2}-[0-9]{2}", text) is None, name + " has no date")

    header = outputs["win32_shims.hpp"]
    expect("namespace age::runtime::win32::kernel32 {" in header, "semantic namespace")
    expect("std::uint32_t GetLastError(ThreadCtx& thread);" in header, "zero-arg semantic decl")
    expect("inline std::uint32_t shim_GetLastError() {" in header, "zero-arg machine wrapper")
    expect(
        "return ::age::runtime::win32::kernel32::GetLastError(::age::runtime::current_thread());"
        in header,
        "machine wrapper binds current_thread()",
    )
    expect("shim_Foo_00001004" in header and "shim_Foo_0000101c" in header, "collision suffix")
    expect("inline std::uint32_t shim_Foo(" not in header, "no unsuffixed colliding Foo")
    expect("shim_ordinal_0008" in header, "ordinal machine symbol")
    expect("age::runtime::win32::oleaut32::ordinal_0008" in header, "ordinal semantic symbol")
    expect("__stdcall __noreturn *ExitProcess" in header, "original prototype comment kept")
    expect(
        "inline std::uint32_t shim_EnumFoo(std::uint32_t arg0, std::uint32_t arg1) {"
        in header,
        "nested function-pointer prototype arity",
    )
    expect(
        '[[noreturn]] inline std::uint32_t shim_D3DXThing(...) {' in header,
        "manual trap placeholder",
    )
    expect(
        'trap_win32_shim(0x00001010u, "d3dx9_43.dll", "D3DXThing", "D3DXThing", "no_prototype", "manual_trap"'
        in header,
        "manual trap metadata",
    )
    expect("win32::d3dx9_43" not in header, "trap has no semantic declaration")
    expect(
        'trap_win32_shim(0x00001014u, "USER32.dll", "wsprintfA", "wsprintfA", "varargs", "auto_trap"'
        in header,
        "missing override still traps loudly",
    )
    expect('trap_win32_shim(0x00001018u' in header, "wide_or_aggregate auto trap")
    expect("return 0;" not in header, "no silent zero return in traps")

    catalog = outputs["win32_shim_catalog.inc"]
    catalog_entries = [line for line in catalog.splitlines() if line.startswith("AGE_WIN32_SHIM(")]
    expect(len(catalog_entries) == 9, "catalog has every slot")
    expect(catalog_entries[0].startswith("AGE_WIN32_SHIM(0x00001000u, kernel32,"), "catalog sorted first")
    expect(catalog_entries[-1].startswith("AGE_WIN32_SHIM(0x00001020u, user32,"), "catalog sorted last")
    expect("AGE_WIN32_SHIM_TRAP" in catalog and "AGE_WIN32_SHIM_SEMANTIC" in catalog, "catalog kinds")
    expect('"#8"' in catalog and "ordinal_0008" in catalog, "catalog ordinal entry")

    manifest = outputs["manifest.tsv"]
    manifest_lines = manifest.splitlines()
    expect(manifest_lines[0] == "# age-win32-shim-manifest v1", "manifest version")
    data_lines = manifest_lines[4:]
    expect(len(data_lines) == 9, "manifest row count")
    expect(all(len(line.split("\t")) == 12 for line in data_lines), "manifest columns")
    expect(data_lines[0].startswith("0x00001000\tKERNEL32.dll\tkernel32\t"), "manifest first row")
    expect(data_lines[4].split("\t")[6] == "manual_trap", "manifest trap disposition")
    expect(data_lines[4].split("\t")[9] == "-", "manifest trap semantic symbol")
    expect(data_lines[3].split("\t")[3] == "#8", "manifest ordinal import key")
    expect(data_lines[3].split("\t")[4] == "VariantInit", "manifest ordinal listing name")

    # Determinism: input row order must not matter.
    shuffled = "\n".join(
        ["# synthetic contracts", "\t".join(CONTRACT_COLUMNS)] + list(reversed(rows))
    ) + "\n"
    outputs_again, _ = generate(shuffled, override_text)
    expect(outputs_again == outputs, "input row order does not affect output")
    outputs_repeat, _ = generate(contracts_text, override_text)
    expect(outputs_repeat == outputs, "repeat generation is byte-identical")

    # Explicit manual_trap on an otherwise ok slot wins.
    trap_ok_text = "\n".join(
        [
            "# synthetic overrides",
            "\t".join(OVERRIDE_COLUMNS),
            "0x00001004\tKERNEL32.dll\tFoo\tok\tmanual_trap\thandwritten trap",
        ]
    ) + "\n"
    trap_ok_outputs, trap_ok_stats = generate(contracts_text, trap_ok_text)
    expect(trap_ok_stats["traps"] == 4 and trap_ok_stats["semantic"] == 5, "override on ok slot")
    expect('trap_win32_shim(0x00001004u' in trap_ok_outputs["win32_shims.hpp"], "ok slot trap code")

    # check_outputs byte comparison.
    with tempfile.TemporaryDirectory() as temp_name:
        temp_dir = Path(temp_name)
        write_outputs(temp_dir, outputs)
        expect(check_outputs(temp_dir, outputs) == [], "check accepts written outputs")
        manifest_path = temp_dir / "manifest.tsv"
        manifest_path.write_bytes(manifest_path.read_bytes() + b"x")
        expect(check_outputs(temp_dir, outputs) != [], "check detects byte change")
        manifest_path.unlink()
        expect(check_outputs(temp_dir, outputs) != [], "check detects missing file")

    # Negative input cases.
    good_header = "\t".join(CONTRACT_COLUMNS)
    expect_raises(
        lambda: parse_contracts("\n".join([good_header, rows[0], rows[0]])),
        "duplicate contract slot",
    )
    bad_status = rows[0].replace("\tok\t", "\tbogus\t")
    expect_raises(lambda: parse_contracts("\n".join([good_header, bad_status])), "unknown status")
    bad_nargs = rows[1].replace("\t__stdcall\t2\t0\t2\tok\t", "\t__stdcall\t3\t0\t3\tok\t")
    expect_raises(lambda: parse_contracts("\n".join([good_header, bad_nargs])), "nargs mismatch")
    bad_stack = rows[1].replace("\t__stdcall\t2\t0\t2\tok\t", "\t__stdcall\t2\t0\t3\tok\t")
    expect_raises(lambda: parse_contracts("\n".join([good_header, bad_stack])), "stack mismatch")
    bad_conv = rows[1].replace("__stdcall", "__cdecl")
    expect_raises(lambda: parse_contracts("\n".join([good_header, bad_conv])), "non-stdcall ok")
    bad_varargs = rows[1].replace("\t__stdcall\t2\t0\t2\tok\t", "\t__stdcall\t2\t1\t2\tok\t")
    expect_raises(lambda: parse_contracts("\n".join([good_header, bad_varargs])), "ok varargs")
    bad_proto = rows[1].replace("int (__stdcall *Foo)(int a, const char *b)", "not a prototype")
    expect_raises(lambda: parse_contracts("\n".join([good_header, bad_proto])), "malformed proto")
    expect_raises(lambda: parse_contracts("slot_ea\tdll\n"), "wrong contract header")
    expect_raises(lambda: parse_overrides(""), "missing override header")
    bad_disposition = override_text.replace("manual_trap", "auto_magic")
    expect_raises(lambda: parse_overrides(bad_disposition), "unknown disposition")
    duplicate_override = "\n".join(
        [
            "\t".join(OVERRIDE_COLUMNS),
            "0x00001010\td3dx9_43.dll\tD3DXThing\tno_prototype\tmanual_trap\ta",
            "0x00001010\td3dx9_43.dll\tD3DXThing\tno_prototype\tmanual_trap\tb",
        ]
    ) + "\n"
    expect_raises(lambda: parse_overrides(duplicate_override), "duplicate override slot")
    unknown_override = "\n".join(
        [
            "\t".join(OVERRIDE_COLUMNS),
            "0x00009999\td3dx9_43.dll\tD3DXThing\tno_prototype\tmanual_trap\ta",
        ]
    ) + "\n"
    expect_raises(
        lambda: generate(contracts_text, unknown_override), "override unknown slot"
    )
    mismatch_override = "\n".join(
        [
            "\t".join(OVERRIDE_COLUMNS),
            "0x00001010\tKERNEL32.dll\tD3DXThing\tno_prototype\tmanual_trap\ta",
        ]
    ) + "\n"
    expect_raises(
        lambda: generate(contracts_text, mismatch_override), "override metadata mismatch"
    )

    print("selftest ok: %d checks" % checks)
    return 0


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--write", action="store_true", help="regenerate output files")
    action.add_argument("--check", action="store_true", help="compare in-memory output byte-for-byte")
    action.add_argument("--selftest", action="store_true", help="run built-in unit tests")
    parser.add_argument("--contracts", type=Path, default=DEFAULT_CONTRACTS)
    parser.add_argument("--overrides", type=Path, default=DEFAULT_OVERRIDES)
    parser.add_argument("--out-dir", type=Path, default=DEFAULT_OUT_DIR)
    args = parser.parse_args(argv)

    if args.selftest:
        return selftest()

    try:
        contracts_text = args.contracts.read_text(encoding="utf-8")
        overrides_text = args.overrides.read_text(encoding="utf-8")
    except OSError as error:
        print("error: %s" % error, file=sys.stderr)
        return 2
    try:
        outputs, stats = generate(contracts_text, overrides_text)
    except ContractError as error:
        print("error: %s" % error, file=sys.stderr)
        return 2

    if args.check:
        problems = check_outputs(args.out_dir, outputs)
        if problems:
            for problem in problems:
                print("check failed: %s" % problem, file=sys.stderr)
            return 1
        print("check ok: %d files byte-identical; %s" % (len(OUTPUT_NAMES), stats_line(stats)))
        return 0

    write_outputs(args.out_dir, outputs)
    print(
        "wrote %d files to %s; %s"
        % (len(OUTPUT_NAMES), args.out_dir, stats_line(stats))
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
