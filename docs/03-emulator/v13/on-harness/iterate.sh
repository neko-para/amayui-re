#!/usr/bin/env bash
# =====================================================================================
# iterate.sh —— macOS 上的「一次 ON（D-ABI）迭代」= configure + build + 跑 + 写结果
#
#   用法：
#     bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-26.txt --label x26
#     bash .tmp/v13-onmac/iterate.sh --roots .../prefix-50.txt --label x50 --stats
#     bash .tmp/v13-onmac/iterate.sh --roots .../prefix-105.txt --dabi-union 0x004B92F0 --label x105u
#     bash .tmp/v13-onmac/iterate.sh --roots .../prefix-3376.txt --label m2-full --split 1 --hard-timeout 3600
#     bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore   # 把 out/ 放回 OFF 产品档
#     bash .tmp/v13-onmac/iterate.sh --parse-only <log> --label reparse  # 只从留档 log 重出 result
#
#   参数：
#     --roots <file>       根集文件（roots.sh 生成；ON 档必给）
#     --label <Label>      结果文件名；只许 [A-Za-z0-9._-]
#     --split N            LIFT_AOT_SPLIT（缺省 **8**；1 = 单份 `lift_aot.ll`，N>1 = `lift_aot.partNN.ll`）。
#                          `--restore-off` 档**恒为 8**（给别的值只 warn + 强制 8）。
#                          切形状时脚本会清掉**另一种形状**的生成物（split=1 必须没有
#                          `lift_aot.split.txt`，见 `lift_gen.cpp` 的 `--verify-split` 判据）
#     --max-frames N       Present N 帧后停（缺省 240；三态 oracle 的绿要求 frames == N）
#     --time-limit SEC     guest 墙钟上限（缺省 180；只在 Present 观察点生效）
#     --hard-timeout SEC   看门狗（缺省 420；0 = 关）。超时只 kill 本脚本起的那个 pid
#     --stats              跑的时候带 LIFT_PROTO_DABI_STATS=1（多一行 proto-dabi: dispatches=…）
#     --skip=on|off        LIFT_AOT_PROTO_DABI_SKIP（缺省 **on**，见脚本里的长注释）
#     --dabi-union <EA>    额外把 <EA> **并进** D-ABI 集合（`-DLIFT_AOT_PROTO_DABI=<EA>`，与 `_FILE` 并存；
#                          缺省空 = 纯根集）。并集是 P3.5 既有行为（S4a 的 SAVE10 配方用它收 `sync-call=42`）
#     --no-build           跳过 configure/build（复用当前 out/；产物新鲜度由 stale 检查兜底）
#     --restore-off        只做 OFF 还原（configure 空 DABI + build），不跑
#     --parse-only <log>   只解析已有 log（不 configure / build / 跑）；配 --parse-exit N
#
#   产物（全部落 `.tmp/v13-onmac/`）：
#     <Label>-result.txt   一行一个 `key=value`，机器可 diff（**build 失败也写**）
#     <Label>.log          这一跑的 stdout+stderr（2>&1 合并；⛔ 不要整份 diff，见 plan.md §1）
#     <Label>.build.log    configure+build 的全部输出（生成器的 `proto-dabi:` 覆盖报告在这里）
#
#   ⛔ 硬纪律：
#     · 不 `pkill` / 不 `killall` / 不按名字杀进程。唯一允许的 kill 是**本脚本自己起的那个 pid**
#       （看门狗超时时；杀之前先跑 `node tools/experience.mjs status`，并把 `ps -p` 的命令行
#       与本脚本的 exe 路径逐字比对防 pid 复用）。
#     · 不动 `out-user/`。
#     · 不改产品代码；本脚本只 configure / build / 跑。
# =====================================================================================
set -uo pipefail   # ⚠ 刻意**不用** `-e`：任何一步失败都必须写出一份 result 文件

here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
app="$repo/apps/emulator-lift"
exe_rel="./out/amayui-cli"
game_rel="../../links/install"

label=""
roots=""
max_frames=240
time_limit=180
hard_timeout=420
split=16             # ★ LIFT_AOT_SPLIT；1 = 单份 `.ll`，N>1 = partNN（`--restore-off` 档恒为 16）
stats=0
skip_dabi=1          # ★ 1 = LIFT_AOT_PROTO_DABI_SKIP=ON（见 --skip 的说明）
dabi_union=""        # ★ 空 = 纯根集；非空 = `-DLIFT_AOT_PROTO_DABI=<EA>` 与 `_FILE` 取并集（P3.5）
mode="on"            # on | off
do_build=1
parse_only=""
parse_exit="0"

