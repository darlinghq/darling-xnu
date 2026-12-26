#!/bin/bash
# Usage: darling/tests/run-commpage-caps-host.sh [source-root]
#
# Check that Darling's private comm page bits exist on x86 only and that Apple's
# x86 capability bits leave them free. Needs clang.
# Pass another checkout to run this same fixture before the fix.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
cc=${CC:-clang}

for target in x86_64-apple-macos10.15 i386-apple-macos10.13 arm64-apple-macos11 powerpc-unknown-linux-gnu aarch64-linux-gnu; do
	for lang in c c++; do
		"$cc" -target $target -x $lang -fsyntax-only -nostdinc -I "$root/darling/include" \
			"$here/commpage-caps.c" || { echo "FAIL: $target $lang" >&2; exit 1; }
	done
done

# 61 and 60 are the two Darling bits.
seen=0
while read -r name value; do
	seen=$((seen + 1))
	if (( value & 0x3000000000000000 )); then
		echo "FAIL: $name uses a Darling bit" >&2; exit 1
	fi
done < <(sed -nE 's/^#define[[:space:]]+(k[A-Za-z0-9_]+)[[:space:]]+(0x[0-9A-Fa-f]+)(ULL)?([[:space:]].*)?$/\1 \2/p' \
	"$root/osfmk/i386/cpu_capabilities.h")
(( seen )) || { echo "FAIL: no capability bits found" >&2; exit 1; }
echo "commpage-caps: ok"
