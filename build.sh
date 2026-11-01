#!/bin/bash
# Cross-builds the shell DLL for Windows x64 and ARM64 with Zig (pip install ziglang).
# Any Windows C++ toolchain works too; the source only uses plain Win32/COM.
set -e
cd "$(dirname "$0")"
OBJ=$(mktemp -d)
for pair in x86_64:x64 aarch64:arm64; do
  t=${pair%%:*}; d=${pair##*:}
  mkdir -p bin/$d
  # compile as C++ (no libc++ needed: no STL/exceptions/RTTI), link as C
  python3 -m ziglang cc -x c++ -std=c++17 -target $t-windows-gnu -Os \
      -fno-exceptions -fno-rtti -fno-asynchronous-unwind-tables -fno-unwind-tables \
      -Wall -Wextra -Wno-unused-parameter -c src/ColourLabelShell.cpp -o $OBJ/$d.o
  python3 -m ziglang cc -target $t-windows-gnu -shared -s -Wl,--gc-sections \
      $OBJ/$d.o src/ColourLabelShell.def \
      -lole32 -lshell32 -lshlwapi -luuid -luser32 -ladvapi32 -o bin/$d/ColourLabelShell.dll
  python3 -m ziglang cc -target $t-windows-gnu -Os -s src/stub.c -o bin/$d/ColourLabelHost.exe
  rm -f bin/$d/*.lib
  echo "built bin/$d"
done
rm -rf $OBJ
