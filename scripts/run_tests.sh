#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."

echo "=== Core-only build + unit tests ==="
cmake -S . -B build-core -DAEROBOOK_CORE_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-core -j
ctest --test-dir build-core -L unit --output-on-failure

echo ""
echo "=== Full build + unit + integration tests ==="
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
