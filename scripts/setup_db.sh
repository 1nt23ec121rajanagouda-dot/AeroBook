#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."

if [[ ! -f .env ]]; then
  cp .env.example .env
  echo "Created .env from .env.example (update credentials if needed)."
fi

docker compose up -d --wait
./build/aerobook migrate
./build/aerobook seed
./build/aerobook health
