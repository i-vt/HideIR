; RUN: env HIDEIR_BCF_PROB=1 opt -load-pass-plugin=%{bogus_control_flow_plugin} -passes="EnterpriseBogusControlFlow" -S < %s | FileCheck %s

define i32 @bloated(i32 %x) {
; CHECK-LABEL: @bloated(
; CHECK: bcf.key
; CHECK: bcf.junk:
; CHECK: store volatile i32
entry:
  %a = add i32 %x, 1
  %b = mul i32 %a, 3
  %c = xor i32 %b, 7
  %d = sub i32 %c, 2
  ret i32 %d
}