die()  { printf 'iterate.sh: %s\n' "$*" >&2; exit 2; }
say()  { printf '%s\n' "$*"; }
usage() { awk 'NR<4 {next} /^# =+$/ {exit} {sub(/^# ?/,""); print}' "$0"; }

while [ $# -gt 0 ]; do
    case "$1" in
        -h|--help) usage; exit 0 ;;
        --roots) [ $# -ge 2 ] || die "--roots 需要值"; roots="$2"; shift 2 ;;
        --roots=*) roots="${1#--roots=}"; shift ;;
        --label) [ $# -ge 2 ] || die "--label 需要值"; label="$2"; shift 2 ;;
        --label=*) label="${1#--label=}"; shift ;;
        --max-frames) [ $# -ge 2 ] || die "--max-frames 需要值"; max_frames="$2"; shift 2 ;;
        --max-frames=*) max_frames="${1#--max-frames=}"; shift ;;
        --time-limit) [ $# -ge 2 ] || die "--time-limit 需要值"; time_limit="$2"; shift 2 ;;
        --hard-timeout) [ $# -ge 2 ] || die "--hard-timeout 需要值"; hard_timeout="$2"; shift 2 ;;
        --split) [ $# -ge 2 ] || die "--split 需要值（1 = 单份 .ll）"; split="$2"; shift 2 ;;
        --split=*) split="${1#--split=}"; shift ;;
        --stats) stats=1; shift ;;
        --skip=on)  skip_dabi=1; shift ;;
        --skip=off) skip_dabi=0; shift ;;
        --dabi-union) [ $# -ge 2 ] || die "--dabi-union 需要值（如 0x004B92F0）"; dabi_union="$2"; shift 2 ;;
        --dabi-union=*) dabi_union="${1#--dabi-union=}"; shift ;;
        --no-build) do_build=0; shift ;;
        --restore-off) mode="off"; do_build=1; shift ;;
        --parse-only) [ $# -ge 2 ] || die "--parse-only 需要 log 路径"; parse_only="$2"; shift 2 ;;
        --parse-exit) [ $# -ge 2 ] || die "--parse-exit 需要值"; parse_exit="$2"; shift 2 ;;
        --parse-only=*) parse_only="${1#--parse-only=}"; shift ;;
        *) die "不认识的参数 '$1'（--help 看用法）" ;;
    esac
done

# ---- 基本校验 ------------------------------------------------------------------------
case "$label" in
    '') die "缺 --label（结果文件名用它）；例：--label x26" ;;
    *[!A-Za-z0-9._-]*) die "--label 只许 [A-Za-z0-9._-]（会进文件名）：'$label'" ;;
esac
case "$max_frames" in ''|*[!0-9]*) die "--max-frames 要正整数" ;; esac
case "$time_limit" in ''|*[!0-9]*) die "--time-limit 要整数秒" ;; esac
case "$hard_timeout" in ''|*[!0-9]*) die "--hard-timeout 要整数秒（0 = 关，不推荐）" ;; esac
case "$split" in ''|*[!0-9]*) die "--split 要正整数（1 = 单份 .ll）" ;; esac
[ "$split" -ge 1 ] || die "--split 要 >= 1（0 非法）"
[ "$split" -le 100 ] || die "--split 要 <= 100（CMake 的硬上限，见 src/gen/CMakeLists.txt）"
[ -d "$app" ] || die "缺 $app"
[ -f "$app/CMakePresets.json" ] || die "缺 $app/CMakePresets.json"

case "$dabi_union" in
    '') : ;;
    0x*|0X*) case "${dabi_union#0[xX]}" in ''|*[!0-9A-Fa-f]*) die "--dabi-union 要 0x + 十六进制：'$dabi_union'" ;; esac ;;
    *) die "--dabi-union 要 0x + 十六进制：'$dabi_union'" ;;
