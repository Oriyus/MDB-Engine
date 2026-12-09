#!/usr/bin/env bash
# Configures and builds the engine, editor and game on Linux (WSL included).
#   Tools/build_linux.sh [Debug|Release] [build dir] [jobs]
# The build dir defaults to ~/mdb-build/<config> (inside the Linux file system: much faster than /mnt/<drive>).
set -euo pipefail
config="${1:-Debug}"
src="$(cd "$(dirname "$0")/.." && pwd)"
out="${2:-$HOME/mdb-build/$config}"
jobs="${3:-$(( $(nproc) / 2 > 0 ? $(nproc) / 2 : 1 ))}"
cmake -S "$src" -B "$out" -G Ninja -DCMAKE_BUILD_TYPE="$config" -Wno-dev
cmake --build "$out" -j "$jobs"
