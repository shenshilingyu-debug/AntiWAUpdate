#!/usr/bin/env bash
# 本地交叉编译：Linux 上直接产出 iOS arm64 的 Mach-O dylib，不需要 macOS。
# 依赖：clang + lld（Debian/Ubuntu: sudo apt-get install -y clang lld）
set -euo pipefail

OUT="${1:-AntiWAUpdate.dylib}"

clang \
  -target arm64-apple-ios15.1 \
  -O2 -Wall -Wextra \
  -ffreestanding -nostdlibinc -nostdlib \
  -dynamiclib -fuse-ld=lld \
  -Wl,-undefined,dynamic_lookup \
  -Wl,-platform_version,ios,15.1,15.1 \
  -Wl,-install_name,@executable_path/AntiWAUpdate.dylib \
  -o "$OUT" AntiWAUpdate.c

file "$OUT"
ls -lh "$OUT"
