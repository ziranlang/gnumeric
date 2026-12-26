#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
out=$(mktemp -d "${TMPDIR:-/tmp}/gnumeric-calculation.XXXXXXXX")
trap 'rm -rf -- "$out"' EXIT
clang -ffunction-sections -Wl,--gc-sections -I../../src \
  -idirafter ../../../harmony/harmony/native/linux/sessions \
  tests/calculation.c calculator.c ../../src/zx/context.c ../../build/libzx.a -lm -o "$out/check"
"$out/check"
