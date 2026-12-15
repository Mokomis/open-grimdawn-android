#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

mkdir -p build/obj/rt

# Hand-written files with strict warnings
for src in \
  native/tests/winmain_boot_probe.c \
  native/runtime/ogd_ucrt.c \
  native/runtime/ogd_win32_stubs.c \
  native/runtime/ogd_dsound.c \
  native/runtime/rt_host_posix.c
do
  obj="build/obj/rt/$(basename "${src%.c}").o"
  if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
    clang -O2 -std=c11 -Wall -Wextra -Werror \
      -I native/runtime -I native/android/app \
      -c "$src" -o "$obj"
  fi
done

# Runtime files inherited from open-amalur-android
for src in \
  native/runtime/rt_core.c \
  native/runtime/rt_kernel32.c \
  native/runtime/rt_sync.c \
  native/runtime/rt_dinput.c
do
  obj="build/obj/rt/$(basename "${src%.c}").o"
  if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
    clang -O2 -std=c11 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
      -I native/runtime \
      -c "$src" -o "$obj"
  fi
done

# Compile all 7 lifted PE modules (204 shards + 7 dispatch files) in parallel
JOBS=6
COMPILE_LIST="$(mktemp)"
trap 'rm -f "$COMPILE_LIST"' EXIT

ALL_OBJS=()
for mod in direct3d11 directinput ds8sound engine game grimdawn lua51; do
  mkdir -p "build/obj/$mod"
  for src in build/lifted/"$mod"/shard_*.c build/lifted/"$mod"/dispatch_*.c; do
    obj="build/obj/$mod/$(basename "${src%.c}").o"
    ALL_OBJS+=("$obj")
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
      printf '%s\0%s\0' "$src" "$obj" >> "$COMPILE_LIST"
    fi
  done
done

if [ -s "$COMPILE_LIST" ]; then
  echo "Compiling updated lifted shards in parallel (-P $JOBS)..."
  xargs -0 -n2 -P "$JOBS" bash -c '
    src="$1"; obj="$2"
    sz=$(stat -f%z "$src" 2>/dev/null || echo 0)
    OPT="-O1"
    [ "$sz" -gt 4194304 ] && OPT="-O0"
    clang "$OPT" -std=c11 -Wno-unused-label -Wno-unused-variable -Wno-unused-parameter \
      -I native/runtime -I build/inc -c "$src" -o "$obj"
  ' _ < "$COMPILE_LIST"
fi

clang -O2 \
  build/obj/rt/winmain_boot_probe.o \
  build/obj/rt/ogd_ucrt.o \
  build/obj/rt/ogd_win32_stubs.o \
  build/obj/rt/ogd_dsound.o \
  build/obj/rt/rt_host_posix.o \
  build/obj/rt/rt_core.o \
  build/obj/rt/rt_kernel32.o \
  build/obj/rt/rt_sync.o \
  build/obj/rt/rt_dinput.o \
  "${ALL_OBJS[@]}" \
  -lm -lpthread -lz \
  -o build/winmain_boot_probe

echo "Built build/winmain_boot_probe (${#ALL_OBJS[@]} lifted objects)"
