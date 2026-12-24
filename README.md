# HideIR

HideIR is an LLVM-based obfuscation framework. It builds C, C++, and Rust
programs with 13 obfuscation passes and returns a hardened binary. A REST API
wraps the whole pipeline: send source, receive an obfuscated ELF.

![Strings before and after obfuscation](docs/images/strings-before-after.png)

## Quick start

```bash
# Build the passes, the compiler wrapper, and the API server
./build.sh
(cd api && go build -o ../build/hideir-api .)

# Obfuscate a C program
./hideir.sh examples/main.c -o secureapp
./secureapp 1234        # valid licence: digits sum to an even number

# Obfuscate a Rust program
./hideir.sh examples/hello.rs -o hello_rs
./hello_rs

# Or run the API server and submit source over HTTP
./build/hideir-api &    # listens on :8080, set PORT to change
curl -s localhost:8080/obfuscate -H 'Content-Type: application/json' \
  -d '{"source":"#include <stdio.h>\nint main(){puts(\"hi\");return 0;}"}' \
  | jq -r .binary_base64 | base64 -d > app && chmod +x app
```

Full agent-oriented usage guide: [AI.md](AI.md). Endpoint reference with
parameters and sample output: [API.md](API.md).

## Architecture

```mermaid
flowchart LR
    subgraph Client
        A[Source code<br>C / C++ / Rust]
    end
    subgraph API["hideir-api (Go)  -  api/main.go"]
        B[POST /obfuscate]
        C[bubblewrap sandbox<br>+ prlimit + timeout]
    end
    subgraph Wrapper["hideir.sh -> compiler_wrapper (Go)"]
        D[YAML config<br>orchestrator/config/]
        E[argv rewrite]
    end
    subgraph Cpp["C / C++ pipeline"]
        F["clang-18 -fpass-plugin=..."]
    end
    subgraph Rust["Rust pipeline (bitcode round-trip)"]
        G["rustc --emit=llvm-bc"]
        H["opt-18 + 13 pass plugins"]
        I["llc-18 -> object"]
        J["link: stub crate + clang"]
    end
    K[(Obfuscated ELF)]

    A --> B --> C --> D --> E
    E --> F --> K
    E --> G --> H --> I --> J --> K
```

The wrapper reads `OBFUSCATOR_CONFIG` and injects one `-fpass-plugin` flag per
enabled pass. Rust does not accept `-fpass-plugin`, so the wrapper runs a
bitcode round-trip: `rustc` emits LLVM bitcode, `opt` runs the plugins
(same LLVM build as the plugins), `llc` makes an object file, and a stub
crate link supplies the Rust runtime and allocator shim.

## Passes (13)

| Pass | What it does |
|---|---|
| Control Flow Flattening | Replaces structured control flow with an indirect-branch dispatcher. The dispatcher state reaches the slot through a `noinline` identity call. |
| String Encryption | Encrypts string constants at compile time. Per-string keys are stored masked under a runtime seed. Decryption runs in a global constructor. |
| Opaque Predicates | Injects always-true branches backed by a volatile global. The false edge holds unreachable junk code. |
| Bogus Control Flow | Splits blocks and inserts inline junk blocks behind opaque predicates. This inflates the linear path that a disassembler sees. |
| Basic Block Splitting | Randomly splits large blocks to inflate the control-flow graph. |
| Function Outlining | Extracts blocks into separate `noinline` functions to scatter logic. |
| Instruction Substitution | Replaces `add`, `sub`, `xor`, `and`, `or` with equivalent multi-instruction forms. Decomposes constant multiplies into shifts and adds. |
| MBA | Replaces `xor` and `add` with linear mixed Boolean-arithmetic identities that resist symbolic solving. |
| Constant Encryption | Hides integer constants behind a runtime-derived seed. Values only materialize at run time. |
| Virtualization | Translates eligible straight-line `i64` functions into bytecode for a custom threaded-code VM interpreter. |
| API Hiding | Replaces direct calls to external functions with `dlsym` resolution and a direct-call fallback. |
| Anti-Debugging | Checks `/proc/self/status` TracerPid before `ptrace(TRACEME)`. Adds `rdtsc` timing checks on x86 and PPC. CPUID hypervisor detection is an opt-in (`vm_detection: true`). |
| Anti-Tampering | Hashes the first 256 bytes of each function at start-up and re-verifies at every function entry. Expected hashes are stored masked under a runtime seed. |

All passes skip functions whose name contains `no_obf` and functions marked
with `__attribute__((annotate("hideir.skip")))`.

![Symbol table before and after](docs/images/nm-before-after.png)

![Binary size growth from obfuscation](docs/images/size-explosion.png)

## Configuration

`orchestrator/config/default_config.yaml` enables all passes. Per-pass
`probability` values control cost. Example:

```yaml
global:
  enabled: true
  strip_symbols: true
passes:
  flattening:
    enabled: true
    probability: 1.0
  opaque_predicate:
    enabled: true
    probability: 0.8
  virtualization:
    enabled: true
    min_instructions: 5
    max_instructions: 40
  anti_debugging:
    enabled: true
    vm_detection: false   # true traps on VMs; most production systems are VMs
```

Pass cost note: the passes are aggressive by design. C++ with heavy template
code (for example `<iostream>`) can take minutes to obfuscate. Lower
`probability` on the control-flow passes for large translation units.

## Project layout

```
src/                    LLVM pass plugins (C++, one directory per pass)
orchestrator/           Go compiler wrapper and config
  cmd/rust_build.go     Rust bitcode round-trip pipeline
api/                    REST API server (Go)
rust/hideir_str/        Proc-macro crate for compile-time string encryption
tests/                  lit tests (IR level) and shell E2E suites
  torture/              Compile-and-run edge cases
docs/images/            Screenshots used by this README
```

## Documentation

- [AI.md](AI.md): usage guide for AI agents, with a Python client.
- [API.md](API.md): REST endpoint reference with parameters and sample output.
- [SBOM.md](SBOM.md): software bill of materials.
- [KNOWLEDGE-TRANSFER.md](KNOWLEDGE-TRANSFER.md): lessons learned and known traps.
- [DESIGN-SYSTEM.md](DESIGN-SYSTEM.md): interface design tokens and behavior.

## Testing

```bash
pip install lit
./build.sh
(cd build && make check-obfuscator)   # or: lit build/tests
tests/rust/run_rust_tests.sh          # Rust end-to-end (5 cases)
tests/torture/run_torture.sh          # compile-and-run edge cases (10 cases)
(cd orchestrator && go test ./...)
(cd api && go test ./...)
```
