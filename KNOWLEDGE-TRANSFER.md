# Knowledge Transfer: Lessons Learned

Notes for the next maintainer. Each entry states the problem, the evidence,
and the rule that follows from it.

## 1. Operator preferences and deployment facts

- The service shares the host with two other CTF components. Do not stop
  their containers. Port 8080 is taken by `rcm-server`, 80 and 443 by the
  web redirector. HideIR uses 8090.
- Project lives at `/root/HideIR` on the host, runs as the systemd unit
  `hideir`, cache at `/var/cache/hideir`.
- Commit style: plain fast-forward commits. Never force-push history.
- Documentation style: BLUF (conclusion first) and Simplified Technical
  English. No em dashes in comments or docs; use a plain hyphen. Do not
  leave "FIXED", "NEW FEATURE", or dated markers in comments.

## 2. LLVM API traps

### 2.1 `AllocaInst::isStaticAlloca()` requires the entry block

Symptom: an alloca-hoisting loop silently skipped every alloca it was
written to move.

```cpp
// Wrong filter for "can this alloca be moved to the entry block":
if (!AI->isStaticAlloca()) continue;   // false for every non-entry alloca
```

`isStaticAlloca()` checks both a constant size and entry-block placement.
A mid-block alloca from inlined code returns false even though it is a
fixed-size slot. Filter on `isArrayAllocation()` instead.

Rule: read the implementation of LLVM predicates before relying on their
names. Verify with a five-line probe against the installed headers.

### 2.2 GEP index arithmetic steps by whole elements

Symptom: string decryption wrote to offsets `j * N` instead of `j`, which
corrupted neighboring globals and crashed the program.

```cpp
// Element type [N x i8], one index: advances j whole arrays.
Value *gep = B.CreateInBoundsGEP(arrTy, GV, B.getInt64(j));
// Correct for a byte array at offset 0 of the global:
Value *gep = B.CreateInBoundsGEP(B.getInt8Ty(), GV, B.getInt64(j));
```

Rule: when a global's first member sits at offset 0, GEP with the innermost
element type and a single index. A struct wrapper around `[N x i8]` does
not change the address.

### 2.3 `CreateTrunc` to a wider type

Symptom: compiling any function with an `__int128` constant failed inside
the pass.

Rule: use `CreateZExtOrTrunc` whenever the destination width is not proven
narrower than the source.

## 3. Pass interaction bugs

### 3.1 A module-global flattening state is not reentrant

Symptom: recursive functions returned wrong values (`fib(10)` returned 10).

Cause: the dispatcher state reached a stack slot through a module-global
pointer. A nested call stored its own slot address into the global. When
the caller resumed, the dispatcher loaded the callee's dead frame and
jumped to a stale `blockaddress`.

Fix: keep the slot on the stack and pass it through a `noinline`,
`optimize_none` identity function (`obf.state_id`). This stays reentrant
and still blocks simple pattern matching.

Rule: any per-function state stored in a module global breaks recursion.
Test with `tests/torture/recurse.c` after any dispatcher change.

### 3.2 Anti-tamper entry splits must come after allocas

Splitting the entry block at `getFirstInsertionPt()` moves static allocas
into a non-entry block. After flattening, no non-entry block dominates the
rest, so the verifier reports "Instruction does not dominate all uses".
Split after allocas instead.

### 3.3 TRACEME before TracerPid

`ptrace(PTRACE_TRACEME)` makes the parent the tracer. A TracerPid check
placed after it always fires, on every machine, because
`/proc/self/status` then reports the parent PID. Order: TracerPid check
first, then TRACEME. The CPUID hypervisor-bit trap stays opt-in
(`vm_detection: true`): most cloud hosts set the bit, so a default-on trap
kills every produced binary on real infrastructure.

## 4. Rust toolchain facts

### 4.1 rustc's cdylib version script hides foreign symbols

rustc links cdylib with an anonymous version script `{ local: *; }`. No
linker flag (`--export-dynamic`, `--export-dynamic-symbol`,
`--dynamic-list`) overrides it. Symbols from a linked-in object file end
up local. Working flow: build a `staticlib`, inject the object with
`ar r`, then link the shared object with clang.

### 4.2 `-C link-arg` objects do not enter staticlibs

On rustc 1.80 the object passed via `-C link-arg` is linked but not
archived into a `--crate-type staticlib` output. Inject it afterwards:

```
ar r libout.a user.o
```

### 4.3 `/etc/alternatives` breaks inside a sandbox

The default linker `cc` resolves through `/etc/alternatives`. A sandbox
that hides `/etc` turns every Rust link into `linker 'cc' not found`.
Pass `-C linker=/usr/bin/clang-18` (absolute path, lives under `/usr`).

### 4.4 Loading plugins into rustc directly

`-Z llvm-plugins` works on the pinned 1.80.1 (with `RUSTC_BOOTSTRAP=1`)
because its internal LLVM 18.1.7 is ABI-close to the system LLVM 18.1.8.
This is luck, not a guarantee. The default stays the bitcode round-trip
through `opt` and `llc`.

### 4.5 Proc-macro string encryption must block constant folding

LLVM folded the decrypt loop of `hideir_str!` at compile time and placed
the plaintext in `.rodata`. `std::hint::black_box` on the key stops the
fold. Check with `strings` on the output.

## 5. Service and sandbox traps

- bubblewrap mount order matters. A `--tmpfs /tmp` placed before a workdir
  bind hides the bind. Place the tmpfs first, then bind the workdir.
- `/bin`, `/sbin`, `/lib`, `/lib64` are symlinks into `/usr` on Debian.
  Recreate them inside the sandbox or `#!/bin/bash` shebangs fail with
  "No such file or directory".
- The Go wrapper used to exec itself when the config was missing, which
  fork-bombed the host. The bypass path now resolves the real compiler
  name first.
- SFTP uploads can report success and still not land. Verify the remote
  size after every upload.
- Rapid-fire SSH sessions get throttled on this host (connection resets
  for several minutes). Batch work into single connections.

## 6. Foreseeable future issues

- LLVM version drift: Ubuntu and apt.llvm.org ship different patch
  versions of LLVM 18. Plugins load per major version, but layout changes
  between patches can still break the in-process Rust path. Re-test it
  after any toolchain update.
- `lit` 23 removed the external shell option; `tests/lit.cfg.py` uses the
  internal shell. New tests must not rely on `VAR=value cmd` prefixes;
  use `env VAR=value cmd`.
- C++ with `<iostream>` can exceed the 120 s compile budget. Clients
  should lower pass probabilities; consider a second, cheaper default
  profile if this becomes common.
- The 64-process `prlimit` can break builds that spawn many parallel jobs;
  the wrapper already passes `-C codegen-units=1`, and C/C++ compiles are
  single TU per request.
- Cache keys cover source, config, language, and entry, but not the server
  binary version. A rebuilt service can serve stale binaries from the
  cache; clear `/var/cache/hideir` after upgrading passes.
