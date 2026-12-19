#!/bin/sh
# Test the rustc and sysroot produced by a completed stage.
set -eu
unset RUSTC_BOOTSTRAP
stage=$1
mkdir -p "$stage/check"
libc=$(sh tools/target.sh)
"$stage/bin/rustc" -vV | grep -Fx "host: x86_64-unknown-linux-$libc"

compile() {
    # Only the GNU target defaults to lld and accepts this option on stable.
    if test "$libc" = gnu; then
        set -- -Clinker-features=-lld "$@"
    fi
    "$stage/bin/rustc" --edition=2024 -Clinker="${CC:-cc}" "$@"
}

compile -O tests/bootstrap/runtime.rs -o "$stage/smoke"
test "$("$stage/smoke" 世界🙃)" = '世界🙃 42'

if test "$libc" = musl; then
    readelf -lW -dW "$stage/smoke" > "$stage/check/static.elf"
    if grep -Eq 'INTERP|NEEDED' "$stage/check/static.elf"; then
        echo "expected a static musl executable" >&2
        exit 1
    fi
    compile -O -Ctarget-feature=+crt-static tests/bootstrap/unwind.rs -o "$stage/check/unwind"
    "$stage/check/unwind"
    compile -O -Ctarget-feature=-crt-static tests/bootstrap/thread.rs -o "$stage/check/dynamic"
    readelf -lW "$stage/check/dynamic" | grep -Fq 'ld-musl-x86_64.so.1'
    "$stage/check/dynamic"
fi

# Load a native procedural macro and exercise all three entry points.
macros=$stage/check/libtest_macros.so
compile --crate-type proc-macro --crate-name test_macros --extern proc_macro \
    tests/bootstrap/echo.rs -o "$macros"
compile --extern test_macros="$macros" tests/bootstrap/call.rs -o "$stage/check/call"
"$stage/check/call"

# An error should diagnose the source and exit normally.
status=0
compile --emit=metadata tests/fail/types.rs -o "$stage/check/types.rmeta" \
    2>"$stage/check/types.stderr" || status=$?
test "$status" = 1
grep -Fq 'error[E0308]' "$stage/check/types.stderr"

# Cross-check the standalone examples with rustc. A few of them exercise
# unstable syntax used in the compiler itself.
for src in tests/pass/*.rs; do
    (
        if grep -q '^#!\[feature(' "$src"; then
            export RUSTC_BOOTSTRAP=1
        fi
        compile -O -A warnings "$src" -o "$stage/check/example"
        timeout 5 "$stage/check/example"
    )
done
