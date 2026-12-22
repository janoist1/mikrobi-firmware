#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

# --preset runs every common gate and one preset. Hosted CI runs all three side by side.
presets=(host-debug host-release host-tsan)
mode='' scope=full
case "$#:${1:-}" in
0:) ;;
1:--fast) mode=--fast ;;
2:--preset)
    [[ " ${presets[*]} " == *" $2 "* && "$2" != *' '* ]] || {
        printf 'Unknown preset: %s\n' "$2" >&2
        exit 2
    }
    presets=("$2") scope=$2
    ;;
*)
    printf 'Usage: %s [--fast | --preset <host preset>]\n' "$0" >&2
    exit 2
    ;;
esac

export UV_CACHE_DIR="$PWD/.uv-cache"
export UV_PROJECT_ENVIRONMENT="$PWD/.venv"
export UV_PYTHON_DOWNLOADS=never

export LC_ALL=C UV_NO_CONFIG=1 PYTHONNOUSERSITE=1
unset PYTHONHOME PYTHONPATH PYTHONWARNINGS
unset UV_INDEX UV_INDEX_URL UV_DEFAULT_INDEX UV_EXTRA_INDEX_URL UV_FIND_LINKS
unset UV_NO_VERIFY_HASHES UV_NO_DEPS UV_NO_SYNC UV_NO_BUILD_ISOLATION UV_NO_SOURCES
unset CFLAGS CXXFLAGS CPPFLAGS LDFLAGS CMAKE_PREFIX_PATH CMAKE_TOOLCHAIN_FILE
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH SDKROOT ARCHFLAGS MACOSX_DEPLOYMENT_TARGET
unset ASAN_SYMBOLIZER_PATH
while IFS= read -r variable; do
    if [[ "$variable" == *_OPTIONS ]]; then
        unset "$variable"
    fi
done < <(compgen -e)

python3.12 -I tools/gates/bootstrap.py
mkdir -p build
if ! mkdir build/.quality-gates-lock; then
    printf 'Another quality run owns build/.quality-gates-lock\n' >&2
    exit 1
fi
trap 'rmdir build/.quality-gates-lock' EXIT
if [[ "$mode" != "--fast" ]]; then
    python3.12 -I tools/gates/evidence.py start 0 "$scope"
fi

gate() {
    local label=$1 status=0
    shift
    printf '\n== %s ==\n' "$label"
    "$@" || status=$?
    if [[ "$mode" != "--fast" ]]; then
        python3.12 -I tools/gates/evidence.py "$label" "$status" "$scope"
    fi
    if [[ "$status" -ne 0 ]]; then
        printf 'FAIL %s (exit %s)\n' "$label" "$status" >&2
        exit "$status"
    fi
    printf 'PASS %s\n' "$label"
}

gate 'Dependency versions and notice declarations' python3.12 -I tools/gates/dependencies.py
gate 'Locked wheel environment' uv sync --locked --no-build
py=.venv/bin/python
gate 'Installed wheel notices and pinned workflow actions' "$py" -I tools/gates/dependencies.py --installed

if [[ "$(uname -s)" == Darwin ]]; then
    export CC=clang CXX=clang++
else
    export CC=clang-18 CXX=clang++-18
fi
gate 'Toolchain and dependency inputs' "$py" tools/gates/toolchain.py ${mode:+"$mode"}
gate 'Source inventory, suppressions and clang-format' "$py" tools/gates/source.py format

if [[ "$mode" != "--fast" ]]; then
    cmake="$PWD/.venv/bin/cmake"
    host_cmake() { (cd host && "$cmake" "$@"); }

    gate 'Quality gate regression tests' "$py" tools/gates/regressions.py
    for preset in "${presets[@]}"; do
        gate "Configure $preset" host_cmake --fresh --preset "$preset"
        db="build/$preset/compile_commands.json"
        gate "Compile inventory, portable dependencies and clang-tidy ($preset)" \
            "$py" tools/gates/source.py compile "$db" "$preset"
        gate "cppcheck ($preset)" cppcheck --enable=warning,style,performance,portability \
            --error-exitcode=1 --suppressions-list=tools/gates/cppcheck.suppressions --project="$db"
        gate "Build $preset" host_cmake --build --preset "$preset" --parallel 4
        gate "CTest $preset" "$py" tools/gates/host_tests.py "$preset"
    done
    gate 'Synthetic linker-map budget' "$py" tools/gates/map_budget.py \
        tests/quality/fixtures/smoke.ldmap tests/quality/fixtures/smoke-map-profile.json \
        --evidence build/gate-evidence/map.json
fi

[[ "$scope" == full ]] || mode="--preset $scope"
printf '\nPASS firmware CI%s\n' "${mode:+ ($mode)}"