esac
if [ "$mode" = "on" ] && [ -z "${parse_only:-}" ]; then
    [ -n "$roots" ] || die "ON 档必须给 --roots <根集文件>（roots.sh 生成）"
    case "$roots" in
        /*) : ;;
        *) roots="$repo/$roots" ;;
    esac
    [ -f "$roots" ] || die "根集文件不存在：$roots"
fi

result="$here/$label-result.txt"
log="$here/$label.log"
build_log="$here/$label.build.log"
: > "$result"
: > "$log"
: > "$build_log"

emit() { printf '%s=%s\n' "$1" "${2-}" >> "$result"; }
# 一次“没有跑”的收口：键集与正常路径**逐键一致**（⇒ 任意两份 result 可以逐列 diff）
emit_run_placeholders() {
    emit appdata ""
    emit run_cmd ""
    emit run_exit "n/a"
    emit run_seconds 0
    emit run_hard_timeout 0
    emit run_hard_killed 0
    emit shape ""
    emit stop_line ""
    emit stop_reason "$1"
    emit stop_ea ""
    emit frames 0
    emit arena_in_use "" ; emit arena_peak "" ; emit arena_surfaces "" ; emit heap_blocks ""
    emit table_entries "" ; emit table_lookups "" ; emit table_hits "" ; emit table_misses ""
    emit insns ""
    emit proto_dabi_stats ""
}


# ---- 抽指纹 + 三态 oracle ---------------------------------------------------------------
# 输入：全局 `$log`（这一跑的 stdout+stderr 合并）与 `$max_frames`；参数 = 进程 exit code。
# 输出：往 $result 追加 shape / stop / frames / arena / table / insns / oracle / verdict。
#
# 格式串真源（⛔ 不是抄文档；文档里的 `stopped @ 00498AE4` 是**缩写**）：
#   `aot_host.cpp:604`  -> `stop      : %s @ eip=%08X（%s）%s%s`
#                          ⇒ 实到行 = `stop      : stopped @ eip=00498AE4（正常结局） — max-frames（shim …）`
#   `aot_host.cpp:655`  -> `frames    : %llu（present 计数；本臂 --max-frames=%u）`
#   `aot_host.cpp:680`  -> `table     : entries=%zu lookups=%llu hits=%llu misses=%llu %s`
#   `aot_host.cpp:684`  -> `region    : arena in_use=%u peak=%u surfaces=%zu heap_blocks=%zu`
#   `run_app.cpp`       -> `amayui-cli: AOT 形状 LIFT_AOT_SHAPE="%s"（split=%d…）`（只在 --log-level info）
# 这三行只在 `--log-level info` 才打（`readout_detail`，`run_app.cpp:1324`）⇒ 本脚本恒定 info。

extract_fields() {
    # ★ 修正（2026-12-14）：BSD sed 在 UTF-8 locale 下对含非 UTF-8 字节的日志行会打
    #   `sed: RE error: illegal byte sequence`（无害，但会让 stdout/stderr 看起来像失败了）。
    #   抽字段的 regex 全是按字节的（`.*` / `[0-9A-Fa-f]`）⇒ 在函数内固定 C locale，值逐字不变。
    local LC_ALL=C
    export LC_ALL   # ★ `local` 只建局部变量、**不导出** ⇒ 子进程 sed 仍按 shell 的 locale；显式 export
    run_exit="$1"
    line_of() { grep -m1 -E "$1" "$log" 2>/dev/null || true; }

    shape="$(sed -n 's/.*LIFT_AOT_SHAPE="\([^"]*\)".*/\1/p' "$log" | head -1)"
    emit shape "$shape"

    stop_line="$(grep -m1 -E '^stop +: ' "$log" | tr -d '\r' || true)"
    emit stop_line "$stop_line"
    stop_reason="$(printf '%s' "$stop_line" | sed -n 's/^stop *: \([^ ]*\) @ eip=.*/\1/p')"
    stop_ea="$(printf '%s' "$stop_line" | sed -n 's/^stop *: .* @ eip=\([0-9A-Fa-f]*\).*/\1/p')"
    emit stop_reason "$stop_reason"
    emit stop_ea "$stop_ea"

    frames="$(line_of '^frames +: [0-9]+' | sed -n 's/^frames *: \([0-9]*\).*/\1/p')"
    emit frames "$frames"

    region="$(line_of '^region +: arena in_use=')"
    emit arena_in_use "$(printf '%s' "$region" | sed -n 's/.*in_use=\([0-9]*\).*/\1/p')"
    emit arena_peak    "$(printf '%s' "$region" | sed -n 's/.*peak=\([0-9]*\).*/\1/p')"
    emit arena_surfaces "$(printf '%s' "$region" | sed -n 's/.*surfaces=\([0-9]*\).*/\1/p')"
    emit heap_blocks   "$(printf '%s' "$region" | sed -n 's/.*heap_blocks=\([0-9]*\).*/\1/p')"

    table="$(line_of '^table +: entries=')"
    emit table_entries "$(printf '%s' "$table" | sed -n 's/.*entries=\([0-9]*\).*/\1/p')"
    emit table_lookups "$(printf '%s' "$table" | sed -n 's/.*lookups=\([0-9]*\).*/\1/p')"
    emit table_hits    "$(printf '%s' "$table" | sed -n 's/.*hits=\([0-9]*\).*/\1/p')"
    emit table_misses  "$(printf '%s' "$table" | sed -n 's/.*misses=\([0-9]*\).*/\1/p')"
    emit insns "$(line_of '^insns +: [0-9]+' | sed -n 's/^insns *: \([0-9]*\).*/\1/p')"
    emit proto_dabi_stats "$(line_of '^proto-dabi: dispatches=' | tr -d '\r')"

    # 三态 oracle（设计 §12 第 13 轮）+ 更细的 verdict
    #   绿  = exit 0 + `stopped @ eip=00498AE4` + frames == --max-frames
    #   错  = 停在**别的** EA（含 `unimplemented` / `unimplemented-slot` / `resource-exhausted`）/
    #         跑成 `time-limit`（没到 240 帧就不是同一条轨迹）
    #   崩  = exit 3（guest fault，`core/memory.h` 的 `_Exit(3)`）/ 4（host 深度）/ 6（收口超时），
    #         或 `decode-error` / `unhandled-exception` / `noncontinuable-exception`
    verdict="other"
    oracle3="wrong"
    if [ "${run_timed_out:-0}" -eq 1 ]; then
        verdict="hard-timeout"; oracle3="wrong"
    elif [ "$run_exit" = "3" ] || [ "$run_exit" = "4" ] || [ "$run_exit" = "6" ]; then
        verdict="crash-exit-$run_exit"; oracle3="crash"
    else
        case "$stop_reason" in
            decode-error)             verdict="decode-error";    oracle3="crash" ;;
            unhandled-exception)      verdict="unhandled-exc";   oracle3="crash" ;;
            noncontinuable-exception) verdict="noncontinuable";  oracle3="crash" ;;
            stopped)
                if [ "$stop_ea" = "00498AE4" ] && [ "$run_exit" = "0" ] && [ "$frames" = "$max_frames" ]; then
                    verdict="ok"; oracle3="green"
                else
                    verdict="wrong-stop"; oracle3="wrong"
                fi ;;
            time-limit)          verdict="time-limit";          oracle3="wrong" ;;
            unimplemented)       verdict="unimplemented-stop";  oracle3="wrong" ;;
            unimplemented-slot)  verdict="trap-slot";           oracle3="wrong" ;;
            resource-exhausted)  verdict="resource-exhausted";  oracle3="wrong" ;;
            '')                  verdict="no-stop-line";        oracle3="wrong" ;;
            *)                   verdict="stop-$stop_reason";   oracle3="wrong" ;;
        esac
    fi
    emit oracle "$oracle3"
    emit verdict "$verdict"
    emit log "$log"
}

