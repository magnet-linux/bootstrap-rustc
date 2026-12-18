#!/bin/sh
set -eu
brc=${BRC:-build/brc}
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
ok=0
bad=0
for path in tests/pass/*.rs; do
    if "$brc" "$path" -o "$dir/out.s" &&
       "${CC:-cc}" -o "$dir/out" "$dir/out.s" -lm &&
       timeout 5 "$dir/out"; then
        ok=$((ok+1))
    else
        echo "FAIL $path" >&2
        bad=$((bad+1))
    fi
done
for path in tests/fail/*.rs; do
    expected=$(sed -n '1s|^// error: ||p' "$path")
    status=0
    "$brc" "$path" >"$dir/out.s" 2>"$dir/err" || status=$?
    if test "$status" = 0; then
        echo "FAIL $path (accepted)" >&2
    elif test "$status" = 1 && test -n "$expected" &&
         grep -F "error: $expected" "$dir/err" >/dev/null && ! test -s "$dir/out.s"; then
        ok=$((ok+1))
        continue
    else
        echo "FAIL $path (exit $status, wrong diagnostic or partial output)" >&2
        cat "$dir/err" >&2
    fi
    bad=$((bad+1))
done
echo "$ok passed, $bad failed"
test "$bad" = 0
