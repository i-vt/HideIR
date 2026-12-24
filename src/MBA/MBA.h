#ifndef MBA_H
#define MBA_H

#include "llvm/IR/PassManager.h"
#include "llvm/IR/Function.h"

namespace llvm {

// Mixed Boolean-Arithmetic obfuscation: replaces XOR/ADD with linear MBA
// identities that are obvious to execute but painful for symbolic solvers:
//   a ^ b == (a + b) - 2 * (a & b)
//   a + b == (a ^ b) + 2 * (a & b)
class MBAPass : public PassInfoMixin<MBAPass> {
public:
    PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM);
    static bool isRequired() { return true; }
};

} // namespace llvm

#endif // MBA_H
