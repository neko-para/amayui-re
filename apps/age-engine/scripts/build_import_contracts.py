#!/usr/bin/env python3
"""Build/verify the S2c-r2 import signature contracts.

Read-only over the corpus PE and IDA .lst.  The output is a frozen, deterministic
10-column TSV consumed by the body-emit driver as the eighth input argument.

Sources:
  * PE optional-header import directory (DataDirectory[1]); the import table
    walk mirrors the product PeImage semantics (no hard-coded RVA,
    OriginalFirstThunk == 0, by-ordinal, duplicate DLL rejection).
  * IDA .lst data definition comments at the import slot EAs.

The script supports:
  --selftest   built-in parser/PE/identity checks (does not read the corpus)
  --check      regenerate and compare byte-for-byte with the existing TSV
  --stats      coverage table (PE imports, prototype/status counts, B usage)
  --out PATH   output TSV path (default: apps/age-engine/abi/import-contracts.tsv)
  --pe PATH    corpus PE path
  --lst PATH   corpus .lst path
  --sites PATH target-resolution census sites.tsv (for B coverage; '-' = off)
"""

from __future__ import annotations

import argparse
import hashlib
import re
import struct
import sys
from collections import defaultdict
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_PE = REPO_ROOT / "corpus" / "assets" / "age" / "AGE.EXE__dumped.sectfix.EXE"
DEFAULT_LST = REPO_ROOT / "corpus" / "disasm" / "files" / "AGE.EXE__dumped.sectfix.EXE.lst"
DEFAULT_OUT = REPO_ROOT / "apps" / "age-engine" / "abi" / "import-contracts.tsv"
DEFAULT_SITES = (
    REPO_ROOT / "docs" / "05-redesign" / "2026-12-21-lift-body-codegen" /
    "census" / "target-resolution-census" / "sites.tsv"
)

VERSION_LINE = "# age-import-contracts v1"
COLUMN_HEADER = (
    "slot_ea\tdll\timport_key\tlisting_name\tproto_conv\tproto_nargs\t"
    "varargs\tstack_slots\tstatus\tprototype"
)

KNOWN_CONVENTIONS = (
    "__stdcall",
    "__cdecl",
    "__fastcall",
    "__thiscall",
    "__vectorcall",
)
# Known >32-bit / aggregate tokens, matched by exact identifier equality (not
# substring).  `struct`/`union` are keywords; any by-value occurrence rejects.
WIDE_TOKENS = frozenset(
    {
        "__int64",
        "LONGLONG",
        "ULONGLONG",
        "LARGE_INTEGER",
        "ULARGE_INTEGER",
        "DWORD64",
        "QWORD",
        "double",
        "float",
        "FILETIME",
        "SYSTEMTIME",
        "POINT",
        "SIZE",
        "RECT",
        "MSG",
        "MMCKINFO",
        "JOYINFO",
        "JOYINFOEX",
        "SECURITY_ATTRIBUTES",
        "OVERLAPPED",
        "GUID",
        "LUID",
        "VARIANT",
        "PROPVARIANT",
        "struct",
        "union",
    }
)
ATTRIBUTE_TOKENS = frozenset(KNOWN_CONVENTIONS) | frozenset(
    {
        "__noreturn",
        "__declspec",
        "__w64",
        "__forceinline",
        "__inline",
        "__restrict",
        "__unaligned",
        "const",
        "volatile",
    }
)

STATUS_ORDER = (
    "no_prototype",
    "parse_error",
    "label_mismatch",
    "varargs",
    "non_stdcall",
    "wide_or_aggregate",
    "too_many_args",
    "ok",
)


class ImportParseError(Exception):
    pass


def _u16(data: bytes, offset: int) -> int:
    return struct.unpack_from("<H", data, offset)[0]


def _u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


