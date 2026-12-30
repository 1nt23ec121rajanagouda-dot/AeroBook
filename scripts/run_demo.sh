#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."

echo "=== AeroBook Repeatable Non-Interactive Demo ==="
./build/aerobook demo --test-db

echo ""
echo "=== Rejected Short Transfer & Budget Cap Check ==="
./build/aerobook search --from BLR --to DEL --date 2030-01-10 --earliest 05:30 --max-stops 1 --max-fare 4000 --demo-clock 2029-12-31T18:30:00Z --test-db

echo ""
echo "=== Parameterized Last-Seat Race (100 Clients) ==="
./build/aerobook race --clients 100 --test-db