now_iso() { date -u '+%Y-%m-%dT%H:%M:%SZ'; }
secs() { printf '%s' "$(( $(date +%s) - $1 ))"; }
sha_of() { if command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | awk '{print $1}'; else sha256sum "$1" | awk '{print $1}'; fi; }

# ---- `--parse-only <log>`：只解析一份已有的 log（**不** configure / build / 跑）-------------
#   用途：① 校验本脚本的字段抽取（拿 `.tmp/lead-phase0-mac/run.log` 这种真 mac 日志自检）；
#         ② 事后从一份留档 log 重新出 result 列（不用重跑）。⚠ 没有真实 exit code ⇒
#         `--parse-exit N` 指定（缺省 0），oracle 只是“若 exit 是 N 会怎么判”。
if [ -n "$parse_only" ]; then
    case "$parse_only" in /*) : ;; *) parse_only="$repo/$parse_only" ;; esac
    [ -f "$parse_only" ] || die "--parse-only 的 log 不存在：$parse_only"
    log="$parse_only"
    result="$here/$label-result.txt"
    : > "$result"
    emit label "$label"
    emit mode "parse-only"
    emit when "$(now_iso)"
    emit host "$(uname -srm)"
    emit git_head "$(git -C "$repo" rev-parse --short HEAD 2>/dev/null || echo '?')"
    emit parse_only_log "$log"
    extract_fields "${parse_exit:-0}"
    say "== parse-only：$log -> $result"
    exit 0
fi

run_start=$(date +%s)

emit label "$label"
emit mode "$mode"
emit when "$(now_iso)"
emit host "$(uname -srm)"
emit git_head "$(git -C "$repo" rev-parse --short HEAD 2>/dev/null || echo '?')"
if [ -n "$(git -C "$repo" status --porcelain 2>/dev/null)" ]; then emit git_dirty 1; else emit git_dirty 0; fi
emit max_frames "$max_frames"
emit time_limit "$time_limit"

if [ "$mode" = "off" ]; then
    # ---------------------------------------------------------------- OFF 还原档
    if [ -n "$dabi_union" ]; then
        say "⚠ --restore-off 档忽略 --dabi-union $dabi_union（OFF 档必须把两个 DABI cache 都清空）"
        dabi_union=""
    fi
    # ★ 产品档 = `LIFT_AOT_SPLIT=16`（与 M0/OFF 基线同一形状）⇒ ⛔ 不许被 `--split` 带偏。
    if [ "$split" -ne 16 ]; then
        say "⚠ --restore-off 档忽略 --split $split（产品档恒为 16）"
    fi
    split=16
    emit roots_file ""
    emit roots_sha256 ""
    emit roots_count 0
    emit skip "n/a"
    emit dabi_union ""
    cmake_args=("-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=" "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" "-DLIFT_AOT_SPLIT=16")
    note_restore=1
else
    roots_count=$(grep -c -E '^[[:space:]]*0[xX][0-9a-fA-F]+' "$roots" || true)
    [ "$roots_count" -gt 0 ] || die "根集文件里 0 个 EA：$roots（文法见 roots.sh 头注）"
    emit roots_file "$roots"
    emit roots_sha256 "$(sha_of "$roots")"
    emit roots_count "$roots_count"
    if [ "$skip_dabi" -eq 1 ]; then emit skip ON; else emit skip OFF; fi
    emit dabi_union "$dabi_union"
    # ★ SKIP=ON 的理由（写死在脚本里，因为它是**读数能不能存在**的前提）：
    #   `LIFT_AOT_PROTO_DABI_SKIP=OFF` 时，被选中但形状不支持（x87 / SSE / fs-gs / 桩页 /
    #   host hook / 多 entry …）的 root 会让**整趟生成失败**（`lift_gen_emit.cpp` 的 `fail()`），
    #   构建红；而设计 §12 第 18–21 轮的读数（26 根 `specialized=24 skipped=2`）只有在 SKIP=ON 下
    #   才可能产生 —— `reportProtoDabiCoverage()`（`lift_gen_emit.cpp` ~11840）在 skip 关时**直接 return**，
    #   连 `proto-dabi: specialized=… skipped=… of …` 这一行都不会打。
    #   ⇒ 默认 ON；要复现“SKIP=OFF 的硬失败面”用 `--skip=off`（那条**必然** build 红，是预期行为）。
    # ★ 并集（P3.5 既有行为）：`-DLIFT_AOT_PROTO_DABI=<EA>` 与 `-DLIFT_AOT_PROTO_DABI_FILE=<roots>` 并存；
    #   空值也必须**显式传**（否则上一次 ON 档留在 cache 里的 EA 会残留）。SKIP 的默认值不受影响。
    if [ "$skip_dabi" -eq 1 ]; then
        cmake_args=("-DLIFT_AOT_PROTO_DABI=$dabi_union" "-DLIFT_AOT_PROTO_DABI_FILE=$roots" "-DLIFT_AOT_PROTO_DABI_SKIP=ON" "-DLIFT_AOT_SPLIT=$split")
    else
        cmake_args=("-DLIFT_AOT_PROTO_DABI=$dabi_union" "-DLIFT_AOT_PROTO_DABI_FILE=$roots" "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" "-DLIFT_AOT_SPLIT=$split")
    fi
fi
emit split "$split"
emit cmake_args "${cmake_args[*]}"

# ---- 形状切换：清掉**另一种形状**的生成物 ----------------------------------------------
#   · split=1 分支要求 `lift_aot.split.txt` **不存在**（`--verify-split` 的 stale manifest 判据：
#     "split=1 but ... exists (stale manifest / two shapes mixed in one tree)"）。
#   · 反过来，split>1 时留着单份 `lift_aot.ll` 会让 out/aot 里两种形状混住（收工比 OFF 基线时
#     多出文件）。⇒ 每次 build 前按目标形状清掉另一形状的**生成物**（全部 gitignored）。
#   ⚠ 只删 out/aot 下这几个确切名字；⛔ 不碰其它任何路径。split=1 时 old part*.ll / *.obj 不进构建图。
if [ "$do_build" -eq 1 ]; then
    if [ "$split" -eq 1 ]; then
        rm -f "$app/out/aot/lift_aot.split.txt"
        rm -f "$app"/out/aot/lift_aot.part*.ll "$app"/out/aot/lift_aot.part*.obj
    else
        rm -f "$app/out/aot/lift_aot.ll" "$app/out/aot/lift_aot.obj"
    fi
fi

# ---- configure ------------------------------------------------------------------------
configure_exit="n/a"
build_exit="n/a"
if [ "$do_build" -eq 1 ]; then
    say "== configure（preset macos-arm64；ON 档 = 只覆盖 4 个 cache 变量）"
    t0=$(date +%s)
    ( cd "$app" && cmake --preset macos-arm64 "${cmake_args[@]}" ) >> "$build_log" 2>&1
    configure_exit=$?
    emit configure_exit "$configure_exit"
    emit configure_seconds "$(secs "$t0")"
    if [ "$configure_exit" -ne 0 ]; then
        emit build_exit "n/a"
        emit build_seconds 0
        emit build_log "$build_log"
        emit oracle build-fail
        emit verdict configure-failed
        emit log "$log"
        say "⛔ configure 失败（exit=$configure_exit）⇒ 已写 $result；看 $build_log"
        exit 3
    fi
    say "== build（cmake --build out；⚠ 改过 cache ⇒ lift-aot 那几步会全跑）"
    t0=$(date +%s)
    ( cd "$app" && cmake --build out ) >> "$build_log" 2>&1
    build_exit=$?
    emit build_exit "$build_exit"
    emit build_seconds "$(secs "$t0")"
else
    emit configure_exit "n/a"
    emit configure_seconds 0
    emit build_exit "n/a"
    emit build_seconds 0
fi
emit build_log "$build_log"

# ---- 生成物读数（构建期；与运行时无关）--------------------------------------------------
dabi_line="$(grep -m1 -E '^proto-dabi: specialized=' "$build_log" || true)"
if [ -n "$dabi_line" ]; then
    emit dabi_line "$dabi_line"
    emit dabi_specialized "$(printf '%s' "$dabi_line" | sed -n 's/.*specialized=\([0-9]*\).*/\1/p')"
    emit dabi_skipped "$(printf '%s' "$dabi_line" | sed -n 's/.*skipped=\([0-9]*\).*/\1/p')"
    emit dabi_of "$(printf '%s' "$dabi_line" | sed -n 's/.* of \([0-9]*\).*/\1/p')"
    emit dabi_skip_reason_lines "$(grep -c -E '^proto-dabi:   skip ' "$build_log" || true)"
