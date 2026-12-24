#include "BogusControlFlow.h"
#include "../Utils/ObfUtils.h"
#include "../Utils/Random.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include <cstdlib>

using namespace llvm;

// Probability from HIDEIR_BCF_PROB, set by the orchestrator. Default 0.5.
static double getBogusProbability() {
    if (const char *env = std::getenv("HIDEIR_BCF_PROB")) {
        double val = std::atof(env);
        if (val >= 0.0 && val <= 1.0) return val;
    }
    return 0.5;
}

// Fill a junk block with volatile side effects so it survives DCE but never
// executes at runtime (its incoming edge is an opaque always-false branch).
static void emitJunk(BasicBlock *Junk, GlobalVariable *Dummy, LLVMContext &ctx) {
    IRBuilder<> B(Junk);
    Value *x = B.CreateLoad(B.getInt32Ty(), Dummy, true, "bcf.junk.ld");
    unsigned ops = ObfuscatorUtils::Random::generateRandomIntInRange(3, 8);
    for (unsigned i = 0; i < ops; ++i) {
        uint32_t r = ObfuscatorUtils::Random::generateRandomIntInRange(1, 0xFFFF);
        switch (ObfuscatorUtils::Random::generateRandomIntInRange(0, 3)) {
        case 0: x = B.CreateAdd(x, B.getInt32(r)); break;
        case 1: x = B.CreateMul(x, B.getInt32(r | 1)); break;
        case 2: x = B.CreateXor(x, B.getInt32(r)); break;
        default: x = B.CreateOr(x, B.getInt32(r)); break;
        }
    }
    B.CreateStore(x, Dummy, true);
    (void)ctx;
}

PreservedAnalyses BogusControlFlowPass::run(Function &F, FunctionAnalysisManager &) {
    if (F.hasFnAttribute(Attribute::OptimizeNone) || ObfuscatorUtils::shouldSkipFunction(F))
        return PreservedAnalyses::all();

    double prob = getBogusProbability();

    Module *M = F.getParent();
    LLVMContext &ctx = F.getContext();

    // Volatile globals backing the opaque predicate and the junk side effects.
    GlobalVariable *key = M->getGlobalVariable("obf.opaque_key");
    if (!key)
        key = new GlobalVariable(*M, Type::getInt32Ty(ctx), false,
                                 GlobalValue::PrivateLinkage,
                                 ConstantInt::get(Type::getInt32Ty(ctx), 0),
                                 "obf.opaque_key");
    GlobalVariable *dummy = M->getGlobalVariable("obf.bcf_dummy");
    if (!dummy)
        dummy = new GlobalVariable(*M, Type::getInt32Ty(ctx), false,
                                   GlobalValue::PrivateLinkage,
                                   ConstantInt::get(Type::getInt32Ty(ctx), 0),
                                   "obf.bcf_dummy");

    std::vector<BasicBlock *> blocks;
    for (BasicBlock &BB : F) blocks.push_back(&BB);

    bool modified = false;
    for (BasicBlock *BB : blocks) {
        // Any block with a splittable terminator and enough real instructions;
        // never touch EH pads, switches, invokes or indirect branches.
        Instruction *term = BB->getTerminator();
        if (!term || isa<SwitchInst>(term) || isa<IndirectBrInst>(term) ||
            isa<InvokeInst>(term) || BB->isEHPad()) continue;
        unsigned insts = 0;
        for (Instruction &I : *BB) if (!I.isDebugOrPseudoInst()) ++insts;
        if (insts < 4) continue;

        if (prob < 1.0) {
            double roll = ObfuscatorUtils::Random::generateRandomIntInRange(0, 10000) / 10000.0;
            if (roll > prob) continue;
        }

        // Pick a mid-block split point (skip the terminator and the first inst).
        unsigned splitAt = ObfuscatorUtils::Random::generateRandomIntInRange(1, insts - 2);
        auto it = BB->begin();
        unsigned walked = 0;
        while (walked < splitAt && it != BB->end()) {
            if (!it->isDebugOrPseudoInst()) ++walked;
            ++it;
        }
        if (it == BB->end() || it->isTerminator() || isa<PHINode>(&*it)) continue;

        IRBuilder<> B(&*it);
        uint32_t v1 = ObfuscatorUtils::Random::generateRandomIntInRange(2, 50);
        uint32_t v2 = ObfuscatorUtils::Random::generateRandomIntInRange(2, 50);
        LoadInst *ldKey = B.CreateLoad(Type::getInt32Ty(ctx), key, true, "bcf.key");
        Value *mul = B.CreateMul(ldKey, B.getInt32(v1), "bcf.mul");
        Value *add = B.CreateAdd(mul, B.getInt32(v2), "bcf.add");
        Value *cmp = B.CreateICmpEQ(add, B.getInt32(v2), "bcf.cmp");

        BasicBlock *tail = BB->splitBasicBlock(&*it, "bcf.real");
        BasicBlock *junk = BasicBlock::Create(ctx, "bcf.junk", &F, tail);
        emitJunk(junk, dummy, ctx);

        // head: if (opaque) tail else junk ;  junk: ... ; br tail
        BB->getTerminator()->eraseFromParent();
        IRBuilder<> headB(BB);
        headB.CreateCondBr(cmp, tail, junk);
        IRBuilder<> junkB(junk);
        junkB.CreateBr(tail);

        modified = true;
    }

    return modified ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

PassPluginLibraryInfo getBogusControlFlowPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION, "EnterpriseBogusControlFlow", "1.0",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, FunctionPassManager &FPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                    if (Name == "EnterpriseBogusControlFlow") {
                        FPM.addPass(BogusControlFlowPass());
                        return true;
                    }
                    return false;
                });
            PB.registerOptimizerLastEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel) {
                    FunctionPassManager FPM;
                    FPM.addPass(BogusControlFlowPass());
                    MPM.addPass(createModuleToFunctionPassAdaptor(std::move(FPM)));
                });
        }};
}

extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return getBogusControlFlowPluginInfo();
}
