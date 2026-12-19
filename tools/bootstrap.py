"""Read the Rust release's locked dependency graph without requiring Cargo."""

import argparse
import shlex
import subprocess
from concurrent.futures import ThreadPoolExecutor
from collections import defaultdict
import os
from pathlib import Path
import re
import tomllib

ROOT = Path(os.environ.get("RUST_SRC", "build/rust")).resolve()
TARGET_ENV = subprocess.check_output(["sh", "tools/target.sh"], text=True).strip()
TARGET = "x86_64-unknown-linux-" + TARGET_ENV
SIMD = ("sse2", "sse41", "avx2", "avx512")
CFG = {"unix", "target_os=linux", "target_env=" + TARGET_ENV, "target_arch=x86_64",
       "target_family=unix", "target_pointer_width=64", "target_endian=little",
       "target_vendor=unknown", "target_feature=sse", "target_feature=sse2",
       "target_feature=fxsr", "target_thread_local",
       *(f"target_has_atomic={w}" for w in ("8", "16", "32", "64", "ptr"))}


def read(path):
    with path.open("rb") as f:
        return tomllib.load(f)


def applies(target):
    if not target.startswith("cfg("):
        return target == TARGET
    tokens = re.findall(r'[\w-]+|"[^"]*"|[^\s]', target)[::-1]

    def test():
        key = tokens.pop()
        if tokens[-1] == "=":
            tokens.pop()
            key += "=" + tokens.pop().strip('"')
        if tokens[-1] != "(":
            return key in CFG
        tokens.pop()
        args = []
        while tokens[-1] != ")":
            args.append(test())
            if tokens[-1] == ",":
                tokens.pop()
        tokens.pop()
        if key == "all":
            return all(args)
        if key == "any":
            return any(args)
        if key in ("not", "cfg") and len(args) == 1:
            return args[0] != (key == "not")
        raise ValueError(target)

    active = test()
    if tokens:
        raise ValueError(target)
    return active


def crate_name(name):
    return name.replace("-", "_")


class Package:
    def __init__(self, path, host):
        self.path = path.resolve()
        m = read(path / "Cargo.toml")
        lib = m.get("lib", {})
        p = m["package"]
        self.name = p["name"]
        self.version = p["version"]
        self.crate = lib.get("name", crate_name(self.name))
        self.edition = p.get("edition", "2015")
        self.proc = lib.get("proc-macro", lib.get("proc_macro", False))
        self.host = host or self.proc
        self.source = self.path / lib.get("path", "src/lib.rs")
        self.build = p.get("build", (path / "build.rs").exists())
        self.features = m.get("features", {})
        self.enabled = set()
        self.active = set()
        self.requested = defaultdict(set)
        self.deps = {}
        self.declarations = []
        targets = [t for cond, t in m.get("target", {}).items() if applies(cond)]
        for table in [m, *targets]:
            for name, dep in table.get("dependencies", {}).items():
                if isinstance(dep, str):
                    dep = {"version": dep}
                self.declarations.append((name, dep))

    def enable(self, feature):
        if feature in self.enabled:
            return
        if feature == "default" and feature not in self.features:
            return
        self.enabled.add(feature)
        # An optional dependency defines an implicit feature of the same name.
        for action in self.features.get(feature, ["dep:" + feature]):
            if action.startswith("dep:"):
                self.active.add(action[4:])
            elif "/" in action:
                dep, sub = action.split("/", 1)
                if not dep.endswith("?"):
                    self.active.add(dep)
                    if dep in self.features:
                        self.enable(dep)
                self.requested[dep.rstrip("?")].add(sub)
            else:
                self.enable(action)


