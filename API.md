# HideIR REST API

The API is a thin HTTP wrapper around the HideIR compiler pipeline. Send
source code, receive an obfuscated binary. This document lists every
endpoint, where it is implemented, its parameters, and sample output.

Implementation: `api/main.go`. Every endpoint returns JSON. Errors share one
shape:

```json
{ "error": "human-readable reason", "log": "optional compiler output" }
```

## Authentication

Set `HIDEIR_API_TOKEN` on the server to require a bearer token on
`/obfuscate` and `/binary/<key>`. Send the token per request:

```
Authorization: Bearer <token>
```

A missing or wrong token returns 401. The comparison is constant-time.

## GET /health

Live status and a real verification that the obfuscation passes work.
Implemented by `handleHealth` in `api/main.go`.

Sample output:

```json
{
  "status": "ok",
  "timestamp": "2026-12-24T21:41:57Z",
  "version": "1.1.0",
  "passes_ok": true,
  "probes": { "c": true, "rust": true },
  "last_ok_time": "2026-12-24T21:34:46Z"
}
```

`passes_ok` is the result of background probe compiles (one C program, one
Rust program) whose canary string must be absent from the produced binaries.
A `degraded` status means the pipeline is up but the passes are not firing.

## GET /config

The active default pass configuration. Implemented by `handleGetConfig` in
`api/main.go`. Use it as the base for custom configs.

Sample output (abridged):

```json
{
  "default_config": {
    "global": { "enabled": true, "strip_symbols": true },
    "passes": {
      "flattening": { "enabled": true, "probability": 1.0 },
      "anti_debugging": { "enabled": true, "vm_detection": false }
    }
  }
}
```

## POST /obfuscate

Compile and obfuscate source code. Implemented by `handleObfuscate` in
`api/main.go`. The handler writes the request into a scratch directory and
runs `hideir.sh` inside a bubblewrap sandbox with `prlimit` resource caps
and a wall-clock timeout. See [AI.md](AI.md) for the sandbox details.

### Parameters

| Field | Type | Required | Description |
|---|---|---|---|
| `source` | string | one of + | Source code as a plain string. |
| `source_base64` | string | one of + | Source code, base64-encoded. Use for content that is not safe in JSON strings. |
| `files` | object | one of + | Multi-file request. Map of relative path to file content. |
| `lang` | string | no | `c` (default), `cpp`, or `rust`. |
| `entry` | string | with `files` | Entry point for Rust. Default `main.rs`. For C and C++ the request compiles and links all matching sources together. |
| `crate_type` | string | no | Rust only: `bin` (default), `cdylib`, or `staticlib`. |
| `config` | object | no | Per-pass overrides. Omit to use the server defaults. |

+ Provide exactly one of `source`, `source_base64`, or `files`.

Limits: request body 8 MB (default, `HIDEIR_MAX_BODY_MB`); compile 120 s
wall-clock (`HIDEIR_COMPILE_TIMEOUT`), 110 s CPU, 4 GB address space, 64
processes.

### Example: minimal C request

```bash
curl -s localhost:8080/obfuscate -H 'Content-Type: application/json' -d '{
  "source": "#include <stdio.h>\nint main(){puts(\"hello\");return 0;}"
}'
```

Output:

```json
{
  "binary_base64": "f0VMRgIBAQAAAAAAAAAAAA...",
  "log": "",
  "duration_ms": 378,
  "cache_key": "da75dee42b15bbfbb5530d1c1a2f7ec331aa9d8e02ab04e0f53d81a4ba0f2222"
}
```

Save the binary:

```bash
echo "$binary_base64" | base64 -d > app && chmod +x app && ./app
```

### Example: Rust with a custom config

