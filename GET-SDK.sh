#!/usr/bin/env bash
# Fetch and unpack the aadc-ng C++ SDK release.
#
#   ./GET-SDK.sh [VERSION] [DEST]
#   default: 2.3.0 -> ../aadc-ng-sdk
#
# Then build with the find_package path -- no hand-set include/lib paths:
#   cmake -S . -B build -DCMAKE_PREFIX_PATH=<DEST>
#
# NOTE: the PyPI package `aadc` is NOT this. That wheel ships the Python module,
# the runtime libaadc-ng.so and one capsule header (ng_capsule.h, for other
# Python extensions such as QuantLib-SWIG). It carries NO include/aadcNG/*.h and
# no CMake config, so a C++ client cannot build against it. This generic SDK
# package is the one with headers + share/aadcNG/cmake/aadcNGConfig.cmake.
set -euo pipefail
VER="${1:-2.3.0}"
DEST="${2:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/aadc-ng-sdk}"
# WHERE TO GET IT. aadc-ng is a separately distributed SDK, not vendored in this
# repository and not fetchable anonymously, so there is no public default here --
# a baked-in URL would either leak an internal host or promise a download that
# does not exist for most readers.
#
#   see https://matlogica.com for access, then point this at your source:
#     AADCNG_SDK_BASE=<base-url> ./GET-SDK.sh 2.3.0
#
# The URL is expected to resolve <BASE>/<VERSION>/<ASSET>. Matlogica developers:
# use the internal package registry base for `generic/aadc-ng-sdk`.
#
# Already have the SDK unpacked? Skip this script entirely and build with
#   cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/aadc-ng-sdk
BASE="${AADCNG_SDK_BASE:-}"
if [ -z "$BASE" ]; then
    cat >&2 <<'MSG'
GET-SDK.sh: set AADCNG_SDK_BASE to the aadc-ng SDK download base URL.

  AADCNG_SDK_BASE=<base-url> ./GET-SDK.sh 2.3.0 [DEST]

aadc-ng is distributed separately (https://matlogica.com) and is not vendored
here. If you already have it unpacked, you do not need this script -- build with
  cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/aadc-ng-sdk
MSG
    exit 2
fi

case "$(uname -s)/$(uname -m)" in
  Linux/x86_64)  ASSET="aadc-ng-${VER}-alpha-linux-x86_64.tar.gz" ;;
  Linux/aarch64) ASSET="aadc-ng-${VER}-alpha-linux-aarch64.tar.gz" ;;
  Darwin/arm64)  ASSET="aadc-ng-${VER}-alpha-darwin-arm64.tar.gz" ;;
  *) echo "unsupported platform $(uname -s)/$(uname -m)" >&2; exit 1 ;;
esac

tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
echo "fetching ${ASSET}"
curl -fsSL -o "$tmp/$ASSET" "${BASE}/${VER}/${ASSET}"
# Refuse to wipe anything that is not already an SDK dir or absent. `rm -rf` on
# a mistyped DEST would otherwise delete a real directory without asking.
if [ -e "$DEST" ] && [ ! -e "$DEST/include/aadcNG" ] && [ -n "$(ls -A "$DEST" 2>/dev/null)" ]; then
    echo "GET-SDK.sh: $DEST is non-empty and does not look like an unpacked SDK." >&2
    echo "            Refusing to delete it. Remove it yourself or pass another DEST." >&2
    exit 3
fi
rm -rf "$DEST"; mkdir -p "$DEST"
tar xzf "$tmp/$ASSET" -C "$DEST" --strip-components=1

test -f "$DEST/include/aadcNG/aadcNG.h"            || { echo "no headers in SDK" >&2; exit 1; }
test -f "$DEST/share/aadcNG/cmake/aadcNGConfig.cmake" || { echo "no cmake config" >&2; exit 1; }
echo "SDK ${VER} -> $DEST"
echo "  headers : $(find "$DEST/include/aadcNG" -name '*.h' | wc -l)"
echo "  runtime : $(basename "$(readlink -f "$DEST/lib/libaadc-ng.so")")"
echo
echo "build with:  cmake -S . -B build -DCMAKE_PREFIX_PATH=$DEST"