class Graph:
    def __init__(self, workspace=ROOT):
        self.packages = {}
        self.lock = {}
        for p in read(workspace / "Cargo.lock")["package"]:
            self.lock[p["name"], p["version"]] = p
        self.patches = read(workspace / "Cargo.toml").get("patch", {}).get("crates-io", {})
        self.workspace = workspace

    def locate(self, parent, name, spec):
        if "path" in spec:
            return parent.path / spec["path"]
        name = spec.get("package", name)
        if name in self.patches:
            return self.workspace / self.patches[name]["path"]
        p = self.lock[parent.name, parent.version]
        edges = [s.split() for s in p["dependencies"] if s.split()[0] == name]
        choices = [v for n, v in self.lock if n == name and
                   any(len(e) == 1 or e[1] == v for e in edges)]
        if len(choices) != 1:
            raise ValueError((parent.name, name, spec, choices))
        return ROOT / "vendor" / f"{name}-{choices[0]}"

    def load(self, path, host=False):
        path = path.resolve()
        if (path, host) in self.packages:
            return self.packages[path, host]
        p = Package(path, host)
        return self.packages.setdefault((path, p.host), p)

    def resolve(self):
        if self.workspace == ROOT:
            root = self.load(ROOT / "compiler/rustc")
            root.enable("llvm")
            root.enable("max_level_info")
        else:
            root = self.load(self.workspace / "proc_macro")
            root.enable("default")
            self.load(self.workspace / "std").enable("panic-unwind")
        # Cargo resolver 2 keeps proc macro dependencies separate from target crates.
        pending = [root]
        while pending:
            p = pending.pop()
            for name, spec in p.declarations:
                if spec.get("optional") and name not in p.active:
                    continue
                dep = self.load(self.locate(p, name, spec), p.host)
                before = len(dep.enabled)
                # The seed uses the upstream portable implementations.
                if dep.name in ("sha1", "sha2"):
                    dep.enable("force-soft")
                if spec.get("default-features", spec.get("default_features", True)):
                    dep.enable("default")
                for feature in (*spec.get("features", []), *sorted(p.requested[name])):
                    dep.enable(feature)
                alias = crate_name(name) if "package" in spec else dep.crate
                if alias not in p.deps or before != len(dep.enabled):
                    p.deps[alias] = dep
                    pending.append(dep)
        return root


def order(roots):
    seen = set()

    def visit(pkg):
        if pkg not in seen:
            seen.add(pkg)
            for dep in pkg.deps.values():
                yield from visit(dep)
            yield pkg

    for root in roots:
        yield from visit(root)


def unit_name(p):
    if p.proc:
        return p.crate
    return p.crate + "_" + re.sub(r"\W", "_", p.version)


def llvm(*args):
    config = os.environ.get("LLVM_CONFIG", "llvm-config")
    return shlex.split(subprocess.check_output([config, *args], text=True))


def components():
    script = (ROOT / "compiler/rustc_llvm/build.rs").read_text()
    supported = re.findall(r'"(\w+)"', script.split("fn detect_llvm_link")[0])
    return sorted(set(supported).intersection(llvm("--components")))


def native(name):
    """Build one native archive used by the seed and later stages."""
    dest = Path("build/native")
    dest.mkdir(parents=True, exist_ok=True)
    if name == "llvm-wrapper":
        flags = [f"-DLLVM_COMPONENT_{c.upper()}" for c in components()]
        flags.extend(llvm("--cxxflags"))
        cxx = os.environ.get("CXX", "c++")
        wrapper = ROOT / "compiler/rustc_llvm/llvm-wrapper"
        jobs = [[cxx, *flags, "-DNDEBUG", "-O2", "-fPIC", "-c", f,
                 "-o", dest / (f.stem + ".o")] for f in sorted(wrapper.glob("*.cpp"))]
    elif name == "blake3":
        jobs = []
        for arch in SIMD:
            source = ROOT / f"vendor/blake3-1.8.2/c/blake3_{arch}_x86-64_unix.S"
            jobs.append([os.environ.get("CC", "cc"), "-c", source, "-o", dest / f"blake3_{arch}.o"])
    else:
        raise SystemExit(f"unknown native archive: {name}")
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(subprocess.check_call, jobs))
    archive = dest / f"lib{name}.a"
    archive.unlink(missing_ok=True)
    members = [job[-1] for job in jobs]
    subprocess.run([os.environ.get("AR", "ar"), "rcs", archive, *members], check=True)


def compiler_env():
    commit, _, date = (ROOT / "git-commit-info").read_text().splitlines()
    return dict(CFG_RELEASE=(ROOT / "src/version").read_text().strip(),
                CFG_RELEASE_CHANNEL="stable", CFG_COMPILER_HOST_TRIPLE=TARGET,
                CFG_DISABLE_UNSTABLE_FEATURES="1",
                CFG_DEFAULT_CODEGEN_BACKEND="llvm", CFG_LIBDIR_RELATIVE="lib",
                CFG_VERSION=(ROOT / "version").read_text().strip(),
                CFG_VER_HASH=commit, CFG_VER_DATE=date, RUSTC_INSTALL_BINDIR="bin")


