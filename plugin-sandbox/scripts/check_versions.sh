#!/usr/bin/env bash
# ABI and SDK use different encodings: ABI=1, SDK=102 (1.2). Do not compare
# unrelated integers for equality. This check changes no files and runs no plugin.
set -euo pipefail
ROOT="${1:-$(cd "$(dirname "$0")/.." && pwd)}"
SPEC_FILE="${2:-}"
abi=$(awk '/^#define[[:space:]]+RUOYI_ABI_VERSION[[:space:]]+/ {print $3; exit}' "$ROOT/abi/plugin_abi.h")
sdk=$(awk '/^#define[[:space:]]+RUOYI_SDK_VERSION[[:space:]]+/ {print $3; exit}' "$ROOT/abi/plugin_abi.h")
[[ "$abi" =~ ^[0-9]+$ && "$sdk" =~ ^[0-9]+$ ]] || { printf '%s\n' 'FAIL: missing/invalid ABI or SDK macro' >&2; exit 1; }
schema=$(python3 -I -c 'import json,sys; v=json.load(open(sys.argv[1],encoding="utf-8"))["version"]; assert type(v) is int; print(v)' "$ROOT/abi/plugin.schema.json")
[[ "$abi" == 1 && "$sdk" == 102 && "$schema" == 1 ]] || { printf '%s\n' 'FAIL: unsupported ABI/SDK/schema compatibility tuple; update policy and tests together' >&2; exit 1; }
if [[ -n "$SPEC_FILE" ]]; then
  [[ -f "$SPEC_FILE" ]] || { printf '%s\n' 'FAIL: spec file missing' >&2; exit 1; }
  spec=$(awk '/^SPEC_VERSION / {print $2; exit}' "$SPEC_FILE")
  [[ "$spec" == 1.* ]] || { printf '%s\n' 'FAIL: incompatible SPEC major' >&2; exit 1; }
fi
printf 'OK: ABI=%s SDK=%s schema=%s compatibility tuple\n' "$abi" "$sdk" "$schema"