class PeImage:
    """Minimal PE32 reader mirroring product PeImage import semantics."""

    def __init__(self, data: bytes):
        self.data = data
        self.sha256 = hashlib.sha256(data).hexdigest()
        self._parse_headers()
        self.imports = self._parse_imports()

    def _parse_headers(self) -> None:
        data = self.data
        if len(data) < 0x40:
            raise ImportParseError("file too small for a DOS header")
        pe = _u32(data, 0x3C)
        if pe + 24 > len(data) or data[pe : pe + 4] != b"PE\0\0":
            raise ImportParseError("missing PE signature")
        self.machine = _u16(data, pe + 4)
        if self.machine != 0x014C:
            raise ImportParseError("not a 32-bit x86 (0x014C) image")
        self.number_of_sections = _u16(data, pe + 6)
        self.size_of_optional_header = _u16(data, pe + 20)
        opt = pe + 24
        if opt + self.size_of_optional_header > len(data) or self.size_of_optional_header < 96:
            raise ImportParseError("optional header is truncated")
        if _u16(data, opt) != 0x010B:
            raise ImportParseError("not a PE32 optional header (magic 0x010B)")
        self.image_base = _u32(data, opt + 28)
        self.size_of_headers = _u32(data, opt + 60)
        self.number_of_rva_and_sizes = _u32(data, opt + 92)
        self.import_directory_rva = 0
        self.import_directory_size = 0
        if self.number_of_rva_and_sizes >= 2:
            self.import_directory_rva = _u32(data, opt + 96 + 8)
            self.import_directory_size = _u32(data, opt + 96 + 12)
        if self.number_of_rva_and_sizes > 16:
            raise ImportParseError("NumberOfRvaAndSizes exceeds the PE32 table")
        self.sections = []
        table = opt + self.size_of_optional_header
        if table + 40 * self.number_of_sections > len(data):
            raise ImportParseError("section table is truncated")
        for index in range(self.number_of_sections):
            base = table + index * 40
            name = data[base : base + 8].rstrip(b"\0").decode("latin1")
            vsize = _u32(data, base + 8)
            va = _u32(data, base + 12)
            raw_size = _u32(data, base + 16)
            raw_offset = _u32(data, base + 20)
            characteristics = _u32(data, base + 36)
            self.sections.append(
                {
                    "name": name,
                    "va": va,
                    "vsize": vsize,
                    "raw_size": raw_size,
                    "raw_offset": raw_offset,
                    "characteristics": characteristics,
                    "executable": bool(characteristics & 0x20000000),
                }
            )

    def section_of_rva(self, rva: int):
        for section in self.sections:
            if rva < section["va"]:
                continue
            if rva - section["va"] < section["vsize"]:
                return section
        return None

    def map_raw_at(self, rva: int):
        data = self.data
        if rva < self.size_of_headers:
            limit = min(self.size_of_headers, len(data))
            if rva >= limit:
                return None
            return (rva, limit - rva)
        for section in self.sections:
            if rva < section["va"]:
                continue
            delta = rva - section["va"]
            if delta >= section["vsize"]:
                continue
            if delta >= section["raw_size"]:
                return None
            return (section["raw_offset"] + delta, section["raw_size"] - delta)
        return None

    def map_raw_span(self, rva: int, length: int):
        if length == 0:
            return 0
        mapped = self.map_raw_at(rva)
        if mapped is None:
            return None
        offset, available = mapped
        if available < length:
            return None
        return offset

    def read_ascii(self, rva: int) -> str:
        mapped = self.map_raw_at(rva)
        if mapped is None:
            raise ImportParseError("RVA 0x%08X is not backed by raw data" % rva)
        offset, available = mapped
        blob = self.data[offset : offset + available]
        nul = blob.find(b"\0")
        if nul < 0:
            raise ImportParseError("RVA 0x%08X has no NUL terminator" % rva)
        return blob[:nul].decode("latin1")

    def _parse_imports(self):
        if self.import_directory_rva == 0:
            return []
        imports = []
        seen_slots = set()
        seen_dlls = {}
        descriptor_index = 0
        while True:
            if descriptor_index > 0xFFFFFFFF:
                raise ImportParseError("import descriptor index exceeds 32 bits")
            descriptor_rva64 = self.import_directory_rva + descriptor_index * 20
            if descriptor_rva64 > 0xFFFFFFFF:
                raise ImportParseError(
                    "import descriptor table is not terminated by an all-zero descriptor"
                )
            descriptor_offset = self.map_raw_span(int(descriptor_rva64), 20)
            if descriptor_offset is None:
                raise ImportParseError(
                    "import descriptor #%d at RVA 0x%08X is not backed by raw data"
                    % (descriptor_index, descriptor_rva64)
                )
            oft = _u32(self.data, descriptor_offset + 0)
            tds = _u32(self.data, descriptor_offset + 4)
            fc = _u32(self.data, descriptor_offset + 8)
            name_rva = _u32(self.data, descriptor_offset + 12)
            ft = _u32(self.data, descriptor_offset + 16)
            if oft == 0 and tds == 0 and fc == 0 and name_rva == 0 and ft == 0:
                break
            if name_rva == 0:
                raise ImportParseError(
                    "import descriptor #%d has Name RVA 0" % descriptor_index
                )
            if ft == 0:
                raise ImportParseError(
                    "import descriptor #%d has FirstThunk 0" % descriptor_index
                )
            dll = self.read_ascii(name_rva)
            if dll == "":
                raise ImportParseError(
                    "import descriptor #%d has an empty module name" % descriptor_index
                )
            folded = "".join(
                chr(ord(ch) - 32) if "a" <= ch <= "z" else ch for ch in dll
            )
            if folded in seen_dlls:
                raise ImportParseError(
                    "duplicate import descriptor DLL name '%s' at descriptor #%d"
                    % (dll, descriptor_index)
                )
            seen_dlls[folded] = descriptor_index
            name_array_rva = oft if oft != 0 else ft
            thunk_index = 0
            while True:
                if thunk_index > 0xFFFFFFFF:
                    raise ImportParseError(
                        "import thunk index exceeds 32 bits in descriptor #%d"
                        % descriptor_index
                    )
                thunk_rva64 = name_array_rva + thunk_index * 4
                if thunk_rva64 > 0xFFFFFFFF:
                    raise ImportParseError(
                        "import thunk table has no zero terminator in descriptor #%d"
                        % descriptor_index
                    )
                thunk_offset = self.map_raw_span(int(thunk_rva64), 4)
                if thunk_offset is None:
                    raise ImportParseError(
                        "import thunk #%d at RVA 0x%08X is not backed by raw data"
                        % (thunk_index, thunk_rva64)
                    )
                value = _u32(self.data, thunk_offset)
                if value == 0:
                    break
                slot_rva64 = ft + thunk_index * 4
                if slot_rva64 > 0xFFFFFFFF:
                    raise ImportParseError(
                        "IAT slot RVA overflows 32 bits in descriptor #%d"
                        % descriptor_index
                    )
                slot_rva = int(slot_rva64)
                if self.section_of_rva(slot_rva) is None:
                    raise ImportParseError(
                        "IAT slot RVA 0x%08X is not in any mapped section" % slot_rva
                    )
                slot_ea64 = self.image_base + slot_rva
                if slot_ea64 > 0xFFFFFFFF:
                    raise ImportParseError("IAT slot EA overflows 32 bits")
                slot_ea = int(slot_ea64)
                if slot_ea in seen_slots:
                    raise ImportParseError("duplicate IAT slot EA 0x%08X" % slot_ea)
                seen_slots.add(slot_ea)
                if value & 0x80000000:
                    if value & 0x7FFF0000:
                        raise ImportParseError(
                            "ordinal import thunk 0x%08X has invalid high bits"
                            % value
                        )
                    by_ordinal = True
                    ordinal = value & 0xFFFF
                    name = ""
                    hint = 0
                else:
                    hint_span = self.map_raw_span(value, 2)
                    if hint_span is None:
                        raise ImportParseError(
                            "hint/name RVA 0x%08X is not backed by raw data" % value
                        )
                    hint = _u16(self.data, hint_span)
                    if value + 2 > 0xFFFFFFFF:
                        raise ImportParseError("hint/name RVA overflows 32 bits")
                    name = self.read_ascii(value + 2)
                    if name == "":
                        raise ImportParseError(
                            "import thunk #%d has an empty function name" % thunk_index
                        )
                    by_ordinal = False
                    ordinal = 0
                imports.append(
                    {
                        "slot_ea": slot_ea,
                        "dll": dll,
                        "by_ordinal": by_ordinal,
                        "ordinal": ordinal,
                        "name": name,
                        "import_key": ("#%d" % ordinal) if by_ordinal else name,
                        "hint": hint,
                        "descriptor_index": descriptor_index,
                        "slot_index": thunk_index,
                        "original_first_thunk": oft,
                        "first_thunk": ft,
                        "name_array_from_first_thunk": oft == 0,
                    }
                )
                thunk_index += 1
            descriptor_index += 1
        return imports


