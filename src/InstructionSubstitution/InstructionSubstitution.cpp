#include "InstructionSubstitution.h"
#include "../Utils/ObfUtils.h"
#include "../Utils/Random.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include <cstdlib>

using namespace llvm;

// Substitution probability from the HIDEIR_SUBST_PROB environment variable,
// set by the orchestrator from the YAML config. Defaults to 0.4.
static double getSubstitutionProbability() {
    if (const char *env = std::getenv("HIDEIR_SUBST_PROB")) {
        double val = std::atof(env);
        if (val >= 0.0 && val <= 1.0) return val;
    }
    return 0.4;
}

static bool roll() {
    double prob = getSubstitutionProbability();
    if (prob >= 1.0) return true;
    return ObfuscatorUtils::Random::generateRandomIntInRange(0, 10000) / 10000.0 < prob;
}

// Decompose a constant multiply into shifts and adds:
//   x * C == (x << b1) + (x << b2) + ...  for each set bit bi of C.
// Exact under wrapping (two's-complement) semantics.
static bool expandMultiply(BinaryOperator *Mul) {
    auto *RHS = dyn_cast<ConstantInt>(Mul->getOperand(1));
    if (!RHS) return false;
    const APInt &C = RHS->getValue();
    unsigned BitWidth = C.getBitWidth();
    if (BitWidth < 8 || C == 0 || C.isAllOnes()) return false;

    // Bound the growth: only small constants with few set bits.
    APInt AbsVal = C.isNegative() ? -C : C;
    if (AbsVal.getActiveBits() > 16) return false;
    unsigned SetBits = AbsVal.popcount();
    if (SetBits == 0 || SetBits > 4) return false;
    if (AbsVal.countTrailingZeros() + AbsVal.getActiveBits() > 16) return false;

    IRBuilder<> B(Mul);
    Value *X = Mul->getOperand(0);
    bool First = true;
    Value *Acc = nullptr;

    APInt Rem = AbsVal;
    unsigned Pos = 0;
    while (!Rem.isZero()) {
        if (Rem[0]) {
            Value *Term = (Pos == 0) ? X : B.CreateShl(X, ConstantInt::get(X->getType(), Pos));
            Acc = First ? Term : B.CreateAdd(Acc, Term);
            First = false;
        }
        Rem = Rem.lshr(1);
        ++Pos;
    }
    if (C.isNegative())
        Acc = B.CreateNeg(Acc);
    Mul->replaceAllUsesWith(Acc);
    Mul->eraseFromParent();
    return true;
}

PreservedAnalyses InstructionSubstitutionPass::run(Function &F, FunctionAnalysisManager &) {
    if (F.hasFnAttribute(Attribute::OptimizeNone) || ObfuscatorUtils::shouldSkipFunction(F))
        return PreservedAnalyses::all();

    std::vector<Instruction *> worklist;
    for (BasicBlock &BB : F)
        for (Instruction &I : BB)
            if (isa<BinaryOperator>(&I)) worklist.push_back(&I);

    bool modified = false;
    for (Instruction *I : worklist) {
        auto *BO = cast<BinaryOperator>(I);
        if (!BO->getType()->isIntegerTy()) continue;
        if (!roll()) continue;

        IRBuilder<> B(BO);
        Value *A = BO->getOperand(0);
        Value *C = BO->getOperand(1);
        Value *NewVal = nullptr;

        switch (BO->getOpcode()) {
        case Instruction::Add:
            // a + b == (a ^ b) + 2 * (a & b)   (full adder, wrapping-exact)
            NewVal = B.CreateAdd(B.CreateXor(A, C), B.CreateShl(B.CreateAnd(A, C), 1));
            break;
        case Instruction::Sub:
            // a - b == a + (~b) + 1
            NewVal = B.CreateAdd(B.CreateAdd(A, B.CreateNot(C)),
                                 ConstantInt::get(BO->getType(), 1));
            break;
        case Instruction::And:
            // a & b == (a | b) ^ (a ^ b)
            NewVal = B.CreateXor(B.CreateOr(A, C), B.CreateXor(A, C));
            break;
        case Instruction::Or:
            // a | b == (a & b) | (a ^ b)
            NewVal = B.CreateOr(B.CreateAnd(A, C), B.CreateXor(A, C));
            break;
        case Instruction::Xor:
            // a ^ b == (a | b) - (a & b)   (no borrows: disjoint bit sets)
            NewVal = B.CreateSub(B.CreateOr(A, C), B.CreateAnd(A, C));
            break;
        case Instruction::Mul:
            modified |= expandMultiply(BO);
            continue; // expandMultiply already replaced and erased BO
        default:
            continue;
        }

        BO->replaceAllUsesWith(NewVal);
        BO->eraseFromParent();
        modified = true;
    }

    return modified ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

PassPluginLibraryInfo getInstructionSubstitutionPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION, "EnterpriseInstructionSubstitution", "1.0",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, FunctionPassManager &FPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                    if (Name == "EnterpriseInstructionSubstitution") {
                        FPM.addPass(InstructionSubstitutionPass());
                        return true;
                    }
                    return false;
                });
            PB.registerOptimizerLastEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel) {
                    FunctionPassManager FPM;
                    FPM.addPass(InstructionSubstitutionPass());
                    MPM.addPass(createModuleToFunctionPassAdaptor(std::move(FPM)));
                });
        }};
}

extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return getInstructionSubstitutionPluginInfo();
}
