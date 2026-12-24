#ifndef CONSTANT_ENCRYPTION_H
#define CONSTANT_ENCRYPTION_H

#include "llvm/IR/PassManager.h"
#include "llvm/IR/Function.h"

namespace llvm {

// Hides integer constants used inside functions. Each constant C is rewritten
// as  (volatile_load(obf.const_seed) ^ (C ^ seed))  so the value only
// materialises at run time; LLVM cannot fold the XOR through the volatile
// load, and the plaintext constant never appears in the binary.
class ConstantEncryptionPass : public PassInfoMixin<ConstantEncryptionPass> {
public:
    PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM);
    static bool isRequired() { return true; }
};

} // namespace llvm

#endif // CONSTANT_ENCRYPTION_H
