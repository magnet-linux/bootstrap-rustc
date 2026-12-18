#!/bin/sh
set -eu
r=${RUST_SRC:-build/rust}
v=$r/vendor
exec sh tools/with-std.sh \
    --cfg feature=std --cfg feature=alloc --cfg feature=default --crate memchr="$v/memchr-2.8.0/src/lib.rs" \
    --cfg feature=emoji --crate unicode_properties="$v/unicode-properties-0.1.4/src/lib.rs" \
    --crate unicode_ident="$v/unicode-ident-1.0.24/src/lib.rs" \
    --crate rustc_lexer="$r/compiler/rustc_lexer/src/lib.rs" "$@"
