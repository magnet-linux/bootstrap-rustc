#!/bin/sh
set -eu
r=${RUST_SRC:-build/rust}
exec sh tools/with-std.sh \
    --cfg feature=rustc-dep-of-std \
    --crate rustc_literal_escaper="$r/vendor/rustc-literal-escaper-0.0.8/src/lib.rs" \
    --cfg feature=rustc-dep-of-std --cfg feature=default \
    --crate proc_macro="$r/library/proc_macro/src/lib.rs" "$@"
