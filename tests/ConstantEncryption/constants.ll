; RUN: opt -load-pass-plugin=%{constant_encryption_plugin} -passes="EnterpriseConstantEncryption" -S < %s | FileCheck %s

define i1 @cmp_const(i32 %x) {
; CHECK-LABEL: @cmp_const(
; The constant 1337 must be hidden behind a volatile seed load.
; CHECK: load volatile i64, ptr @obf.const_seed
; CHECK: xor
  %c = icmp eq i32 %x, 1337
  ret i1 %c
}

define i64 @arith_consts(i64 %x) {
; CHECK-LABEL: @arith_consts(
; CHECK: load volatile i64
; CHECK: xor
  %a = add i64 %x, 42
  ret i64 %a
}