else
    emit dabi_line ""
    emit dabi_specialized "n/a"
    emit dabi_skipped "n/a"
    emit dabi_of "n/a"
    emit dabi_skip_reason_lines 0
fi

# IR 面的三条静态交叉核对（都只读 out/aot；★ 按当前形状选文件：split=1 ⇒ `lift_aot.ll`，
#   split>1 ⇒ `lift_aot.part*.ll` —— `src/gen/CMakeLists.txt` 的产物名口径与 `--verify-split` 一致）：
#   · `@g_<EA>_s` 的个数应当 == `specialized`（发射器认为切了几个）；
#   · `@g_<EA>`（返回 `%GuestRet` 的 thunk）个数应当 == 被选的 root 数；
#   · `@lift_call_guest_sync` 的 define 必须存在（ON 档 `runApp` 启动时靠它判“接缝在”）——
#     缺 ⇒ 启动即 exit 2（`run_app.cpp:446-459`），不是静默退回旧路。
if [ "$split" -eq 1 ]; then
    ir_files=("$app/out/aot/lift_aot.ll")
else
    ir_files=("$app"/out/aot/lift_aot.part*.ll)
fi
ir_d_bodies="$(grep -h -E '^define .*@g_[0-9A-F]+_s\(' "${ir_files[@]}" 2>/dev/null | wc -l | tr -d ' ')"
ir_thunks="$(grep -h -E '^define %GuestRet @g_[0-9A-F]+ ?\(' "${ir_files[@]}" 2>/dev/null | wc -l | tr -d ' ')"
ir_seam="$(grep -h -c -E '^define %GuestOut @lift_call_guest_sync\(' "${ir_files[@]}" 2>/dev/null | awk '{s+=$1} END{print s+0}')"
emit ir_d_bodies "$ir_d_bodies"
emit ir_thunks "$ir_thunks"
emit ir_seam "$ir_seam"
emit ir_parts "$(ls "${ir_files[@]}" 2>/dev/null | wc -l | tr -d ' ')"

