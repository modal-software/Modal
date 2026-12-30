# Project Modal: General Ecosystem Platform (GEP)

This repository implements Modal, a language runtime focusing on performance and low-level control. The core design follows an "Explicit" philosophy, providing low-level language features (like manual memory control) while offering abstraction layers. The goal is a General Ecosystem Platform (GEP).

## 🛠️ Dev Environment & Setup

The project is primarily developed in C, targeting x86-64 architectures. It uses a multi-version source structure that must be managed by the build system:

*   `src/v4/`: the compiler being written, with the Jacquard architecture (`docs/jacquard.md`). Its judge (`src/v4/tests`, `make judge`) and its core exist (numbers, functions, loops, arrays, literals, structs, slices; what is missing of the language is in `docs/jacquard.md` §9; `make v4` builds `./modal4`, `make v4-test` tests it): all new work goes there, on the branch `v4`. What the language does today, v4 must do.
*   `src/tear/`: the library it stands on. It includes nothing of Modal.
*   `src/v2/`: the compiler in use, built as `./modal`. It only gets fixes, and it is the judge that v4 is compared with.
*   `src/v3/`: abandoned on 2026-12-30, built as `./modal3` by `make v3`. It is kept as a source of proven parts, and is not changed.

`docs/README.md` says what each document holds. Where two disagree: what the owner said last, then `docs/decisoes.md`, then `docs/jacquard.md`.

**Build Command:**
\`make\` (This compiles v2 into the \`./modal\` executable; \`make v3\` builds \`./modal3\`).

**Testing/Benchmarking:**
Tests are highly version-specific: \`make test\` and \`make bench\` are v2's; v3's are the scripts of \`src/v3/tests\` (\`docs/desenvolvimento.md\` §4), \`make judge\` is v4's, and \`make tear\` tests the engine.

## 📚 Code Conventions

*   **Versioning:** Source code is partitioned by version in the directory structure (\`src/v2/\`, \`src/v3/\`, \`src/v4/\`).
*   **Design Pattern:** The design is explicitly focused on control, featuring switchable memory management models (manual, GC, borrow-checker concepts). For now nothing is implicit, in the compiler or in the language: every memory has an owner and a written line that gives it back (\`docs/decisoes.md\` §1).
*   **Naming:** File and target naming is granular, reflecting specific parser components (e.g., \`syntax/parser/parse_stmt.c\`).

## ⚠️ Known Pitfalls & Constraints

*   **AVX2 Compatibility:** When compiling, be aware of the comment in the Makefile regarding AVX2. The code must utilize runtime dispatch for target \`"avx2"\` sections to maintain safety across all x86-64 processors. Do not assume native AVX2 support without checking the tagged section.
*   **Source Structure:** The Makefile relies on a very specific, hand-managed set of source files. Do not attempt large-scale automated file changes without understanding the `v2`, `v3` and `v4` partitioning.
*   **Tooling:** The project does not use a package manager (like Cargo or npm). Dependencies are linked via system libraries and explicit CFLAGS/LIBS.
