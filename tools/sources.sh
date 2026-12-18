#!/bin/sh
# Extract a release source distribution including vendored dependencies.
set -eu
version=1.100.1
sha=0478d9d8c0e462dfc51bc277c77dab80de8f93d83a39ad8f258bf92e6678a5ad
name=rustc-$version-src.tar.xz
if test -f build/rust/src/version && test "$(cat build/rust/src/version)" = "$version"; then
    exit 0
fi
mkdir -p build
if test -e build/rust; then
    echo "build/rust already exists and is not the expected source tree" >&2
    exit 1
fi
archive=${1:-build/$name}
if test ! -f "$archive" && test "$#" -eq 0; then
    curl --fail --location --retry 3 "https://static.rust-lang.org/dist/$name" -o "$archive.tmp"
    mv "$archive.tmp" "$archive"
fi
printf '%s  %s\n' "$sha" "$archive" | sha256sum -c -
dir=$(mktemp -d build/src.XXXXXX)
trap 'rm -rf "$dir"' EXIT
tar -xJf "$archive" -C "$dir" --strip-components=1
test "$(cat "$dir/src/version")" = "$version"
mv "$dir" build/rust