# ---------------------------------------------------------------------------
# .lst parsing
# ---------------------------------------------------------------------------

SECTION_LINE = re.compile(r"^([A-Za-z0-9_.$?@]*):([0-9A-Fa-f]{8})(?:\s(.*))?$")
DATA_DIRECTIVES = {"db", "dw", "dd", "dq", "dt", "dp", "df"}


def parse_listing(path: Path):
    """Return (comments_by_ea, labels_by_ea) for every EA in the .lst."""
    comments = defaultdict(list)
    labels = {}
    with path.open("r", encoding="utf-8", errors="replace") as handle:
        for raw_line in handle:
            line = raw_line.rstrip("\n")
            if line.endswith("\r"):
                line = line[:-1]
            match = SECTION_LINE.match(line)
            if not match:
                continue
            # Instruction/code segments are not data definitions; the census
            # ignores non-import code comments (only data-defined EAs and their
            # adjacent comments participate in the contract).
            if match.group(1) in (".text", "poly"):
                continue
            ea = int(match.group(2), 16)
            rest = (match.group(3) or "").strip()
            if not rest:
                continue
            if rest.startswith(";"):
                comments[ea].append(rest[1:].strip())
                continue
            body = rest.split(";", 1)[0].rstrip()
            semi = rest.find(";")
            trailing = rest[semi + 1 :].strip() if semi >= 0 else ""
            if body.endswith(":"):
                name = body[:-1].strip()
                if name:
                    labels.setdefault(ea, name.split()[0])
                continue
            tokens = body.split()
            if len(tokens) >= 2 and tokens[1].lower() in DATA_DIRECTIVES:
                labels.setdefault(ea, tokens[0])
                if trailing:
                    comments[ea].append(trailing)
    return comments, labels


# ---------------------------------------------------------------------------
# Prototype shape / parsing
# ---------------------------------------------------------------------------


def _match_paren(text: str, start: int):
    depth = 0
    for index in range(start, len(text)):
        ch = text[index]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return index
    return None


def find_fp_shape(text: str):
    """Locate the first top-level group containing '*' and its param group.

    Returns (decl_group, params_text) or ("malformed", decl_group, None) when
    the declaration group is not followed by a parameter group, or None when
    the comment has no function-pointer declaration shape.
    """
    i = 0
    n = len(text)
    while i < n:
        if text[i] != "(":
            i += 1
            continue
        close = _match_paren(text, i)
        if close is None:
            return None
        group = text[i + 1 : close]
        if "*" not in group:
            i = close + 1
            continue
        k = close + 1
        while k < n and text[k].isspace():
            k += 1
        if k >= n or text[k] != "(":
            return ("malformed", group, None)
        param_close = _match_paren(text, k)
        if param_close is None:
            return ("malformed", group, None)
        return (group, text[k + 1 : param_close])
    return None


def declaration_name(decl_group: str):
    star = decl_group.find("*")
    if star < 0:
        return None
    for match in re.finditer(r"[A-Za-z_][A-Za-z0-9_]*", decl_group[star + 1 :]):
        token = match.group(0)
        if token in ATTRIBUTE_TOKENS:
            continue
        return token
    return None


