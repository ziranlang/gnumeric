#!/bin/sh
cd "$(dirname "$0")/.." || exit 1
set -eu
d=$(mktemp -d "${TMPDIR:-/tmp}/gnumeric-undo.XXXXXXXX")
trap 'rm -rf -- "$d"' EXIT
export PKG_CONFIG_PATH="$(sh ../../tools/native-env --print-pkg-config-path)"
case ${1:-} in
  --sanitize) set -- -fsanitize=address,undefined -fno-sanitize-recover=all ;;
  '') set -- ;;
  *) exit 2 ;;
esac
clang "$@" -O1 -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -I. -I../../src tests/undo-memory.c ../../src/zx/context.c ../../build/libzx.a \
  $(pkg-config --cflags --libs libspreadsheet-1.12 libgsf-1 gtk+-3.0 librsvg-2.0) -lm -o "$d/check"
printf '17,=A1*2\n' > "$d/small.csv"
awk 'BEGIN {for(i=1;i<=4097;i++)print i ",=A" i "*3"}' > "$d/large.csv"
HOME="$d" "$d/check" "$d/small.csv" "$d/large.csv"
