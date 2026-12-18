#!/usr/bin/env bash
# Build inside a nix-shell that provides FTXUI + libpulse (NixOS has no system copies).
#   ./build.sh          -> ./tsu
#   ./build.sh test     -> ./selftest, ./modtest  (headless checks on every map:
#                          ./selftest maps/*/*.osu   ./modtest maps/*/*.osu)
set -euo pipefail
cd "$(dirname "$0")"
if [[ "${1:-}" == "test" ]]; then
  g++ -std=c++20 -O2 -Wall -Wextra -o selftest selftest.cpp
  exec g++ -std=c++20 -O2 -Wall -Wextra -o modtest modtest.cpp
fi
exec nix-shell -p ftxui pkg-config libpulseaudio nlohmann_json --run \
  'g++ -std=c++20 -O2 -Wall -Wextra -o tsu main.cpp $(pkg-config --cflags --libs ftxui libpulse-simple nlohmann_json) -pthread'
