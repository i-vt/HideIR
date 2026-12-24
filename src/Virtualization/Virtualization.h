#ifndef VIRTUALIZATION_H
#define VIRTUALIZATION_H

#include "llvm/IR/PassManager.h"
#include "llvm/IR/Function.h"

namespace llvm {

// Translates eligible functions into bytecode for a custom threaded-code VM
// interpreter injected into the module.
//
// v1 eligibility (documented in README):
//   - single basic block, no PHIs, no memory operations, no calls
//   - integer arithmetic/logic only, i64 operands
//   - i64 arguments, i64 or void return
//   - constants fit in 63 bits
//   - instruction count within [HIDEIR_VM_MIN, HIDEIR_VM_MAX] (default 5..40)
class VirtualizationPass : public PassInfoMixin<VirtualizationPass> {
public:
    PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM);
    static bool isRequired() { return true; }
};

} // namespace llvm

#endif // VIRTUALIZATION_H
