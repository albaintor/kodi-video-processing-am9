#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
include="$root/include"
extension="$root/src"
tests="$root/tests"
# Supply VP_INCLUDES / VP_LIBS on hosts without system development symlinks.
: "${VP_INCLUDES:=}"
: "${VP_LIBS:=-lGLESv2 -lEGL}"
: "${CXX:=c++}"
unique=
if echo 'int x;' | "${CXX}" -fno-gnu-unique -x c++ -fsyntax-only - 2>/dev/null; then unique=-fno-gnu-unique; fi
"${CXX}" -std=c++17 -O2 -Wall -Wextra -Werror=return-type -fPIC -shared \
  $unique -fvisibility=hidden -DFMT_HEADER_ONLY $VP_INCLUDES -I"$include" \
  "$extension/AM9Module.cpp" -o "$build/module.so" -Wl,-z,defs $VP_LIBS -ldl -pthread
"${CXX}" -std=c++17 -O2 -Wall -Wextra $VP_INCLUDES -I"$include" -I"$tests" "$tests/check.cpp" \
  -o "$build/check" $VP_LIBS -ldl -pthread
EGL_PLATFORM=surfaceless "$build/check" "$build/module.so" > "$build/first.log" || { cat "$build/first.log"; exit 1; }
cat "$build/first.log"
# The second start loads every program from the cache, a damaged file is rebuilt.
if ls "$build"/cache/*.bin >/dev/null 2>&1; then
  EGL_PLATFORM=surfaceless "$build/check" "$build/module.so" > "$build/second.log" || { cat "$build/second.log"; exit 1; }
  cat "$build/second.log"
  grep -q "compiled=[1-9]" "$build/first.log"
  ! grep -q "compiled=[1-9]" "$build/second.log"
  for file in "$build"/cache/*.bin; do printf damaged | dd of="$file" bs=1 seek=40 conv=notrunc 2>/dev/null; done
  EGL_PLATFORM=surfaceless "$build/check" "$build/module.so" > "$build/third.log" || { cat "$build/third.log"; exit 1; }
  cat "$build/third.log"
  ! grep -q "cached=[1-9]" "$build/third.log"
else
  echo "No program binaries on this driver, cache not tested"
fi
"${CXX}" -std=c++17 -O2 -fPIC -shared $unique -fvisibility=hidden -DFMT_HEADER_ONLY \
  -DAM9_MODULE_NAME='"AM9 updated"' $VP_INCLUDES -I"$include" "$extension/AM9Module.cpp" \
  -o "$build/updated.so" -Wl,-z,defs $VP_LIBS -ldl -pthread
"${CXX}" -std=c++17 -O2 -Wall -Wextra -I"$include" -I"$tests" "$tests/reload.cpp" -o "$build/reload" -ldl
"$build/reload" "$build/module.so" "$build/updated.so" "$build"
"${CXX}" -std=c++17 -O2 -fPIC -shared "$tests/fake-adla.cpp" -o "$build/fake-adla.so"
"${CXX}" -std=c++17 -O2 -Wall -Wextra -fPIC -shared \
  $unique -fvisibility=hidden -DFMT_HEADER_ONLY $VP_INCLUDES -I"$include" \
  "$extension/AM9Module.cpp" "$tests/fake-adla-paths.cpp" -o "$build/module-test.so" \
  -Wl,--wrap=access,--wrap=dlopen,-z,defs $VP_LIBS -ldl -pthread
AM9_FAKE_RUNTIME="$build/fake-adla.so" EGL_PLATFORM=surfaceless "$build/check" "$build/module-test.so" fake

# Exercise add-on-relative loading using the same fake inference SDK, never
# the vendor ARM64 library on the desktop host.
mkdir -p "$build/adla/models/hd" "$build/adla/models/ultimate"
cp "$build/fake-adla.so" "$build/adla/librife-adla.so"
touch "$build/adla/libadla.so" "$build/adla/libnnsdk.so"
for stage in 0 1 2 3; do
  for profile in "" hd/ ultimate/; do
    touch "$build/adla/models/${profile}if${stage}.adla"
  done
done
AM9_FAKE_RUNTIME="$build/fake-adla.so" EGL_PLATFORM=surfaceless "$build/check" "$build/module-test.so" bundled
AM9_FAKE_STALE_MARKER=1 EGL_PLATFORM=surfaceless "$build/check" "$build/module-test.so" bundled

if [ -n "${VP_MVC_ROOT:-}" ]; then
  "${CC:-cc}" -std=gnu11 -O2 -fPIC -fwrapv -flax-vector-conversions \
    -Wno-override-init -I"$VP_MVC_ROOT" -c "$VP_MVC_ROOT/src/edge264mvc.c" -o "$build/edge.o"
  "$CXX" -std=c++17 -O2 -fPIC -shared -fvisibility=hidden -DFMT_HEADER_ONLY \
    $VP_INCLUDES -I"$VP_MVC_ROOT" -I"$include" "$extension/AM9Module.cpp" "$build/edge.o" \
    -o "$build/module-mvc.so" -Wl,-z,defs $VP_LIBS -ldl -pthread
  "$CXX" -std=c++17 -O2 -I"$include" -I"$tests" "$tests/mvc.cpp" -o "$build/mvc" -ldl -pthread
  "$build/mvc" "$build/module-mvc.so" "$VP_MVC_ROOT/tests/liveness/mvc_gop16_dpb_cavlc.264"
fi

if [ -n "${VP_KODI_DEVKIT:-}" ]; then
  "$CXX" -std=c++17 -O2 -fvisibility=hidden -DFMT_HEADER_ONLY $VP_INCLUDES \
    -I"$include" -I"$VP_KODI_DEVKIT" "$extension/AM9Module.cpp" "$tests/kodi.cpp" \
    -o "$build/kodi" $VP_LIBS -ldl -pthread
  "$build/kodi"
fi

# Private in-process bridge, without changing the standalone module ABI.
"$CXX" -std=c++17 -O2 -fvisibility=hidden -DFMT_HEADER_ONLY $VP_INCLUDES \
  -I"$include" "$extension/AM9Module.cpp" "$tests/borrowed.cpp" \
  -o "$build/borrowed" $VP_LIBS -ldl -pthread
EGL_PLATFORM=surfaceless "$build/borrowed"

"$CXX" -std=c++17 -O2 -Wall -Wextra -I"$extension" "$tests/priority.cpp" -o "$build/priority" -pthread
"$build/priority"