# ★ stale 检查（**这条踩过**：CTX §6.2 的 mtime 坑；这里还有一条结构性原因 ——
#   `add_custom_command` 的 DEPENDS 只列 `emulator-lift-gen` / `closure.txt` / AGE.EXE /
#   intrinsics，**没有** `--proto-dabi-file` 那个文件 ⇒ 原地改根集内容**不会**让 ninja 重新生成。
#   换路径（prefix-26 → prefix-50）会改 COMMAND ⇒ 会重生成；原地改内容不会。）
#   ⇒ 判据：每份 `.ll` 的 mtime 必须不早于根集文件。早于 ⇒ 产物与根集不对应，跑出来的读数没有意义。
stale=0
if [ "$mode" = "on" ] && [ "$do_build" -eq 1 ]; then
    for ll in "${ir_files[@]}"; do
        [ -f "$ll" ] || continue
        if [ "$ll" -ot "$roots" ]; then stale=1; fi
    done
fi
emit stale_artifacts "$stale"
ll_newest="$(ls -t "${ir_files[@]}" 2>/dev/null | head -1)"
if [ -n "$ll_newest" ]; then
    ll_epoch="$(stat -f %m "$ll_newest" 2>/dev/null || stat -c %Y "$ll_newest" 2>/dev/null || echo 0)"
    emit ll_newest_mtime "$(date -r "$ll_epoch" -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || echo '?')"
    emit ll_newest_mtime_epoch "$ll_epoch"