def extract_convention(decl_group: str):
    tokens = re.findall(r"__[A-Za-z_][A-Za-z0-9_]*", decl_group)
    known = [token for token in tokens if token in KNOWN_CONVENTIONS]
    unique = set(known)
    if len(unique) > 1:
        return None, True  # multiple distinct conventions -> parse_error
    return (known[0] if known else None), False


def split_params(text: str):
    if text.strip() == "":
        return []
    parts = []
    current = []
    depth = 0
    for ch in text:
        if ch in "([{<":
            depth += 1
        elif ch in ")]}>":
            depth -= 1
            if depth < 0:
                return None
        if ch == "," and depth == 0:
            parts.append("".join(current).strip())
            current = []
        else:
            current.append(ch)
    if depth != 0:
        return None
    parts.append("".join(current).strip())
    if any(part == "" for part in parts):
        return None
    return parts


def is_wide_by_value(param: str) -> bool:
    if "*" in param or "[" in param:
        return False  # pointer / array / function-pointer form: one slot
    identifiers = re.findall(r"[A-Za-z_][A-Za-z0-9_]*", param)
    for token in identifiers:
        if token in WIDE_TOKENS:
            return True
    long_count = sum(1 for token in identifiers if token.lower() == "long")
    if long_count >= 2:
        return True
    return False


def analyze_prototype(text: str):
    """Parse a single candidate prototype comment.

    Returns (ok, info) where info has keys: declared_name, conv, nargs,
    varargs, wide, malformed.
    """
    shape = find_fp_shape(text)
    if shape is None:
        return False, {"malformed": True, "declared_name": None, "conv": None,
                       "nargs": None, "varargs": False, "wide": False}
    if shape[0] == "malformed":
        return False, {"malformed": True, "declared_name": declaration_name(shape[1]),
                       "conv": None, "nargs": None, "varargs": False, "wide": False}
    decl_group, params_text = shape
    name = declaration_name(decl_group)
    conv, multi_conv = extract_convention(decl_group)
    if multi_conv or name is None:
        return False, {"malformed": True, "declared_name": name, "conv": conv,
                       "nargs": None, "varargs": False, "wide": False}
    params = split_params(params_text)
    if params is None:
        return False, {"malformed": True, "declared_name": name, "conv": conv,
                       "nargs": None, "varargs": False, "wide": False}
    varargs = False
    fixed = []
    for param in params:
        if param.strip() == "...":
            varargs = True
            continue
        if "..." in param:
            return False, {"malformed": True, "declared_name": name, "conv": conv,
                           "nargs": None, "varargs": False, "wide": False}
        fixed.append(param)
    if any(param.strip().lower() == "void" for param in params):
        if len(params) != 1 or varargs:
            return False, {"malformed": True, "declared_name": name, "conv": conv,
                           "nargs": None, "varargs": False, "wide": False}
        fixed = []
    wide = any(is_wide_by_value(param) for param in fixed)
    return True, {
        "declared_name": name,
        "conv": conv,
        "nargs": len(fixed),
        "varargs": varargs,
        "wide": wide,
        "malformed": False,
        "params_text": params_text,
    }


def normalize_prototype(text: str) -> str:
    return text.replace("\t", " ").replace("\r", " ").replace("\n", " ")


def build_contract_row(pe_import, comments, label):
    """Build one TSV row (dict of string fields) for a PE import slot."""
    candidates = []
    for comment in comments:
        shape = find_fp_shape(comment)
        if shape is not None:
            candidates.append(comment)
    row = {
        "slot_ea": "0x%08X" % pe_import["slot_ea"],
        "dll": pe_import["dll"],
        "import_key": pe_import["import_key"],
        "listing_name": label if label else "-",
        "proto_conv": "-",
        "proto_nargs": "-",
        "varargs": "0",
        "stack_slots": "-",
        "status": "no_prototype",
        "prototype": "",
    }
    if len(candidates) == 0:
        return row
    prototype = candidates[0]
    row["prototype"] = normalize_prototype(prototype)
    if len(candidates) > 1:
        row["status"] = "parse_error"
        return row
    ok, info = analyze_prototype(prototype)
    if not ok:
        row["status"] = "parse_error"
        return row
    conv = info["conv"]
    nargs = info["nargs"]
    varargs = info["varargs"]
    wide = info["wide"]
    row["proto_conv"] = conv if conv else "-"
    row["proto_nargs"] = str(nargs)
    row["varargs"] = "1" if varargs else "0"
    label_text = label if label else None
    declared = info["declared_name"]
    name_mismatch = False
    if label_text is None:
        name_mismatch = True
    else:
        if pe_import["by_ordinal"]:
            if declared != label_text:
                name_mismatch = True
        else:
            if label_text != pe_import["name"] or declared != label_text:
                name_mismatch = True
    if name_mismatch:
        row["status"] = "label_mismatch"
    elif varargs:
        row["status"] = "varargs"
    elif conv != "__stdcall":
        row["status"] = "non_stdcall"
    elif wide:
        row["status"] = "wide_or_aggregate"
    elif nargs > 16:
        row["status"] = "too_many_args"
    else:
        row["status"] = "ok"
        row["stack_slots"] = str(nargs)
    return row


def build_rows(pe: PeImage, comments, labels):
    rows = []
    for pe_import in pe.imports:
        slot = pe_import["slot_ea"]
        rows.append(
            build_contract_row(
                pe_import, comments.get(slot, []), labels.get(slot)
            )
        )
    rows.sort(key=lambda row: int(row["slot_ea"], 16))
    return rows


