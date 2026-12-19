# bootstrap-rustc

`brc` is a small Rust compiler written in C11. It implements the subset of
Rust needed to bootstrap rustc 1.100.1 on x86-64 Linux with glibc or musl.
It reads a whole program with its dependencies and emits GNU assembler text
directly. The bootstrap starts without an installed rustc or Cargo.

## Source releases

Each [release](https://github.com/magnet-linux/bootstrap-rustc/releases)
includes a source tarball and its SHA-256 checksum. For a package recipe,
pin the uploaded tarball by URL and digest. It extracts to a single
versioned directory. For example, with the two files for 0.2.0 in the
current directory, run

```sh
sha256sum -c bootstrap-rustc-0.2.0.tar.gz.sha256
tar -xzf bootstrap-rustc-0.2.0.tar.gz
cd bootstrap-rustc-0.2.0
```

The Rust source distribution is a separate input. The bootstrap is native.
The host and target are both `x86_64-unknown-linux-gnu` (glibc) or both
`x86_64-unknown-linux-musl`. Use a fresh build directory for each toolchain.

## Build and test

Use a C11 compiler with 128-bit integers, GNU binutils (including `as`,
`ld`, `ar` and `readelf`), GNU make 4.2.1 or newer, a POSIX shell, grep,
sed and the usual coreutils, including `timeout`. The build uses
`cc -dumpmachine` to select the native libc. Set `CC` and `CXX` to select
different compiler executables.

```sh
make -j4
make test
build/brc tests/pass/control.rs -o build/control.s
cc build/control.s -lm -o build/control
build/control
```

The source tests use the unmodified Rust distribution, including its vendored
crates. `make sources` downloads the archive using curl, checks its SHA-256
digest and extracts it with tar and xz. For an offline build supply the
archive to `sh tools/sources.sh /path/to/rustc-1.100.1-src.tar.xz` first.
The build reuses an existing `build/rust` tree with the same version number.
Start in a fresh directory to verify the archive and rebuild everything.

```sh
make sources
make test-source
make test-macros
```

The last target requires Python 3.11 or newer. It builds the procedural
macros used by rustc, then uses the resulting compiler to expand
`rustc_index_macros::newtype_index!` in a test program.

## Bootstrapping rustc

Use Python 3.11 or newer, a C++ compiler with libstdc++ for Rust's LLVM
bindings, and a shared LLVM 23 installation with headers and the X86
backend. Set `LLVM_CONFIG` to the path of its `llvm-config` executable
if that command is absent from your PATH. The C compiler, C++ compiler
and LLVM must use the same libc. For an LLVM installation outside the
system library search path, add its `lib` directory to `LD_LIBRARY_PATH`.
On musl, see the [additional prerequisites](#building-on-musl) below.

On the test host with GCC 16.2, GNU binutils 2.46 and LLVM 23.1.6, the
build directory used about 8 GiB including the extracted sources. The
largest process used about 7 GiB of RAM. Allow additional memory for
parallel builds. brc writes about 600 MB of seed assembly to a temporary
file before copying it to the output path.

```sh
make sources
python3 tools/bootstrap.py graph
make -j4 bootstrap
build/stage2/bin/rustc -vV
build/stage2/bin/rustc -O tests/bootstrap/runtime.rs -o build/hello
build/hello 世界🙃
```

Each target includes the steps above it.

| Target | Compiler produced | Built by |
| --- | --- | --- |
| `make seed` | `build/seed/bin/rustc` | brc, the system assembler and linker |
| `make stage1` | `build/stage1/bin/rustc` | the seed |
| `make bootstrap` | `build/stage2/bin/rustc` | stage 1 |

`tools/bootstrap.py` reads the release's Cargo.toml files and Cargo.lock.
It supplies the target settings and build-script outputs for this release.
brc loads crates in dependency order. It first builds four procedural macro
crates needed by other macros, then all 17 macro crates used by rustc. Each
group becomes assembly and is linked back into brc. The final invocation
compiles `compiler/rustc/src/main.rs` with its dependencies to `build/seed.s`.
The system assembler and linker turn that file and two native archives
into the seed. The archives contain the release's C++ LLVM bindings and
BLAKE3 assembly. Subsequent stages bundle each archive in its Rust crate.

The seed has no installed sysroot. For each subsequent stage, `tools/stage.py`
uses the previous compiler to build 16 standard library crates and the
280 build units for rustc, including its procedural macros. The driver
sets `RUSTC_BOOTSTRAP=1` for Rust's own sources, which use unstable features.
It uses `-Copt-level=1` for both stages so that stage 1 can build stage 2
quickly.

Make's `-j` controls the build through the seed. The stage driver manages
its own parallelism and builds up to four independent crates at once.
It divides the available CPUs among them and caps each rustc frontend and
backend thread pool at eight threads. This lets a crate such as `core` use several
CPUs while its dependents wait. Two crates, `bstr` and `rustc_lint`, use a
single frontend thread because rustc 1.100.1 can otherwise emit their
nested statics in different orders. For a smaller machine, run
`python3 -B tools/stage.py 1 -j1` after `make seed`, then repeat with stage 2.
This builds one crate at a time with one thread per pool. Add `-v` to see
the rustc invocations.

The Makefile runs `tests/stage.sh` on each new compiler and its own sysroot.
With `RUSTC_BOOTSTRAP` unset, it checks an optimized program with Unicode
arguments, a procedural macro library and its client, and the diagnostic
and exit status for a type error. It also compiles and runs every program
in `tests/pass` with optimizations, enabling unstable features only for
examples with an explicit `#![feature(...)]` attribute.

The resulting compiler and its standard library live under `build/stage2`.
To use it elsewhere on the same host, copy `bin` and `lib` together. The
compiler locates the sysroot relative to its executable. It still needs the
system's shared LLVM library and a C linker. The `deps` directory contains
intermediate crates for building rustc. The bootstrap omits Cargo, libtest,
rustdoc, other tools and other targets.

## Building on musl

Use native musl C and C++ drivers that link dynamically by default and
also support static linking. In magpkg's Rust build environment these are
`/usr/libexec/rust/cc` and `/usr/libexec/rust/c++`.
The compiler itself links dynamically so it can use shared LLVM and load
procedural macros. The programs it builds default to static linking.
Pass `-Ctarget-feature=-crt-static` to the resulting rustc to build a
dynamically linked program.

Install musl's startup objects and `libc.a`, the compiler's startup objects
and LLVM's static `libunwind.a`. The driver locates these inputs with
`cc -print-file-name` and copies them into each stage's
`lib/rustlib/x86_64-unknown-linux-musl/lib/self-contained` directory.
For example, `cc -print-file-name=libunwind.a` should print a path to the
archive. If you need to build it, use the LLVM sources in the Rust release
after `make sources` and before `make bootstrap`.

```sh
cmake -S build/rust/src/llvm-project/runtimes -B build/unwind \
    -DCMAKE_BUILD_TYPE=Release -DLLVM_ENABLE_RUNTIMES=libunwind \
    -DLLVM_DEFAULT_TARGET_TRIPLE=x86_64-unknown-linux-musl \
    -DLIBUNWIND_ENABLE_SHARED=OFF -DLIBUNWIND_INCLUDE_TESTS=OFF
cmake --build build/unwind --target unwind_static -j4
export LIBRARY_PATH="$PWD/build/unwind/lib${LIBRARY_PATH:+:$LIBRARY_PATH}"
```

The musl stage tests check the executable's ELF headers, catch a panic
in a statically linked program and run a dynamically linked threaded program.

## Checking the bootstrap

Run the complete test suite and bootstrap from the same working directory.
Then use `cmp` and `diff` to compare what the seed compiled with what
the resulting rustc compiled. This checks the executable, the standard
library, the procedural macros and the other dependencies of rustc.

```sh
make -j4 test test-source test-macros bootstrap
cmp build/stage1/bin/rustc build/stage2/bin/rustc
diff -qr build/stage1/lib build/stage2/lib
diff -qr build/stage1/deps build/stage2/deps
```

The comparisons are silent on success. For 1.100.1 they cover 296 files
produced by each stage. On musl they also check the 11 native files copied
into the self-contained sysroot. Paths to source files can appear in
diagnostics and crate metadata, so builds in different directories can
produce different bytes.

## Scope

The intended input is the trusted release source with the chosen features.
brc assumes valid Rust, including correct borrowing and lifetimes. It checks
function bodies as they become reachable. Unsupported operations encountered
there should produce a diagnostic. Unused bodies and inactive configuration
branches can contain features outside the bootstrap subset.

Only use trusted sources. The bootstrap executes procedural macros compiled
from the release. brc does not perform borrow checking, enforce visibility
or check all Rust validity rules. It uses its own Rust layout and calling
conventions internally. All Rust code in the seed is compiled together.

The seed uses immediate-abort panics and the system allocator. It can
abort after a fatal diagnostic since rustc uses unwinding to recover from
errors. The standard libraries built for stages 1 and 2 support unwinding.
The SHA-1 and SHA-2 crates use their portable implementations. LLVM is the
backend of the Rust compiler being built. brc translates Rust to assembly
itself.

## Source guide

* `lex.c`, `item.c`, `resolve.c`, `macro.c` and `proc.c` load items, resolve
  paths and expand macros.
* `expr.c`, `pattern.c`, `signature.c` and `check.c` parse and check reachable
  definitions. `type.c` and `trait.c` instantiate types and select impls.
* `emit.c` maintains a worklist of concrete functions. `layout.c` lays out
  values. `ir.c` lowers one function at a time to reads and writes of typed
  places.
* `eval.c` evaluates constants through the same operations. `ownership.c`
  and `drop.c` handle moves and destruction.
* `ssa.c` builds basic blocks and gives each definition of a promotable
  scalar a unique name in static single assignment (SSA) form. A read
  before the first write in a block takes a parameter from its predecessors.
  These parameters (phi nodes) and their inputs share a location, so no
  moves are needed on edges, including loop back edges. Pattern types and
  wrappers with one scalar and zero-sized fields can use that scalar's
  register representation. Before building SSA, the compiler also removes
  whole-slot copies used only by the next call or return.
* `regalloc.c` assigns integer registers by linear scan. A value live across
  a call needs a callee-saved register or a stack slot. Under pressure the
  allocator spills the value whose last use is furthest away.
* `x86.c` computes argument locations, lays out the frame and selects
  instructions as it writes assembly. For example, a comparison used only
  by the next branch can jump directly on the processor flags. Address-taken
  locals, partial writes, floating-point values and large aggregates stay
  in memory. An internal call followed by a return of its result can
  use a direct jump if all arguments and results fit in registers and the
  function has no inline assembly or addresses taken of local slots.

Each file in `tests/pass` is compiled, assembled, linked and run. Each file
in `tests/fail` specifies the expected diagnostic on the first line. The
test runner checks for exit status 1, the diagnostic and empty stdout.

## License

bootstrap-rustc is distributed under the [BSD 2-Clause License](LICENSE).
