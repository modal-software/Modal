CC = gcc
# CFLAGS = -Wall -O3 -Wextra -g -std=c17 -MMD -MP -I ./ -I src/v1/compiler -I src
TARGET = jma
LIBS = -lm -lpthread -ldl

SRCS = ./src/v2/main.c ./src/v2/compiler/cx.c ./src/v2/compiler/syntax/scanner.c ./src/v2/compiler/syntax/parser/parser.c ./src/v2/compiler/syntax/parser/parse_decl.c ./src/v2/compiler/syntax/parser/parse_expr.c ./src/v2/compiler/syntax/parser/parse_stmt.c ./src/v2/compiler/ast/ast.c ./src/v2/compiler/ast/symbol.c ./src/v2/compiler/sema/resolve.c ./src/v2/compiler/sema/module.c ./src/v2/compiler/sema/check.c ./src/v2/compiler/sema/types.c ./src/v2/compiler/sema/layout.c ./src/v2/compiler/sema/cache.c ./src/v2/compiler/sema/comptime.c ./src/v2/compiler/sema/audit.c ./src/v2/compiler/sema/order.c ./src/v2/compiler/backend/registry.c ./src/v2/compiler/backend/stack_plan.c ./src/v2/compiler/backend/c/emit.c ./src/v2/compiler/backend/native/emit.c ./src/v2/compiler/backend/native/macho.c ./src/v2/compiler/backend/native/elf.c ./src/v2/compiler/backend/native/run.c ./src/v2/compiler/backend/native/regalloc.c ./src/v2/compiler/backend/native/vector.c ./src/v2/compiler/backend/native/arch_arm64.c ./src/v2/compiler/backend/native/arch_x86_64.c ./src/v2/compiler/mir/lower.c ./src/v2/compiler/mir/opt.c ./src/v2/compiler/sema/pack.c
NATIVE = ./src/v2/compiler/backend/native
HDRS = $(wildcard ./src/v2/compiler/*.h ./src/v2/compiler/*/*.h ./src/v2/compiler/*/*/*.h)
# -flto: the sources are optimized as one program (about 7% faster: hot helpers inline
# across files, as in TCC's one-source build).
# _GNU_SOURCE: on glibc, -std=c17 hides the POSIX names the driver uses (realpath, PATH_MAX,
# sigaltstack, memmem, strdup); macOS shows them without it.
CFLAGS = -Wall -Wextra -O2 -flto -g -std=c17 -I src -D_GNU_SOURCE
OBJS = $(SRCS:.c=.o)
# Linux: linked static, when the C library has a static archive. No dynamic loader runs: a
# process starts with no libc.so to find, map and relocate (`--help` 0.71 -> 0.51 ms, a small
# compile 0.82 -> 0.72 ms, median). Not PIE: no relocations of its own either. macOS has no
# static libc, and a system without libc.a gets the dynamic link.
ifeq ($(shell uname -s),Linux)
ifneq ($(shell $(CC) -print-file-name=libc.a),libc.a)
LDFLAGS += -static
endif
endif

OUT_DIR := ./out
	
# Paths
PREFIX ?= /usr/local
BINDIR = ${PREFIX}/bin

# %.o: %.c
# 	$(CC) $(CFLAGS) -c $< -o $@

# The linker writes the file in pieces of 4 KB, and a process started from it maps it in as many:
# written again in one go, the same bytes start 6% to 14% faster (study R92 and R98).
modal: $(SRCS) $(HDRS) $(NATIVE)/stencils_arm64.h $(NATIVE)/stencils_x86_64.h
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o ./modal.new
	dd if=./modal.new of=./modal.new2 bs=33554432 2>/dev/null && chmod +x ./modal.new2
	rm -f ./modal.new && mv -f ./modal.new2 ./modal

# Native backend: the stencils (machine-code templates) are compiled by clang for the target CPU
# and turned into a header by stencilgen. The header is kept in the tree, so building Modal
# needs clang only after stencils.c changes. ELF objects are used on every host: their
# relocations are simple to read, and the machine code is the same.
STENCIL_CC = clang
STENCIL_FLAGS = -ffreestanding -fno-pic -O2 -fno-stack-protector -fno-asynchronous-unwind-tables \
	-fno-unwind-tables -ffunction-sections -fno-jump-tables -Wall -Wextra
# arm64: holes are movz/movk immediates (large code model); x18 is the platform register
# on Apple and is never touched. x86-64: holes are 32-bit immediates (small code model).
STENCIL_ARM64 = --target=aarch64-unknown-linux-gnu -mcmodel=large -ffixed-x18
STENCIL_X86_64 = --target=x86_64-unknown-linux-gnu

stencils: $(NATIVE)/stencils_arm64.h $(NATIVE)/stencils_x86_64.h