def render_tsv(rows, pe_sha: str, lst_sha: str) -> str:
    lines = [
        VERSION_LINE,
        "# pe_sha256 " + pe_sha,
        "# lst_sha256 " + lst_sha,
        "# generated_by build_import_contracts.py",
        COLUMN_HEADER,
    ]
    for row in rows:
        lines.append(
            "\t".join(
                [
                    row["slot_ea"],
                    row["dll"],
                    row["import_key"],
                    row["listing_name"],
                    row["proto_conv"],
                    row["proto_nargs"],
                    row["varargs"],
                    row["stack_slots"],
                    row["status"],
                    row["prototype"],
                ]
            )
        )
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------
# Statistics
# ---------------------------------------------------------------------------

STATUS_KEYS = {
    "ok": "ok",
    "varargs": "varargs",
    "non_stdcall": "non_stdcall",
    "no_prototype": "no_prototype",
    "parse_error": "parse_error",
    "wide_or_aggregate": "wide_or_aggregate",
    "too_many_args": "too_many_args",
    "label_mismatch": "label_mismatch",
}


def load_sites(path: Path):
    rows = []
    with path.open("r", encoding="utf-8", errors="replace") as handle:
        header = handle.readline().rstrip("\n").split("\t")
        index = {name: position for position, name in enumerate(header)}
        for line in handle:
            line = line.rstrip("\n")
            if not line:
                continue
            fields = line.split("\t")
            if len(fields) < len(header):
                fields += [""] * (len(header) - len(fields))
            rows.append(fields)
    return header, index, rows


def print_stats(pe: PeImage, rows, comments, labels, sites_path):
    status_counts = {key: 0 for key in STATUS_KEYS}
    for row in rows:
        status_counts[row["status"]] += 1
    name_slots = sum(1 for item in pe.imports if not item["by_ordinal"])
    ordinal_slots = sum(1 for item in pe.imports if item["by_ordinal"])
    import_eas = {item["slot_ea"] for item in pe.imports}
    prototype_count = 0
    empty_parens_slots = 0
    void_slots = 0
    noreturn_slots = 0
    for row in rows:
        proto = row["prototype"]
        if proto == "":
            continue
        if find_fp_shape(proto) is not None:
            prototype_count += 1
        shape = find_fp_shape(proto)
        if shape is not None and shape[0] != "malformed":
            params = shape[1]
            if params.strip() == "":
                empty_parens_slots += 1
            elif params.strip().lower() == "void":
                void_slots += 1
        if "__noreturn" in proto:
            noreturn_slots += 1
    ignored_fp_eas = set()
    ignored_regex_eas = set()
    for ea, comment_list in comments.items():
        if ea in import_eas:
            continue
        for comment in comment_list:
            shape = find_fp_shape(comment)
            if shape is not None and shape[0] != "malformed":
                ignored_fp_eas.add(ea)
            if re.search(r"\(\s*(?:__\w+\s+)?\*", comment):
                ignored_regex_eas.add(ea)
    print("pe_imports_total=%d" % len(pe.imports))
    print("pe_imports_name=%d" % name_slots)
    print("pe_imports_ordinal=%d" % ordinal_slots)
    print("prototype_fp_comments=%d" % prototype_count)
    print("no_prototype=%d" % status_counts["no_prototype"])
    for status in (
        "ok",
        "varargs",
        "non_stdcall",
        "parse_error",
        "wide_or_aggregate",
        "too_many_args",
        "label_mismatch",
    ):
        print("status_%s=%d" % (status, status_counts[status]))
    print("empty_parens_slots=%d" % empty_parens_slots)
    print("void_parens_slots=%d" % void_slots)
    print("noreturn_slots=%d" % noreturn_slots)
    print("ignored_non_import_fp_eas=%d" % len(ignored_fp_eas))
    print("ignored_non_import_fp_regex_eas=%d" % len(ignored_regex_eas))

    if sites_path is None or not Path(sites_path).exists():
        print("b_coverage=unavailable")
        return
    _, index, site_rows = load_sites(Path(sites_path))
    b_slots = {}
    b_points = 0
    for fields in site_rows:
        if fields[index["target_class"]] != "B":
            continue
        slot_text = fields[index["slot"]]
        if not slot_text:
            continue
        slot = int(slot_text, 16)
        b_points += 1
        b_slots[slot] = b_slots.get(slot, 0) + 1
    row_by_slot = {int(row["slot_ea"], 16): row for row in rows}
    b_slots_with_proto = 0
    b_points_with_proto = 0
    b_ok_slots = 0
    b_ok_points = 0
    b_status_slots = {key: 0 for key in STATUS_KEYS}
    b_status_points = {key: 0 for key in STATUS_KEYS}
    for slot, points in b_slots.items():
        row = row_by_slot.get(slot)
        status = row["status"] if row is not None else "not_provided"
        if row is not None and row["status"] != "no_prototype":
            b_slots_with_proto += 1
            b_points_with_proto += points
        if status == "ok":
            b_ok_slots += 1
            b_ok_points += points
        if status in b_status_slots:
            b_status_slots[status] += 1
            b_status_points[status] += points
        else:
            b_status_slots.setdefault(status, 0)
            b_status_slots[status] += 1
            b_status_points.setdefault(status, 0)
            b_status_points[status] += points
    print("b_slots=%d" % len(b_slots))
    print("b_points=%d" % b_points)
    print("b_slots_with_prototype=%d" % b_slots_with_proto)
    print("b_points_with_prototype=%d" % b_points_with_proto)
    print("b_ok_slots=%d" % b_ok_slots)
    print("b_ok_points=%d" % b_ok_points)
    for status in sorted(b_status_slots):
        print("b_status_%s_slots=%d" % (status, b_status_slots[status]))
        print("b_status_%s_points=%d" % (status, b_status_points[status]))


