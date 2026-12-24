# HideIR API

A lightweight REST API that wraps the HideIR LLVM obfuscation framework, letting you submit C/C++ source code and receive a compiled, obfuscated binary in return.

---

## Quick start

```bash
# Build & run
docker compose up --build

# Verify
curl http://localhost:8080/health
```

---

## Endpoints

### `GET /health`

Returns service health.

```json
{ "status": "ok", "timestamp": "2026-05-30T12:00:00Z", "version": "1.0.0" }
```

---

### `GET /config`

Returns the active default obfuscation config as JSON, so callers can inspect and override individual fields.

```json
{
  "default_config": {
    "global": { "enabled": true, "strip_symbols": true },
    "passes": {
      "flattening":        { "enabled": true, "probability": 1.0 },
      "string_encryption": { "enabled": true },
      "api_hiding":        { "enabled": true },
      ...
    }
  }
}
```

---

### `POST /obfuscate`

Compile and obfuscate C or C++ source code.

#### Request body (JSON)

| Field          | Type   | Required | Description |
|----------------|--------|----------|-------------|
| `source`       | string | one of † | Source code as a plain string |
| `source_base64`| string | one of † | Source code Base64-encoded (binary-safe alternative) |
| `files`        | object | one of † | Multi-file: map of path → content (see below) |
| `lang`         | string | no       | `"c"` (default), `"cpp"` or `"rust"` |
| `entry`        | string | no       | Multi-file entry point (rust crate root; default `main.rs`) |
| `crate_type`   | string | no       | Rust only: `bin` (default), `cdylib` or `staticlib` |
| `config`       | object | no       | Pass configuration (see `/config` for schema). Omit to use server defaults. |

† Provide exactly one of `source`, `source_base64` or `files`.

> **Rust builds.** Rust is compiled through a bitcode round-trip:
> `rustc --emit=llvm-bc → opt-18 (HideIR pass plugins) → llc-18 → link`
> against the Rust standard libraries. The passes are loaded into the system
> `opt` (same LLVM build as the plugins) rather than into rustc itself, which
> links its own private LLVM copy. Builds use `-C panic=abort` and a single
> codegen unit so the control-flow passes see the whole crate without EH pads.
>
> **Sandboxing.** Compiles run under bubblewrap with a minimal filesystem
> (only `/usr`, the HideIR toolchain and the per-request scratch dir are
> visible) plus `prlimit` resource caps and a wall-clock timeout
> (`HIDEIR_COMPILE_TIMEOUT`, default 120s). The compiler cannot read
> `/etc`, `/root`, `/flag`, the docker socket, etc., which closes the
> compiler-as-oracle hole. Set `HIDEIR_SANDBOX=0` to disable.
>
> **Auth.** Set `HIDEIR_API_TOKEN` to require `Authorization: Bearer <token>`
> on `/obfuscate`.
>
> **Multi-file example.** `{"lang":"rust","entry":"main.rs","files":{"main.rs":"mod util;\nfn main(){...}","util.rs":"pub fn ..."}}`

#### Successful response `200`

```json
{
  "binary_base64": "<base64-encoded ELF binary>",
  "log":           "<compiler stdout+stderr>",
  "duration_ms":   1234
}
```

Decode and save the binary:
```bash
echo "$binary_base64" | base64 -d > my_app && chmod +x my_app
```

#### Error response `4xx / 5xx`

```json
{ "error": "human-readable reason", "log": "<optional compiler output>" }
```

---

## Examples

### Minimal — use server defaults

```bash
curl -s http://localhost:8080/obfuscate \
  -H 'Content-Type: application/json' \
  -d '{
    "source": "#include <stdio.h>\nint main(){printf(\"hello\\n\");return 0;}"
  }' | jq -r .binary_base64 | base64 -d > hello && chmod +x hello && ./hello
```

### Custom config — disable anti-tampering, lower flattening probability

```bash
curl -s http://localhost:8080/obfuscate \
  -H 'Content-Type: application/json' \
  -d '{
    "source": "...",
    "lang": "c",
    "config": {
      "global": { "enabled": true, "strip_symbols": true },
      "passes": {
        "flattening":        { "enabled": true, "probability": 0.5 },
        "string_encryption": { "enabled": true },
        "opaque_predicate":  { "enabled": true, "probability": 0.6 },
        "split_basic_block": { "enabled": true, "threshold": 4 },
        "function_outlining":{ "enabled": true },
        "anti_debugging":    { "enabled": true },
        "api_hiding":        { "enabled": true },
        "anti_tampering":    { "enabled": false }
      }
    }
  }'
```

### Base64 source (for files with special characters)

```bash
SRC=$(base64 -w0 examples/main.c)
curl -s http://localhost:8080/obfuscate \
  -H 'Content-Type: application/json' \
  -d "{\"source_base64\": \"$SRC\", \"lang\": \"c\"}" \
  | jq -r .binary_base64 | base64 -d > secureapp && chmod +x secureapp
```

### Rust

```bash
curl -s http://localhost:8080/obfuscate \
  -H 'Content-Type: application/json' \
  -d '{"lang": "rust",
       "source": "fn main(){ println!(\"hello from rust\"); }"}' \
  | jq -r .binary_base64 | base64 -d > hello_rs && chmod +x hello_rs && ./hello_rs
```

---

## Environment variables

| Variable               | Default                                              | Description |
|------------------------|------------------------------------------------------|-------------|
| `PORT`                 | `8080`                                               | TCP port to listen on |
| `HIDEIR_WRAPPER`       | `/hideir/hideir.sh`                                  | Path to the hideir shell wrapper |
| `HIDEIR_DEFAULT_CONFIG`| `/hideir/orchestrator/config/default_config.yaml`    | Default YAML config used when no `config` is POSTed |

---

## Building without Docker

```bash
# 1. Build LLVM passes + Go orchestrator as usual
./build.sh

# 2. Build the API server
cd api
go mod tidy
go build -o ../build/hideir-api .

# 3. Run
HIDEIR_WRAPPER=$(pwd)/../hideir.sh \
HIDEIR_DEFAULT_CONFIG=$(pwd)/../orchestrator/config/default_config.yaml \
../build/hideir-api
```
