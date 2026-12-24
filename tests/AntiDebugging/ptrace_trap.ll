; RUN: opt -load-pass-plugin=%{anti_debug_plugin} -passes="EnterpriseAntiDebugging" -S < %s | FileCheck %s

target triple = "x86_64-unknown-linux-gnu"

define i32 @simple_func(i32 %x) {
entry:
  %res = add i32 %x, 1
  ret i32 %res
}

; Verify the anti-debug constructor is created and registered
; CHECK: @llvm.global_ctors = appending global {{.*}}@obf.anti_debug_init{{.*}}

; Verify the constructor: TracerPid check runs before ptrace(TRACEME).
; Checks follow the printed (block-creation) order.
; CHECK: define internal void @obf.anti_debug_init()
; CHECK: entry:
; CHECK: br label %tracer
; CHECK: trap:
; CHECK: call void @llvm.trap()
; CHECK: unreachable
; CHECK: tracer:
; CHECK: @open(
; CHECK: ptrace:
; CHECK: call i64 @ptrace(
; CHECK: icmp eq i64
; CHECK: br i1
; CHECK: tracer.read:
; CHECK: @strstr(
; CHECK: tracer.parse:
; CHECK: @atoi(