# ---------------------------------------------------------------------------
# Self-test
# ---------------------------------------------------------------------------


class _PeBuilder:
    def __init__(self):
        self.section = bytearray(0x1000)
        self.import_rva = 0x1000

    def put(self, rva: int, payload: bytes) -> None:
        offset = rva - 0x1000
        if offset < 0 or offset + len(payload) > len(self.section):
            raise AssertionError("test PE layout overflow at RVA 0x%X" % rva)
        self.section[offset : offset + len(payload)] = payload

    def put_str(self, rva: int, text: str) -> None:
        self.put(rva, text.encode("latin1") + b"\0")

    def descriptor(self, rva: int, oft: int, name_rva: int, ft: int) -> None:
        self.put(rva, struct.pack("<IIIII", oft, 0, 0, name_rva, ft))

    def build(self) -> bytes:
        file_size = 0x200 + len(self.section)
        data = bytearray(file_size)
        data[0:2] = b"MZ"
        pe = 0x80
        struct.pack_into("<I", data, 0x3C, pe)
        data[pe : pe + 4] = b"PE\0\0"
        struct.pack_into("<HH", data, pe + 4, 0x14C, 1)
        struct.pack_into("<H", data, pe + 20, 0xE0)
        opt = pe + 24
        struct.pack_into("<H", data, opt, 0x010B)
        struct.pack_into("<I", data, opt + 28, 0x400000)
        struct.pack_into("<I", data, opt + 60, 0x200)
        struct.pack_into("<I", data, opt + 92, 16)
        struct.pack_into("<I", data, opt + 96 + 8, self.import_rva)
        struct.pack_into("<I", data, opt + 96 + 12, 0x200)
        table = opt + 0xE0
        data[table : table + 8] = b".idata\0\0"
        struct.pack_into("<I", data, table + 8, 0x1000)   # VirtualSize
        struct.pack_into("<I", data, table + 12, 0x1000)  # VirtualAddress
        struct.pack_into("<I", data, table + 16, 0x1000)  # SizeOfRawData
        struct.pack_into("<I", data, table + 20, 0x200)   # PointerToRawData
        struct.pack_into("<I", data, table + 36, 0xC0000040)
        data[0x200 : 0x200 + len(self.section)] = self.section
        return bytes(data)


