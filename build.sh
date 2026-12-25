#!/usr/bin/env bash
set -euo pipefail

# Path to extracted VISE Developer SDK v0.9.10+ headers (vise.h, vise.hpp, vise_natives.hpp, vise_game.hpp)
VISE_SDK_INC="${VISE_SDK_INC:-./vise_sdk/include}"

mkdir -p build
x86_64-w64-mingw32-g++ \
  -std=c++20 -O2 -Wall -Wextra -shared -s \
  -static -static-libgcc -static-libstdc++ \
  -I "$VISE_SDK_INC" \
  -I src \
  src/payne_dive.cpp \
  -o build/payne_dive.asi \
  -luser32 -lkernel32

echo "Built build/payne_dive.asi successfully."
