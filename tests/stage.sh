#!/bin/sh
# Test the rustc and sysroot produced by a completed stage.
set -eu
unset RUSTC_BOOTSTRAP
stage=$1
mkdir -p "$stage/check"

compile() {
    "$stage/bin/rustc" --edition=2024 -Clinker-features=-lld "$@"
}

compile -O tests/bootstrap/runtime.rs -o "$stage/smoke"
test "$("$stage/smoke" 世界🙃)" = '世界🙃 42'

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