./src/v2/tools/stencilgen: ./src/v2/tools/stencilgen.c
	$(CC) -O2 -Wall -Wextra -std=c17 $< -o $@

$(NATIVE)/stencils_%.h: $(NATIVE)/stencils.c ./src/v2/tools/stencilgen
	$(STENCIL_CC) $(STENCIL_$(shell echo $* | tr a-z A-Z)) $(STENCIL_FLAGS) -c $< -o $(NATIVE)/stencils_$*.o
	./src/v2/tools/stencilgen $(NATIVE)/stencils_$*.o $* > $@.tmp && mv $@.tmp $@
	rm -f $(NATIVE)/stencils_$*.o

# v3: a rewrite abandoned on 2026-12-30 for v4 (docs/jacquard.md), kept as a source of proven parts.
# tools/ and tests/ have their own main; mir/stencils_v3.c is generated stencil source for clang.
TEAR_SRCS = ./src/tear/tear.c ./src/tear/grow.c ./src/tear/green.c
V3_SRCS = $(filter-out ./src/v3/tools/% ./src/v3/tests/% ./src/v3/mir/stencils_v3.c,$(wildcard ./src/v3/*.c ./src/v3/*/*.c)) $(TEAR_SRCS)
V3_HDRS = $(wildcard ./src/tear/*.h ./src/v3/*/*.h ./src/v3/defs/*.def)
V3_CFLAGS = -Wall -Wextra -Werror -O2 -g -std=c17 -I src -D_GNU_SOURCE
# Linked static where libc.a exists, as v2: no ld.so to run (hello --resolve 0.33 -> 0.22 ms).
V3_LDFLAGS =
ifeq ($(shell uname -s),Linux)
ifneq ($(shell $(CC) -print-file-name=libc.a),libc.a)
V3_LDFLAGS += -static
endif
endif

v3: modal3

# the programs of README.md, run by v2 (C and native) and by v3: each prints what the page says
readme: modal modal3
	bash ./src/v3/tests/readme.sh

# The library (src/tear) is a project of its own: it includes nothing of the compiler. `make tear` builds it and
# its tests alone, and fails if it comes to need anything else. v3 uses only the files of its first folder; v4 has
# the strands (work), the tape and the gate (tape), the backward (back) and the finish (finish).
# `make tear-bench` says what a strand costs.
TEAR_WORK = ./src/tear/tear.c ./src/tear/grow.c ./src/tear/green.c $(wildcard ./src/tear/work/*.c)
TEAR_CODE = $(wildcard ./src/tear/tape/*.c ./src/tear/back/*.c ./src/tear/finish/*.c)
TEAR_CC = $(CC) -Wall -Wextra -Werror -O2 -g -std=c17 -I src -pthread
tear:
	! grep -n '#include "' $$(find ./src/tear -name '*.[ch]') | grep -v '"tear/'
	$(TEAR_CC) ./src/tear/*.c -o ./tear-test
	$(TEAR_CC) ./src/tear/tests/strands.c $(TEAR_WORK) -o ./tear-strands
	$(TEAR_CC) ./src/tear/tests/tape.c $(TEAR_WORK) $(TEAR_CODE) -o ./tear-tape
	./tear-test
	./tear-strands
	TEAR_JITTER=1 ./tear-strands
	./tear-tape 0 1000
	rm -f ./tear-test ./tear-strands

tear-bench:
	$(TEAR_CC) ./src/tear/tests/strands.c $(TEAR_WORK) -o ./tear-strands
	./tear-strands bench
	rm -f ./tear-strands

# v4 (docs/jacquard.md): it stands on src/tear, and what it knows of Modal is src/v4.
V4_SRCS = $(TEAR_WORK) $(TEAR_CODE) $(wildcard ./src/v4/*.c ./src/v4/*/*.c)
V4_HDRS = $(shell find ./src/tear ./src/v4 -name '*.h')
v4: modal4

modal4: $(V4_SRCS) $(V4_HDRS)
	$(TEAR_CC) -flto=auto $(V4_SRCS) $(V3_LDFLAGS) -o ./modal4

# The programs of the judge, by v4; and programs drawn at random, against v2 (v3 where v2 makes no code).
v4-test: modal modal3 modal4
	python3 ./src/v4/tests/judge.py --as v4 --least 337
	python3 ./src/v4/tests/small.py
	python3 ./src/v4/tests/drawn.py --of any -n 300
	python3 ./src/v4/tests/drawn.py --of known -n 300
	python3 ./src/v4/tests/drawn.py --of array -n 300

modal3: $(V3_SRCS) $(V3_HDRS)
	$(CC) $(V3_CFLAGS) $(V3_SRCS) $(V3_LDFLAGS) -o ./modal3

