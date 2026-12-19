# bootstrap-rustc

`brc` bootstraps rustc 1.100.1 and its standard library on x86-64 Linux
(glibc or musl) without an installed Rust toolchain. Written in C11, it
compiles just enough Rust to build rustc and emits assembly directly.

## Bootstrapping rustc

Use a native C11/C++ toolchain with 128-bit integers and libstdc++, GNU Make
4.2.1+, binutils, Python 3.11+, curl, tar, xz and shared LLVM 23 with headers
and the X86 backend. Set `LLVM_CONFIG` if `llvm-config` isn't on `PATH`.

On musl, use compilers that link dynamically by default. You'll also need
startup objects, `libc.a` and LLVM's `libunwind.a` for static executables.

```sh
make test               # Build and test brc
make -j4 bootstrap      # Fetch Rust sources and bootstrap rustc
build/stage2/bin/rustc -vV
```

For offline builds, run `sh tools/sources.sh /path/to/rustc-1.100.1-src.tar.xz`
first. The build puts rustc and its standard library in `build/stage2`.
Cargo is separate.

Use only trusted sources. `brc` skips borrow checking and runs procedural macros.

[Releases](https://github.com/magnet-linux/bootstrap-rustc/releases) · [BSD 2-Clause License](LICENSE)
