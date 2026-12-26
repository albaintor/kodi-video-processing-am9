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
"${CXX}" -std=c++17 -O2 -Wall -Wextra -Werror=return-type -fPIC -shared \
  -fvisibility=hidden -DFMT_HEADER_ONLY $VP_INCLUDES -I"$include" \
  "$extension/AM9Module.cpp" -o "$build/module.so" -Wl,-z,defs $VP_LIBS -ldl -pthread
"${CXX}" -std=c++17 -O2 -Wall -Wextra $VP_INCLUDES -I"$include" -I"$tests" "$tests/check.cpp" \
  -o "$build/check" $VP_LIBS -ldl -pthread
EGL_PLATFORM=surfaceless "$build/check" "$build/module.so"
"${CXX}" -std=c++17 -O2 -fPIC -shared "$tests/fake-adla.cpp" -o "$build/fake-adla.so"
"${CXX}" -std=c++17 -O2 -Wall -Wextra -fPIC -shared \
  -fvisibility=hidden -DFMT_HEADER_ONLY $VP_INCLUDES -I"$include" \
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

if [ -n "${VP_MVC_ROOT:-}" ]; then
  "${CC:-cc}" -std=gnu11 -O2 -fPIC -fwrapv -flax-vector-conversions \
    -Wno-override-init -I"$VP_MVC_ROOT" -c "$VP_MVC_ROOT/src/edge264mvc.c" -o "$build/edge.o"
  "$CXX" -std=c++17 -O2 -fPIC -shared -fvisibility=hidden -DFMT_HEADER_ONLY \
    $VP_INCLUDES -I"$VP_MVC_ROOT" -I"$include" "$extension/AM9Module.cpp" "$build/edge.o" \
    -o "$build/module-mvc.so" -Wl,-z,defs $VP_LIBS -ldl -pthread
  "$CXX" -std=c++17 -O2 -I"$include" -I"$tests" "$tests/mvc.cpp" -o "$build/mvc" -ldl -pthread
  "$build/mvc" "$build/module-mvc.so" "$VP_MVC_ROOT/tests/liveness/mvc_gop16_dpb_cavlc.264"
fi
