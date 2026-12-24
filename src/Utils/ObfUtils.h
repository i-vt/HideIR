#ifndef OBFUSCATOR_OBF_UTILS_H
#define OBFUSCATOR_OBF_UTILS_H

#include "llvm/IR/Function.h"

namespace ObfuscatorUtils {

/// Returns true if the function must be skipped by every HideIR pass.
///
/// Skip rules:
///  - names containing "obf."   (HideIR-generated code)
///  - names containing "no_obf" (user opt-out; works for C symbols and for
///    mangled Rust paths, e.g. _ZN7no_obf3foo...)
///  - annotated with __attribute__((annotate("hideir.skip"))) or
///    #[annotate(...)]-equivalent metadata on the function
bool shouldSkipFunction(const llvm::Function &F);

/// Returns true if the function carries a "hideir.skip" annotation metadata.
bool hasSkipAnnotation(const llvm::Function &F);

} // namespace ObfuscatorUtils

#endif // OBFUSCATOR_OBF_UTILS_H
