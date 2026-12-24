# HideIR API — Usage Guide for AI Agents

HideIR is an LLVM-obfuscation-as-a-service. You POST source code (C, C++ or
Rust), it compiles the code with 13 obfuscation pass plugins and returns the
obfuscated binary as base64. This document is written for AI coding agents:
it assumes you will call the API programmatically, handle errors, and verify
results.

---

## 1. Endpoints

| Endpoint | Method | Auth | Purpose |
|---|---|---|---|
| `/health` | GET | no | Liveness + **real** pass verification (probes compile canary programs). `passes_ok: true` means obfuscation is actually working. |
| `/config` | GET | no | The active default pass configuration as JSON — use it as the base for custom configs. |
| `/obfuscate` | POST | yes* | Compile + obfuscate source. Returns the binary. |
| `/binary/<cache_key>` | GET | yes* | Re-fetch a previously obfuscated binary from the cache. |

\* Auth is only required when the operator sets `HIDEIR_API_TOKEN`; then every
request needs `Authorization: Bearer <token>`. If a 401 arrives, you need a
token — ask the operator.

Base URL (deployed instance): `http://<host>:8090`

---

## 2. Minimal request

```bash
curl -s http://localhost:8090/obfuscate \
  -H 'Content-Type: application/json' \
  -d '{
    "source": "#include <stdio.h>\nint main(){puts(\"hi\");return 0;}",
    "lang": "c"
  }'
```

Response:

```json
{
  "binary_base64": "<base64 ELF>",
  "log": "<compiler stdout/stderr>",
  "duration_ms": 380,
  "cache_key": "da75dee42b15bbfbb553..."
}
```

Decode and run:

```bash
echo "$binary_base64" | base64 -d > app && chmod +x app && ./app
```

---

## 3. Request schema (POST /obfuscate)

| Field | Type | Required | Notes |
|---|---|---|---|
| `source` | string | one of † | Plain source code. |
| `source_base64` | string | one of † | Base64 source (use for binary-safe/UTF-8-heavy content). |
| `files` | object | one of † | Multi-file: map of relative path → content (see §6). |
| `lang` | string | no | `"c"` (default), `"cpp"` or `"rust"`. |
| `entry` | string | with `files` | Entry point for rust (`main.rs` default). For c/cpp all matching sources are compiled and linked together. |
| `crate_type` | string | no | Rust only: `bin` (default), `cdylib`, `staticlib`. |
| `config` | object | no | Per-pass overrides. Omit to use server defaults. |

† Exactly one of `source`, `source_base64`, `files`.

Limits: request body ≤ 8 MB (default); compile ≤ 120 s wall-clock, 110 s CPU,
4 GB address space, 64 processes. Violations → 422.

### Config schema

`GET /config` returns the live defaults. Every pass has `enabled`; several
accept `probability` (0.0–1.0, fraction of eligible targets) or thresholds:

```json
{
  "global": { "enabled": true, "strip_symbols": true },
  "passes": {
    "split_basic_block":        { "enabled": true, "threshold": 3 },
    "instruction_substitution": { "enabled": true, "probability": 0.4 },
    "mba":                      { "enabled": true, "probability": 0.6 },
    "constant_encryption":      { "enabled": true },
    "bogus_control_flow":       { "enabled": true, "probability": 0.5 },
    "flattening":               { "enabled": true, "probability": 1.0 },
    "opaque_predicate":         { "enabled": true, "probability": 0.8 },
    "string_encryption":        { "enabled": true },
    "function_outlining":       { "enabled": true },
    "anti_debugging":           { "enabled": true, "vm_detection": false },
    "api_hiding":               { "enabled": true },
    "anti_tampering":           { "enabled": true },
    "virtualization":           { "enabled": true, "min_instructions": 5, "max_instructions": 40 }
  }
}
```

**Cost warning for agents:** the full set is deliberately aggressive. Heavy
C++ template code (e.g. `<iostream>`) can take minutes. If a build times out
or is too slow, lower `probability` on `flattening`/`opaque_predicate`/
`bogus_control_flow`/`mba`, or disable `virtualization`/`anti_tampering`.

---

## 4. Error catalog

| Code | Meaning | What to do |
|---|---|---|
| 400 | Bad JSON / bad `lang` / neither `source` nor `files` / invalid file path. | Fix the request. |
| 401 | Missing/invalid bearer token. | Add `Authorization: Bearer <token>`. |
| 404 | `GET /binary/<key>`: key not in cache (LRU-evicted or never existed). | Re-obfuscate. |
| 405 | Wrong HTTP method. | Use the method from the table above. |
| 413 | Body over the size limit. | Shrink source; multi-file via `files` still counts toward the same limit. |
| 422 | Compilation failed or timed out. **`log` contains the compiler output — read it.** | Fix the source, or reduce the pass set (see §7). |

