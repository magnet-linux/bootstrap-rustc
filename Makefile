CC ?= cc
LLVM_CONFIG ?= llvm-config
export LLVM_CONFIG
.DELETE_ON_ERROR:
CFLAGS ?= -g -O2
LDLIBS += -lm
WARN = -Wall -Wextra -Werror -Wno-unused-parameter -std=c11
sources := $(wildcard src/*.c)
objects := $(sources:src/%.c=build/%.o)

.PHONY: all clean test
all: build/brc

build/brc: $(objects)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

target_env := $(shell CC="$(CC)" sh tools/target.sh)
ifeq ($(target_env),)
$(error cannot determine native libc)
endif
build/cfg.o: tools/target.sh
build/cfg.o: private override CPPFLAGS += -DBRC_TARGET_ENV='"$(target_env)"'

build/%.o: src/%.c $(wildcard src/*.h)
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) -c -o $@ $<

test: build/brc
	sh tests/run.sh

clean:
	rm -f $(objects) build/brc build/brc-host build/brc-full build/host.obj build/full.obj

.PHONY: sources test-source
sources:
	sh tools/sources.sh

# Each test has a single Rust source and uses just the crates it needs.
core_tests = drop operand-drop array-move borrow-branches borrow-index core iterator residual comparison function-bound callback caller condition diverge ssa-pattern
std_tests = boxed arc-align borrow-deref format-borrow pin thread generator shuffle partition borrow-key collect static-cow static-unit \
    field-copy field-capture capture-ref
lexer_tests = lexer tokenize
programs = $(core_tests) $(std_tests) $(lexer_tests) crc adler

$(addprefix build/test-,$(addsuffix .s,$(core_tests))): front = build/brc --crate core=build/rust/library/core/src/lib.rs
$(addprefix build/test-,$(addsuffix .s,$(std_tests))): front = sh tools/with-std.sh
$(addprefix build/test-,$(addsuffix .s,$(lexer_tests))): front = sh tools/with-lexer.sh
build/test-adler.s: front = build/brc --crate core=build/rust/library/core/src/lib.rs --edition 2018 \
    --crate simd_adler32=build/rust/vendor/simd-adler32-0.3.7/src/lib.rs
build/test-crc.s: front = sh tools/with-std.sh --edition 2021 --cfg feature=std \
    --crate crc32fast=build/rust/vendor/crc32fast-1.5.0/src/lib.rs

build/test-%.s: tests/bootstrap/%.rs build/brc tools/with-std.sh tools/with-lexer.sh | sources
	$(front) $< -o $@

build/test-%: build/test-%.s
	$(CC) $(LDFLAGS) $< -o $@ $(LDLIBS)

test-source: build/brc $(addprefix build/test-,$(programs)) | sources
	set -e; for t in $(programs); do build/test-$$t; done
	sh tools/with-std.sh tests/bootstrap/runtime.rs -o build/runtime.s
	$(CC) build/runtime.s -o build/runtime-test
	test "$$(build/runtime-test 世界🙃)" = '世界🙃 42'
	sh tools/with-proc.sh --cfg proc_macro --crate test_macros=tests/bootstrap/echo.rs --emit-macros -o build/echo.s
	$(CC) $(LDFLAGS) -o build/brc-test $(objects) build/echo.s $(LDLIBS)
	build/brc-test --plugin test_macros tests/bootstrap/call.rs -o build/call.s
	$(CC) build/call.s -o build/call-test
	build/call-test

# The first four macro crates are dependencies of other macro crates.
# Each step relinks the same C compiler with a larger set of Rust macros.
macros = tools/bootstrap.py tools/with-proc.sh tools/with-std.sh
first = displaydoc thiserror-impl darling_macro proc-macro-hack

build/host.s: build/brc $(macros) | sources
	BRC=build/brc python3 tools/bootstrap.py clients $(first) -o $@

build/full.s: build/brc-host $(macros)
	BRC=build/brc-host python3 tools/bootstrap.py clients -o $@

build/%.obj: build/%.s
	$(CC) -c $< -o $@

build/brc-host: $(objects) build/host.obj
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/brc-full: $(objects) build/full.obj
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

.PHONY: test-macros native seed
test-macros: build/brc-full
	BRC=build/brc-full sh tools/with-std.sh --plugin rustc_index_macros \
	    --crate rustc_index=build/rust/compiler/rustc_index/src/lib.rs \
	    tests/bootstrap/index.rs -o build/index-test.s
	$(CC) build/index-test.s -o build/index-test
	test "$$(build/index-test)" = idx19

native_libs = build/native/libllvm-wrapper.a build/native/libblake3.a
native: $(native_libs)

build/native/lib%.a: tools/bootstrap.py | sources
	python3 tools/bootstrap.py native $*

build/seed.s: build/brc-full $(macros)
	BRC=build/brc-full python3 tools/bootstrap.py seed -o $@

build/seed/bin/rustc: build/seed.obj $(native_libs)
	mkdir -p $(@D)
	$(CXX) $(LDFLAGS) -o $@ $^ \
	    $$($(LLVM_CONFIG) --link-shared --ldflags --libs --system-libs) $(LDLIBS)

seed: build/seed/bin/rustc
	$< -vV

.PHONY: stage1 bootstrap
# The stage driver schedules several rustc processes in one recipe.
# Each has its own thread limit and cannot assume it owns a make job.
stage1 bootstrap: private MAKEFLAGS :=
stage1 bootstrap: private MFLAGS :=

stage1: seed
	python3 -B tools/stage.py 1
	sh tests/stage.sh build/stage1

bootstrap: stage1
	python3 -B tools/stage.py 2
	sh tests/stage.sh build/stage2
