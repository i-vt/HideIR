#ifndef INSTRUCTION_SUBSTITUTION_H
#define INSTRUCTION_SUBSTITUTION_H

#include "llvm/IR/PassManager.h"
#include "llvm/IR/Function.h"

namespace llvm {

// Replaces integer arithmetic/logic instructions with semantically identical
// multi-instruction sequences (full-adder identities, De Morgan duals, and
// shift/add decompositions of multiplications).
class InstructionSubstitutionPass : public PassInfoMixin<InstructionSubstitutionPass> {
public:
    PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM);
    static bool isRequired() { return true; }
};

} // namespace llvm

#endif // INSTRUCTION_SUBSTITUTION_H
