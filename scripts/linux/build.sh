#!/bin/bash
# Builds the Linux engines, the programs and the package inside the image of scripts/linux/Dockerfile
# (docs/packaging.md "Linux").
#
#   build.sh [SRC] [OUT]          defaults: /src (the checkout, read-only is fine) and /out (written)
#
# Environment: JOBS (default 8), BTS_ALLOW_DIRTY=1 to package a tree with changes (local tests only),
# BTS_SKIP_ENGINES=1 to reuse engines already in OUT/engines.
#
# Output: OUT/engines/<flavour>/ (build_engine.py's folders), OUT/build/ (the programs), OUT/pkg/ (the package and its
# .tar.gz), OUT/logs/. Nothing is written into SRC.
set -euo pipefail
SRC=${1:-/src}
OUT=${2:-/out}
JOBS=${JOBS:-8}
mkdir -p "$OUT/logs"
log() { echo "$(date +%T) $*" | tee -a "$OUT/logs/build.log"; }

log "$(${CXX:-g++} --version | head -1); $(cmake --version | head -1); $(ldd --version | head -1)"

if [ "${BTS_SKIP_ENGINES:-0}" != 1 ]; then
  for flavour in x64soft render; do
    log "engine $flavour"
    python3 "$SRC/engine/build/build_engine.py" --flavour "$flavour" --out "$OUT/engines/$flavour" --jobs "$JOBS" \
      2>&1 | tee "$OUT/logs/engine_$flavour.log" | tail -1
  done
fi

log "programs"
cmake -S "$SRC" -B "$OUT/build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBTS_BUILD_GUI=ON \
  > "$OUT/logs/configure.log" 2>&1
cmake --build "$OUT/build" -j "$JOBS" > "$OUT/logs/build_programs.log" 2>&1
log "ctest"
ctest --test-dir "$OUT/build" --output-on-failure > "$OUT/logs/ctest.log" 2>&1
tail -3 "$OUT/logs/ctest.log"

log "package"
dirty=()
[ "${BTS_ALLOW_DIRTY:-0}" = 1 ] && dirty=(--allow-dirty)
mkdir -p "$OUT/pkg"
python3 "$SRC/scripts/package.py" --build "$OUT/build" --engines "$OUT/engines" --out "$OUT/pkg" --zip "${dirty[@]}" \
  2>&1 | tee "$OUT/logs/package.log"
log "done"
