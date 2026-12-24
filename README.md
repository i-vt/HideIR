# HideIR
 Cross-platform LLVM-based obfuscation framework, integrating directly into the compiler pipeline. 

## Getting Started
```
python3 -m venv venv
source venv/bin/activate
pip install lit
```

### Testing
```
# Compile
./hideir.sh -c examples/my_config.yaml examples/main.c -o secureapp
chmod +x secureapp

# Functionality Test
./secureapp           # invalid licence (digits sum odd)
./secureapp 1234      # valid licence (1+2+3+4 = 10, even)

# Rust works too
./hideir.sh examples/hello.rs -o hello_rs
./hello_rs            # same passes via the rustc bitcode round-trip

# Compare
clang examples/main.c -o secureapp_ref -O1
strings secureapp_ref | grep -i "hunter2\|password\|admin"   # plaintext
strings secureapp     | grep -i "hunter2\|password\|admin"   # gone
objdump -T secureapp_ref | grep UND    # strcmp, printf visible
objdump -T secureapp     | grep UND    # replaced by dlsym
```

 ## Features

 - **Control Flow Flattening** — Replaces structured control flow with an indirect-branch dispatcher, defeating static CFG recovery in IDA/Ghidra. The dispatcher state is routed through a private global (points-to indirection), not a plainly trackable stack slot.
 - **String Encryption** — Encrypts string constants at compile time with a rolling multi-byte XOR key and decrypts them at program startup via a global constructor. Per-string keys are themselves stored XOR-masked under a runtime master seed, so key material at rest is garbage.
 - **Opaque Predicates** — Injects always-true conditional branches backed by a volatile global, adding unreachable junk code paths that confuse disassemblers.
 - **Bogus Control Flow** — Splits blocks and inserts inline junk blocks guarded by opaque predicates, inflating the linear path disassemblers see (unlike OpaquePredicate's parallel dead edges).
 - **Basic Block Splitting** — Randomly splits large basic blocks to inflate the CFG and complicate pattern matching. Configurable instruction threshold.
 - **Function Outlining** — Extracts basic blocks into separate `noinline` functions, scattering logic across the binary.
 - **Instruction Substitution** — Rewrites `add/sub/xor/and/or` with equivalent multi-instruction identities (full adder, De Morgan) and decomposes constant multiplies into shift/add chains.
 - **MBA (Mixed Boolean-Arithmetic)** — Replaces `xor`/`add` with linear MBA identities (`a^b == a+b-2·(a&b)`) that execute identically but resist symbolic solving.
 - **Constant Encryption** — Hides integer constants used in code behind a runtime-derived seed; values only materialise at run time.
 - **Virtualization** — Translates eligible small straight-line `i64` functions into bytecode for a custom threaded-code VM interpreter (single-BB, integer-only, no calls/memory; see `virtualization` config bounds).
 - **API Hiding** — Replaces direct calls to external functions with runtime resolution via `dlsym`/`GetProcAddress` (with a direct-call fallback when a symbol is not resolvable), hiding imported symbols from static analysis.
 - **Anti-Debugging** — `/proc/self/status` TracerPid check *before* `ptrace`/`IsDebuggerPresent`, `rdtsc`-based timing checks (x86/PPC) to detect single-stepping, and an opt-in CPUID hypervisor-bit trap (`vm_detection: true`).
 - **Anti-Tampering** — FNV-1a hashes the first 256 bytes of each function's machine code at startup and re-verifies at every function entry; expected hashes are stored XOR-masked under a runtime seed.
 - **Per-function opt-out** — Any function whose name contains `no_obf` (C: `no_obf_foo`, Rust: `no_obf::foo` module) or that carries `__attribute__((annotate("hideir.skip")))` is skipped by every pass.
 - **Rust support** — `lang: "rust"` compiles through a bitcode round-trip (`rustc --emit=llvm-bc → opt → llc → link`); multi-file crates via the API `files`/`entry` fields; `crate_type: bin|cdylib|staticlib`; plus `rust/hideir_str`, a proc-macro crate that encrypts literals at compile time (pair with the `string_encryption` pass for defense in depth).
 - **Go Orchestrator** — A drop-in compiler wrapper that reads a YAML config and transparently injects all enabled passes, requiring zero build system changes.
 - **Hardened API** — Optional bearer auth (constant-time token compare), request size limits, per-compile timeout + `prlimit` resource caps, bubblewrap sandboxing (compiler sees only `/usr`, the toolchain and its scratch dir — closing the `#include "/flag"` compiler-oracle hole), content-addressed binary cache with `GET /binary/<cache_key>` re-fetch, and a `/health` endpoint that continuously probes that the passes really fire.
 - **Fast Rust path (opt-in)** — set `HIDEIR_RUST_PLUGIN_MODE=plugins` to load the passes directly into rustc via `-Z llvm-plugins` (single process). Only safe when the plugins' LLVM matches rustc's; the default bitcode round-trip remains the compatible option.
 - **Torture suite** — `tests/torture/run_torture.sh` compile-and-runs edge cases (i128 constants, switch/goto/function-pointer control flow, recursion, varargs, FP, heavy straight-line code for timing-check false positives, annotate opt-out, C++ EH).

> **Pass cost note:** the passes are deliberately aggressive; C++ with heavy template code (e.g. `<iostream>`) can take minutes to obfuscate. Use per-pass `probability` and the `virtualization` size bounds to control cost.

 ## Proof Of Concept
 (non-obfuscated on the left, after obfuscation on the right)
 
 ### Strings
 
 <img width="1299" height="534" alt="image" src="https://github.com/user-attachments/assets/a4aef918-c52b-4f3e-9a91-7207effd69c7" />

### nm (symbols)

<img width="1299" height="534" alt="image" src="https://github.com/user-attachments/assets/e3c49f74-f563-41a8-a698-abc1ead5a4f1" />

### objdump (dynamic symbols)


<img width="1719" height="269" alt="image" src="https://github.com/user-attachments/assets/14a2f5a5-d919-4a61-b6df-fc08efa9b6d3" />

### objdump (control flow)

<img width="766" height="2058" alt="image" src="https://github.com/user-attachments/assets/df381c72-995b-4cf7-9263-4229f59fdbdc" />

