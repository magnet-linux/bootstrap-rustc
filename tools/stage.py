"""Rebuild the standard library and rustc with the compiler built from source."""

import argparse
from concurrent.futures import FIRST_COMPLETED, ThreadPoolExecutor, wait
from graphlib import TopologicalSorter
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

from bootstrap import ROOT, TARGET, TARGET_ENV, Graph, compiler_env, crate_settings, llvm, order, unit_name


def settings(pkg, env):
    """Translate the same per-crate settings to rustc's command line."""
    args = []
    for key, value in crate_settings(pkg):
        if key == "--env":
            name, val = value.split("=", 1)
            env[name] = val
        elif key == "--cfg":
            name, sep, val = value.partition("=")
            args.extend(["--cfg", name + sep + ('"' + val + '"' if sep else '')])
    if pkg.name == "std":
        args.extend(["--cfg", "backtrace_in_libstd"])
        env["STD_ENV_ARCH"] = "x86_64"
    if pkg.name == "compiler_builtins":
        for key in ("intrinsics_enabled", "mem_unaligned", "f16_enabled", "f128_enabled"):
            args.extend(["--cfg", key])
        args.append("-Ccodegen-units=10000")
    if pkg.name == "panic_abort":
        args.append("-Cpanic=abort")
    if pkg.proc:
        args.extend(["--extern", "proc_macro"])
    return args


def link_args():
    flags = llvm("--link-shared", "--ldflags", "--libs", "--system-libs")
    return ["-Clink-arg=" + s for s in [*flags, "-lstdc++", "-lm"]]


def install_musl_crt(syslib):
    # rustc links musl executables statically by default. Its self-contained
    # linker looks for the startup objects, libc and unwinder in the sysroot.
    dest = syslib / "self-contained"
    dest.mkdir(exist_ok=True)
    cc = os.environ.get("CC", "cc")
    for name in ("crt1.o", "Scrt1.o", "rcrt1.o", "crti.o", "crtn.o", "crtbegin.o",
                 "crtbeginS.o", "crtend.o", "crtendS.o", "libc.a", "libunwind.a"):
        path = subprocess.check_output([cc, "-print-file-name=" + name], text=True).strip()
        if path == name or not Path(path).is_file():
            raise SystemExit(f"{cc} could not locate {name} for {TARGET}")
        shutil.copyfile(path, dest / name)


def build_graph(root, build, jobs):
    graph = TopologicalSorter({p: p.deps.values() for p in order([root])})
    graph.prepare()
    pending = {}
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        while graph.is_active():
            for pkg in graph.get_ready():
                pending[pool.submit(build, pkg)] = pkg
            done, _ = wait(pending, return_when=FIRST_COMPLETED)
            for future in done:
                try:
                    future.result()
                except BaseException:
                    for task in pending:
                        task.cancel()
                    raise
                graph.done(pending.pop(future))


def run(opts):
    dest = Path(f"build/stage{opts.stage}").resolve()
    previous = "seed" if opts.stage == 1 else f"stage{opts.stage - 1}"
    rustc = Path("build", previous, "bin/rustc").resolve()
    syslib = dest / "lib/rustlib" / TARGET / "lib"
    deps = dest / "deps"
    for path in (syslib, deps, dest / "bin"):
        path.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, **compiler_env(), RUSTC_BOOTSTRAP="1")
    # The seed still keeps aggregates and address-taken locals on the stack.
    env.setdefault("RUST_MIN_STACK", str(64 * 1024 * 1024))
    # Share CPUs among crates, keeping both rustc thread pools small.
    # Large crates such as core can run in parallel even on their own.
    cpus = len(os.sched_getaffinity(0))
    threads = 1 if opts.jobs == 1 else min(8, max(1, cpus // opts.jobs))
    outputs = {}
    base = [rustc, "--sysroot", dest, "--target", TARGET, "--cap-lints=allow",
            "-Copt-level=1", "-Cembed-bitcode=no", "-Zforce-unstable-if-unmarked",
            "-Zunstable-options", f"--jobs-backend={threads}"]
    if TARGET_ENV == "musl":
        # The compiler uses shared LLVM and loads procedural macros with dlopen.
        base.append("-Ctarget-feature=-crt-static")
        install_musl_crt(syslib)
    else:
        base.append("-Clinker-features=-lld")
    if "CC" in env:
        base.append("-Clinker=" + env["CC"])
    subprocess.run([rustc, "-vV"], check=True, env=env)

    def build(pkg, directory):
        exe = pkg.name == "rustc-main"
        mode = "bin" if exe else "proc-macro" if pkg.proc else "rlib"
        tag = "std" if directory == syslib else "host" if pkg.host else "compiler"
        identity = tag + "_" + unit_name(pkg)
        if exe:
            out = dest / "bin/rustc"
        else:
            suffix = ".so" if pkg.proc else ".rlib"
            out = directory / f"lib{pkg.crate}-{identity}{suffix}"
        source = pkg.path / "src/main.rs" if exe else pkg.source
        outputs[pkg] = out
        inputs = [rustc, source, Path(__file__), Path("tools/bootstrap.py")]
        inputs.extend(outputs[p] for p in pkg.deps.values())
        if directory != syslib:
            inputs.append(outputs[std])
        native = {"rustc_codegen_llvm": "llvm-wrapper", "blake3": "blake3"}.get(pkg.name)
        if native:
            inputs.append(Path("build/native", f"lib{native}.a"))
        if out.exists() and out.stat().st_mtime_ns > max(p.stat().st_mtime_ns for p in inputs):
            return
        local = env.copy()
        # rustc 1.100.1 assigns IDs to nested statics in evaluation order.
        # Keep that order deterministic in the two crates that emit them.
        frontend = 1 if pkg.name in ("bstr", "rustc_lint") else threads
        args = [*base, f"--jobs-frontend={frontend}", "--crate-name", pkg.crate,
                "--edition", pkg.edition,
                "--crate-type", mode, "-Cmetadata=" + identity, "-Ldependency=" + str(directory),
                *settings(pkg, local)]
        for name, dep in pkg.deps.items():
            args.extend(["--extern", f"{name}={outputs[dep]}"])
        if native:
            # Bundle the static library in the crate which uses it. The
            # LLVM backend already declares its #[link] in llvm/ffi.rs.
            args.append("-Lnative=build/native")
            if native == "blake3":
                args.append("-lstatic=blake3")
        if exe:
            args.extend(link_args())
        args.extend([source, "-o", out])
        print("Building", identity, flush=True)
        if opts.verbose:
            print(shlex.join(map(str, args)), flush=True)
        try:
            subprocess.run(args, env=local, check=True)
        except BaseException:
            out.unlink(missing_ok=True)
            print(f"Failed to build {identity} with {previous}", file=sys.stderr)
            raise

    std = Graph(ROOT / "library").resolve()
    build_graph(std, lambda p: build(p, syslib), opts.jobs)
    if not opts.std_only:
        build_graph(Graph().resolve(), lambda p: build(p, deps), opts.jobs)
        subprocess.run([dest / "bin/rustc", "-vV"], check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("stage", type=int, choices=(1, 2))
    parser.add_argument("-j", "--jobs", type=int, default=4)
    parser.add_argument("--std-only", action="store_true")
    parser.add_argument("-v", "--verbose", action="store_true")
    opts = parser.parse_args()
    if opts.jobs < 1:
        parser.error("jobs must be positive")
    try:
        run(opts)
    except subprocess.CalledProcessError as error:
        raise SystemExit(error.returncode)
