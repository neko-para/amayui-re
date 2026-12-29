#!/usr/bin/env python3
"""Generate the age-engine Win32 shim skeleton.

Inputs:
  apps/age-engine/abi/import-contracts.tsv              310-slot frozen import contracts
  apps/age-engine/shim/contracts/win32-overrides.tsv    metadata for non-ok slots
  apps/age-engine/shim/contracts/implemented.tsv        slots with real semantic impls
                                                        (optional; default path)
  apps/age-engine/shim/contracts/dynamic_exports.tsv    GetProcAddress dynamic export table
                                                        (optional; default path)
  apps/age-engine/shim/contracts/com_interfaces.tsv     COM interface slot counts
                                                        (optional; default path)
  apps/age-engine/shim/contracts/com_methods.tsv        COM vtable method contracts
                                                        (optional; default path)

Outputs (deterministic, LF, sorted by slot EA, no timestamps/absolute paths):
  apps/age-engine/shim/generated/win32_shims.hpp
  apps/age-engine/shim/generated/win32_shim_catalog.inc
  apps/age-engine/shim/generated/manifest.tsv
  apps/age-engine/shim/generated/win32_shim_stubs.cpp
  apps/age-engine/shim/generated/win32_dynamic_exports.hpp
  apps/age-engine/shim/generated/win32_dynamic_exports.cpp
  apps/age-engine/shim/generated/win32_com_thunks.hpp
  apps/age-engine/shim/generated/win32_com_thunks.cpp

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
  * A non-ok slot becomes a real two-layer skeleton when the override
    disposition supplies the missing shape:
      - `fixed_stdcall`: formal `__stdcall` prototype from FORMAL_PROTOTYPES;
        the flat layers use one uint32_t per x86 stack slot, named after the
        formal prototype parameters;
      - `cdecl_varargs`: formal `__cdecl` prototype ending in `...`; the fixed
        prefix is flat uint32_t and the machine boundary is a C++ variadic
        template `Args...` forwarding to the semantic `...` interface.
  * A slot explicitly marked `manual_trap` (or a non-ok slot without an
    override) gets a loud trap placeholder that prints a diagnostic and aborts.
    It never returns 0.
  * `implemented.tsv` lists (dll, symbol) pairs whose real implementation is
    compiled separately.  Every pair must match exactly one semantic manifest
    row (never a trap slot); duplicates and unknown rows fail closed.  The
    header keeps every declaration and machine wrapper, while the generated
    stub file skips the implemented semantic definitions.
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
from dataclasses import dataclass, replace
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_CONTRACTS = REPO_ROOT / "apps" / "age-engine" / "abi" / "import-contracts.tsv"
DEFAULT_OVERRIDES = (
    REPO_ROOT / "apps" / "age-engine" / "shim" / "contracts" / "win32-overrides.tsv"
)
DEFAULT_IMPLEMENTED = (
    REPO_ROOT / "apps" / "age-engine" / "shim" / "contracts" / "implemented.tsv"
)
DEFAULT_DYNAMIC_EXPORTS = (
    REPO_ROOT / "apps" / "age-engine" / "shim" / "contracts" / "dynamic_exports.tsv"
)
DEFAULT_COM_INTERFACES = (
    REPO_ROOT / "apps" / "age-engine" / "shim" / "contracts" / "com_interfaces.tsv"
)
DEFAULT_COM_METHODS = (
    REPO_ROOT / "apps" / "age-engine" / "shim" / "contracts" / "com_methods.tsv"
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
IMPLEMENTED_COLUMNS = ("dll", "symbol", "note")
DYNAMIC_EXPORT_COLUMNS = (
    "module_key",
    "export_name",
    "arity",
    "ret",
    "semantic",
    "status",
    "note",
)
COM_INTERFACE_COLUMNS = ("interface", "slot_count", "note")
COM_METHOD_COLUMNS = (
    "interface",
    "offset",
    "method",
    "argc",
    "ret",
    "semantic",
    "note",
)
OUTPUT_NAMES = (
    "win32_shims.hpp",
    "win32_shim_catalog.inc",
    "manifest.tsv",
    "win32_shim_stubs.cpp",
    "win32_dynamic_exports.hpp",
    "win32_dynamic_exports.cpp",
    "win32_com_thunks.hpp",
    "win32_com_thunks.cpp",
)

DYNAMIC_RET_TAGS = {
    "u32": "U32",
    "u64": "U64",
    "double": "Double",
    "void": "Void",
}
DYNAMIC_RET_TYPES = {
    "u32": "std::uint32_t",
    "u64": "std::uint64_t",
    "double": "double",
    "void": "void",
}

# SignatureTag: bits[1:0] return, bits[7:2] arity, then 2 bits per argument
# across two 64-bit words. (128 - 8) / 2 = 60 flat arguments including the
# implicit COM `this`.
MAX_SIGNATURE_ARGS = 60
COM_MAX_ARGC = 59
COM_THUNK_BASE = 0x7E900000
COM_THUNK_STRIDE = 16
COM_THUNK_CAPACITY = 0x4000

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
ALLOWED_DISPOSITIONS = frozenset({"manual_trap", "fixed_stdcall", "cdecl_varargs"})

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

# Formal prototypes for the non-ok import-contract slots that are emitted as
# real two-layer skeletons.  import-contracts.tsv only classifies these rows
# (no_prototype / varargs / wide_or_aggregate); the authoritative shapes below
# were checked against the emulator-lift implementations:
#   * 19 d3dx9_43.dll exports: the `shims.add("d3dx9_43", ..., Conv::Stdcall,
#     <N>, ...)` registrations in src/win32-shim/d3dx9.cpp (16), and
#     d3dx9_mesh.cpp / d3dx9_effect.cpp (3).  N is the exact arity.
#   * Direct3DCreate9Ex: 2-parameter __stdcall, (SDKVersion, ppD3D).
#   * SetFilePointerEx: the 4-parameter prototype has LARGE_INTEGER by value
#     (8 bytes = 2 x86 stack slots), so the flat ABI has 5 uint32_t slots:
#     hFile, dist_lo, dist_hi, lpNewFilePointer, dwMoveMethod.
#   * wsprintfA: cdecl, 2 fixed parameters (lpOut, lpFmt) then `...`.
FORMAL_PROTOTYPES: dict[tuple[str, str], str] = {
    ("KERNEL32.dll", "SetFilePointerEx"): (
        "BOOL (__stdcall *SetFilePointerEx)(HANDLE hFile, DWORD dist_lo, DWORD dist_hi, "
        "PLARGE_INTEGER lpNewFilePointer, DWORD dwMoveMethod)"
    ),
    ("USER32.dll", "wsprintfA"): (
        "int (__cdecl *wsprintfA)(_DWORD lpOut, const char *lpFmt, ...)"
    ),
    ("d3d9.dll", "Direct3DCreate9Ex"): (
        "HRESULT (__stdcall *Direct3DCreate9Ex)(UINT SDKVersion, IDirect3D9Ex **ppD3D)"
    ),
    ("d3dx9_43.dll", "D3DXCreateEffectFromResourceA"): (
        "HRESULT (__stdcall *D3DXCreateEffectFromResourceA)(LPDIRECT3DDEVICE9 pDevice, "
        "HMODULE hSrcModule, LPCSTR pSrcResource, const D3DXMACRO *pDefines, "
        "LPD3DXINCLUDE pInclude, DWORD Flags, LPD3DXEFFECTPOOL pPool, "
        "LPD3DXEFFECT *ppEffect, LPD3DXBUFFER *ppCompilationErrors)"
    ),
    ("d3dx9_43.dll", "D3DXCreateTextureFromFileInMemory"): (
        "HRESULT (__stdcall *D3DXCreateTextureFromFileInMemory)(LPDIRECT3DDEVICE9 pDevice, "
        "LPCVOID pSrcData, UINT SrcDataSize, LPDIRECT3DTEXTURE9 *ppTexture)"
    ),
    ("d3dx9_43.dll", "D3DXMatrixTranslation"): (
        "D3DXMATRIX *(__stdcall *D3DXMatrixTranslation)(D3DXMATRIX *pOut, FLOAT x, "
        "FLOAT y, FLOAT z)"
    ),
    ("d3dx9_43.dll", "D3DXMatrixRotationYawPitchRoll"): (
        "D3DXMATRIX *(__stdcall *D3DXMatrixRotationYawPitchRoll)(D3DXMATRIX *pOut, "
        "FLOAT fYaw, FLOAT fPitch, FLOAT fRoll)"
    ),
    ("d3dx9_43.dll", "D3DXMatrixScaling"): (
        "D3DXMATRIX *(__stdcall *D3DXMatrixScaling)(D3DXMATRIX *pOut, FLOAT sx, "
        "FLOAT sy, FLOAT sz)"
    ),
    ("d3dx9_43.dll", "D3DXFrameFind"): (
        "D3DXFRAME *(__stdcall *D3DXFrameFind)(D3DXFRAME *pFrameRoot, LPCSTR pName)"
    ),
    ("d3dx9_43.dll", "D3DXLoadMeshHierarchyFromXInMemory"): (
        "HRESULT (__stdcall *D3DXLoadMeshHierarchyFromXInMemory)(const void *pData, "
        "DWORD SizeOfData, DWORD MeshOptions, IDirect3DDevice9 *pD3DDevice, "
        "ID3DXAllocateHierarchy *pAllocateHierarchy, ID3DXLoadUserData *pLoadUserData, "
        "D3DXFRAME **ppFrameHierarchy, ID3DXAnimationController **ppAnimController)"
    ),
    ("d3dx9_43.dll", "D3DXComputeNormals"): (
        "HRESULT (__stdcall *D3DXComputeNormals)(ID3DXMesh *pMesh, const DWORD *pAdjacency)"
    ),
    ("d3dx9_43.dll", "D3DXLoadSurfaceFromSurface"): (
        "HRESULT (__stdcall *D3DXLoadSurfaceFromSurface)(IDirect3DSurface9 *pDestSurface, "
        "const PALETTEENTRY *pDestPalette, const RECT *pDestRect, "
        "IDirect3DSurface9 *pSrcSurface, const PALETTEENTRY *pSrcPalette, "
        "const RECT *pSrcRect, DWORD Filter, D3DCOLOR ColorKey)"
    ),
    ("d3dx9_43.dll", "D3DXCreateTexture"): (
        "HRESULT (__stdcall *D3DXCreateTexture)(LPDIRECT3DDEVICE9 pDevice, UINT Width, "
        "UINT Height, UINT MipLevels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, "
        "LPDIRECT3DTEXTURE9 *ppTexture)"
    ),
    ("d3dx9_43.dll", "D3DXMatrixLookAtLH"): (
        "D3DXMATRIX *(__stdcall *D3DXMatrixLookAtLH)(D3DXMATRIX *pOut, "
        "const D3DXVECTOR3 *pEye, const D3DXVECTOR3 *pAt, const D3DXVECTOR3 *pUp)"
    ),
    ("d3dx9_43.dll", "D3DXVec3Normalize"): (
        "D3DXVECTOR3 *(__stdcall *D3DXVec3Normalize)(D3DXVECTOR3 *pOut, "
        "const D3DXVECTOR3 *pV)"
    ),
    ("d3dx9_43.dll", "D3DXMatrixPerspectiveFovLH"): (
        "D3DXMATRIX *(__stdcall *D3DXMatrixPerspectiveFovLH)(D3DXMATRIX *pOut, "
        "FLOAT fovY, FLOAT Aspect, FLOAT zn, FLOAT zf)"
    ),
    ("d3dx9_43.dll", "D3DXMatrixRotationAxis"): (
        "D3DXMATRIX *(__stdcall *D3DXMatrixRotationAxis)(D3DXMATRIX *pOut, "
        "const D3DXVECTOR3 *pV, FLOAT Angle)"
    ),
    ("d3dx9_43.dll", "D3DXMatrixDecompose"): (
        "HRESULT (__stdcall *D3DXMatrixDecompose)(D3DXVECTOR3 *pOutScale, "
        "D3DXQUATERNION *pOutRotation, D3DXVECTOR3 *pOutTranslation, "
        "const D3DXMATRIX *pM)"
    ),
    ("d3dx9_43.dll", "D3DXCreateSprite"): (
        "HRESULT (__stdcall *D3DXCreateSprite)(LPDIRECT3DDEVICE9 pDevice, "
        "LPD3DXSPRITE *ppSprite)"
    ),
    ("d3dx9_43.dll", "D3DXMatrixOrthoLH"): (
        "D3DXMATRIX *(__stdcall *D3DXMatrixOrthoLH)(D3DXMATRIX *pOut, FLOAT w, "
        "FLOAT h, FLOAT zn, FLOAT zf)"
    ),
    ("d3dx9_43.dll", "D3DXVec4Transform"): (
        "D3DXVECTOR4 *(__stdcall *D3DXVec4Transform)(D3DXVECTOR4 *pOut, "
        "const D3DXVECTOR4 *pV, const D3DXMATRIX *pM)"
    ),
    ("d3dx9_43.dll", "D3DXMatrixMultiply"): (
        "D3DXMATRIX *(__stdcall *D3DXMatrixMultiply)(D3DXMATRIX *pOut, "
        "const D3DXMATRIX *pM1, const D3DXMATRIX *pM2)"
    ),
}

_PARAM_NAME_RE = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*$")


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
class ImplementedRow:
    dll: str
    symbol: str
    note: str


@dataclass(frozen=True)
class DynamicExportRow:
    module_key: str
    export_name: str
    arity: int
    ret: str
    semantic: str
    status: str
    note: str


@dataclass(frozen=True)
class ComInterfaceRow:
    interface: str
    slot_count: int
    note: str


@dataclass(frozen=True)
class ComMethodRow:
    interface: str
    offset: int
    method: str
    argc: int
    ret: str
    semantic: str
    note: str


@dataclass(frozen=True)
class ComSlot:
    interface: str
    offset: int
    export_name: str
    argc: int
    ret: str
    semantic: str
    trap: bool
    wrapper: str
    entry_index: int = 0
    token: int = 0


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
    arg_names: tuple[str, ...]
    variadic: bool
    return_type: str
    decl_name: str
    implemented: bool = False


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


def parse_implemented(text: str) -> list[ImplementedRow]:
    raw_rows = _parse_tsv(text, IMPLEMENTED_COLUMNS, "implemented")
    result: list[ImplementedRow] = []
    seen: set[tuple[str, str]] = set()
    for index, raw in enumerate(raw_rows, 2):
        label = "implemented row %d" % index
        dll = raw["dll"].strip()
        symbol = raw["symbol"].strip()
        note = raw["note"].strip()
        if not dll or not symbol:
            raise ContractError("%s: empty dll or symbol" % label)
        if any(char in note for char in "\t\r\n"):
            raise ContractError("%s: note contains a control delimiter" % label)
        key = (dll.lower(), symbol)
        if key in seen:
            raise ContractError(
                "%s: duplicate implemented entry %s!%s" % (label, dll, symbol)
            )
        seen.add(key)
        result.append(ImplementedRow(dll=dll, symbol=symbol, note=note))
    return result


def parse_dynamic_exports(text: str) -> list[DynamicExportRow]:
    """Parse the GetProcAddress dynamic export table (fail closed)."""
    if not text.strip():
        return []
    raw_rows = _parse_tsv(text, DYNAMIC_EXPORT_COLUMNS, "dynamic_exports")
    module_re = re.compile(r"^[a-z0-9_]+$")
    semantic_re = re.compile(r"^([a-z0-9_]+)::([A-Za-z_][A-Za-z0-9_]*)$")
    result: list[DynamicExportRow] = []
    seen: set[tuple[str, str]] = set()
    for index, raw in enumerate(raw_rows, 2):
        label = "dynamic_exports row %d" % index
        module_key = raw["module_key"]
        export_name = raw["export_name"]
        ret = raw["ret"]
        semantic = raw["semantic"]
        status = raw["status"]
        note = raw["note"]
        if not module_re.match(module_key):
            raise ContractError(
                "%s: module_key %r is not normalized lowercase (no .dll)" % (label, module_key)
            )
        if not export_name or any(ord(ch) < 33 or ord(ch) > 126 for ch in export_name):
            raise ContractError("%s: export_name %r is not a printable ASCII name" % (label, export_name))
        if any(ch in "\\/\"\t\r\n" for ch in export_name):
            raise ContractError("%s: export_name %r contains an illegal character" % (label, export_name))
        try:
            arity = int(raw["arity"], 10)
        except ValueError:
            raise ContractError("%s: arity %r is not an integer" % (label, raw["arity"])) from None
        if arity < 0 or arity > MAX_SIGNATURE_ARGS:
            raise ContractError(
                "%s: arity %d outside 0..%d" % (label, arity, MAX_SIGNATURE_ARGS)
            )
        if ret not in DYNAMIC_RET_TAGS:
            raise ContractError("%s: unknown ret %r (expected u32/u64/double/void)" % (label, ret))
        if status not in ("implemented", "absent"):
            raise ContractError("%s: unknown status %r (expected implemented/absent)" % (label, status))
        if status == "implemented":
            if not semantic_re.match(semantic):
                raise ContractError(
                    "%s: implemented semantic %r must be <module_ns>::<symbol>" % (label, semantic)
                )
        elif semantic != "-":
            raise ContractError("%s: absent row must use '-' as semantic" % label)
        if any(ord(ch) < 32 or ord(ch) > 126 for ch in note):
            raise ContractError("%s: note is not printable ASCII" % label)
        key = (module_key, export_name)
        if key in seen:
            raise ContractError(
                "%s: duplicate dynamic export %s!%s" % (label, module_key, export_name)
            )
        seen.add(key)
        result.append(
            DynamicExportRow(
                module_key=module_key,
                export_name=export_name,
                arity=arity,
                ret=ret,
                semantic=semantic,
                status=status,
                note=note,
            )
        )
    result.sort(key=lambda row: (row.module_key.encode("ascii"), row.export_name.encode("ascii")))
    return result


def parse_com_interfaces(text: str) -> list[ComInterfaceRow]:
    """Parse the COM interface slot-count table (fail closed)."""
    if not text.strip():
        return []
    raw_rows = _parse_tsv(text, COM_INTERFACE_COLUMNS, "com_interfaces")
    name_re = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
    result: list[ComInterfaceRow] = []
    seen: set[str] = set()
    for index, raw in enumerate(raw_rows, 2):
        label = "com_interfaces row %d" % index
        interface = raw["interface"]
        if not name_re.match(interface):
            raise ContractError("%s: invalid interface name %r" % (label, interface))
        if interface in seen:
            raise ContractError("%s: duplicate interface %r" % (label, interface))
        seen.add(interface)
        try:
            slot_count = int(raw["slot_count"], 10)
        except ValueError:
            raise ContractError("%s: slot_count %r is not an integer" % (label, raw["slot_count"])) from None
        if slot_count < 1 or slot_count > 1024:
            raise ContractError("%s: slot_count %d outside 1..1024" % (label, slot_count))
        note = raw["note"]
        if any(ord(ch) < 32 or ord(ch) > 126 for ch in note):
            raise ContractError("%s: note is not printable ASCII" % label)
        result.append(ComInterfaceRow(interface=interface, slot_count=slot_count, note=note))
    result.sort(key=lambda row: row.interface.encode("ascii"))
    return result


def parse_com_methods(text: str, interfaces: list[ComInterfaceRow]) -> list[ComMethodRow]:
    """Parse the COM vtable method table against the registered interfaces."""
    if not text.strip():
        return []
    raw_rows = _parse_tsv(text, COM_METHOD_COLUMNS, "com_methods")
    by_name = {row.interface: row for row in interfaces}
    method_re = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
    semantic_re = re.compile(r"^([a-z0-9_]+)::([A-Za-z_][A-Za-z0-9_]*)$")
    result: list[ComMethodRow] = []
    seen_offsets: set[tuple[str, int]] = set()
    seen_methods: set[tuple[str, str]] = set()
    for index, raw in enumerate(raw_rows, 2):
        label = "com_methods row %d" % index
        interface = raw["interface"]
        iface = by_name.get(interface)
        if iface is None:
            raise ContractError("%s: unknown interface %r" % (label, interface))
        raw_offset = raw["offset"]
        try:
            offset = int(raw_offset, 16) if raw_offset.lower().startswith("0x") else int(raw_offset, 10)
        except ValueError:
            raise ContractError("%s: offset %r is not an integer" % (label, raw_offset)) from None
        if offset < 0 or offset % 4 != 0:
            raise ContractError("%s: offset 0x%X is not 4-byte aligned" % (label, offset))
        if offset >= iface.slot_count * 4:
            raise ContractError(
                "%s: offset 0x%X outside %s (%d slots)"
                % (label, offset, interface, iface.slot_count)
            )
        method = raw["method"]
        if not method_re.match(method):
            raise ContractError("%s: invalid method name %r" % (label, method))
        try:
            argc = int(raw["argc"], 10)
        except ValueError:
            raise ContractError("%s: argc %r is not an integer" % (label, raw["argc"])) from None
        if argc < 0 or argc > COM_MAX_ARGC:
            raise ContractError("%s: argc %d outside 0..%d" % (label, argc, COM_MAX_ARGC))
        ret = raw["ret"]
        if ret not in DYNAMIC_RET_TAGS:
            raise ContractError("%s: unknown ret %r (expected u32/u64/double/void)" % (label, ret))
        semantic = raw["semantic"]
        if not semantic_re.match(semantic):
            raise ContractError(
                "%s: semantic %r must be <module_ns>::<symbol>" % (label, semantic)
            )
        note = raw["note"]
        if any(ord(ch) < 32 or ord(ch) > 126 for ch in note):
            raise ContractError("%s: note is not printable ASCII" % label)
        offset_key = (interface, offset)
        if offset_key in seen_offsets:
            raise ContractError(
                "%s: duplicate offset 0x%X for interface %s"
                % (label, offset, interface)
            )
        seen_offsets.add(offset_key)
        method_key = (interface, method)
        if method_key in seen_methods:
            raise ContractError(
                "%s: duplicate method %s::%s" % (label, interface, method)
            )
        seen_methods.add(method_key)
        result.append(
            ComMethodRow(
                interface=interface,
                offset=offset,
                method=method,
                argc=argc,
                ret=ret,
                semantic=semantic,
                note=note,
            )
        )
    result.sort(key=lambda row: (row.interface.encode("ascii"), row.offset))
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


def parameter_names(params: tuple[str, ...]) -> tuple[str, ...]:
    """Derive C++ identifier names for flat uint32_t parameters.

    Uses the trailing identifier of each formal WinAPI parameter declaration
    (e.g. ``const D3DXMATRIX *pM`` -> ``pM``); unnamed or keyword-only
    declarations fall back to ``argN``.  ``thread`` is reserved for the leading
    ThreadCtx reference and names are unique within one signature.
    """
    names: list[str] = []
    used: set[str] = {"thread"}
    for index, param in enumerate(params):
        text = param.strip()
        name = ""
        match = _PARAM_NAME_RE.search(text)
        if match is not None:
            raw = match.group(1)
            prefix = text[: match.start()].rstrip()
            if raw not in CPP_KEYWORDS and prefix and (
                prefix.endswith("*")
                or prefix.endswith("&")
                or prefix[-1].isalnum()
                or prefix[-1] == "_"
            ):
                name = sanitize_identifier(raw, "")
        if not name or name in used:
            name = "arg%d" % index
        while name in used:
            name += "_%d" % index
        used.add(name)
        names.append(name)
    return tuple(names)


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


def _formal_prototype(row: ContractRow, disposition: str) -> PrototypeInfo:
    """Resolve and validate the formal prototype for a non-ok override."""
    text = FORMAL_PROTOTYPES.get((row.dll, row.import_key))
    if text is None:
        raise ContractError(
            "slot 0x%08X (%s!%s): disposition=%s requires a formal prototype in "
            "FORMAL_PROTOTYPES" % (row.slot_ea, row.dll, row.import_key, disposition)
        )
    try:
        proto = parse_prototype(text)
    except ContractError as error:
        raise ContractError("slot 0x%08X: formal prototype: %s" % (row.slot_ea, error)) from None
    import_key = row.import_key
    expected_name = row.listing_name if import_key.startswith("#") else import_key
    if expected_name not in ("", "-") and proto.decl_name != expected_name:
        raise ContractError(
            "slot 0x%08X: formal prototype declares %r, expected %r"
            % (row.slot_ea, proto.decl_name, expected_name)
        )
    if disposition == "fixed_stdcall":
        if proto.convention != "__stdcall":
            raise ContractError(
                "slot 0x%08X: fixed_stdcall prototype must be __stdcall" % row.slot_ea
            )
        if any("..." in param for param in proto.params):
            raise ContractError(
                "slot 0x%08X: fixed_stdcall prototype must not be variadic" % row.slot_ea
            )
        if row.varargs not in (None, 0):
            raise ContractError(
                "slot 0x%08X: fixed_stdcall override on a varargs contract" % row.slot_ea
            )
        if row.stack_slots is not None and row.stack_slots != len(proto.params):
            raise ContractError(
                "slot 0x%08X: fixed_stdcall prototype has %d stack slots, contract stack_slots=%d"
                % (row.slot_ea, len(proto.params), row.stack_slots)
            )
    elif disposition == "cdecl_varargs":
        if proto.convention != "__cdecl":
            raise ContractError(
                "slot 0x%08X: cdecl_varargs prototype must be __cdecl" % row.slot_ea
            )
        if not proto.params or proto.params[-1].strip() != "...":
            raise ContractError(
                "slot 0x%08X: cdecl_varargs prototype must end with ..." % row.slot_ea
            )
        if any("..." in param for param in proto.params[:-1]):
            raise ContractError(
                "slot 0x%08X: cdecl_varargs ellipsis must be the last parameter" % row.slot_ea
            )
        fixed_count = len(proto.params) - 1
        if row.varargs not in (None, 1):
            raise ContractError(
                "slot 0x%08X: cdecl_varargs override on a non-varargs contract" % row.slot_ea
            )
        if row.proto_nargs is not None and row.proto_nargs != fixed_count:
            raise ContractError(
                "slot 0x%08X: cdecl_varargs prototype has %d fixed params, contract proto_nargs=%d"
                % (row.slot_ea, fixed_count, row.proto_nargs)
            )
    else:
        raise ContractError(
            "slot 0x%08X: disposition %r does not provide a prototype" % (row.slot_ea, disposition)
        )
    return proto


def _resolve_implemented(
    implemented: list[ImplementedRow], entries: list[ShimEntry]
) -> set[int]:
    """Map implemented.tsv rows to manifest entries (fail closed)."""
    by_symbol: dict[tuple[str, str], ShimEntry] = {}
    for entry in entries:
        dll = entry.dll.lower()
        by_symbol[(dll, entry.import_key)] = entry
        if entry.listing_name not in ("", "-"):
            by_symbol.setdefault((dll, entry.listing_name), entry)
    slots: set[int] = set()
    for row in implemented:
        entry = by_symbol.get((row.dll.lower(), row.symbol))
        if entry is None:
            raise ContractError(
                "implemented entry %s!%s is not present in manifest.tsv"
                % (row.dll, row.symbol)
            )
        if entry.is_trap:
            raise ContractError(
                "implemented entry %s!%s refers to trap slot 0x%08X"
                % (row.dll, row.symbol, entry.slot_ea)
            )
        slots.add(entry.slot_ea)
    return slots


def build_plan(
    contracts: list[ContractRow],
    overrides: dict[int, OverrideRow],
    implemented: list[ImplementedRow] | None = None,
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
        is_trap = False
        variadic = False
        prototype_text = row.prototype
        params: tuple[str, ...] = ()
        arg_names: tuple[str, ...] = ()
        proto = row.proto
        disposition = "semantic"
        reason = ""
        if override is not None:
            disposition = override.disposition
            reason = override.reason
            if disposition == "manual_trap":
                is_trap = True
            else:
                proto = _formal_prototype(row, disposition)
                prototype_text = FORMAL_PROTOTYPES[(row.dll, row.import_key)]
                if disposition == "cdecl_varargs":
                    variadic = True
                    params = proto.params[:-1]
                else:
                    params = proto.params
                arg_names = parameter_names(params)
        elif row.status == "ok":
            params = proto.params if proto is not None else ()
            arg_names = tuple("arg%d" % index for index in range(len(params)))
        else:
            is_trap = True
            disposition = "auto_trap"
            reason = "contract status=%s; no manual override" % row.status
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
                prototype=prototype_text,
                is_trap=is_trap,
                params=params,
                arg_names=arg_names,
                variadic=variadic,
                return_type=proto.return_type if proto is not None else "",
                decl_name=proto.decl_name if proto is not None else "",
            )
        )
    implemented_slots = _resolve_implemented(implemented or [], entries)
    if implemented_slots:
        entries = [
            replace(entry, implemented=entry.slot_ea in implemented_slots)
            for entry in entries
        ]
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
        "//   apps/age-engine/shim/contracts/implemented.tsv",
        "//",
        "// Two layers:",
        "//   age::runtime::win32::<dll>::<ApiName>(ThreadCtx&, uint32_t...)  semantic layer",
        "//   age::generated::rt::shim_<ApiName>(uint32_t...)                 machine boundary",
        "// Both layers are flat uint32_t; the original WinAPI prototype is kept in",
        "// the comment above each wrapper. Machine wrappers bind the calling guest",
        "// thread through age::runtime::current_thread(); an unbound thread aborts.",
        "// fixed_stdcall slots use one uint32_t per x86 stack slot (formal names",
        "// from the registry prototype). cdecl_varargs slots keep their fixed",
        "// uint32_t prefix and take a C++ variadic Args... template, forwarded to",
        "// the semantic ... interface.",
        "// Non-ok or manual_trap slots are loud traps: they print a diagnostic and",
        "// abort, never return 0.",
        "#pragma once",
        "",
        "#include <cstdint>",
        "#include <cstdio>",
        "#include <cstdlib>",
        "",
        '#include "../../src/runtime/os_state.h"',
        '#include "../../src/runtime/shim_profile.h"',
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
            params.extend("std::uint32_t %s" % name for name in entry.arg_names)
            if entry.variadic:
                params.append("...")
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
        elif entry.variadic:
            fixed = ", ".join(
                "std::uint32_t %s" % name for name in entry.arg_names
            )
            signature = fixed + ", Args... args" if fixed else "Args... args"
            call_args = [name for name in entry.arg_names]
            call_args.append("args...")
            lines.append("template <typename... Args>")
            lines.append("inline std::uint32_t shim_%s(%s) {" % (entry.cpp_name, signature))
            lines.append(
                '    static constinit ::age::runtime::ShimProfSite _prof_site{"%s!%s"};'
                % (entry.dll_ns, entry.cpp_name)
            )
            lines.append("    ::age::runtime::ShimProfScope _prof_scope(_prof_site);")
            lines.append(
                "    return ::age::runtime::win32::%s::%s(%s);"
                % (
                    entry.dll_ns,
                    entry.cpp_name,
                    ", ".join(["::age::runtime::current_thread()"] + call_args),
                )
            )
            lines.append("}")
        else:
            params = ", ".join(
                "std::uint32_t %s" % name for name in entry.arg_names
            )
            lines.append("inline std::uint32_t shim_%s(%s) {" % (entry.cpp_name, params))
            lines.append(
                '    static constinit ::age::runtime::ShimProfSite _prof_site{"%s!%s"};'
                % (entry.dll_ns, entry.cpp_name)
            )
            lines.append("    ::age::runtime::ShimProfScope _prof_scope(_prof_site);")
            call_args = ["::age::runtime::current_thread()"]
            call_args.extend(entry.arg_names)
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


def render_stubs(entries: list[ShimEntry]) -> str:
    lines: list[str] = [
        "// Generated by apps/age-engine/scripts/gen_win32_shims.py --write.",
        "// DO NOT EDIT. Re-run the generator; --check verifies byte identity.",
        "//",
        "// Loud-trap definitions for every semantic-layer declaration in",
        "// win32_shims.hpp that is not listed in shim/contracts/implemented.tsv.",
        "// Slots with a real implementation are skipped here so the semantic",
        "// definitions live only in age_engine_win32_shims.  Reaching any",
        "// remaining stub prints a diagnostic and aborts.",
        '#include "win32_shims.hpp"',
        "",
        "#include <cstdio>",
        "#include <cstdlib>",
        "",
        "namespace age::generated::rt {",
        "namespace detail {",
        "",
        "[[noreturn]] inline void stub_win32_shim_trap(std::uint32_t slot_ea, const char* dll,",
        "                                             const char* import_key,",
        "                                             const char* symbol) {",
        "    std::fprintf(stderr,",
        '                 "age-engine win32 shim stub trap: slot=0x%08X dll=%s import=%s "',
        '                 "symbol=%s\\n",',
        "                 static_cast<unsigned int>(slot_ea), dll, import_key, symbol);",
        "    std::fflush(stderr);",
        "    std::abort();",
        "}",
        "",
        "}  // namespace detail",
        "}  // namespace age::generated::rt",
        "",
    ]
    by_namespace: dict[str, list[ShimEntry]] = {}
    for entry in entries:
        if entry.is_trap or entry.implemented:
            continue
        by_namespace.setdefault(entry.dll_ns, []).append(entry)
    for namespace in sorted(by_namespace):
        group = by_namespace[namespace]
        lines.append("namespace age::runtime::win32::%s {" % namespace)
        lines.append("")
        for entry in group:
            lines.append(
                "// slot=0x%08X import=%s"
                % (entry.slot_ea, entry.import_key)
            )
            params = ["ThreadCtx& thread"]
            params.extend("std::uint32_t %s" % name for name in entry.arg_names)
            if entry.variadic:
                params.append("...")
            lines.append(
                "std::uint32_t %s(%s) {" % (entry.cpp_name, ", ".join(params))
            )
            lines.append("    (void)thread;")
            for name in entry.arg_names:
                lines.append("    (void)%s;" % name)
            lines.append(
                "    ::age::generated::rt::detail::stub_win32_shim_trap("
                "0x%08Xu, %s, %s, %s);"
                % (
                    entry.slot_ea,
                    cpp_string(entry.dll),
                    cpp_string(entry.import_key),
                    cpp_string(entry.cpp_name),
                )
            )
            lines.append("}")
            lines.append("")
        lines.append("}  // namespace age::runtime::win32::%s" % namespace)
        lines.append("")
    return "\n".join(lines) + "\n"


def _dynamic_wrapper_name(row: DynamicExportRow) -> str:
    return "dyn_shim_" + sanitize_identifier(row.export_name, "export")


def _dynamic_semantic_parts(row: DynamicExportRow) -> tuple[str, str]:
    ns, symbol = row.semantic.split("::", 1)
    return ns, symbol


def _dynamic_params(row: DynamicExportRow, include_type: bool) -> str:
    parts = []
    for index in range(row.arity):
        if include_type:
            parts.append("std::uint32_t arg%d" % index)
        else:
            parts.append("arg%d" % index)
    return ", ".join(parts)


def render_dynamic_header(
    entries: list[ShimEntry], dynamic_rows: list[DynamicExportRow]
) -> str:
    existing_semantics = {
        (entry.dll_ns, entry.cpp_name) for entry in entries if not entry.is_trap
    }
    implemented = [row for row in dynamic_rows if row.status == "implemented"]
    new_decls: dict[str, list[tuple[DynamicExportRow, str]]] = {}
    for row in implemented:
        ns, symbol = _dynamic_semantic_parts(row)
        if (ns, symbol) not in existing_semantics:
            new_decls.setdefault(ns, []).append((row, symbol))

    lines: list[str] = [
        "// Generated by apps/age-engine/scripts/gen_win32_shims.py --write.",
        "// DO NOT EDIT. Re-run the generator; --check verifies byte identity.",
        "//",
        "// Inputs (repo-relative):",
        "//   apps/age-engine/shim/contracts/dynamic_exports.tsv",
        "//",
        "// Dynamic exports reachable through GetProcAddress.  GetProcAddress",
        "// returns kDynamicShimBase + index * kDynamicShimStride; rt::resolve_fn<Fn>",
        "// validates the signature tag and returns the flat boundary wrapper.",
        "#pragma once",
        "",
        "#include <cstdint>",
        "",
    ]
    if new_decls:
        lines.append('#include "../../src/runtime/os_state.h"')
        lines.append("")
        lines.append("// ---- semantic declarations for dynamic-only exports ----")
        lines.append("")
        for ns in sorted(new_decls):
            lines.append("namespace age::runtime::win32::%s {" % ns)
            lines.append("")
            for row, symbol in new_decls[ns]:
                params = ["ThreadCtx& thread", _dynamic_params(row, True)]
                signature = ", ".join(part for part in params if part)
                lines.append("std::uint32_t %s(%s);" % (symbol, signature))
            lines.append("")
            lines.append("}  // namespace age::runtime::win32::%s" % ns)
            lines.append("")
    lines.extend(
        [
            "// ---- flat boundary wrappers (Fn = ret(uint32_t x arity)) ----",
            "",
            "namespace age::generated::rt {",
            "",
        ]
    )
    for row in implemented:
        lines.append(
            "%s %s(%s);"
            % (
                DYNAMIC_RET_TYPES[row.ret],
                _dynamic_wrapper_name(row),
                _dynamic_params(row, True),
            )
        )
    lines.extend(["", "}  // namespace age::generated::rt", ""])
    return "\n".join(lines) + "\n"


def render_dynamic_cpp(dynamic_rows: list[DynamicExportRow]) -> str:
    implemented = [row for row in dynamic_rows if row.status == "implemented"]
    lines: list[str] = [
        "// Generated by apps/age-engine/scripts/gen_win32_shims.py --write.",
        "// DO NOT EDIT. Re-run the generator; --check verifies byte identity.",
        "//",
        "// Flat boundary wrappers for dynamic exports and the sorted",
        "// kDynamicShimEntries table indexed by GetProcAddress handles.",
        '#include "win32_dynamic_exports.hpp"',
        '#include "win32_shims.hpp"',
        '#include "runtime/dynamic_dispatch.h"',
        '#include "runtime/shim_profile.h"',
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        "namespace age::generated::rt {",
        "",
    ]
    for row in implemented:
        ns, symbol = _dynamic_semantic_parts(row)
        ret = DYNAMIC_RET_TYPES[row.ret]
        wrapper = _dynamic_wrapper_name(row)
        call_args = ["::age::runtime::current_thread()"]
        call_args.extend("arg%d" % index for index in range(row.arity))
        call = "::age::runtime::win32::%s::%s(%s)" % (
            ns,
            symbol,
            ", ".join(call_args),
        )
        lines.append("%s %s(%s) {" % (ret, wrapper, _dynamic_params(row, True)))
        lines.append(
            '    static constinit ::age::runtime::ShimProfSite _prof_site{"%s!%s"};'
            % (ns, symbol)
        )
        lines.append("    ::age::runtime::ShimProfScope _prof_scope(_prof_site);")
        if row.ret == "void":
            lines.append("    %s;" % call)
        else:
            lines.append("    return %s;" % call)
        lines.append("}")
        lines.append("")
    lines.append("}  // namespace age::generated::rt")
    lines.append("")
    lines.append("namespace age::runtime::dynamic_dispatch {")
    lines.append("")
    if implemented:
        lines.append("const DynamicShimEntry kDynamicShimEntries[] = {")
        for row in implemented:
            wrapper = _dynamic_wrapper_name(row)
            arg_tags = ", ".join(["ArgTag::U32"] * row.arity)
            lines.append(
                '    {%s, %s, %du, RetTag::%s, '
                "reinterpret_cast<std::uintptr_t>(&::age::generated::rt::%s), "
                "make_signature_tag(RetTag::%s, {%s})},"
                % (
                    cpp_string(row.module_key),
                    cpp_string(row.export_name),
                    row.arity,
                    DYNAMIC_RET_TAGS[row.ret],
                    wrapper,
                    DYNAMIC_RET_TAGS[row.ret],
                    arg_tags,
                )
            )
        lines.append("};")
        lines.append(
            "const std::size_t kDynamicShimEntryCount = "
            "sizeof(kDynamicShimEntries) / sizeof(kDynamicShimEntries[0]);"
        )
    else:
        lines.append("const DynamicShimEntry kDynamicShimEntries[1] = {")
        lines.append('    {"", "", 0u, RetTag::Void, 0u, 0u},')
        lines.append("};")
        lines.append("const std::size_t kDynamicShimEntryCount = 0;")
    lines.append("")
    lines.append("}  // namespace age::runtime::dynamic_dispatch")
    return "\n".join(lines) + "\n"


def build_com_plan(
    interfaces: list[ComInterfaceRow], methods: list[ComMethodRow]
) -> list[ComSlot]:
    by_interface: dict[str, list[ComMethodRow]] = {}
    for row in methods:
        by_interface.setdefault(row.interface, []).append(row)
    semantic_sigs: dict[tuple[str, str], tuple[int, str]] = {}
    raw_slots: list[ComSlot] = []
    for iface in sorted(interfaces, key=lambda row: row.interface.encode("ascii")):
        by_offset = {row.offset: row for row in by_interface.get(iface.interface, [])}
        iface_san = sanitize_identifier(iface.interface, "iface")
        for slot_index in range(iface.slot_count):
            offset = slot_index * 4
            method = by_offset.get(offset)
            if method is not None:
                ns, symbol = method.semantic.split("::", 1)
                signature = (method.argc, method.ret)
                previous = semantic_sigs.get((ns, symbol))
                if previous is not None and previous != signature:
                    raise ContractError(
                        "COM semantic %s::%s declared with conflicting argc/ret"
                        % (ns, symbol)
                    )
                semantic_sigs[(ns, symbol)] = signature
                raw_slots.append(
                    ComSlot(
                        interface=iface.interface,
                        offset=offset,
                        export_name=method.method,
                        argc=method.argc,
                        ret=method.ret,
                        semantic=method.semantic,
                        trap=False,
                        wrapper="com_method_%s_%s"
                        % (iface_san, sanitize_identifier(method.method, "method")),
                    )
                )
            else:
                raw_slots.append(
                    ComSlot(
                        interface=iface.interface,
                        offset=offset,
                        export_name="unsupported+0x%02X" % offset,
                        argc=0,
                        ret="u32",
                        semantic="",
                        trap=True,
                        wrapper="com_trap_%s_%02X" % (iface_san, offset),
                    )
                )
    ordered = sorted(
        raw_slots,
        key=lambda slot: (
            slot.interface.encode("ascii"),
            slot.export_name.encode("ascii"),
        ),
    )
    if len(ordered) > COM_THUNK_CAPACITY:
        raise ContractError(
            "COM thunk table %d slots exceeds capacity %d"
            % (len(ordered), COM_THUNK_CAPACITY)
        )
    wrappers: dict[str, str] = {}
    for slot in ordered:
        owner = wrappers.get(slot.wrapper)
        if owner is not None:
            raise ContractError(
                "COM wrapper collision: %s for %s and %s"
                % (slot.wrapper, owner, slot.export_name)
            )
        wrappers[slot.wrapper] = "%s::%s" % (slot.interface, slot.export_name)
    planned: list[ComSlot] = []
    for index, slot in enumerate(ordered):
        planned.append(
            replace(
                slot,
                entry_index=index,
                token=COM_THUNK_BASE + index * COM_THUNK_STRIDE,
            )
        )
    return planned


def _com_semantic_parts(semantic: str) -> tuple[str, str]:
    ns, symbol = semantic.split("::", 1)
    return ns, symbol


def _com_params(argc: int, include_type: bool) -> str:
    parts = []
    if include_type:
        parts.append("std::uint32_t self")
        parts.extend("std::uint32_t arg%d" % index for index in range(argc))
    else:
        parts.append("self")
        parts.extend("arg%d" % index for index in range(argc))
    return ", ".join(parts)


def render_com_header(
    interfaces: list[ComInterfaceRow], slots: list[ComSlot]
) -> str:
    declarations: dict[str, dict[str, tuple[int, str]]] = {}
    for slot in slots:
        if slot.trap:
            continue
        ns, symbol = _com_semantic_parts(slot.semantic)
        declarations.setdefault(ns, {})[symbol] = (slot.argc, slot.ret)
    lines: list[str] = [
        "// Generated by apps/age-engine/scripts/gen_win32_shims.py --write.",
        "// DO NOT EDIT. Re-run the generator; --check verifies byte identity.",
        "//",
        "// Inputs (repo-relative):",
        "//   apps/age-engine/shim/contracts/com_interfaces.tsv",
        "//   apps/age-engine/shim/contracts/com_methods.tsv",
        "//",
        "// COM vtable method tokens are opaque 32-bit handles in the reserved",
        "// [kComThunkBase, kComThunkEnd) range.  rt::resolve_fn<Fn> decodes a",
        "// token to the generated flat boundary wrapper and checks SignatureTag.",
        "#pragma once",
        "",
        "#include <cstdint>",
        "",
        '#include "../../src/runtime/os_state.h"',
        '#include "../../src/runtime/shim_profile.h"',
        '#include "../../src/runtime/com.h"',
        "",
        "// ---- COM semantic method declarations ----",
        "",
    ]
    for ns in sorted(declarations):
        lines.append("namespace age::runtime::win32::%s {" % ns)
        lines.append("")
        for symbol in sorted(declarations[ns]):
            argc, ret = declarations[ns][symbol]
            params = ["ThreadCtx& thread"]
            if argc >= 0:
                params.append(_com_params(argc, True))
            lines.append(
                "%s %s(%s);"
                % (DYNAMIC_RET_TYPES[ret], symbol, ", ".join(params))
            )
        lines.append("")
        lines.append("}  // namespace age::runtime::win32::%s" % ns)
        lines.append("")
    lines.extend(
        [
            "// ---- COM vtable specs ----",
            "",
            "namespace age::generated::com {",
            "",
            "const ::age::runtime::ComVtableSpec* find_com_vtable(const char* iface) noexcept;",
            "",
            "}  // namespace age::generated::com",
            "",
        ]
    )
    return "\n".join(lines) + "\n"


def render_com_cpp(slots: list[ComSlot]) -> str:
    lines: list[str] = [
        "// Generated by apps/age-engine/scripts/gen_win32_shims.py --write.",
        "// DO NOT EDIT. Re-run the generator; --check verifies byte identity.",
        "//",
        "// Flat COM vtable boundary wrappers, the kComShimEntries table indexed",
        "// by COM thunk tokens, and the per-interface vtable specs.",
        '#include "win32_com_thunks.hpp"',
        '#include "runtime/dynamic_dispatch.h"',
        '#include "runtime/shim_profile.h"',
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <cstdio>",
        "#include <cstdlib>",
        "#include <cstring>",
        "",
        "namespace age::generated::com {",
        "namespace {",
        "",
    ]
    for slot in slots:
        if slot.trap:
            lines.append(
                "[[noreturn]] std::uint32_t %s(std::uint32_t self) {"
                % slot.wrapper
            )
            lines.append("    (void)self;")
            lines.append(
                '    std::fprintf(stderr, "age-engine COM vtable trap: '
                'iface=%%s method=%%s offset=0x%%02X\\n", %s, %s, 0x%02Xu);'
                % (cpp_string(slot.interface), cpp_string(slot.export_name), slot.offset)
            )
            lines.append("    std::fflush(stderr);")
            lines.append("    std::abort();")
            lines.append("}")
        else:
            ns, symbol = _com_semantic_parts(slot.semantic)
            ret_type = DYNAMIC_RET_TYPES[slot.ret]
            lines.append(
                "%s %s(%s) {"
                % (ret_type, slot.wrapper, _com_params(slot.argc, True))
            )
            lines.append(
                '    static constinit ::age::runtime::ShimProfSite _prof_site{"%s!%s"};'
                % (slot.interface, slot.export_name)
            )
            lines.append("    ::age::runtime::ShimProfScope _prof_scope(_prof_site);")
            call_args = ["::age::runtime::current_thread()"]
            call_args.append("self")
            call_args.extend("arg%d" % index for index in range(slot.argc))
            call = "::age::runtime::win32::%s::%s(%s)" % (
                ns,
                symbol,
                ", ".join(call_args),
            )
            if slot.ret == "void":
                lines.append("    %s;" % call)
            else:
                lines.append("    return %s;" % call)
            lines.append("}")
        lines.append("")
    lines.append("}  // namespace")
    lines.append("")
    lines.append("}  // namespace age::generated::com")
    lines.append("")
    lines.append("namespace age::runtime::dynamic_dispatch {")
    lines.append("")
    if slots:
        lines.append("const DynamicShimEntry kComShimEntries[] = {")
        for slot in slots:
            arg_tags = ", ".join(["ArgTag::U32"] * (1 + slot.argc))
            arity = 1 + slot.argc
            lines.append(
                '    {%s, %s, %du, RetTag::%s, '
                "reinterpret_cast<std::uintptr_t>(&::age::generated::com::%s), "
                "make_signature_tag(RetTag::%s, {%s})},"
                % (
                    cpp_string(slot.interface),
                    cpp_string(slot.export_name),
                    arity,
                    DYNAMIC_RET_TAGS[slot.ret],
                    slot.wrapper,
                    DYNAMIC_RET_TAGS[slot.ret],
                    arg_tags,
                )
            )
        lines.append("};")
        lines.append(
            "const std::size_t kComShimEntryCount = "
            "sizeof(kComShimEntries) / sizeof(kComShimEntries[0]);"
        )
    else:
        lines.append("const DynamicShimEntry kComShimEntries[1] = {")
        lines.append('    {"", "", 0u, RetTag::Void, 0u, 0u},')
        lines.append("};")
        lines.append("const std::size_t kComShimEntryCount = 0;")
    lines.append("")
    lines.append("}  // namespace age::runtime::dynamic_dispatch")
    lines.append("")
    lines.append("namespace age::generated::com {")
    lines.append("")
    grouped: dict[str, list[ComSlot]] = {}
    for slot in slots:
        grouped.setdefault(slot.interface, []).append(slot)
    interface_names = sorted(grouped, key=lambda name: name.encode("ascii"))
    for name in interface_names:
        array_name = "kComVtable_%s" % sanitize_identifier(name, "iface")
        lines.append(
            "const ::age::runtime::ComVtableSlot %s[] = {" % array_name
        )
        for slot in sorted(grouped[name], key=lambda row: row.offset):
            lines.append(
                "    {0x%02Xu, 0x%08Xu},"
                % (slot.offset, slot.token)
            )
        lines.append("};")
        lines.append("")
    if interface_names:
        for name in interface_names:
            array_name = "kComVtable_%s" % sanitize_identifier(name, "iface")
            spec_name = "kComVtableSpec_%s" % sanitize_identifier(name, "iface")
            slot_count = len(grouped[name])
            lines.append(
                "const ::age::runtime::ComVtableSpec %s = {%s, %s, %du};"
                % (spec_name, cpp_string(name), array_name, slot_count)
            )
        lines.append("")
        lines.append(
            "const ::age::runtime::ComVtableSpec* find_com_vtable(const char* iface) noexcept {"
        )
        lines.append("    if (iface == nullptr) return nullptr;")
        lines.append(
            "    static const ::age::runtime::ComVtableSpec* const kSpecs[] = {"
        )
        for name in interface_names:
            spec_name = "kComVtableSpec_%s" % sanitize_identifier(name, "iface")
            lines.append("        &%s," % spec_name)
        lines.append("    };")
        lines.append(
            "    for (const ::age::runtime::ComVtableSpec* spec : kSpecs) {"
        )
        lines.append(
            "        if (std::strcmp(spec->iface, iface) == 0) return spec;"
        )
        lines.append("    }")
        lines.append("    return nullptr;")
        lines.append("}")
    else:
        lines.append(
            "const ::age::runtime::ComVtableSpec* find_com_vtable(const char* iface) noexcept {"
        )
        lines.append("    (void)iface;")
        lines.append("    return nullptr;")
        lines.append("}")
    lines.append("")
    lines.append("}  // namespace age::generated::com")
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
        "implemented": sum(1 for entry in entries if entry.implemented),
        "traps": sum(1 for entry in entries if entry.is_trap),
        "manual_trap": sum(1 for entry in entries if entry.disposition == "manual_trap"),
        "auto_trap": sum(1 for entry in entries if entry.disposition == "auto_trap"),
        "fixed_stdcall": sum(1 for entry in entries if entry.disposition == "fixed_stdcall"),
        "cdecl_varargs": sum(1 for entry in entries if entry.disposition == "cdecl_varargs"),
        "overrides": override_count,
        "dlls": len({entry.dll for entry in entries}),
        "com_interfaces": 0,
        "com_methods": 0,
        "com_thunks": 0,
        "non_ok_statuses": statuses or "-",
    }


def generate(
    contracts_text: str,
    overrides_text: str,
    implemented_text: str = "",
    dynamic_exports_text: str = "",
    com_interfaces_text: str = "",
    com_methods_text: str = "",
) -> tuple[dict[str, str], dict[str, object]]:
    contracts = parse_contracts(contracts_text)
    overrides = parse_overrides(overrides_text)
    implemented = parse_implemented(implemented_text) if implemented_text.strip() else []
    dynamic_rows = (
        parse_dynamic_exports(dynamic_exports_text)
        if dynamic_exports_text.strip()
        else []
    )
    com_interfaces = (
        parse_com_interfaces(com_interfaces_text)
        if com_interfaces_text.strip()
        else []
    )
    com_methods = (
        parse_com_methods(com_methods_text, com_interfaces)
        if com_methods_text.strip()
        else []
    )
    com_slots = build_com_plan(com_interfaces, com_methods)
    wrapper_names: dict[str, str] = {}
    for row in dynamic_rows:
        if row.status != "implemented":
            continue
        wrapper = _dynamic_wrapper_name(row)
        owner = wrapper_names.get(wrapper)
        if owner is not None:
            raise ContractError(
                "dynamic export wrapper collision: %s for %s and %s"
                % (wrapper, owner, row.export_name)
            )
        wrapper_names[wrapper] = row.export_name
    entries = build_plan(contracts, overrides, implemented)
    outputs = {
        "win32_shims.hpp": render_header(entries),
        "win32_shim_catalog.inc": render_catalog(entries),
        "manifest.tsv": render_manifest(entries),
        "win32_shim_stubs.cpp": render_stubs(entries),
        "win32_dynamic_exports.hpp": render_dynamic_header(entries, dynamic_rows),
        "win32_dynamic_exports.cpp": render_dynamic_cpp(dynamic_rows),
        "win32_com_thunks.hpp": render_com_header(com_interfaces, com_slots),
        "win32_com_thunks.cpp": render_com_cpp(com_slots),
    }
    for name, text in outputs.items():
        if "\r" in text:
            raise ContractError("internal error: CR byte in generated %s" % name)
    stats = compute_stats(entries, len(overrides))
    stats["com_interfaces"] = len(com_interfaces)
    stats["com_methods"] = len(com_methods)
    stats["com_thunks"] = len(com_slots)
    return outputs, stats


def stats_line(stats: dict[str, object]) -> str:
    return (
        "slots={slots} ok={ok} non_ok={non_ok} semantic={semantic} "
        "implemented={implemented} traps={traps} "
        "manual_trap={manual_trap} auto_trap={auto_trap} "
        "fixed_stdcall={fixed_stdcall} cdecl_varargs={cdecl_varargs} "
        "overrides={overrides} dlls={dlls} "
        "com_interfaces={com_interfaces} com_methods={com_methods} "
        "com_thunks={com_thunks} non_ok_statuses={non_ok_statuses}"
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

    stubs = outputs["win32_shim_stubs.cpp"]
    expect('#include "win32_shims.hpp"' in stubs, "stubs include shim header")
    expect(stubs.count("::age::generated::rt::detail::stub_win32_shim_trap(0x") == 6,
           "stubs cover every semantic declaration")
    expect(
        "std::uint32_t GetLastError(ThreadCtx& thread) {" in stubs
        and 'stub_win32_shim_trap(0x00001000u, "KERNEL32.dll", "GetLastError", '
            '"GetLastError");' in stubs,
        "stubs zero-arg definition and loud trap call",
    )
    expect(
        "std::uint32_t Foo_00001004(ThreadCtx& thread, std::uint32_t arg0, "
        "std::uint32_t arg1) {"
        in stubs,
        "stubs named-parameter definition",
    )
    expect(
        "std::uint32_t Foo_0000101c(ThreadCtx& thread, std::uint32_t arg0) {" in stubs
        and "namespace age::runtime::win32::other {" in stubs,
        "stubs second collision namespace definition",
    )
    expect("D3DXThing" not in stubs, "trap slot has no semantic stub definition")
    expect("std::uint32_t shim_" not in stubs, "stubs define no machine wrappers")
    expect("age::runtime::win32::kernel32::GetLastError" not in stubs,
           "stubs define functions inside their namespace block")
    expect("return 0;" not in stubs, "stubs never return a silent zero")

    # Determinism: input row order must not matter.
    shuffled = "\n".join(
        ["# synthetic contracts", "\t".join(CONTRACT_COLUMNS)] + list(reversed(rows))
    ) + "\n"
    outputs_again, _ = generate(shuffled, override_text)
    expect(outputs_again == outputs, "input row order does not affect output")
    outputs_repeat, _ = generate(contracts_text, override_text)
    expect(outputs_repeat == outputs, "repeat generation is byte-identical")

    # implemented.tsv skips only the stub definition; header declarations and
    # machine wrappers stay, and unknown/duplicate/trap entries fail closed.
    implemented_text = "\n".join(
        [
            "# synthetic implemented slots",
            "\t".join(IMPLEMENTED_COLUMNS),
            "KERNEL32.dll\tGetLastError\timplemented by a real cpp",
        ]
    ) + "\n"
    implemented_outputs, implemented_stats = generate(
        contracts_text, override_text, implemented_text
    )
    expect(implemented_stats["implemented"] == 1, "implemented stats count")
    expect(implemented_stats["semantic"] == 6, "implemented keeps semantic count")
    implemented_header = implemented_outputs["win32_shims.hpp"]
    expect(
        "std::uint32_t GetLastError(ThreadCtx& thread);" in implemented_header,
        "implemented slot keeps semantic declaration",
    )
    expect(
        "inline std::uint32_t shim_GetLastError() {" in implemented_header,
        "implemented slot keeps machine wrapper",
    )
    implemented_stubs = implemented_outputs["win32_shim_stubs.cpp"]
    expect(
        "std::uint32_t GetLastError(ThreadCtx& thread) {" not in implemented_stubs,
        "implemented slot skips stub definition",
    )
    expect("GetLastError" not in implemented_stubs, "implemented slot absent from stubs")
    expect(
        implemented_stubs.count("::age::generated::rt::detail::stub_win32_shim_trap(0x") == 5,
        "implemented slot removes exactly one stub trap",
    )
    expect(
        "std::uint32_t Foo_00001004(ThreadCtx& thread, std::uint32_t arg0, "
        "std::uint32_t arg1) {" in implemented_stubs,
        "unimplemented slots keep stub definitions",
    )

    header_only_implemented = "\n".join(
        ["# synthetic implemented slots", "\t".join(IMPLEMENTED_COLUMNS)]
    ) + "\n"
    header_only_outputs, header_only_stats = generate(
        contracts_text, override_text, header_only_implemented
    )
    expect(header_only_stats["implemented"] == 0, "empty implemented list")
    expect(header_only_outputs == outputs, "empty implemented list is byte-identical")

    duplicate_implemented = "\n".join(
        [
            "\t".join(IMPLEMENTED_COLUMNS),
            "KERNEL32.dll\tGetLastError\ta",
            "KERNEL32.dll\tGetLastError\tb",
        ]
    ) + "\n"
    expect_raises(
        lambda: generate(contracts_text, override_text, duplicate_implemented),
        "duplicate implemented entry",
    )
    unknown_implemented = "\n".join(
        [
            "\t".join(IMPLEMENTED_COLUMNS),
            "KERNEL32.dll\tNoSuchApi\ta",
        ]
    ) + "\n"
    expect_raises(
        lambda: generate(contracts_text, override_text, unknown_implemented),
        "unknown implemented symbol",
    )
    unknown_dll_implemented = "\n".join(
        [
            "\t".join(IMPLEMENTED_COLUMNS),
            "OTHER.dll\tGetLastError\ta",
        ]
    ) + "\n"
    expect_raises(
        lambda: generate(contracts_text, override_text, unknown_dll_implemented),
        "implemented unknown dll",
    )
    trap_implemented = "\n".join(
        [
            "\t".join(IMPLEMENTED_COLUMNS),
            "d3dx9_43.dll\tD3DXThing\ta",
        ]
    ) + "\n"
    expect_raises(
        lambda: generate(contracts_text, override_text, trap_implemented),
        "implemented trap slot",
    )
    expect_raises(
        lambda: parse_implemented("dll\tsymbol\nKERNEL32.dll\tGetLastError\n"),
        "implemented header mismatch",
    )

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

    # Formal-prototype registry entries all parse and name their import.
    for (dll_name, import_name), prototype_text in FORMAL_PROTOTYPES.items():
        info = parse_prototype(prototype_text)
        expect(info.decl_name == import_name, "formal prototype name %s!%s" % (dll_name, import_name))
        expect(info.convention in ("__stdcall", "__cdecl"), "formal prototype convention")
    expect(len(FORMAL_PROTOTYPES) == 22, "formal prototype registry has all 22 non-ok slots")

    # fixed_stdcall / cdecl_varargs generate real two-layer semantic skeletons
    # (no trap) with named flat uint32_t parameters.
    semantic_rows = [
        contract_row(
            0x2000,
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
            0x2004,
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
            0x2008,
            "d3d9.dll",
            "Direct3DCreate9Ex",
            "Direct3DCreate9Ex",
            "-",
            "-",
            0,
            "-",
            "no_prototype",
            "",
        ),
        contract_row(
            0x200C,
            "d3dx9_43.dll",
            "D3DXMatrixTranslation",
            "D3DXMatrixTranslation",
            "-",
            "-",
            0,
            "-",
            "no_prototype",
            "",
        ),
        contract_row(
            0x2010,
            "d3dx9_43.dll",
            "D3DXCreateEffectFromResourceA",
            "D3DXCreateEffectFromResourceA",
            "-",
            "-",
            0,
            "-",
            "no_prototype",
            "",
        ),
    ]
    semantic_contracts = "\n".join(
        ["# synthetic semantic skeletons", "\t".join(CONTRACT_COLUMNS)] + semantic_rows
    ) + "\n"
    semantic_overrides = "\n".join(
        [
            "# synthetic fixed_stdcall / cdecl_varargs overrides",
            "\t".join(OVERRIDE_COLUMNS),
            "0x00002000\tKERNEL32.dll\tSetFilePointerEx\twide_or_aggregate\tfixed_stdcall\tfive x86 stack slots",
            "0x00002004\tUSER32.dll\twsprintfA\tvarargs\tcdecl_varargs\ttwo fixed args then Args...",
            "0x00002008\td3d9.dll\tDirect3DCreate9Ex\tno_prototype\tfixed_stdcall\tstdcall 2 params",
            "0x0000200C\td3dx9_43.dll\tD3DXMatrixTranslation\tno_prototype\tfixed_stdcall\tstdcall 4 params",
            "0x00002010\td3dx9_43.dll\tD3DXCreateEffectFromResourceA\tno_prototype\tfixed_stdcall\tstdcall 9 params",
        ]
    ) + "\n"
    semantic_outputs, semantic_stats = generate(semantic_contracts, semantic_overrides)
    expect(
        semantic_stats["slots"] == 5
        and semantic_stats["semantic"] == 5
        and semantic_stats["traps"] == 0,
        "fixed_stdcall/cdecl_varargs produce no traps",
    )
    expect(
        semantic_stats["fixed_stdcall"] == 4 and semantic_stats["cdecl_varargs"] == 1,
        "disposition counters",
    )
    semantic_header = semantic_outputs["win32_shims.hpp"]
    expect(
        "std::uint32_t SetFilePointerEx(ThreadCtx& thread, std::uint32_t hFile, "
        "std::uint32_t dist_lo, std::uint32_t dist_hi, std::uint32_t lpNewFilePointer, "
        "std::uint32_t dwMoveMethod);" in semantic_header,
        "SetFilePointerEx semantic five-slot signature",
    )
    expect(
        "inline std::uint32_t shim_SetFilePointerEx(std::uint32_t hFile, std::uint32_t dist_lo, "
        "std::uint32_t dist_hi, std::uint32_t lpNewFilePointer, std::uint32_t dwMoveMethod) {"
        in semantic_header,
        "SetFilePointerEx machine five-slot signature",
    )
    expect(
        "return ::age::runtime::win32::kernel32::SetFilePointerEx("
        "::age::runtime::current_thread(), hFile, dist_lo, dist_hi, lpNewFilePointer, "
        "dwMoveMethod);" in semantic_header,
        "SetFilePointerEx forwarding",
    )
    expect(
        "inline std::uint32_t shim_Direct3DCreate9Ex(std::uint32_t SDKVersion, "
        "std::uint32_t ppD3D) {" in semantic_header,
        "Direct3DCreate9Ex named two-slot wrapper",
    )
    expect(
        "std::uint32_t D3DXMatrixTranslation(ThreadCtx& thread, std::uint32_t pOut, "
        "std::uint32_t x, std::uint32_t y, std::uint32_t z);" in semantic_header,
        "d3dx9 fixed_stdcall four-slot signature",
    )
    expect(
        "std::uint32_t D3DXCreateEffectFromResourceA(ThreadCtx& thread, "
        "std::uint32_t pDevice, std::uint32_t hSrcModule, std::uint32_t pSrcResource, "
        "std::uint32_t pDefines, std::uint32_t pInclude, std::uint32_t Flags, "
        "std::uint32_t pPool, std::uint32_t ppEffect, std::uint32_t ppCompilationErrors);"
        in semantic_header,
        "d3dx9 CreateEffect nine-slot signature",
    )
    expect(
        "std::uint32_t wsprintfA(ThreadCtx& thread, std::uint32_t lpOut, "
        "std::uint32_t lpFmt, ...);" in semantic_header,
        "wsprintfA semantic variadic interface",
    )
    expect(
        "template <typename... Args>\n"
        "inline std::uint32_t shim_wsprintfA(std::uint32_t lpOut, std::uint32_t lpFmt, "
        "Args... args) {\n"
        "    return ::age::runtime::win32::user32::wsprintfA("
        "::age::runtime::current_thread(), lpOut, lpFmt, args...);\n"
        "}" in semantic_header,
        "wsprintfA variadic machine template",
    )
    expect(
        "trap_win32_shim(0x" not in semantic_header,
        "no generated trap calls for semantic dispositions",
    )
    semantic_catalog_entries = [
        line
        for line in semantic_outputs["win32_shim_catalog.inc"].splitlines()
        if line.startswith("AGE_WIN32_SHIM(")
    ]
    expect(
        len(semantic_catalog_entries) == 5
        and all("AGE_WIN32_SHIM_SEMANTIC" in line for line in semantic_catalog_entries),
        "catalog marks fixed_stdcall/cdecl_varargs as semantic",
    )
    semantic_manifest_rows = semantic_outputs["manifest.tsv"].splitlines()[4:]
    expect(
        len(semantic_manifest_rows) == 5
        and all(row.split("\t")[9] != "-" for row in semantic_manifest_rows),
        "manifest gives fixed_stdcall/cdecl_varargs semantic symbols",
    )
    expect(
        any(row.startswith("0x00002004\tUSER32.dll\tuser32\twsprintfA\t")
            and row.split("\t")[6] == "cdecl_varargs"
            for row in semantic_manifest_rows),
        "manifest reports cdecl_varargs disposition",
    )
    semantic_stubs = semantic_outputs["win32_shim_stubs.cpp"]
    expect(
        semantic_stubs.count("::age::generated::rt::detail::stub_win32_shim_trap(0x")
        == 5,
        "semantic outputs get one stub definition each",
    )
    expect(
        "std::uint32_t SetFilePointerEx(ThreadCtx& thread, std::uint32_t hFile, "
        "std::uint32_t dist_lo, std::uint32_t dist_hi, "
        "std::uint32_t lpNewFilePointer, std::uint32_t dwMoveMethod) {" in semantic_stubs,
        "fixed_stdcall stub definition carries the five named slots",
    )
    expect(
        "std::uint32_t wsprintfA(ThreadCtx& thread, std::uint32_t lpOut, "
        "std::uint32_t lpFmt, ...) {" in semantic_stubs,
        "cdecl_varargs stub definition keeps the variadic tail",
    )

    # Semantic dispositions reject missing or inconsistent formal prototypes.
    missing_formal = "\n".join(
        [
            "\t".join(OVERRIDE_COLUMNS),
            "0x00001010\td3dx9_43.dll\tD3DXThing\tno_prototype\tfixed_stdcall\tno registry entry",
        ]
    ) + "\n"
    expect_raises(
        lambda: generate(contracts_text, missing_formal),
        "fixed_stdcall without registry prototype",
    )
    wrong_convention = "\n".join(
        [
            "\t".join(OVERRIDE_COLUMNS),
            "0x00002004\tUSER32.dll\twsprintfA\tvarargs\tfixed_stdcall\tregistry is cdecl",
        ]
    ) + "\n"
    expect_raises(
        lambda: generate(semantic_contracts, wrong_convention),
        "fixed_stdcall rejects a __cdecl registry prototype",
    )
    wrong_cdecl = "\n".join(
        [
            "\t".join(OVERRIDE_COLUMNS),
            "0x00002000\tKERNEL32.dll\tSetFilePointerEx\twide_or_aggregate\tcdecl_varargs\tregistry is stdcall",
        ]
    ) + "\n"
    expect_raises(
        lambda: generate(semantic_contracts, wrong_cdecl),
        "cdecl_varargs rejects a __stdcall registry prototype",
    )
    non_varargs_contract = semantic_contracts.replace(
        "\t2\t1\t-\tvarargs\t", "\t2\t0\t-\tvarargs\t"
    )
    expect_raises(
        lambda: generate(non_varargs_contract, semantic_overrides),
        "cdecl_varargs requires a varargs contract row",
    )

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

    # COM interface/method contracts (Batch 1a).
    com_iface_header = "\t".join(COM_INTERFACE_COLUMNS)
    com_method_header = "\t".join(COM_METHOD_COLUMNS)
    com_ifaces_text = "\n".join(
        [
            com_iface_header,
            "IUnknown\t3\tbase",
            "IFoo\t4\tfour slots",
        ]
    ) + "\n"
    com_methods_text = "\n".join(
        [
            com_method_header,
            "IUnknown\t0x00\tQueryInterface\t2\tu32\tcom::com_IUnknown_QueryInterface\tqi",
            "IUnknown\t0x04\tAddRef\t0\tu32\tcom::com_IUnknown_AddRef\taddref",
            "IUnknown\t0x08\tRelease\t0\tu32\tcom::com_IUnknown_Release\trelease",
            "IFoo\t0x04\tBar\t1\tu32\tfoo::foo_Bar\tone arg",
            "IFoo\t0x0C\tBaz\t0\tu32\tfoo::foo_Baz\tlast slot",
        ]
    ) + "\n"
    com_ifaces = parse_com_interfaces(com_ifaces_text)
    expect(len(com_ifaces) == 2 and com_ifaces[0].interface == "IFoo", "COM interfaces parsed/sorted")
    com_methods = parse_com_methods(com_methods_text, com_ifaces)
    expect(len(com_methods) == 5, "COM methods parsed")
    com_slots = build_com_plan(com_ifaces, com_methods)
    expect(len(com_slots) == 7, "COM plan fills every slot (including traps)")
    expect(
        [(slot.interface, slot.export_name) for slot in com_slots]
        == sorted((slot.interface, slot.export_name) for slot in com_slots),
        "COM entries sorted by (interface, export_name)",
    )
    expect(
        sorted(slot.offset for slot in com_slots if slot.interface == "IFoo")
        == [0x00, 0x04, 0x08, 0x0C],
        "COM plan offsets are contiguous",
    )
    expect(
        sum(1 for slot in com_slots if slot.trap) == 2
        and all(slot.export_name.startswith("unsupported+0x") for slot in com_slots if slot.trap),
        "COM unlisted slots become traps",
    )
    expect(all(
        slot.token == COM_THUNK_BASE + slot.entry_index * COM_THUNK_STRIDE
        for slot in com_slots
    ), "COM token = base + index * stride")
    expect(
        len({slot.token for slot in com_slots}) == len(com_slots)
        and all(
            COM_THUNK_BASE <= slot.token
            < COM_THUNK_BASE + COM_THUNK_CAPACITY * COM_THUNK_STRIDE
            for slot in com_slots
        )
        and all(slot.token % COM_THUNK_STRIDE == 0 for slot in com_slots),
        "COM tokens are unique, aligned and in range",
    )
    com_outputs, com_stats = generate(
        contracts_text, override_text, "", "", com_ifaces_text, com_methods_text
    )
    expect(set(com_outputs) == set(OUTPUT_NAMES), "COM generation emits all outputs")
    expect(
        com_stats["com_interfaces"] == 2
        and com_stats["com_methods"] == 5
        and com_stats["com_thunks"] == 7,
        "COM stats count interfaces/methods/thunks",
    )
    com_header = com_outputs["win32_com_thunks.hpp"]
    com_cpp = com_outputs["win32_com_thunks.cpp"]
    expect(
        "std::uint32_t foo_Bar(ThreadCtx& thread, std::uint32_t self, "
        "std::uint32_t arg0);" in com_header,
        "COM header declares semantic methods",
    )
    expect(
        "const ::age::runtime::ComVtableSpec* find_com_vtable(const char* iface) noexcept;"
        in com_header,
        "COM header declares find_com_vtable",
    )
    expect(
        '{"IUnknown", "AddRef", 1u, RetTag::U32,' in com_cpp
        and '{"IUnknown", "QueryInterface", 3u, RetTag::U32,' in com_cpp,
        "COM cpp table carries arity = 1 + argc",
    )
    expect(
        "make_signature_tag(RetTag::U32, {ArgTag::U32, ArgTag::U32, ArgTag::U32})"
        in com_cpp,
        "COM signature tag matches QueryInterface arity 3",
    )
    expect(
        '{"IFoo", "unsupported+0x00", 1u, RetTag::U32,' in com_cpp
        and "com_trap_IFoo_00" in com_cpp,
        "COM trap slot wrapper/table entry generated",
    )
    expect(
        "const ::age::runtime::ComVtableSlot kComVtable_IFoo[]" in com_cpp
        and '{"IFoo", kComVtable_IFoo, 4u}' in com_cpp,
        "COM vtable spec has slot_count entries",
    )
    for name in ("win32_com_thunks.hpp", "win32_com_thunks.cpp"):
        expect("\r" not in com_outputs[name] and com_outputs[name].endswith("\n"),
               "COM output is LF-only: " + name)

    empty_com_outputs, empty_com_stats = generate(
        contracts_text, override_text, "", "", "", ""
    )
    expect(
        empty_com_stats["com_interfaces"] == 0
        and empty_com_stats["com_methods"] == 0
        and empty_com_stats["com_thunks"] == 0,
        "empty COM tables produce zero counts",
    )
    empty_com_cpp = empty_com_outputs["win32_com_thunks.cpp"]
    expect(
        "kComShimEntryCount = 0;" in empty_com_cpp
        and "const DynamicShimEntry kComShimEntries[1]" in empty_com_cpp,
        "empty COM table emits a valid sentinel",
    )
    expect("return nullptr;" in empty_com_cpp, "empty COM tables: find_com_vtable returns null")

    expect_raises(
        lambda: parse_com_interfaces("\n".join([com_iface_header, "IFoo\t4\ta", "IFoo\t4\tb"])),
        "duplicate COM interface",
    )
    expect_raises(
        lambda: parse_com_interfaces("\n".join([com_iface_header, "IFoo\t0\tbad"])),
        "COM slot_count out of range",
    )
    expect_raises(
        lambda: parse_com_interfaces("\n".join([com_iface_header, "1Foo\t4\tbad"])),
        "bad COM interface name",
    )
    expect_raises(
        lambda: parse_com_methods(
            com_method_header + "\nNope\t0x00\tX\t0\tu32\tnope::X\tn\n",
            com_ifaces,
        ),
        "COM method unknown interface",
    )
    expect_raises(
        lambda: parse_com_methods(
            "\n".join([
                com_method_header,
                "IFoo\t0x04\tBar\t1\tu32\tfoo::foo_Bar\ta",
                "IFoo\t0x04\tBaz\t0\tu32\tfoo::foo_Baz\tb",
            ]) + "\n",
            com_ifaces,
        ),
        "COM duplicate offset",
    )
    expect_raises(
        lambda: parse_com_methods(
            "\n".join([
                com_method_header,
                "IFoo\t0x04\tBar\t1\tu32\tfoo::foo_Bar\ta",
                "IFoo\t0x08\tBar\t0\tu32\tfoo::foo_Baz\tb",
            ]) + "\n",
            com_ifaces,
        ),
        "COM duplicate method name",
    )
    expect_raises(
        lambda: parse_com_methods(
            com_method_header + "\nIFoo\t0x02\tBar\t1\tu32\tfoo::foo_Bar\ta\n",
            com_ifaces,
        ),
        "COM misaligned offset",
    )
    expect_raises(
        lambda: parse_com_methods(
            com_method_header + "\nIFoo\t0x10\tBar\t1\tu32\tfoo::foo_Bar\ta\n",
            com_ifaces,
        ),
        "COM offset outside interface",
    )
    expect_raises(
        lambda: parse_com_methods(
            com_method_header + "\nIFoo\t0x04\tBar\t60\tu32\tfoo::foo_Bar\ta\n",
            com_ifaces,
        ),
        "COM argc above 59",
    )
    expect_raises(
        lambda: parse_com_methods(
            com_method_header + "\nIFoo\t0x04\tBar\t1\tptr\tfoo::foo_Bar\ta\n",
            com_ifaces,
        ),
        "COM unknown return tag",
    )
    expect_raises(
        lambda: parse_com_methods(
            com_method_header + "\nIFoo\t0x04\tBar\t1\tu32\tfoo_Bar\ta\n",
            com_ifaces,
        ),
        "COM malformed semantic",
    )
    expect_raises(
        lambda: build_com_plan(
            com_ifaces,
            parse_com_methods(
                "\n".join([
                    com_method_header,
                    "IFoo\t0x04\tBar\t1\tu32\tshared::Same\ta",
                    "IFoo\t0x08\tBaz\t2\tu32\tshared::Same\tb",
                ]) + "\n",
                com_ifaces,
            ),
        ),
        "COM semantic conflicting signature",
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
    parser.add_argument("--implemented", type=Path, default=DEFAULT_IMPLEMENTED)
    parser.add_argument("--dynamic-exports", type=Path, default=DEFAULT_DYNAMIC_EXPORTS)
    parser.add_argument("--com-interfaces", type=Path, default=DEFAULT_COM_INTERFACES)
    parser.add_argument("--com-methods", type=Path, default=DEFAULT_COM_METHODS)
    parser.add_argument("--out-dir", type=Path, default=DEFAULT_OUT_DIR)
    args = parser.parse_args(argv)

    if args.selftest:
        return selftest()

    try:
        contracts_text = args.contracts.read_text(encoding="utf-8")
        overrides_text = args.overrides.read_text(encoding="utf-8")
        if args.implemented == DEFAULT_IMPLEMENTED and not args.implemented.is_file():
            implemented_text = ""
        else:
            implemented_text = args.implemented.read_text(encoding="utf-8")
        if (
            args.dynamic_exports == DEFAULT_DYNAMIC_EXPORTS
            and not args.dynamic_exports.is_file()
        ):
            dynamic_exports_text = ""
        else:
            dynamic_exports_text = args.dynamic_exports.read_text(encoding="utf-8")
        if (
            args.com_interfaces == DEFAULT_COM_INTERFACES
            and not args.com_interfaces.is_file()
        ):
            com_interfaces_text = ""
        else:
            com_interfaces_text = args.com_interfaces.read_text(encoding="utf-8")
        if args.com_methods == DEFAULT_COM_METHODS and not args.com_methods.is_file():
            com_methods_text = ""
        else:
            com_methods_text = args.com_methods.read_text(encoding="utf-8")
    except OSError as error:
        print("error: %s" % error, file=sys.stderr)
        return 2
    try:
        outputs, stats = generate(
            contracts_text,
            overrides_text,
            implemented_text,
            dynamic_exports_text,
            com_interfaces_text,
            com_methods_text,
        )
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
