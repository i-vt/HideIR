; RUN: env HIDEIR_SUBST_PROB=1 opt -load-pass-plugin=%{subst_plugin} -passes="EnterpriseInstructionSubstitution" -S < %s | FileCheck %s

define i32 @will_be_obfuscated(i32 %a, i32 %b) {
; CHECK-LABEL: @will_be_obfuscated(
; CHECK: and i32
; CHECK: xor i32
  %s = add i32 %a, %b
  ret i32 %s
}

define i32 @no_obf_marker(i32 %a, i32 %b) {
; CHECK-LABEL: @no_obf_marker(
; CHECK-NOT: xor i32
; CHECK: add i32 %a, %b
  %s = add i32 %a, %b
  ret i32 %s
}

define i32 @annotated_skip(i32 %a, i32 %b) !annotation !0 {
; CHECK-LABEL: @annotated_skip(
; CHECK-NOT: xor i32
; CHECK: add i32 %a, %b
  %s = add i32 %a, %b
  ret i32 %s
}

!0 = !{!1}
!1 = !{!"hideir.skip", !""}
