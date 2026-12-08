#!/usr/bin/env bash
# freesp16 — Reusable Local & CI Quality Audit Script
#
# Usage:
#   ./scripts/ci-audit.sh --lint
#   ./scripts/ci-audit.sh --rt-audit <build_dir>
#   ./scripts/ci-audit.sh --clang-tidy <build_dir>
#   ./scripts/ci-audit.sh --metadata [build_dir]
#   ./scripts/ci-audit.sh --all <build_dir>

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

DO_LINT=0
RT_DIR=""
TIDY_DIR=""
DO_METADATA=0
META_DIR=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --lint)
            DO_LINT=1
            ;;
        --rt-audit)
            shift
            RT_DIR="${1:?--rt-audit requires a CMake build directory}"
            ;;
        --clang-tidy)
            shift
            TIDY_DIR="${1:?--clang-tidy requires a CMake build directory}"
            ;;
        --metadata)
            DO_METADATA=1
            if [[ $# -ge 2 && "$2" != --* ]]; then
                shift
                META_DIR="$1"
            fi
            ;;
        --all)
            shift
            ALL_DIR="${1:?--all requires a CMake build directory}"
            DO_LINT=1
            RT_DIR="$ALL_DIR"
            TIDY_DIR="$ALL_DIR"
            DO_METADATA=1
            META_DIR="$ALL_DIR"
            ;;
        -h|--help)
            sed -n '2,9p' "$0"
            exit 0
            ;;
        *)
            echo "ERROR: Unknown option: $1" >&2
            exit 1
            ;;
    esac
    shift
done

if [[ "$DO_LINT" -eq 0 && -z "$RT_DIR" && -z "$TIDY_DIR" && "$DO_METADATA" -eq 0 ]]; then
    echo "ERROR: Specify at least one of --lint, --rt-audit, --clang-tidy, --metadata, or --all" >&2
    exit 1
fi

if [[ "$DO_LINT" -eq 1 ]]; then
    echo "=== Architecture, OS-Isolation & Source RT Linters ==="
    python3 tools/lint/check-deps.py
    python3 tools/lint/lint-specifics.py
    python3 tools/lint/rt-lint.py
    echo "SOURCE_LINTS=PASS"
fi

if [[ -n "$RT_DIR" ]]; then
    echo "=== Binary ELF RT Symbol & Layer-Isolation Audit (${RT_DIR}) ==="
    python3 - "$RT_DIR" <<'PYEOF'
import os
import pathlib
import re
import shutil
import subprocess
import sys

build_dir = pathlib.Path(sys.argv[1]).resolve()

engine_lib = build_dir / "src/engine/libapp_engine.a"
fx_lib = build_dir / "src/fx/libapp_fx.a"
dsp_lib = build_dir / "src/dsp/libapp_dsp.a"
plugin_lib = build_dir / "src/plugin/libapp_plugin.a"
midi_lib = build_dir / "src/midi/libapp_midi.a"
sync_lib = build_dir / "src/sync/libapp_sync.a"

for lib in (engine_lib, fx_lib, dsp_lib, plugin_lib, midi_lib, sync_lib):
    if not lib.is_file():
        sys.exit(f"ERROR: Missing expected static library: {lib}")

# Detect ARM cross objects vs host x86_64 objects.
readelf_bin = shutil.which("arm-linux-gnueabi-readelf") or shutil.which("readelf") or "readelf"
hdr = subprocess.check_output([readelf_bin, "-h", str(engine_lib)], text=True, errors="replace")
is_arm = "Machine:                           ARM" in hdr or re.search(r"Machine:\s+ARM\b", hdr) is not None

if is_arm and shutil.which("arm-linux-gnueabi-objdump"):
    objdump_bin = "arm-linux-gnueabi-objdump"
    nm_bin = shutil.which("arm-linux-gnueabi-gcc-nm") or shutil.which("arm-linux-gnueabi-nm") or "nm"
else:
    objdump_bin = "objdump"
    nm_bin = shutil.which("gcc-nm") or shutil.which("nm") or "nm"

def run_nm(args):
    res = subprocess.run([nm_bin, *args], capture_output=True, text=True, errors="replace", check=True)
    if "plugin needed to handle lto object" in res.stderr:
        sys.exit(f"ERROR: {nm_bin} lacks an LTO plugin for {args[-1]}: {res.stderr.strip()}")
    return res.stdout

# Refuse ASan-instrumented builds: ASan injects synthetic __asan_* allocator/report relocations.
nm_engine = run_nm(["-u", str(engine_lib)])
if "__asan_init" in nm_engine or "__asan_report_" in nm_engine:
    sys.exit(
        f"ERROR: {build_dir} is built with AddressSanitizer. "
        "Run --rt-audit on a non-ASan build (e.g. build/linux-clang, build/linux-release, or build/armel-headless)."
    )