else
    emit ll_newest_mtime "n/a"
    emit ll_newest_mtime_epoch 0
fi

if [ "$build_exit" != "0" ] && [ "$build_exit" != "n/a" ]; then
    emit_run_placeholders "build-failed"
    emit oracle build-fail
    emit verdict build-failed
    emit log "$log"
    say "⛔ build 失败（exit=$build_exit，$(grep -m1 -E 'error|错误' "$build_log" | head -c 200)）⇒ 已写 $result"
    exit 3
fi

if [ "$stale" -eq 1 ]; then
    emit_run_placeholders "stale-artifacts"
    emit oracle stale
    emit verdict stale-artifacts
    emit log "$log"
    say "⛔ 产物比根集文件旧（ninja 不跟踪 \`--proto-dabi-file\` 的 DEPENDS）⇒ **不跑**：跑了也是旧 IR。"
    say "   修：给根集换一个文件名（新路径 ⇒ COMMAND 变 ⇒ 重生成），或 touch 一份副本后重跑。"
    exit 4
fi

# ---- OFF 还原档到此为止 ------------------------------------------------------------------
if [ "$mode" = "off" ]; then
    emit_run_placeholders ""
    emit oracle n/a
    emit verdict off-restored
    emit log ""
    say "== OFF 档已还原（configure_exit=$configure_exit build_exit=$build_exit）"
    say "   核对：grep '^LIFT_AOT_PROTO_DABI' apps/emulator-lift/out/CMakeCache.txt  # 两个都应为空"
    exit 0
fi

# ---- 跑之前：资产可达性 ----------------------------------------------------------------
[ -e "$repo/links/install" ] || die "缺 $repo/links/install（→ ../dist/install 的符号链接）"
[ -d "$repo/dist/install" ]  || die "缺 $repo/dist/install（≈7.5G 的真安装树）"
[ -d "$repo/corpus/assets/fonts" ] || die "缺 $repo/corpus/assets/fonts（两份宿主字体：Amayui-CN_cnjp{,-Bold}.ttf）"
[ -x "$app/out/amayui-cli" ] || die "缺可执行 $app/out/amayui-cli（build 没产出？看 $build_log）"

# 每次全新 appdata（⛔ 绝不用真存档目录；⛔ 不要复用上一跑的）
appdata="$here/appdata-$label-$$"
mkdir -p "$appdata"
emit appdata "$appdata"

run_cmd="./out/amayui-cli --game-dir $game_rel --appdata $appdata --present headless --skip-logo --audio off --max-frames $max_frames --time-limit $time_limit --log-level info"
emit run_cmd "$run_cmd"
say "== run（$run_cmd）"

t0=$(date +%s)
if [ "$stats" -eq 1 ]; then
    ( cd "$app" && exec env LIFT_PROTO_DABI_STATS=1 ./out/amayui-cli \
        --game-dir "$game_rel" --appdata "$appdata" --present headless --skip-logo \
        --audio off --max-frames "$max_frames" --time-limit "$time_limit" --log-level info ) \
        > "$log" 2>&1 &
