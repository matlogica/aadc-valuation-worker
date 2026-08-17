#!/bin/bash
# Fetch build dependencies for aadc-valuation-worker.
#
#   ./get_dependencies.sh
#
# NG PORT: this project used to download the AADC 1.x SDK (a binary drop) into
# 3rdparty/aadc/. It now builds against **aadc-ng**, which is a SOURCE tree with
# an out-of-tree build directory, so there is nothing to download for it — point
# CMake at a checkout instead:
#
#   cmake .. -DAADCNG_ROOT=/path/to/aadc-ng
#
# CMake defaults AADCNG_ROOT to ../aadc-ng (the usual side-by-side checkout) and
# AADCNG_LIB_DIR to $AADCNG_ROOT/build-shared-cxx20. aadc-ng requires C++20.
#
# What this script still does: initialise the pybind11 and googletest
# submodules, which are public GitHub repos and need no credentials.

set -e
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

echo "Initialising submodules (pybind11, googletest)..."
git submodule update --init --depth 1

for d in pybind11 googletest; do
    if [ -f "3rdparty/$d/CMakeLists.txt" ]; then
        echo "  $d: OK"
    else
        echo "  $d: MISSING — check network access to github.com" >&2
        exit 1
    fi
done

NG="${AADCNG_ROOT:-$SCRIPT_DIR/../aadc-ng}"
echo
if [ -f "$NG/include/aadcNG/aadcNG.h" ]; then
    echo "aadc-ng found: $NG"
    if ls "$NG"/build*/libaadc-ng.so >/dev/null 2>&1; then
        echo "aadc-ng library: $(ls "$NG"/build*/libaadc-ng.so | head -1)"
    else
        echo "WARNING: aadc-ng headers found but no libaadc-ng.so — build aadc-ng first." >&2
    fi
else
    echo "NOTE: aadc-ng not at $NG. Pass -DAADCNG_ROOT=/path/to/aadc-ng to cmake." >&2
fi

echo
echo "Done. Build with:"
echo "  mkdir -p build && cd build"
echo "  cmake .. -G Ninja -DAADCNG_ROOT=$NG"
echo "  ninja"