# 1. Relocation-aware RT hot-path audit via objdump -drC.
# Match RT entrypoints in engine, fx, and CLAP RT objects (excluding message-thread prepare/build/collect/ctor/dtor).
RT_FUNC_INCLUDE = re.compile(
    r"(?:"
    r"^engine::Engine::(?:process|processBlock|step[A-Z]|installScene|activateScene)\("
    r"|^engine::bridge::EngineBridge::(?:drain|apply|swapHeld)\("
    r"|^engine::bridge::(?:applyParam|applyLfoDestination)\("
    r"|^engine::parallel::ForkJoin::(?:run|workerLoop)\("
    r"|^engine::(?:mix|voice|seq|mod|notes|midi_rt|taps|afs|sources|transport)::[A-Za-z0-9_:]+::(?:process|render|advance|step|tick|noteOn|noteOff|trigger|apply)[A-Za-z0-9_]*\("
    r"|^dsp::DelayLine::(?:write|read|clear|reset)[A-Za-z0-9_]*\("
    r"|^dsp::stretch::(?:StretchFft::(?:permute|forward|inverse)|(?:\(anonymous namespace\)::)?[A-Za-z0-9_]+Stretcher::(?:process|reset|setRatios|framesNeeded|latencySamples))\("
    r"|^fx::FxProcessor::(?:process|requestType|setBypass|setDisabled|setParam|setOption|retrigger|silenceAndClear|adopt)\("
    r"|^fx::FxShell::(?:process|start|stop|reset)\("
    r"|^fx::[A-Za-z0-9_:]+::process\("
    r"|^plugin::clap::Instance::(?:process|pushNote|automate|modulate|startProcessing|stopProcessing|heldOn|heldOff)\("
    r"|^plugin::clap::pushNote\("
    r"|^plugin::adapters::[A-Za-z0-9_:]+::(?:process|noteOn|noteOff|render|pushNote)\("
    r")"
)
RT_FUNC_EXCLUDE = re.compile(
    r"(?:prepare\(|build\(|makeInstance\(|~|::collect\(|::sendFx\(|::serviceFx\(|::prefetchFx)"
)

# Forbidden relocation targets inside hard-RT functions.
# Matches demangled C++ and C runtime allocator, exception, lock, and stdio symbols.
FORBIDDEN_RELOC = re.compile(
    r"(?:^|[\s<,])("
    r"malloc|calloc|realloc|free|posix_memalign|aligned_alloc"
    r"|operator new(?:\[\])?\("
    r"|operator delete(?:\[\])?\("
    r"|__cxa_throw|__cxa_rethrow|__cxa_allocate_exception|std::__throw_[A-Za-z0-9_]+"
    r"|pthread_mutex_lock|pthread_rwlock_rdlock|pthread_rwlock_wrlock"
    r"|std::mutex::lock\(|std::condition_variable::wait"
    r"|printf|fprintf|vprintf|vfprintf|puts|fputs|perror|fopen|fclose|fread|fwrite"
    r"|std::cout|std::cerr|std::clog"
    r")(?:\b|@|\(|$|[-+>])"
)

def collect_objs(subdir: str, filter_names=None):
    base = build_dir / subdir
    objs = sorted(base.rglob("*.cpp.o"))
    if filter_names is not None:
        objs = [p for p in objs if p.name in filter_names]
    return objs

rt_objs = (
    collect_objs("src/engine/CMakeFiles/app_engine.dir")
    + collect_objs("src/dsp/CMakeFiles/app_dsp.dir")
    + collect_objs("src/fx/CMakeFiles/app_fx.dir")
    + collect_objs(
        "src/plugin/CMakeFiles/app_plugin.dir",
        {"InstanceProcess.cpp.o", "Events.cpp.o", "PluginEffect.cpp.o", "PluginInstrument.cpp.o"},
    )
)
if not rt_objs:
    sys.exit(f"ERROR: Found 0 RT object files under {build_dir}")

func_hdr = re.compile(r"^[0-9a-f]+\s+<(.+)>:$")
reloc_line = re.compile(r"^\s*[0-9a-f]+:\s+R_[A-Z0-9_]+\s+(.+)$")
# Resolved call/branch targets in linked executables (x86_64 call/jmp/jcc and ARMv7/Thumb-2 b/bl/blx).
call_target_line = re.compile(
    r"^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2}\s+|[0-9a-f]{4}\s+|[0-9a-f]{8}\s+)+"
    r"(?:callq?|jmpq?|j[a-z]{1,3}|(?:blx?|b)(?:eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?(?:\.[nw])?)"
    r"(?:\s+[^<]*)?\s+[0-9a-f]+\s+<(.+)>(?:\s*(?:;|@|#).*)?\s*$"
)

