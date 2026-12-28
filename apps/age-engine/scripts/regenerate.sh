#!/usr/bin/env bash
# Regenerate the body-codegen output into an output directory.
#
# Usage: regenerate.sh [indirect-overrides|-] [import-contracts|-] [outdir]
#
#   indirect-overrides  strict 9-column override TSV; default = frozen
#                       apps/age-engine/abi/indirect-overrides.tsv; '-' = none
#   import-contracts    S2c-r2 import contract TSV; default = frozen
#                       apps/age-engine/abi/import-contracts.tsv; '-' = S2c
#                       compatibility mode (target_index = nullptr)
#   outdir              default = apps/age-engine/generated (tracked snapshot)
#
# Host-implemented bodies are always read from abi/host-overrides.tsv; the
# Win32 shim manifest is passed explicitly (same file the driver would
# auto-detect) instead of relying on auto-detection.
# The EH runtime classification table (abi/eh-runtime.tsv) is passed as
# driver argv[10]; it enables the SEH/EH trigger rule and the not_generated
# filtering.
# The entry/ownership v2 table (abi/v2/entries-v2.tsv) is passed as the new
# final positional arg (driver argv[11]); Stage 3 reads only its `fence`
# column as the body extent fence set.
#
# S2c compatibility mode (contracts='-') must write to an independent outdir
# (e.g. /tmp/s2c-compat); writing it to the default generated/ directory is
# rejected so the target-priority output is never overwritten.
set -euo pipefail
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
cd "$repo"
indirect_overrides="${1:-apps/age-engine/abi/indirect-overrides.tsv}"
import_contracts="${2:-apps/age-engine/abi/import-contracts.tsv}"
outdir="${3:-apps/age-engine/generated}"

# Resolve outdir to a canonical absolute path (relative paths are repo-relative;
# trailing slashes, '.'/'..' components and symlinked aliases all collapse).
canonical_path() {
  local path="$1"
  while [ "${#path}" -gt 1 ] && [ "${path%/}" != "$path" ]; do
    path="${path%/}"
  done
  case "$path" in
    /*) ;;
    *) path="$repo/$path" ;;
  esac
  python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "$path"
}
canonical_outdir="$(canonical_path "$outdir")"
generated_outdir="$(canonical_path "apps/age-engine/generated")"
generated_shorthand="$(canonical_path "generated")"
if [ "$import_contracts" = "-" ] &&
   { [ "$canonical_outdir" = "$generated_outdir" ] ||
     [ "$canonical_outdir" = "$generated_shorthand" ]; }; then
  echo "regenerate.sh: refusing contracts='-' with outdir resolving to generated/; pass an independent outdir for the S2c comparison" >&2
  exit 2
fi
if [ "$import_contracts" != "-" ] && [ ! -f "$import_contracts" ]; then
  echo "regenerate.sh: import contracts TSV not found: $import_contracts (run build_import_contracts.py first, or pass '-' for S2c mode)" >&2
  exit 1
fi

apps/age-engine/out/bin/age_engine_body_emit_gen \
  corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  apps/age-engine/abi/groups.tsv \
  "$outdir" \
  apps/age-engine/abi/manual-overrides.tsv \
  apps/age-engine/abi/group-ranges.tsv \
  "$indirect_overrides" \
  "$import_contracts" \
  apps/age-engine/shim/generated/manifest.tsv \
  apps/age-engine/abi/host-overrides.tsv \
  apps/age-engine/abi/eh-runtime.tsv \
  apps/age-engine/abi/v2/entries-v2.tsv