def selftest() -> int:
    checks = 0

    def expect(condition, label):
        nonlocal checks
        checks += 1
        if not condition:
            raise AssertionError("selftest failed: " + label)

    def proto(text, label="proto"):
        ok, info = analyze_prototype(text)
        if not ok:
            raise AssertionError("selftest parse failed for %s: %s" % (label, text))
        return info

    def proto_bad(text, label="proto"):
        ok, _ = analyze_prototype(text)
        expect(not ok, "reject " + label)

    # Prototype shapes and conventions.
    info = proto("void (__stdcall *Foo)(int, const char *)")
    expect(info["conv"] == "__stdcall" and info["nargs"] == 2,
           "stdcall two args")
    info = proto("int (*wsprintfA)(_DWORD, const char *, ...)")
    expect(info["conv"] is None and info["varargs"] and info["nargs"] == 2,
           "wsprintfA varargs, no convention")
    info = proto("void (__stdcall __noreturn *ExitProcess)(UINT uExitCode)")
    expect(info["conv"] == "__stdcall" and info["nargs"] == 1
           and info["declared_name"] == "ExitProcess",
           "__noreturn attribute ignored")
    info = proto("void (__stdcall *FreeLibraryAndExitThread)(HMODULE, DWORD)")
    expect(info["conv"] == "__stdcall" and info["nargs"] == 2,
           "second __noreturn-style import shape")
    info = proto("int (__cdecl *Cdecl)(int)")
    expect(info["conv"] == "__cdecl", "cdecl recognized")
    proto_bad("int (__stdcall __cdecl *Both)(int)", "multiple conventions")
    info = proto("void (__stdcall *Zero)()")
    expect(info["nargs"] == 0 and not info["varargs"], "() is zero params")
    info = proto("void (__stdcall *ZeroVoid)(void)")
    expect(info["nargs"] == 0 and not info["varargs"], "(void) is zero params")
    proto_bad("void (__stdcall *Bad)(int,)", "trailing comma")
    proto_bad("void (__stdcall *Bad)(int,,)", "double comma")
    proto_bad("void (__stdcall *Bad)(void, int)", "void mixed with params")
    proto_bad("int (__stdcall *Bad)", "declaration group without params")
    info = proto("int (__stdcall *Fn)(int (*)(int, int))")
    expect(info["nargs"] == 1, "nested function pointer comma protected")

    # Width / aggregate normalization.
    for text in (
        "void (__stdcall *W)(LARGE_INTEGER)",
        "void (__stdcall *W)(const LARGE_INTEGER)",
        "void (__stdcall *W)(unsigned __int64)",
        "void (__stdcall *W)(long long)",
        "void (__stdcall *W)(long double)",
        "void (__stdcall *W)(float)",
        "void (__stdcall *W)(GUID)",
        "void (__stdcall *W)(struct S)",
    ):
        info = proto(text, "wide")
        expect(info["wide"], "wide token: " + text)
    for text in (
        "void (__stdcall *W)(LARGE_INTEGER *)",
        "void (__stdcall *W)(const LARGE_INTEGER *)",
        "void (__stdcall *W)(LPSECURITY_ATTRIBUTES)",
        "void (__stdcall *W)(PLARGE_INTEGER)",
        "void (__stdcall *W)(long)",
        "void (__stdcall *W)(DWORD)",
    ):
        info = proto(text, "narrow")
        expect(not info["wide"], "not wide: " + text)
    info = proto("void (__stdcall *Many)("
                 + ", ".join("int" for _ in range(17)) + ")")
    expect(info["nargs"] == 17, "17 params parsed")

    # Identity / status precedence.
    pe_name = {"slot_ea": 0x401020, "dll": "KERNEL32.dll", "name": "Foo",
               "by_ordinal": False, "ordinal": 0, "import_key": "Foo"}
    pe_ord = {"slot_ea": 0x401030, "dll": "OLEAUT32.dll", "name": "",
              "by_ordinal": True, "ordinal": 8, "import_key": "#8"}
    row = build_contract_row(pe_name, ["void (__stdcall *Foo)(int)"], "Foo")
    expect(row["status"] == "ok" and row["stack_slots"] == "1",
           "name import ok row")
    row = build_contract_row(pe_name, ["void (__stdcall *Bar)(int)"], "Foo")
    expect(row["status"] == "label_mismatch", "declaration name mismatch")
    row = build_contract_row(pe_name, ["int (*Bar)(int, ...)"], "Foo")
    expect(row["status"] == "label_mismatch",
           "label_mismatch outranks varargs")
    row = build_contract_row(pe_name, ["void (*Bar)(int)"], "Foo")
    expect(row["status"] == "label_mismatch",
           "label_mismatch outranks non_stdcall")
    row = build_contract_row(pe_name, [], "Wrong")
    expect(row["status"] == "no_prototype",
           "no_prototype outranks label mismatch")
    row = build_contract_row(pe_name, ["int (__stdcall *Bad)(int,)"], "Wrong")
    expect(row["status"] == "parse_error",
           "parse_error outranks label mismatch")
    row = build_contract_row(pe_name, ["void (__stdcall *Foo)(int)"], None)
    expect(row["status"] == "label_mismatch" and row["listing_name"] == "-",
           "missing listing label is label_mismatch")
    row = build_contract_row(pe_name, ["void (__cdecl *Foo)(int)"], "Foo")
    expect(row["status"] == "non_stdcall" and row["proto_conv"] == "__cdecl",
           "non_stdcall keeps parsed convention")
    row = build_contract_row(pe_name,
                             ["void (__stdcall *Foo)(LARGE_INTEGER)"], "Foo")
    expect(row["status"] == "wide_or_aggregate", "wide status")
    row = build_contract_row(pe_name,
                             ["void (__stdcall *Foo)("
                              + ", ".join("int" for _ in range(17)) + ")"],
                             "Foo")
    expect(row["status"] == "too_many_args", "too_many_args status")
    row = build_contract_row(pe_ord,
                             ["void (__stdcall *SysStringLen)(int)"],
                             "SysStringLen")
    expect(row["status"] == "ok", "ordinal identity uses label/declaration")
    row = build_contract_row(pe_ord,
                             ["void (__stdcall *Other)(int)"],
                             "SysStringLen")
    expect(row["status"] == "label_mismatch",
           "ordinal declaration name mismatch")
    exit_row = build_contract_row(
        {"slot_ea": 0x401040, "dll": "KERNEL32.dll", "name": "ExitProcess",
         "by_ordinal": False, "ordinal": 0, "import_key": "ExitProcess"},
        ["void (__stdcall __noreturn *ExitProcess)(UINT uExitCode)"],
        "ExitProcess",
    )
    expect(exit_row["status"] == "ok" and exit_row["stack_slots"] == "1",
           "ExitProcess __noreturn ok row")
    ws_row = build_contract_row(
        {"slot_ea": 0x401050, "dll": "USER32.dll", "name": "wsprintfA",
         "by_ordinal": False, "ordinal": 0, "import_key": "wsprintfA"},
        ["int (*wsprintfA)(_DWORD, const char *, ...)"],
        "wsprintfA",
    )
    expect(ws_row["status"] == "varargs" and ws_row["proto_conv"] == "-"
           and ws_row["proto_nargs"] == "2" and ws_row["stack_slots"] == "-",
           "wsprintfA varargs row placeholders")

    # PE import table: OFT == 0, ordinal, duplicate DLL.
    builder = _PeBuilder()
    builder.descriptor(0x1000, 0, 0x1080, 0x1040)
    builder.descriptor(0x1014, 0, 0, 0)
    builder.put_str(0x1080, "KERNEL32.dll")
    builder.put(0x1040, struct.pack("<II", 0x10A0, 0))
    builder.put(0x10A0, struct.pack("<H", 0))
    builder.put_str(0x10A2, "FuncA")
    pe = PeImage(builder.build())
    expect(len(pe.imports) == 1, "synthetic PE import count")
    expect(pe.imports[0]["slot_ea"] == 0x401040, "OFT==0 slot EA")
    expect(pe.imports[0]["name"] == "FuncA"
           and pe.imports[0]["dll"] == "KERNEL32.dll",
           "OFT==0 name/dll")
    expect(pe.imports[0]["name_array_from_first_thunk"],
           "OFT==0 flags first-thunk name array")

    builder = _PeBuilder()
    builder.descriptor(0x1000, 0x1040, 0x1080, 0x1050)
    builder.descriptor(0x1014, 0, 0, 0)
    builder.put_str(0x1080, "OLEAUT32.dll")
    builder.put(0x1040, struct.pack("<II", 0x80000008, 0))
    pe = PeImage(builder.build())
    expect(len(pe.imports) == 1 and pe.imports[0]["by_ordinal"]
           and pe.imports[0]["ordinal"] == 8
           and pe.imports[0]["import_key"] == "#8",
           "ordinal import identity")

    builder = _PeBuilder()
    builder.descriptor(0x1000, 0x1100, 0x1080, 0x1120)
    builder.descriptor(0x1014, 0x1110, 0x1090, 0x1130)
    builder.descriptor(0x1028, 0, 0, 0)
    builder.put_str(0x1080, "KERNEL32.dll")
    builder.put_str(0x1090, "kernel32.DLL")
    builder.put(0x1100, struct.pack("<II", 0x10A0, 0))
    builder.put(0x1110, struct.pack("<II", 0x10B0, 0))
    builder.put(0x10A0, struct.pack("<H", 0))
    builder.put_str(0x10A2, "FuncA")
    builder.put(0x10B0, struct.pack("<H", 0))
    builder.put_str(0x10B2, "FuncB")
    try:
        PeImage(builder.build())
        expect(False, "duplicate DLL rejected")
    except ImportParseError as error:
        expect("duplicate" in str(error).lower(), "duplicate DLL rejected")

    builder = _PeBuilder()
    builder.descriptor(0x1000, 0x1040, 0x1080, 0x1050)
    builder.descriptor(0x1014, 0, 0, 0)
    builder.put_str(0x1080, "KERNEL32.dll")
    builder.put(0x1040, struct.pack("<II", 0x80010008, 0))
    try:
        PeImage(builder.build())
        expect(False, "invalid ordinal high bits rejected")
    except ImportParseError as error:
        expect("high bits" in str(error).lower(),
               "invalid ordinal high bits rejected")

    print("selftest ok: %d checks" % checks)
    return 0


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------


