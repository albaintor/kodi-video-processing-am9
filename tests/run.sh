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