# v3 experiment X1 (71e32ef:docs/v3-resultados.md §6): mir.def read by four consumers. `make v3-x1` builds and runs
# the check; `make v3-x1 ARGS=--bench` the measurements.
V3_X1_SRCS = ./src/v3/tests/mir_x1.c $(filter-out ./src/v3/mir/lower.c,$(filter ./src/v3/mir/%,$(V3_SRCS))) ./src/v3/base/region.c \
	./src/v3/base/vec.c ./src/v3/base/out.c ./src/v3/base/ptime.c ./src/v3/base/blocks.c $(TEAR_SRCS)

modal3-mirx1: $(V3_X1_SRCS) $(V3_HDRS)
	$(CC) $(V3_CFLAGS) $(V3_X1_SRCS) -ldl -o ./modal3-mirx1

v3-x1: modal3-mirx1
	./modal3-mirx1 $(ARGS)

# The stencils of mir.def: mirgen writes their C source, clang compiles it (as for the v2
# stencils above), mirgen turns the object into a header. Both generated files are kept in the
# tree, so building modal3 needs clang only after mir.def changes.
V3_MIR = ./src/v3/mir

stencils-v3: $(V3_MIR)/stencils_v3.h

./src/v3/tools/mirgen: ./src/v3/tools/mirgen.c $(V3_MIR)/mir.c $(V3_MIR)/mir.h $(V3_MIR)/stencil.h ./src/v3/defs/mir.def
	$(CC) $(V3_CFLAGS) ./src/v3/tools/mirgen.c $(V3_MIR)/mir.c -o $@

$(V3_MIR)/stencils_v3.c: ./src/v3/tools/mirgen
	./src/v3/tools/mirgen stencils-c > $@.tmp && mv $@.tmp $@

$(V3_MIR)/stencils_v3.h: $(V3_MIR)/stencils_v3.c ./src/v3/tools/mirgen
	$(STENCIL_CC) $(STENCIL_X86_64) $(STENCIL_FLAGS) -c $< -o $(V3_MIR)/stencils_v3.o
	./src/v3/tools/mirgen header $(V3_MIR)/stencils_v3.o > $@.tmp && mv $@.tmp $@
	rm -f $(V3_MIR)/stencils_v3.o

run: modal
	clear; ./modal --run ./examples/secret.modal

run_test: modal
	clear; ./modal ./examples/secret.modal

test: modal
	sh ./src/v2/tests/run.sh

# The numbers of v2 (times best of N, sizes, memory, RSS): a markdown table.
bench: modal
	sh ./src/v2/tools/bench.sh $(N)

# Random programs, run by every backend: output and status must agree (src/v2/tools/fuzz.py).
fuzz: modal
	python3 -I ./src/v2/tools/fuzz.py $(or $(N),100) $(or $(SEED),1)

# The claims of the study (71e32ef:docs/study.md) about this compiler, each checked by a program
# (src/v2/tests/study/proofs.py). P=id runs one proof; MD=file also writes the report.
study: modal
	python3 -I ./src/v2/tests/study/proofs.py $(P) $(if $(MD),--md $(MD))

# One program on every backend: each line must show the same status and output hash.
backends: modal
	sh ./src/v2/tools/backends.sh $(F)

# The judge of v4 (docs/jacquard.md, J0): v2 still answers what src/v4/tests/record.jsonl says, every
# feature of the language has a program, and a compiler that lies is caught. `judge.py --as v3` asks another.
judge: modal
	python3 ./src/v4/tests/judge.py
	python3 ./src/v4/tests/judge.py --features
	python3 ./src/v4/tests/judge_test.py

# The compiler with AddressSanitizer and UndefinedBehaviorSanitizer, as ./modal-asan. Run the
# suite with it: BIN=./modal-asan make test (and the fuzzer the same way).
asan: $(SRCS) $(HDRS) $(NATIVE)/stencils_arm64.h $(NATIVE)/stencils_x86_64.h
	clang -g -O0 -fsanitize=address,undefined -fno-sanitize-recover=undefined -std=c17 -I src -D_GNU_SOURCE $(SRCS) -o ./modal-asan

test_parser3: src/v2/tests/ll1_parsing_3.c
	$(CC) -Wall -Wextra -O2 -std=c17 -pthread src/v2/tests/ll1_parsing_3.c -o src/v2/tests/test_parser3

bench3: test_parser3
	@echo "== static baseline =="
	./src/v2/tests/test_parser3 static
	@echo "== dynamic queue =="
	./src/v2/tests/test_parser3 dyn
	@echo "== dynamic oversubscribed =="
	./src/v2/tests/test_parser3 dyn 32

clean:
	rm -f $(OBJS) $(OBJS:.o=.d) modal modal-v2 modal-asan

-include $(OBJS:.o=.d)
