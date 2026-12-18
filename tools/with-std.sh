#!/bin/sh
set -eu
r=${RUST_SRC:-build/rust}
l=$r/library
v=$r/vendor
export STD_ENV_ARCH=x86_64
exec "${BRC:-build/brc}" \
    --crate core="$l/core/src/lib.rs" \
    --cfg feature=compiler-builtins --crate compiler_builtins="$l/compiler-builtins/compiler-builtins/src/lib.rs" \
    --crate alloc="$l/alloc/src/lib.rs" \
    --crate rustc_std_workspace_core="$l/rustc-std-workspace-core/lib.rs" \
    --cfg feature=rustc-dep-of-std --crate libc="$v/libc-0.2.189/src/lib.rs" \
    --cfg feature=rustc-dep-of-std --crate cfg_if="$v/cfg-if-1.0.4/src/lib.rs" \
    --cfg feature=rustc-dep-of-std --crate rustc_demangle="$v/rustc-demangle-0.1.28/src/lib.rs" \
    --cfg feature=rustc-dep-of-std --cfg feature=nightly --cfg feature=rustc-internal-api \
    --cfg feature=core --cfg feature=alloc --crate hashbrown="$v/hashbrown-0.17.1/src/lib.rs" \
    --crate panic_abort="$l/panic_abort/src/lib.rs" \
    --crate unwind="$l/unwind/src/lib.rs" \
    --crate std_detect="$l/std_detect/src/lib.rs" \
    --cfg backtrace_in_libstd --crate std="$l/std/src/lib.rs" "$@"
