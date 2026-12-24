#include "MBA.h"
#include "../Utils/ObfUtils.h"
#include "../Utils/Random.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include <cstdlib>

using namespace llvm;

// Probability from HIDEIR_MBA_PROB, set by the orchestrator. Default 0.6.
static double getMBAProbability() {
    if (const char *env = std::getenv("HIDEIR_MBA_PROB")) {
        double val = std::atof(env);
        if (val >= 0.0 && val <= 1.0) return val;
    }
    return 0.6;
}

PreservedAnalyses MBAPass::run(Function &F, FunctionAnalysisManager &) {
    if (F.hasFnAttribute(Attribute::OptimizeNone) || ObfuscatorUtils::shouldSkipFunction(F))
        return PreservedAnalyses::all();

    double prob = getMBAProbability();
    std::vector<BinaryOperator *> worklist;
    for (BasicBlock &BB : F)
        for (Instruction &I : BB)
            if (auto *BO = dyn_cast<BinaryOperator>(&I))
                if (BO->getType()->isIntegerTy() && !BO->getType()->isIntegerTy(1))
                    worklist.push_back(BO);

    bool modified = false;
    for (BinaryOperator *BO : worklist) {
        if (prob < 1.0) {
            double roll = ObfuscatorUtils::Random::generateRandomIntInRange(0, 10000) / 10000.0;
            if (roll > prob) continue;
        }

        IRBuilder<> B(BO);
        Value *A = BO->getOperand(0);
        Value *C = BO->getOperand(1);
        Value *NewVal = nullptr;

        switch (BO->getOpcode()) {
        case Instruction::Xor:
            // a ^ b == (a + b) - (a & b) * 2
            NewVal = B.CreateSub(B.CreateAdd(A, C),
                                 B.CreateShl(B.CreateAnd(A, C), 1));
            break;
        case Instruction::Add:
            // a + b == (a ^ b) + (a & b) * 2
            NewVal = B.CreateAdd(B.CreateXor(A, C),
                                 B.CreateShl(B.CreateAnd(A, C), 1));
            break;
        default:
            continue;
        }

        NewVal->takeName(BO);
        BO->replaceAllUsesWith(NewVal);
        BO->eraseFromParent();
        modified = true;
    }

    return modified ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

PassPluginLibraryInfo getMBAPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION, "EnterpriseMBA", "1.0",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, FunctionPassManager &FPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                    if (Name == "EnterpriseMBA") {
                        FPM.addPass(MBAPass());
                        return true;
                    }
                    return false;
                });
            PB.registerOptimizerLastEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel) {
                    FunctionPassManager FPM;
                    FPM.addPass(MBAPass());
                    MPM.addPass(createModuleToFunctionPassAdaptor(std::move(FPM)));
                });
        }};
}

extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return getMBAPluginInfo();
}
