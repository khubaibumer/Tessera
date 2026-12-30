#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
cd "$REPO_ROOT"

FAIL=0

echo "[1/5] Checking for forbidden relative '../' includes..."
if grep -rn '#include.*\.\./' include/ tests/ examples/ benchmarks/; then
    echo "FAIL: Found relative '../' includes."
    FAIL=1
fi

echo "[2/5] Checking for redundant 'tessera/' prefix inside include/tessera/..."
if grep -rnE '#include[[:space:]]*"tessera/' include/tessera/; then
    echo "FAIL: Found redundant 'tessera/' include prefix inside include/tessera/."
    FAIL=1
fi

echo "[3/5] Checking for forbidden 'virtual' keyword in include/tessera/..."
if grep -rnE '^[[:space:]]*[^/[:space:]].*\bvirtual\b|^[[:space:]]*virtual\b' include/tessera/ | grep -vE ':[0-9]+:[[:space:]]*//'; then
    echo "FAIL: Found 'virtual' keyword in public Tessera headers."
    FAIL=1
fi

echo "[4/5] Checking for forbidden third-party or native driver headers in core layers..."
if grep -rnE '#include[[:space:]]*[<"](sqlite3|libpq|mysql|boost/|Poco/|fmt/)' \
    include/tessera/core/ include/tessera/dialect/ include/tessera/schema/ include/tessera/query/ include/tessera/orm/; then
    echo "FAIL: Found forbidden third-party or backend-specific header in core layers."
    FAIL=1
fi

echo "[5/5] Checking SPDX license headers..."
MISSING="$(grep -rL 'SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial' \
    include/ tests/*.cpp tests/compile_fail/*.cpp examples/*.cpp benchmarks/*.cpp \
    CMakeLists.txt cmake/*.cmake tests/CMakeLists.txt examples/CMakeLists.txt benchmarks/CMakeLists.txt || true)"
if [[ -n "$MISSING" ]]; then
    echo "FAIL: Missing SPDX header in:"
    echo "$MISSING"
    FAIL=1
fi

if [[ "$FAIL" -ne 0 ]]; then
    exit 1
fi

echo "PASS: All Tessera static hygiene checks passed."