else
    ( cd "$app" && exec ./out/amayui-cli \
        --game-dir "$game_rel" --appdata "$appdata" --present headless --skip-logo \
        --audio off --max-frames "$max_frames" --time-limit "$time_limit" --log-level info ) \
        > "$log" 2>&1 &
fi
child=$!

# ---- 看门狗：只杀**自己起的这个 pid** --------------------------------------------------
# `--time-limit` 只在 Present 观察点生效 ⇒ 若 guest 卡在一个不返回 Present 的派发里，
# 进程不会自己停。此时脚本不能无限等：按 hard_timeout 收口（0 = 关）。
hard_killed=0
run_timed_out=0
while kill -0 "$child" 2>/dev/null; do
    elapsed=$(( $(date +%s) - t0 ))
    if [ "$hard_timeout" -gt 0 ] && [ "$elapsed" -ge "$hard_timeout" ]; then
        run_timed_out=1
        say "⚠ 看门狗：${elapsed}s ≥ hard-timeout=${hard_timeout}s ⇒ 只杀本脚本起的 pid=$child"
        # ① 先认人：用户体验锁 ACTIVE 且包含这个 pid ⇒ 不杀（理论上不可能，但纪律要求先看）
        exp_status="$(cd "$repo" && node tools/experience.mjs status 2>/dev/null || true)"
        case "$exp_status" in
            *ACTIVE*) say "⛔ experience status = ACTIVE；仍然只针对 pid=$child（本脚本的子进程）" ;;
        esac
        # ② 防 pid 复用：命令行必须是我们的 exe
        cmdline="$(ps -o command= -p "$child" 2>/dev/null || true)"
        case "$cmdline" in
            *"out/amayui-cli"*)
                kill -TERM "$child" 2>/dev/null || true
                sleep 5
                if kill -0 "$child" 2>/dev/null; then
                    kill -KILL "$child" 2>/dev/null || true
                    hard_killed=1
                fi
                ;;
            *) say "⚠ pid=$child 的命令行不像本脚本的子进程（'$cmdline'）⇒ **不杀**，只等待" ;;
        esac
        break
    fi
    sleep 2
done
wait "$child" 2>/dev/null
run_exit=$?
emit run_exit "$run_exit"
emit run_seconds "$(secs "$t0")"
emit run_hard_timeout "$run_timed_out"
emit run_hard_killed "$hard_killed"

# ---- 抽指纹 + 三态 --------------------------------------------------------------------
# ★ 修正（2026-12-14）：这一行原先**漏了** —— `extract_fields()` 只被 `--parse-only` 调用过，
#   正常跑路径写完 `run_exit` 就直接进收口打印 ⇒ `set -u` 撞 `oracle3: unbound variable`（exit 1），
#   `*-result.txt` 缺 shape/stop/frames/arena/table/insns/oracle/verdict 全部字段。
#   ⇒ 两条路（正常跑 / --parse-only）现在走**同一份**抽取，判据（三态 oracle 的四个字段）未改。
extract_fields "$run_exit"

# ---- 收口打印 -------------------------------------------------------------------------
say ""
say "== $label  (${oracle3:-?} / ${verdict:-?})"
say "   build_exit=$build_exit  build_seconds=$(sed -n 's/^build_seconds=//p' "$result" | tail -1)  configure_seconds=$(sed -n 's/^configure_seconds=//p' "$result" | tail -1)  split=$split"
say "   dabi: specialized=$(sed -n 's/^dabi_specialized=//p' "$result" | tail -1) skipped=$(sed -n 's/^dabi_skipped=//p' "$result" | tail -1) of $(sed -n 's/^dabi_of=//p' "$result" | tail -1)   (IR: @g_*_s=$ir_d_bodies, thunk=$ir_thunks, seam=$ir_seam)"
say "   run_exit=$run_exit  frames=${frames:-?}  stop=${stop_reason:-?} @ ${stop_ea:-?}  arena=${region:+${region##*arena in_use=}}"
say "   table misses=$(sed -n 's/^table_misses=//p' "$result" | tail -1)  insns=$(sed -n 's/^insns=//p' "$result" | tail -1)（insns 有 ~0.2% 抖动，⛔ 不作判据）"
say "   result : $result"
say "   log    : $log  ($(wc -l < "$log" | tr -d ' ') 行)"
say "   build  : $build_log"
say ""
say "⚠ 收尾提醒：\`out/\` 现在是 **ON 档**（cache 里 LIFT_AOT_PROTO_DABI_FILE 非空）。"
say "   产品档 = OFF ⇒ 收工前跑：bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore"
exit 0
