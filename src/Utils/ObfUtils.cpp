#include "ObfUtils.h"
#include "llvm/IR/Metadata.h"

using namespace llvm;

namespace ObfuscatorUtils {

bool hasSkipAnnotation(const llvm::Function &F) {
    MDNode *annotation = F.getMetadata("annotation");
    if (!annotation) return false;
    for (const MDOperand &op : annotation->operands()) {
        auto *tuple = dyn_cast_or_null<MDNode>(op.get());
        if (!tuple || tuple->getNumOperands() < 1) continue;
        auto *str = dyn_cast_or_null<MDString>(tuple->getOperand(0).get());
        if (str && str->getString() == "hideir.skip") return true;
    }
    return false;
}

bool shouldSkipFunction(const llvm::Function &F) {
    if (F.isDeclaration() || F.empty()) return true;
    llvm::StringRef name = F.getName();
    if (name.contains("obf.") || name.contains("no_obf")) return true;
    if (hasSkipAnnotation(F)) return true;
    return false;
}

} // namespace ObfuscatorUtils
