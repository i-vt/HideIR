#!/bin/bash
# Compile-and-run torture tests for the full 13-pass pipeline.
# Each snippet targets a pass interaction that has broken before.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
HIDEIR="$ROOT/hideir.sh"
WORK="$(mktemp -d /tmp/hideir_torture_XXXX)"
trap 'rm -rf "$WORK"' EXIT
export PATH="$HOME/.cargo/bin:$PATH"

pass=0; fail=0
ok()  { pass=$((pass+1)); echo "PASS: $1"; }
bad() { fail=$((fail+1)); echo "FAIL: $1 - $2"; }

run_case() {
  local name="$1" src="$2" expect="$3" lang="${4:-c}"
  local bin="$WORK/$name"
  if ! timeout 280 "$HIDEIR" -s "$WORK/$name.$lang" -o "$bin" >/dev/null 2>"$WORK/$name.log"; then
    bad "$name" "compile failed: $(tail -1 "$WORK/$name.log")"; return
  fi
  local out
  out="$(timeout 30 "$bin" 2>&1)"
  if [ "$out" = "$expect" ]; then ok "$name"; else bad "$name" "got '$out' want '$expect'"; fi
}

# 1. i128 constants (ConstantEncryption width edge)
cat > "$WORK/i128.$$.c" << 'EOF'
#include <stdio.h>
int main(){
  unsigned __int128 x = ((unsigned __int128)0xDEADBEEF12345678ULL << 64) | 0xABCDEF0123456789ULL;
  x ^= (((unsigned __int128)0xAAAAAAAAAAAAAAAAULL << 64) | 0xAAAAAAAAAAAAAAAAULL);
  unsigned long long lo = (unsigned long long)x;
  printf("%llu\n", lo);
  return 0;
}
EOF
mv "$WORK/i128.$$.c" "$WORK/i128.c"
run_case i128 "$(cat "$WORK/i128.c")" "101126119695043875"

# 2. switch-heavy control flow (flattening + split + opaque on switches)
cat > "$WORK/switchy.c" << 'EOF'
#include <stdio.h>
int classify(int x){
  switch (x & 7) {
    case 0: return 100; case 1: return 101; case 2: return 102;
    case 3: return 103; case 4: return 104; case 5: return 105;
    default: return 200;
  }
}
int main(){ int s=0; for (int i=0;i<20;i++) s += classify(i); printf("%d\n", s); return 0; }
EOF
run_case switchy "$(cat "$WORK/switchy.c")" "2436"

# 3. goto spaghetti (flattening demote paths)
cat > "$WORK/goto.c" << 'EOF'
#include <stdio.h>
int main(){
  int i=0, s=0;
loop:
  s += i*2;
  i++;
  if (i < 10) goto loop;
  if (s > 50) goto big;
  s += 7;
big:
  printf("%d\n", s);
  return 0;
}
EOF
run_case goto "$(cat "$WORK/goto.c")" "90"

# 4. function pointers through a table (flattening + outlining + api hiding)
cat > "$WORK/fptr.c" << 'EOF'
#include <stdio.h>
static int add(int a,int b){return a+b;}
static int mul(int a,int b){return a*b;}
static int sub(int a,int b){return a-b;}
int main(){
  int (*ops[3])(int,int) = {add,mul,sub};
  int r=0;
  for (int i=0;i<3;i++) r = ops[i](r, i+2);
  printf("%d\n", r);
  return 0;
}
EOF
run_case fptr "$(cat "$WORK/fptr.c")" "2"

# 5. floats (passes must not touch FP semantics)
cat > "$WORK/floats.c" << 'EOF'
#include <stdio.h>
int main(){
  double a = 3.5, b = 0.25;
  double r = a*b + 1.0;
  printf("%.2f\n", r);
  return 0;
}
EOF
run_case floats "$(cat "$WORK/floats.c")" "1.88"

# 6. varargs
cat > "$WORK/varargs.c" << 'EOF'
#include <stdio.h>
#include <stdarg.h>
static int sum(int n, ...){
  va_list ap; va_start(ap, n);
  int s=0; for (int i=0;i<n;i++) s += va_arg(ap, int);
  va_end(ap); return s;
}
int main(){ printf("%d\n", sum(4, 1, 2, 3, 4)); return 0; }
EOF
run_case varargs "$(cat "$WORK/varargs.c")" "10"

# 7. deep recursion + static arrays
cat > "$WORK/recurse.c" << 'EOF'
#include <stdio.h>
static long fib(int n){ return n < 2 ? n : fib(n-1) + fib(n-2); }
int main(){ printf("%ld\n", fib(20)); return 0; }
EOF
run_case recurse "$(cat "$WORK/recurse.c")" "6765"

# 8. long straight-line computation (timing-check false-positive canary)
cat > "$WORK/busy.c" << 'EOF'
#include <stdio.h>
int main(){
  volatile unsigned long long x = 12345;
  for (int r = 0; r < 3; r++)
    for (unsigned long long i = 0; i < 200000000ULL; i++)
      x = x * 6364136223846793005ULL + 1442695040888963407ULL;
  printf("%llu\n", x);
  return 0;
}
EOF
run_case busy "$(cat "$WORK/busy.c")" "$(gcc -O1 "$WORK/busy.c" -o "$WORK/busy_ref" && "$WORK/busy_ref")"

# 9. no_obf opt-out: both functions must still run and give the same value
cat > "$WORK/optout.c" << 'EOF'
#include <stdio.h>
__attribute__((annotate("hideir.skip")))
static int skipped(int x){ return x * 3 + 1; }
static int obfu(int x){ return x * 3 + 1; }
int main(){ printf("%d %d\n", skipped(5), obfu(5)); return 0; }
EOF
run_case optout "$(cat "$WORK/optout.c")" "16 16"

# 10. C++ exceptions path (flattening vs EH pads — probability skips, must not crash)
cat > "$WORK/cxx_eh.cpp" << 'EOF'
#include <cstdio>
int main(){
  try { throw 42; } catch (int e) { std::printf("caught %d\n", e); }
  return 0;
}
EOF
run_case cxx_eh "$(cat "$WORK/cxx_eh.cpp")" "caught 42" cpp

echo
echo "torture: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