def check_output(out_path: Path, generated: str, pe: PeImage, lst_sha: str) -> int:
    if not out_path.exists():
        print("check failed: %s does not exist" % out_path, file=sys.stderr)
        return 1
    existing = out_path.read_bytes()
    expected = generated.encode("utf-8")
    if existing != expected:
        print("check failed: %s differs from regenerated bytes" % out_path,
              file=sys.stderr)
        return 1
    try:
        text = existing.decode("utf-8")
    except UnicodeDecodeError:
        print("check failed: output is not UTF-8", file=sys.stderr)
        return 1
    lines = text.splitlines()
    pe_header = None
    lst_header = None
    for line in lines:
        if line.startswith("# pe_sha256 "):
            pe_header = line[len("# pe_sha256 "):].strip()
        elif line.startswith("# lst_sha256 "):
            lst_header = line[len("# lst_sha256 "):].strip()
    if pe_header != pe.sha256:
        print("check failed: pe_sha256 header does not match PE", file=sys.stderr)
        return 1
    if lst_header != lst_sha:
        print("check failed: lst_sha256 header does not match .lst", file=sys.stderr)
        return 1
    print("check ok: %s (%d lines, byte-identical)" % (out_path, len(lines)))
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--stats", action="store_true")
    parser.add_argument("--out", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--pe", type=Path, default=DEFAULT_PE)
    parser.add_argument("--lst", type=Path, default=DEFAULT_LST)
    parser.add_argument("--sites", default=str(DEFAULT_SITES))
    args = parser.parse_args(argv)

    if args.selftest:
        return selftest()

    if not args.pe.exists():
        print("missing PE: %s" % args.pe, file=sys.stderr)
        return 2
    if not args.lst.exists():
        print(
            "missing .lst: %s\n"
            "  the disassembly view is not extracted; run `pnpm tools disasm build`"
            % args.lst,
            file=sys.stderr,
        )
        return 2

    pe_bytes = args.pe.read_bytes()
    pe = PeImage(pe_bytes)
    lst_bytes = args.lst.read_bytes()
    lst_sha = hashlib.sha256(lst_bytes).hexdigest()
    comments, labels = parse_listing(args.lst)
    rows = build_rows(pe, comments, labels)
    generated = render_tsv(rows, pe.sha256, lst_sha)

    status = 0
    if args.check:
        status = check_output(args.out, generated, pe, lst_sha)
    if args.stats:
        sites_path = None if args.sites == "-" else args.sites
        print_stats(pe, rows, comments, labels, sites_path)

    if not args.check and not args.stats:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(generated.encode("utf-8"))
        print("wrote %s rows=%d" % (args.out, len(rows)))

    return status


if __name__ == "__main__":
    sys.exit(main())
