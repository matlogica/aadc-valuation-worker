#!/bin/bash
# Download AADC SDK for aadc-valuation-worker
#
# Usage:
#   ./get_dependencies.sh
#
# Environment:
#   AADC_DOWNLOAD_URL - URL to AADC SDK zip (required on first run)
#
# The AADC SDK is a commercial library and is NOT committed to git.
# It is downloaded to 3rdparty/aadc/ which is gitignored.

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
AADC_DIR="${SCRIPT_DIR}/3rdparty/aadc"
AADC_VERSION="2.7.0"  # Update when upgrading AADC

if [ -d "${AADC_DIR}/include" ] && [ -d "${AADC_DIR}/lib" ]; then
    echo "AADC SDK already present at ${AADC_DIR}"
    exit 0
fi

if [ -z "${AADC_DOWNLOAD_URL}" ]; then
    echo "Error: AADC SDK not found at ${AADC_DIR}"
    echo "Set AADC_DOWNLOAD_URL environment variable to the AADC SDK zip URL."
    echo "Expected version: ${AADC_VERSION}"
    echo ""
    echo "Alternatively, manually extract the AADC SDK so that:"
    echo "  ${AADC_DIR}/include/  contains AADC headers"
    echo "  ${AADC_DIR}/lib/      contains AADC libraries"
    exit 1
fi

echo "Downloading AADC SDK ${AADC_VERSION}..."
TMPFILE=$(mktemp /tmp/aadc-sdk-XXXXXX.zip)
trap "rm -f ${TMPFILE}" EXIT

curl -fSL -o "${TMPFILE}" "${AADC_DOWNLOAD_URL}"

echo "Extracting to ${AADC_DIR}..."
mkdir -p "${AADC_DIR}"
unzip -q -o "${TMPFILE}" -d "${AADC_DIR}"

# Handle case where zip contains a top-level directory
if [ ! -d "${AADC_DIR}/include" ]; then
    INNER=$(find "${AADC_DIR}" -maxdepth 1 -mindepth 1 -type d | head -1)
    if [ -d "${INNER}/include" ]; then
        mv "${INNER}"/* "${AADC_DIR}/"
        rmdir "${INNER}"
    fi
fi

if [ ! -d "${AADC_DIR}/include" ] || [ ! -d "${AADC_DIR}/lib" ]; then
    echo "Error: AADC SDK extraction failed. Expected include/ and lib/ in ${AADC_DIR}"
    exit 1
fi

echo "AADC SDK ${AADC_VERSION} ready at ${AADC_DIR}"
