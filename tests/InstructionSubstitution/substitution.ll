; RUN: env HIDEIR_SUBST_PROB=1 opt -load-pass-plugin=%{subst_plugin} -passes="EnterpriseInstructionSubstitution" -S < %s | FileCheck %s

define i32 @add_sub(i32 %a, i32 %b) {
; CHECK-LABEL: @add_sub(
; a + b == (a ^ b) + 2 * (a & b)
; CHECK: and i32
; CHECK: shl i32
; CHECK: xor i32
  %s = add i32 %a, %b
  ret i32 %s
}

define i32 @xor_sub(i32 %a, i32 %b) {
; CHECK-LABEL: @xor_sub(
; a ^ b == (a | b) - (a & b)
; CHECK: and i32
; CHECK: or i32
; CHECK: sub i32
  %x = xor i32 %a, %b
  ret i32 %x
}

define i64 @mul_expand(i64 %a) {
; CHECK-LABEL: @mul_expand(
; 10 == 8 + 2 -> (a << 3) + (a << 1)
; CHECK: shl i64
; CHECK: shl i64
; CHECK: add i64
  %m = mul i64 %a, 10
  ret i64 %m
}
