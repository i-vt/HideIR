#ifndef BOGUS_CONTROL_FLOW_H
#define BOGUS_CONTROL_FLOW_H

#include "llvm/IR/PassManager.h"
#include "llvm/IR/Function.h"

namespace llvm {

// Splits eligible basic blocks and inserts inline junk blocks guarded by an
// always-true opaque predicate. Unlike OpaquePredicate (parallel dead edges),
// this inflates the *linear* path disassemblers see.
class BogusControlFlowPass : public PassInfoMixin<BogusControlFlowPass> {
public:
    PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM);
    static bool isRequired() { return true; }
};

} // namespace llvm

#endif // BOGUS_CONTROL_FLOW_H
