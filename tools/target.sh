#!/bin/sh
# brc and the bootstrap driver must select the same native libc.
set -eu
host=$("${CC:-cc}" -dumpmachine)
case "$host" in
    x86_64-linux-gnu|x86_64-*-linux-gnu) echo gnu ;;
    x86_64-linux-musl|x86_64-*-linux-musl) echo musl ;;
    *) echo "unsupported C compiler target '$host'" >&2; exit 1 ;;
esac
