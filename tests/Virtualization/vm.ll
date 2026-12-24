; RUN: opt -load-pass-plugin=%{virtualization_plugin} -passes="EnterpriseVirtualization" -S < %s | FileCheck %s

define i64 @calc(i64 %a, i64 %b) {
; CHECK-LABEL: @calc(
; The body must be replaced by the VM interpreter loop.
; CHECK: vm.entry:
; CHECK: vm.loop:
; CHECK: @obf.vm_code.calc
; CHECK: switch i64
  %t0 = mul i64 %a, %b
  %t1 = xor i64 %t0, 15
  %t2 = add i64 %t1, %a
  %t3 = sub i64 %t2, %b
  %t4 = and i64 %t3, 255
  ret i64 %t4
}

define i64 @no_obf_passthrough(i64 %a, i64 %b) {
; CHECK-LABEL: @no_obf_passthrough(
; Functions containing "no_obf" must never be virtualized.
; CHECK-NOT: vm.loop
; CHECK: mul i64
; CHECK: ret i64
  %t0 = mul i64 %a, %b
  %t1 = add i64 %t0, 1
  %t2 = add i64 %t1, 2
  %t3 = add i64 %t2, 3
  %t4 = add i64 %t3, 4
  ret i64 %t4
}
