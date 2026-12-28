#!/usr/bin/env bash
# Builds Spatia for this machine. Usage: ./build.sh [windows] [clean] [debug] [test] [run [ARGS...]]
#   windows  cross-build for 64-bit Windows (MinGW-w64, posix threads: g++-mingw-w64-x86-64-posix); tests under Wine
#   clean    wipe the build tree first
#   debug    Debug build, in its own tree (default: Release)
#   test     run the tests after building
#   run      start the game after building; everything after "run" is passed to it (spatia --help)
# The programs (spatia, spatia-server) and the assets land in build/<os>_<arch>/portable/, as Strata's.
set -euo pipefail
cd "$(dirname "$0")"

HOST="$(uname -s | tr '[:upper:]' '[:lower:]')_$(uname -m)"
RUN_DIR="$PWD/build/$HOST/portable"
TYPE=Release TREE=native
CLEAN=0 TEST=0 RUN=0 WINDOWS=0
while [ $# -gt 0 ]; do
  case "$1" in
    windows) WINDOWS=1 ;;
    clean) CLEAN=1 ;;
    debug) TYPE=Debug TREE=debug ;;
    test) TEST=1 ;;
    run) RUN=1; shift; break ;;
    -h|--help) sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option: $1 (see ./build.sh --help)" >&2; exit 1 ;;
  esac
  shift
done

EXTRA=()
if [ "$WINDOWS" = 1 ]; then
  HOST=windows_x86_64 TREE="mingw${TREE#native}"
  RUN_DIR="$PWD/build/$HOST/portable"
  EXTRA=(-DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/mingw-w64.cmake")
fi
BUILD_DIR="build/$HOST/.cmake/$TREE"
if [ "$CLEAN" = 1 ]; then rm -rf "$BUILD_DIR"; fi
cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$TYPE" -DSPATIA_RUN_DIR="$RUN_DIR" "${EXTRA[@]}"
cmake --build "$BUILD_DIR" -j"$(nproc)"
if [ "$WINDOWS" = 0 ]; then ln -sfn "$BUILD_DIR/compile_commands.json" compile_commands.json; fi   # (for clangd)
if [ "$TEST" = 1 ]; then
  ctest --test-dir "$BUILD_DIR" --output-on-failure -j"$(( ($(nproc) + 1) / 2 ))"   # (half the cores: sessions keep time)
fi
if [ "$RUN" = 1 ]; then
  if [ "$WINDOWS" = 1 ]; then exec wine "$RUN_DIR/spatia.exe" "$@"; fi
  exec "$RUN_DIR/spatia" "$@"
fi
