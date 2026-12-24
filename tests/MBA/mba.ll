; RUN: env HIDEIR_MBA_PROB=1 opt -load-pass-plugin=%{mba_plugin} -passes="EnterpriseMBA" -S < %s | FileCheck %s

define i64 @xor_mba(i64 %a, i64 %b) {
; CHECK-LABEL: @xor_mba(
; a ^ b == (a + b) - ((a & b) << 1)
; CHECK: and i64
; CHECK: shl i64
; CHECK: add i64
; CHECK: sub i64
  %x = xor i64 %a, %b
  ret i64 %x
}