def build_script(p):
    """Outputs of the release's Cargo build scripts for this target."""
    if p.name in ("thiserror", "serde", "serde_core", "ref-cast"):
        # Host and target copies of a package can build concurrently.
        out = Path("build/generated", "host" if p.host else "target", unit_name(p)).resolve()
        out.mkdir(parents=True, exist_ok=True)
        script = (p.path / "build.rs").read_text()
        module = script.split('const PRIVATE: &str = "\\\n', 1)[1].split('";', 1)[0]
        (out / "private.rs").write_text(module.replace("$$", p.version.split(".")[2]))
        yield ("--env", f"OUT_DIR={out}")
        if p.name == "serde":
            yield ("--cfg", "if_docsrs_then_no_serde_core")
    if p.name == "proc-macro2":
        for key in ("wrap_proc_macro", "proc_macro_span_location", "proc_macro_span_file"):
            yield ("--cfg", key)
    if p.name == "zerocopy":
        for key in read(p.path / "Cargo.toml")["package"]["metadata"]["build-rs"]:
            yield ("--cfg", crate_name(key))
    if p.name == "rustc_llvm":
        for key in components():
            yield ("--cfg", "llvm_component=" + key)
    cfg = {
        "blake3": [f"blake3_{arch}_ffi" for arch in SIMD],
        "object": ["core_error"],
        "rustix": ["linux_raw", "linux_raw_dep", "linux_like", "linux_kernel",
                   "lower_upper_exp_for_non_zero", "rustc_diagnostics"],
        "nix": ["linux", "linux_android"],
        "serde_json": ["fast_arithmetic=64"],
    }
    for key in cfg.get(p.name, []):
        yield ("--cfg", key)


def crate_settings(p):
    yield from build_script(p)
    for feat in sorted(p.enabled):
        yield "--cfg", "feature=" + feat
    version = p.version.split("+")[0].split("-")[0]
    for key, val in zip(("MAJOR", "MINOR", "PATCH"), version.split(".")):
        yield "--env", f"CARGO_PKG_VERSION_{key}={val}"
    yield "--env", f"CARGO_MANIFEST_DIR={p.path}"
    yield "--env", f"CARGO_PKG_VERSION={p.version}"
    yield "--env", f"CARGO_PKG_NAME={p.name}"
    yield "--env", f"CARGO_CRATE_NAME={p.crate}"


def brc_args(p):
    args = ["--edition", p.edition]
    if p.proc:
        args += ["--cfg", "proc_macro"]
    for flag, value in crate_settings(p):
        args += [flag, value]
    for alias, dep in p.deps.items():
        name = "plugin_" + dep.crate if dep.proc else unit_name(dep)
        args += ["--extern", f"{alias}={name}"]
    return args


def compile_program(roots, output, verbose, main=None):
    args = ["sh", "tools/with-proc.sh"]
    if verbose:
        args.append("-v")
    pkgs = [p for p in order(roots) if not main or not p.host]
    plugins = {dep.crate for p in pkgs for dep in p.deps.values() if dep.proc}
    for name in sorted(plugins):
        args += ["--plugin", f"plugin_{name}={name}"]
    for p in pkgs:
        if p.proc and p not in roots or p.name == "rustc-main":
            continue
        args += brc_args(p) + ["--crate", f"{unit_name(p)}={p.source}"]
    if not main:
        args += ["--emit-macros"]
    elif roots[0].name == "rustc-main":
        args += brc_args(roots[0]) + [main]
    else:
        for p in roots:
            args += ["--extern", f"{p.crate}={unit_name(p)}"]
        args += [main]
    env = dict(os.environ, **compiler_env())
    subprocess.run([*args, "-o", output], check=True, env=env)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=("graph", "clients", "seed", "native"))
    parser.add_argument("packages", nargs="*")
    parser.add_argument("-o")
    parser.add_argument("--main")
    parser.add_argument("-v", action="store_true")
    args = parser.parse_args()
    if args.action == "native":
        for name in args.packages or ("llvm-wrapper", "blake3"):
            native(name)
        return
    root = Graph().resolve()
    pkgs = list(order([root]))
    if args.action == "graph":
        for p in pkgs:
            print("proc" if p.proc else "host" if p.host else "target",
                  "*" if p.build else "-", p.name, p.version, *sorted(p.enabled))
    elif args.action == "clients":
        names = {p.name: p for p in pkgs if p.proc}
        compile_program([names[n] for n in args.packages or names], args.o or "build/clients.s", args.v)
    else:
        names = {p.name: p for p in pkgs if not p.host}
        if bool(args.packages) != bool(args.main):
            parser.error("seed requires --main when selecting individual packages")
        roots = [names[n] for n in args.packages] or [root]
        compile_program(roots, args.o or "build/seed.s", args.v,
                        args.main or root.path / "src/main.rs")


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as e:
        raise SystemExit(e.returncode)