def is_slim_lto_obj(obj: pathlib.Path) -> bool:
    sec = subprocess.check_output([readelf_bin, "-SW", str(obj)], text=True, errors="replace")
    if ".gnu.lto_" not in sec:
        return False
    for line in sec.splitlines():
        m = re.search(r"\]\s+\.text(?:\S*)\s+\S+\s+[0-9a-f]+\s+[0-9a-f]+\s+([0-9a-f]+)\b", line)
        if m and int(m.group(1), 16) > 0:
            return False
    return True

slim_lto = is_slim_lto_obj(rt_objs[0])

audited_funcs = 0
audited_buckets = {"engine": 0, "dsp": 0, "fx": 0, "plugin": 0}
violations = []

def record_rt_func(fn: str) -> bool:
    global audited_funcs
    in_rt = bool(RT_FUNC_INCLUDE.search(fn)) and not bool(RT_FUNC_EXCLUDE.search(fn))
    if in_rt:
        audited_funcs += 1
        if fn.startswith("engine::"):
            audited_buckets["engine"] += 1
        elif fn.startswith("dsp::"):
            audited_buckets["dsp"] += 1
        elif fn.startswith("fx::"):
            audited_buckets["fx"] += 1
        elif fn.startswith("plugin::"):
            audited_buckets["plugin"] += 1
    return in_rt

if slim_lto:
    # GCC slim LTO objects carry GIMPLE IR only (empty .text); audit the linked unstripped executable instead.
    app_bin = build_dir / "src/app/freesp16"
    if not app_bin.is_file():
        sys.exit(f"ERROR: Slim LTO build requires linked executable for RT audit: {app_bin}")
    out = subprocess.check_output([objdump_bin, "-dC", str(app_bin)], text=True, errors="replace")
    cur_fn = None
    in_rt = False
    rel_bin = app_bin.relative_to(build_dir)
    for line in out.splitlines():
        m = func_hdr.match(line)
        if m:
            cur_fn = m.group(1)
            in_rt = record_rt_func(cur_fn)
            continue
        if not in_rt:
            continue
        cm = call_target_line.match(line)
        if cm:
            target = cm.group(1).strip()
            if target == cur_fn or target.startswith(cur_fn + "+"):
                continue
            if FORBIDDEN_RELOC.search(target):
                violations.append(f"RT VIOLATION [{rel_bin}] in {cur_fn}: {target}")
else:
    for obj in rt_objs:
        out = subprocess.check_output([objdump_bin, "-drC", str(obj)], text=True, errors="replace")
        cur_fn = None
        in_rt = False
        for line in out.splitlines():
            m = func_hdr.match(line)
            if m:
                cur_fn = m.group(1)
                in_rt = record_rt_func(cur_fn)
                continue
            if not in_rt:
                continue
            rm = reloc_line.match(line)
            if rm:
                target = rm.group(1).strip()
                if FORBIDDEN_RELOC.search(target):
                    rel_obj = obj.relative_to(build_dir)
                    violations.append(f"RT VIOLATION [{rel_obj}] in {cur_fn}: {target}")

for bucket, count in audited_buckets.items():
    if count == 0:
        sys.exit(f"ERROR: RT audit matched 0 functions for bucket '{bucket}' — check demangled patterns!")

# 2. Pure DSP object audit (nm -uC): setup-free signal kernel TUs must be 100% free of heap/lock/stdio/exception symbols.
pure_dsp_names = {
    "Filters.cpp.o",
    "Oscillator.cpp.o",
    "Ramps.cpp.o",
    "StretchKernels.cpp.o",
}
pure_dsp_objs = collect_objs("src/dsp/CMakeFiles/app_dsp.dir", pure_dsp_names)
if len(pure_dsp_objs) != len(pure_dsp_names):
    found = {p.name for p in pure_dsp_objs}
    missing = sorted(pure_dsp_names - found)
    sys.exit(f"ERROR: Missing expected pure DSP objects: {missing}")

undef_sym_line = re.compile(r"^\s*[Uwv]\s+(.+)$")

for obj in pure_dsp_objs:
    nm_out = run_nm(["-uC", str(obj)])
    for line in nm_out.splitlines():
        um = undef_sym_line.match(line)
        if not um:
            continue
        sym = um.group(1).strip()
        if FORBIDDEN_RELOC.search(sym):
            violations.append(f"PURE DSP VIOLATION [{obj.relative_to(build_dir)}]: undefined symbol '{sym}'")