---

## 5. Python client (recommended helper)

```python
import base64, json, urllib.request, urllib.error

class HideIR:
    def __init__(self, base_url="http://localhost:8090", token=None, timeout=150):
        self.base = base_url.rstrip("/")
        self.headers = {"Content-Type": "application/json"}
        if token:
            self.headers["Authorization"] = f"Bearer {token}"
        self.timeout = timeout

    def _post(self, path, payload):
        req = urllib.request.Request(self.base + path,
                                     data=json.dumps(payload).encode(),
                                     headers=self.headers, method="POST")
        try:
            with urllib.request.urlopen(req, timeout=self.timeout) as r:
                return json.load(r), None
        except urllib.error.HTTPError as e:
            body = e.read().decode(errors="replace")
            try:
                return None, f"HTTP {e.code}: {json.loads(body).get('error')} | log: {json.loads(body).get('log', '')[-500:]}"
            except json.JSONDecodeError:
                return None, f"HTTP {e.code}: {body[:300]}"

    def obfuscate(self, source=None, *, source_base64=None, files=None,
                  lang="c", entry=None, crate_type=None, config=None):
        payload = {"lang": lang}
        if source is not None:            payload["source"] = source
        if source_base64 is not None:     payload["source_base64"] = source_base64
        if files is not None:             payload["files"] = files
        if entry is not None:             payload["entry"] = entry
        if crate_type is not None:        payload["crate_type"] = crate_type
        if config is not None:            payload["config"] = config
        resp, err = self._post("/obfuscate", payload)
        if err:
            return None, err
        return {
            "binary": base64.b64decode(resp["binary_base64"]),
            "log": resp["log"],
            "duration_ms": resp["duration_ms"],
            "cached": resp.get("cached", False),
            "cache_key": resp.get("cache_key"),
        }, None

    def fetch_cached(self, cache_key):
        req = urllib.request.Request(f"{self.base}/binary/{cache_key}",
                                     headers=self.headers)
        try:
            with urllib.request.urlopen(req, timeout=30) as r:
                return base64.b64decode(json.load(r)["binary_base64"]), None
        except urllib.error.HTTPError as e:
            return None, f"HTTP {e.code}"

    def healthy(self):
        try:
            with urllib.request.urlopen(self.base + "/health", timeout=10) as r:
                d = json.load(r)
            return d.get("passes_ok", False)
        except Exception:
            return False
```

### Example: obfuscate C, save, execute

```python
import subprocess, tempfile, os

api = HideIR("http://localhost:8090")          # add token=... if required
assert api.healthy(), "service down or passes broken"

src = r'''
#include <stdio.h>
static const char *SECRET = "hunter2-password";
int main(){ printf("token=%s\n", SECRET); return 0; }
'''

result, err = api.obfuscate(src, lang="c")
if err:
    raise SystemExit(f"obfuscation failed: {err}")

with tempfile.NamedTemporaryFile(delete=False) as f:
    f.write(result["binary"])
    path = f.name
os.chmod(path, 0o755)

out = subprocess.run([path], capture_output=True, text=True, timeout=30)
print(out.stdout)                    # -> token=hunter2-password (decrypted at runtime)

# verify the secret is not present in the binary image
assert b"hunter2-password" not in result["binary"], "string encryption failed!"
print("OK: plaintext absent, runtime output correct")
```

### Example: obfuscate Rust (multi-file crate)

```python
files = {
    "main.rs": 'mod util;\nfn main() { println!("answer={}", util::answer()); }\n',
    "util.rs": 'pub fn answer() -> u64 { let x: u64 = 6; let y: u64 = 7; x * y }\n',
}
result, err = api.obfuscate(files=files, lang="rust", entry="main.rs")
if err:
    raise SystemExit(err)
open("answer_bin", "wb").write(result["binary"])
```

### Example: custom (cheaper) config for a big C++ file

