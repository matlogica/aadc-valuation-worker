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
# What this script still does: initialise the pybind11, googletest and
# hazelcast-cpp-client submodules -- public GitHub repos, no credentials needed.
#
# hazelcast-cpp-client is only needed for -DBUILD_HAZELCAST=ON (default OFF). It
# is pinned to a TAG rather than tracking a branch, so a fresh clone gets a
# known-good client rather than whatever master happens to be. Building it also
# needs Boost >= 1.71 with the thread/future components.

set -e
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

echo "Initialising submodules (pybind11, googletest)..."
git submodule update --init --depth 1

for d in pybind11 googletest hazelcast-cpp-client; do
    if [ -f "3rdparty/$d/CMakeLists.txt" ]; then
        ver="$(git -C "3rdparty/$d" describe --tags 2>/dev/null || echo detached)"
        printf "  %-22s OK  (%s)\n" "$d" "$ver"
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
echo "  cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=<sdk>"
echo "  ninja -C build"
echo
echo "Hazelcast result sink is OFF by default. To build it:"
echo "  cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=\"<sdk>;/opt/boost\" \\"
echo "        -DBOOST_ROOT=/opt/boost -DBUILD_HAZELCAST=ON"
echo "  (its integration tests additionally need a Hazelcast server on :5701)"