```bash
curl -s localhost:8080/obfuscate -H 'Content-Type: application/json' -d '{
  "lang": "rust",
  "source": "fn main(){ let v: Vec<u64> = (0..10).map(|x| x*x).collect(); println!(\"sum={}\", v.iter().sum::<u64>()); }",
  "config": {
    "global": { "enabled": true, "strip_symbols": true },
    "passes": {
      "string_encryption": { "enabled": true },
      "anti_tampering":    { "enabled": false },
      "anti_debugging":    { "enabled": true, "vm_detection": false }
    }
  }
}'
```

### Example: multi-file Rust crate

```bash
curl -s localhost:8080/obfuscate -H 'Content-Type: application/json' -d '{
  "lang": "rust",
  "entry": "main.rs",
  "files": {
    "main.rs": "mod util;\nfn main() { println!(\"answer={}\", util::answer()); }\n",
    "util.rs": "pub fn answer() -> u64 { let x: u64 = 6; let y: u64 = 7; x * y }\n"
  }
}'
```

Paths are validated. Absolute paths and `..` traversal are rejected with
400. Sibling modules resolve through `mod` declarations.

### Example: cdylib

```bash
curl -s localhost:8080/obfuscate -H 'Content-Type: application/json' -d '{
  "lang": "rust",
  "crate_type": "cdylib",
  "source": "#[no_mangle]\npub extern \"C\" fn hideir_add(a: u64, b: u64) -> u64 { a.wrapping_mul(3).wrapping_add(b) }"
}' | jq -r .binary_base64 | base64 -d > libhideir.so
nm -D libhideir.so | grep hideir_add
```

### Error output

Failed compile (HTTP 422):

```json
{
  "error": "compilation failed: exit status 1",
  "log": "input.c:1:10: fatal error: 'flag.h' file not found\n..."
}
```

Timeout (HTTP 422):

```json
{
  "error": "compilation timed out after 2m0s",
  "log": ""
}
```

The sandbox hides most of the host filesystem from the compiler. A request
such as `#include "/etc/hostname"` fails with `file not found`. This is the
intended behavior.

## GET /binary/<cache_key>

Fetch a previously obfuscated binary from the content-addressed cache.
Implemented by `handleGetBinary` in `api/main.go`. The key is the
`cache_key` field of a prior `/obfuscate` response. Cache entries expire
through LRU eviction when the cache exceeds its size cap (512 MB default,
`HIDEIR_CACHE_MAX_MB`).

```bash
curl -s localhost:8080/binary/da75dee42b15... | jq -r .binary_base64 | base64 -d > app
```

Unknown keys return 404:

```json
{ "error": "binary not found in cache (keys expire via LRU)" }
```

## Environment variables

| Variable | Default | Purpose |
|---|---|---|
| `PORT` | `8080` | TCP port. |
| `HIDEIR_WRAPPER` | `/hideir/hideir.sh` | Path to the wrapper script. |
| `HIDEIR_DEFAULT_CONFIG` | `orchestrator/config/default_config.yaml` | Default YAML config. |
| `HIDEIR_API_TOKEN` | unset | Require bearer auth when set. |
| `HIDEIR_MAX_BODY_MB` | `8` | Request body limit. |
| `HIDEIR_COMPILE_TIMEOUT` | `120` | Wall-clock compile limit, seconds. |
| `HIDEIR_CACHE_DIR` | unset | Enable the disk cache when set. |
| `HIDEIR_CACHE_MAX_MB` | `512` | Cache size cap before LRU eviction. |
| `HIDEIR_SANDBOX` | `1` | Set `0` to disable bubblewrap. |
| `HIDEIR_RUST_PLUGIN_MODE` | unset | Set `plugins` for the in-process Rust path. |

## Rust pipeline notes

The default Rust path is a bitcode round-trip. The passes run inside the
system `opt` tool, never inside rustc, because rustc links its own private
LLVM copy and a plugin built against a different LLVM can corrupt the
process. Set `HIDEIR_RUST_PLUGIN_MODE=plugins` to opt into the single-process
`-Z llvm-plugins` path. Use it only when the plugin LLVM build matches the
rustc LLVM build.
