# SBOM: HideIR Software Bill of Materials

Scope: every external dependency of the HideIR framework, the API server, and
its test suites. Dates are UTC with the operator locale (EST, UTC-5) in
parentheses. "Last verified" is the most recent date the dependency was
confirmed present and required.

## Build and runtime dependencies

### LLVM (llvm-18, llvm-18-dev, llvm-18-tools, lld-18)
- Version: 18.1.8 (apt.llvm.org bookworm repo)
- Added: 2026-12-24 19:45 UTC (2026-12-24 14:45 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: the pass plugins build against LLVM 18 headers
  (`llvm-18-dev`) and load with `opt`/`clang` (`llvm-18-tools`). `llc`
  emits objects in the Rust pipeline. `FileCheck` runs the lit suites.
- Scope: all of `src/`, `orchestrator/cmd/rust_build.go` (opt, llc),
  `Dockerfile` builder stage, `tests/lit.cfg.py`.

### Clang (clang-18, libclang-18-dev)
- Version: 18.1.8
- Added: 2026-12-24 19:45 UTC (2026-12-24 14:45 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: C and C++ driver. The wrapper injects pass plugins through
  `-fpass-plugin` and links the final binary.
- Scope: `orchestrator/interceptor/interceptor.go` (`injectPlugin`,
  `buildRustDirective`), `hideir.sh`, `orchestrator/cmd/rust_build.go`
  (`clangLinker`).

### Go toolchain
- Version: go1.22.4 linux/amd64 (go.dev tarball)
- Added: 2026-12-24 19:35 UTC (2026-12-24 14:35 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: builds the compiler wrapper (`orchestrator/`) and the API
  server (`api/`). `api/go.mod` requires go 1.22.
- Scope: `orchestrator/`, `api/`, `build.sh`, `Dockerfile` stage 1b/1c.

### gopkg.in/yaml.v3
- Version: v3.0.1 (from `orchestrator/go.sum`, `api/go.sum`)
- Added: 2026-12-24 19:50 UTC (2026-12-24 14:50 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: parses the YAML pass configuration and serializes per-request
  configs.
- Scope: `orchestrator/interceptor/interceptor.go` (`Config`, `Intercept`),
  `api/main.go` (`PassConfig`, `handleObfuscate`).

### Rust toolchain (rustup, 1.80.1-x86_64-unknown-linux-gnu)
- Version: rustc 1.80.1 (LLVM 18.1.7 inside rustc)
- Added: 2026-12-24 19:35 UTC (2026-12-24 14:35 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: emits LLVM bitcode for Rust sources, links the stub crate with
  the allocator shim and Rust standard libraries, and builds the
  `hideir_str` proc-macro crate. Version is pinned so the rustc LLVM
  (18.1.7) stays ABI-close to the system LLVM 18.
- Scope: `orchestrator/cmd/rust_build.go` (all four pipeline steps),
  `rust/hideir_str/`, `Dockerfile` runtime stage.

### syn, quote, proc-macro2 (crates.io)
- Version: syn 2.x, quote 1.x, proc-macro2 1.x (`rust/hideir_str/Cargo.toml`)
- Added: 2026-12-24 21:36 UTC (2026-12-24 16:36 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: parse the string literal in `hideir_str!` and emit the
  decryption code. syn is used for correct escape handling.
- Scope: `rust/hideir_str/src/lib.rs` only.

### bubblewrap
- Version: 0.12.0 (Debian 12 package)
- Added: 2026-12-24 21:20 UTC (2026-12-24 16:20 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: sandbox for compiler subprocesses. Restricts the visible
  filesystem to `/usr`, the toolchain, and the scratch directory.
- Scope: `api/main.go` (`buildSandboxCmd`). Disabled with
  `HIDEIR_SANDBOX=0`.

### util-linux (prlimit)
- Version: 2.38.1 (Debian 12 base package)
- Added: 2026-12-24 21:29 UTC (2026-12-24 16:29 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: applies CPU, address-space, and process-count limits to each
  compile.
- Scope: `api/main.go` (`runCompile`).

### binutils (nm, ar, strings, strip, objdump)
- Version: 2.40 (Debian 12)
- Added: 2026-12-24 19:45 UTC (2026-12-24 14:45 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: `ar` injects the object into staticlib archives
  (`runRustBuild`). `nm` and `strings` run pre-flight and test-suite
  checks. `objdump` and `strip` support tests and the `strip_symbols`
  option.
- Scope: `orchestrator/cmd/rust_build.go`, `hideir.sh` (preflight),
  `tests/rust/run_rust_tests.sh`, `tests/torture/run_torture.sh`.

### Python and lit
- Version: Python 3.11.2, lit 23.1.8 (pip)
- Added: 2026-12-24 20:55 UTC (2026-12-24 15:55 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: lit drives the IR-level test suites. Python also renders the
  README screenshots and runs the API client examples.
- Scope: `tests/lit.cfg.py`, `tests/*/`, `docs/images` generator.

### glibc / libstdc++
- Version: glibc 2.36, libstdc++ 12 (Debian 12)
- Added: 2026-12-24 19:35 UTC (2026-12-24 14:35 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: C and C++ runtime for the pass plugins, the wrapper, and the
  produced binaries.
- Scope: runtime base of every component.

### ca-certificates, curl, wget
- Version: Debian 12 current
- Added: 2026-12-24 19:35 UTC (2026-12-24 14:35 EST)
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST)
- Reason: bootstrap Go and Rust toolchains over TLS; the API health
  check and the Docker HEALTHCHECK use wget/curl.
- Scope: `Dockerfile`, `docker-compose.yml`, install scripts.

## Container base images

### ubuntu:24.04
- Role: builder stage and runtime stage in `Dockerfile`.
- Added: with the Dockerfile (project import).
- Last verified: 2026-12-25 04:35 UTC (2026-12-24 23:35 EST).
- Reason: reproducible build and deployment environment.

## Removed dependencies

None. `obfuscator_build.log` was removed from the repository in commit
`5f439dc`; it was a checked-in build artifact, not a dependency.
