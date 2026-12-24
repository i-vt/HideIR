#!/bin/bash
# End-to-end Rust tests for HideIR. Drives the full bitcode round-trip
# pipeline (rustc -> opt+passes -> llc -> link) and verifies both program
# behaviour and that protected artefacts really disappear from the binary.
#
# Usage: tests/rust/run_rust_tests.sh [path-to-hideir.sh]
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
HIDEIR="${1:-$ROOT/hideir.sh}"
WORK="$(mktemp -d /tmp/hideir_rust_test_XXXX)"
trap 'rm -rf "$WORK"' EXIT
export PATH="$HOME/.cargo/bin:$PATH"

pass=0; fail=0
ok()   { pass=$((pass+1)); echo "PASS: $1"; }
bad()  { fail=$((fail+1)); echo "FAIL: $1 - $2"; }

# 1. hello.rs: full pass set, correct output, secrets gone.
"$HIDEIR" -s "$ROOT/examples/hello.rs" -o "$WORK/hello_rs" >/dev/null 2>&1
if [ $? -ne 0 ]; then bad "build hello.rs" "compile failed"; else
  out="$("$WORK/hello_rs" 2>&1)"
  echo "$out" | grep -q "\[licence\] OK serial=1234" \
    && echo "$out" | grep -q "Launch codes: 74982-BRAVO-00X" \
    && ok "hello.rs runs correctly" \
    || bad "hello.rs runs correctly" "wrong output: $out"
  if strings "$WORK/hello_rs" | grep -qiE "s3cur3|74982-BRAVO|sk-94a7"; then
    bad "hello.rs secrets encrypted" "plaintext found"
  else ok "hello.rs secrets encrypted"; fi
fi

# 2. Multi-module crate via mod tree.
mkdir -p "$WORK/crate"
cat > "$WORK/crate/main.rs" << 'RS'
mod util;
fn main() { println!("answer={}", util::answer()); }
RS
cat > "$WORK/crate/util.rs" << 'RS'
pub fn answer() -> u64 { let x: u64 = 6; let y: u64 = 7; x * y }
RS
"$HIDEIR" -s "$WORK/crate/main.rs" -o "$WORK/crate_bin" >/dev/null 2>&1
if [ $? -ne 0 ]; then bad "build multi-module" "compile failed"; else
  out="$("$WORK/crate_bin" 2>&1)"
  [ "$out" = "answer=42" ] && ok "multi-module mod tree" || bad "multi-module mod tree" "got: $out"
fi

# 3. cdylib with an exported symbol.
cat > "$WORK/lib.rs" << 'RS'
#[no_mangle]
pub extern "C" fn hideir_add(a: u64, b: u64) -> u64 {
    let t = a.wrapping_mul(3).wrapping_add(b);
    t ^ 0x5A5A
}
RS
OBFUSCATOR_CONFIG="${HIDEIR_CONFIG:-$ROOT/orchestrator/config/default_config.yaml}" \
HIDEIR_RUST_CRATE_TYPE=cdylib "$ROOT/build/compiler_wrapper" "$WORK/lib.rs" -o "$WORK/libhideir.so" >/dev/null 2>&1
if [ $? -ne 0 ]; then bad "build cdylib" "compile failed"; else
  nm -D "$WORK/libhideir.so" 2>/dev/null | grep -q "T hideir_add" \
    && ok "cdylib exports hideir_add" \
    || bad "cdylib exports hideir_add" "symbol missing"
fi

# 4. opt-out: no_obf function keeps its original shape.
cat > "$WORK/optout.rs" << 'RS'
#[no_mangle]
pub fn no_obf_plain() -> u64 {
    let a: u64 = 3; let b: u64 = 4; a * b + 1
}
#[no_mangle]
pub fn obfuscated() -> u64 {
    let a: u64 = 3; let b: u64 = 4; a * b + 1
}
fn main() { println!("{} {}", no_obf_plain(), obfuscated()); }
RS
"$HIDEIR" -s "$WORK/optout.rs" -o "$WORK/optout_bin" >/dev/null 2>&1
if [ $? -ne 0 ]; then bad "build optout" "compile failed"; else
  out="$("$WORK/optout_bin" 2>&1)"
  [ "$out" = "13 13" ] && ok "opt-out functions still correct" || bad "opt-out functions still correct" "got: $out"
fi

echo
echo "rust tests: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