# 3. Layer / UI-isolation ELF audit: DSP, FX, engine, MIDI, sync must never pull GUI/X11/Wayland/EGL/GLES symbols.
UI_FORBIDDEN = re.compile(
    r"(?:"
    r"\b(?:XOpenDisplay|XCloseDisplay|XCreateWindow|XMapWindow|XNextEvent|XFlush)\b"
    r"|\b(?:wl_display_|wl_registry_|wl_surface_|wl_compositor_)"
    r"|\b(?:eglGetDisplay|eglInitialize|eglCreateContext|eglSwapBuffers|glDrawArrays|glUseProgram)\b"
    r"|deck::render::|gui::"
    r")"
)
for lib in (dsp_lib, fx_lib, engine_lib, midi_lib, sync_lib):
    nm_out = run_nm(["-uC", str(lib)])
    for line in nm_out.splitlines():
        um = undef_sym_line.match(line)
        if not um:
            continue
        sym = um.group(1).strip()
        if UI_FORBIDDEN.search(sym):
            violations.append(f"UI ISOLATION VIOLATION [{lib.relative_to(build_dir)}]: undefined symbol '{sym}'")

if violations:
    for v in violations:
        print(v, file=sys.stderr)
    sys.exit(f"RT_AND_LAYER_AUDIT=FAIL ({len(violations)} violation(s))")

arch = "armel" if is_arm else "host"
mode = "lto-bin" if slim_lto else "objects"
print(
    f"RT_AND_LAYER_AUDIT=PASS ({arch}/{mode}, {audited_funcs} RT functions audited: "
    f"engine={audited_buckets['engine']}, dsp={audited_buckets['dsp']}, fx={audited_buckets['fx']}, plugin={audited_buckets['plugin']}; "
    f"{len(pure_dsp_objs)} pure DSP TUs; 5 RT libs UI-isolated)"
)
PYEOF
fi

if [[ -n "$TIDY_DIR" ]]; then
    echo "=== clang-tidy Static Analysis (${TIDY_DIR}) ==="
    if ! command -v clang-tidy >/dev/null 2>&1; then
        echo "ERROR: clang-tidy not found in PATH" >&2
        exit 1
    fi
    if [[ ! -f "${TIDY_DIR}/compile_commands.json" ]]; then
        echo "ERROR: ${TIDY_DIR}/compile_commands.json not found — configure first" >&2
        exit 1
    fi
    mapfile -t SRC_FILES < <(
        python3 - "${TIDY_DIR}/compile_commands.json" "$ROOT_DIR" <<'PYEOF'
import json, os, sys
cc_path, root = sys.argv[1:3]
with open(cc_path, 'r', encoding='utf-8') as f:
    entries = json.load(f)
seen = set()
files = []
for e in entries:
    p = e.get('file', '')
    if not os.path.isabs(p):
        p = os.path.normpath(os.path.join(e.get('directory', '.'), p))
    rel = os.path.relpath(p, root)
    if rel.startswith('src/') and rel.endswith('.cpp') and rel not in seen:
        seen.add(rel)
        files.append(rel)
for rel in sorted(files):
    print(rel)
PYEOF
    )
    if [[ ${#SRC_FILES[@]} -eq 0 ]]; then
        echo "ERROR: No compiled src/*.cpp files found in ${TIDY_DIR}/compile_commands.json" >&2
        exit 1
    fi
    JOBS="$(nproc 2>/dev/null || echo 4)"
    echo "Running clang-tidy across ${#SRC_FILES[@]} compiled C++ source files (jobs=${JOBS})..."
    printf '%s\0' "${SRC_FILES[@]}" | xargs -0 -n 1 -P "$JOBS" clang-tidy --quiet -p "$TIDY_DIR"
    echo "CLANG_TIDY_AUDIT=PASS (${#SRC_FILES[@]} files)"
fi

if [[ "$DO_METADATA" -eq 1 ]]; then
    echo "=== Packaging & Desktop Metadata Validation ==="
    desktop-file-validate packaging/linux/freesp16.desktop
    test -s packaging/linux/70-freesp16-midi.rules
    if [[ -n "$META_DIR" && -x "${META_DIR}/src/app/freesp16" ]]; then
        TMP_APPDIR="$(mktemp -d)"
        trap 'rm -rf "$TMP_APPDIR"' EXIT
        sh packaging/linux/make-appdir.sh "$META_DIR" "$TMP_APPDIR/AppDir"
        test -x "$TMP_APPDIR/AppDir/AppRun"
        test -x "$TMP_APPDIR/AppDir/usr/bin/freesp16"
        test -f "$TMP_APPDIR/AppDir/usr/share/applications/freesp16.desktop"
        test -f "$TMP_APPDIR/AppDir/usr/share/icons/hicolor/512x512/apps/freesp16.png"
        test -d "$TMP_APPDIR/AppDir/usr/share/freesp16/resources/atlas"
        test -d "$TMP_APPDIR/AppDir/usr/share/freesp16/resources/fonts"
        rm -rf "$TMP_APPDIR"
        trap - EXIT
        echo "APPDIR_SMOKE=PASS (${META_DIR})"
    fi
    echo "METADATA_AUDIT=PASS"
fi