```python
cfg = {
    "global": {"enabled": True, "strip_symbols": True},
    "passes": {
        "split_basic_block":        {"enabled": True, "threshold": 3},
        "string_encryption":        {"enabled": True},
        "instruction_substitution": {"enabled": True, "probability": 0.3},
        "flattening":               {"enabled": True, "probability": 0.3},
        "opaque_predicate":         {"enabled": True, "probability": 0.3},
        "bogus_control_flow":       {"enabled": True, "probability": 0.3},
        "mba":                      {"enabled": True, "probability": 0.3},
        "anti_debugging":           {"enabled": False},
        "anti_tampering":           {"enabled": False},
        "api_hiding":               {"enabled": True},
        "constant_encryption":      {"enabled": True},
        "function_outlining":       {"enabled": False},
        "virtualization":           {"enabled": False},
    },
}
result, err = api.obfuscate(open("big.cpp").read(), lang="cpp", config=cfg)
```

---

## 6. Language-specific notes

### Rust (important)

- The pipeline is `rustc --emit=llvm-bc → opt-18 (pass plugins) → llc-18 → link`.
  Passes run in the **system** `opt`, not inside rustc (rustc links its own
  private LLVM copy).
- Builds use `-C panic=abort` and one codegen unit: no EH pads, whole crate
  visible to the CFG passes. Code that must unwind across FFI boundaries may
  need `panic="abort"` compatibility in callers.
- `crate_type: "cdylib"` exports `#[no_mangle] pub extern` functions;
  `"staticlib"` produces a `.a`. Both are loadable/linkable normally.
- **Source-level string hiding** beyond the IR pass: use the bundled
  `rust/hideir_str` proc-macro crate:
  ```rust
  use hideir_str::hideir_str;
  let s = hideir_str!("literal");   // type String, plaintext absent from binary
  ```
- Opt-in fast path: `HIDEIR_RUST_PLUGIN_MODE=plugins` loads plugins directly
  into rustc via `-Z llvm-plugins` (single process). Only safe when the
  plugins' LLVM matches rustc's; the round-trip is the default.

### C / C++

- Multiple sources: use `files` with all `.c`/`.cpp` paths; they are compiled
  and linked together.
- C++ exceptions work, but consider `probability < 1` for large template TUs
  (compile time).
- Any function can be excluded from every pass by name (`no_obf_foo`) or with
  `__attribute__((annotate("hideir.skip")))`.

### Sandbox behavior (all languages)

Compiles run in a bubblewrap sandbox with a minimal filesystem: only `/usr`,
the toolchain and the scratch dir exist. **`#include "/etc/..."`,
`#include "/flag"`, reading `/proc/<pid>/environ` etc. all fail with
"file not found"** — and the compile-time environment carries no service
secrets. Do not attempt host introspection through the compiler; it is not a
vulnerability, it is the design.

---

## 7. Troubleshooting playbook (for agents)

1. **Always read `log` on 422** — it is the real compiler output.
2. **Slow/timeout on big inputs** → reduce probabilities, disable
   `virtualization`/`anti_tampering`/`function_outlining` (see §5 example).
3. **Suspect a pass breaks a function** → bisect: enable one pass at a time
   via `config`; or mark the function `no_obf_…` / `annotate("hideir.skip")`.
4. **Runtime trap (SIGILL/SIGSEGV) in the produced binary** → most likely
   causes: (a) running under a debugger — the anti-debug traps fire
   (expected); (b) genuinely hit the timing-check false positive on a
   heavy straight-line block — lower `anti_debugging` injection via
   `HIDEIR_TIMING_PROB` (server-side) or disable the pass; (c) VM detection
   enabled on a VM host (`vm_detection: true` is opt-in for this reason).
5. **Verify obfuscation worked**: check the returned binary for known
   secrets (`strings` / byte search) and run it to confirm correct output.
   `/health` confirms the passes globally; per-request verification is on you.
6. **Repeated identical requests** are served from cache in ~0 ms
   (`cached: true`); use the `cache_key` + `GET /binary/<key>` to avoid
   re-sending large responses.

---

## 8. One-shot bash template

```bash
#!/bin/bash
# usage: hideir_obf.sh <src-file> <lang> <out-binary>
set -euo pipefail
SRC="$1"; LANG="$2"; OUT="$3"
RESP=$(curl -sf -m 150 http://localhost:8090/obfuscate \
  -H 'Content-Type: application/json' \
  -d "$(python3 -c 'import json,sys; print(json.dumps({"lang": sys.argv[2], "source_base64": __import__("base64").b64encode(open(sys.argv[1],"rb").read()).decode()}))' "$SRC" "$LANG")")
echo "$RESP" | python3 -c 'import json,sys,base64; d=json.load(sys.stdin); open(sys.argv[1],"wb").write(base64.b64decode(d["binary_base64"])); print("duration_ms:", d["duration_ms"])' "$OUT"
chmod +x "$OUT"
```
