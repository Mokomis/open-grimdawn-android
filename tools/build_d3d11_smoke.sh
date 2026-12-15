#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

mkdir -p build/obj

# Compile hand-written runtime and smoke harness with strict warnings.
clang -O2 -std=c11 -Wall -Wextra -Werror \
  -I native/runtime -I native/android/app \
  -c native/tests/d3d11_smoke_test.c -o build/obj/d3d11_smoke_test.o

clang -O2 -std=c11 -Wall -Wextra -Werror \
  -I native/runtime -I native/android/app \
  -c native/runtime/ogd_ucrt.c -o build/obj/ogd_ucrt.o

clang -O2 -std=c11 -Wall -Wextra -Werror \
  -I native/runtime -I native/android/app \
  -c native/runtime/rt_host_posix.c -o build/obj/rt_host_posix.o

clang -O2 -std=c11 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
  -I native/runtime \
  -c native/runtime/rt_core.c -o build/obj/rt_core.o

clang -O2 -std=c11 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
  -I native/runtime \
  -c native/runtime/rt_kernel32.c -o build/obj/rt_kernel32.o

clang -O2 -std=c11 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
  -I native/runtime \
  -c native/runtime/rt_sync.c -o build/obj/rt_sync.o

# Compile generated lifted C shards.
clang -O2 -std=c11 -Wno-unused-label -Wno-unused-variable -Wno-unused-parameter \
  -I native/runtime -I build/inc \
  -c build/lifted/direct3d11/shard_000.c -o build/obj/d3d_shard_000.o

clang -O2 -std=c11 -Wno-unused-label -Wno-unused-variable -Wno-unused-parameter \
  -I native/runtime -I build/inc \
  -c build/lifted/direct3d11/shard_001.c -o build/obj/d3d_shard_001.o

clang -O2 -std=c11 \
  -I native/runtime -I build/inc \
  -c build/lifted/direct3d11/dispatch_direct3d11.c -o build/obj/d3d_dispatch.o

clang -O2 \
  build/obj/d3d11_smoke_test.o \
  build/obj/ogd_ucrt.o \
  build/obj/rt_host_posix.o \
  build/obj/rt_core.o \
  build/obj/rt_kernel32.o \
  build/obj/rt_sync.o \
  build/obj/d3d_shard_000.o \
  build/obj/d3d_shard_001.o \
  build/obj/d3d_dispatch.o \
  -lm -lpthread \
  -o build/d3d11_smoke_test

echo "Built build/d3d11_smoke_test"
