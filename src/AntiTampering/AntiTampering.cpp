#include "../Utils/ObfUtils.h"
#include "../Utils/Random.h"
#include "AntiTampering.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include <vector>

using namespace llvm;

// Number of function bytes covered by the FNV-1a integrity check.
static constexpr unsigned kHashWindow = 256;

static std::pair<Value*, BasicBlock*> createHashLoop(
    LLVMContext &ctx,
    IRBuilder<> &B,
    Function *parentFunc,
    Function *targetFunc,
    BasicBlock *startBlock)
{
    // Create loop blocks
    BasicBlock *loopHeader = BasicBlock::Create(ctx, "hash.loop", parentFunc);
    BasicBlock *loopEnd = BasicBlock::Create(ctx, "hash.end", parentFunc);

    // Branch from startBlock → loopHeader
    IRBuilder<> startBuilder(startBlock);
    startBuilder.CreateBr(loopHeader);

    // Loop body
    IRBuilder<> loopBuilder(loopHeader);

    PHINode *iNode = loopBuilder.CreatePHI(B.getInt32Ty(), 2, "hash.i");
    PHINode *hashNode = loopBuilder.CreatePHI(B.getInt32Ty(), 2, "hash.val");

    Value *startHash = B.getInt32(0x811c9dc5);

    iNode->addIncoming(B.getInt32(0), startBlock);
    hashNode->addIncoming(startHash, startBlock);

    // Cast function to pointer
    Value *funcPtr = loopBuilder.CreatePointerCast(targetFunc, B.getPtrTy());

    // Read byte
    Value *bytePtr = loopBuilder.CreateInBoundsGEP(
        B.getInt8Ty(), funcPtr, iNode);

    Value *byteVal = loopBuilder.CreateLoad(
        B.getInt8Ty(), bytePtr, true);

    Value *byteExt = loopBuilder.CreateZExt(
        byteVal, B.getInt32Ty());

    // FNV-1a
    Value *xorVal = loopBuilder.CreateXor(hashNode, byteExt);
    Value *newHash = loopBuilder.CreateMul(
        xorVal, B.getInt32(16777619));

    Value *nextI = loopBuilder.CreateAdd(
        iNode, B.getInt32(1));

    Value *cond = loopBuilder.CreateICmpSLT(
        nextI, B.getInt32(kHashWindow));

    loopBuilder.CreateCondBr(cond, loopHeader, loopEnd);

    iNode->addIncoming(nextI, loopHeader);
    hashNode->addIncoming(newHash, loopHeader);

    return { newHash, loopEnd };
}

PreservedAnalyses AntiTamperingPass::run(Module &M, ModuleAnalysisManager &) {
    bool modified = false;
    LLVMContext &ctx = M.getContext();
    IRBuilder<> builder(ctx);

    // Collect functions
    std::vector<Function*> targets;
    for (Function &F : M) {
        if (!ObfuscatorUtils::shouldSkipFunction(F)) {
            targets.push_back(&F);
        }
    }

    if (targets.empty())
        return PreservedAnalyses::all();

    // Runtime seed: expected hashes are stored XOR-masked with this value so a
    // memory scan cannot recover them, and the mask must also be patched to
    // defeat the check.
    GlobalVariable *seedGV = new GlobalVariable(
        M, builder.getInt64Ty(), false, GlobalValue::PrivateLinkage,
        ConstantInt::get(builder.getInt64Ty(),
                         (uint64_t)ObfuscatorUtils::Random::generateRandomInt()),
        "obf.tamper_seed");

    // ===============================
    // Create a per-function expected hash global so each function's
    // integrity is verified independently.
    // ===============================
    std::vector<GlobalVariable *> expectedHashes;
    for (size_t i = 0; i < targets.size(); ++i) {
        GlobalVariable *gh = new GlobalVariable(
            M,
            builder.getInt32Ty(),
            false,
            GlobalValue::PrivateLinkage,
            builder.getInt32(0),
            "obf.expected_hash." + targets[i]->getName().str());
        expectedHashes.push_back(gh);
    }

    // ===============================
    // Constructor: compute baseline hash for every target function
    // ===============================
    FunctionType *initTy =
        FunctionType::get(Type::getVoidTy(ctx), false);

    Function *initFunc =
        Function::Create(initTy,
                         GlobalValue::InternalLinkage,
                         "obf.tamper_init",
                         &M);

    BasicBlock *currentBlock =
        BasicBlock::Create(ctx, "entry", initFunc);

    for (size_t i = 0; i < targets.size(); ++i) {
        auto [initHash, initEnd] =
            createHashLoop(ctx, builder, initFunc,
                           targets[i], currentBlock);

        IRBuilder<> storeBuilder(initEnd);
        LoadInst *seedLd = storeBuilder.CreateLoad(builder.getInt64Ty(), seedGV, true);
        Value *seed32 = storeBuilder.CreateTrunc(seedLd, builder.getInt32Ty());
        storeBuilder.CreateStore(storeBuilder.CreateXor(initHash, seed32),
                                 expectedHashes[i], true);

        // Chain: each function's hash loop feeds into the next.
        if (i + 1 < targets.size()) {
            currentBlock = BasicBlock::Create(ctx, "init.next", initFunc);
            storeBuilder.CreateBr(currentBlock);
        } else {
            storeBuilder.CreateRetVoid();
        }
    }

    appendToGlobalCtors(M, initFunc, 0);

    // ===============================
    // Runtime checks: each function hashes *itself*
    // ===============================
    Function *trap =
        Intrinsic::getDeclaration(&M, Intrinsic::trap);

    for (size_t i = 0; i < targets.size(); ++i) {
        Function *F = targets[i];
        BasicBlock &entry = F->getEntryBlock();

        // Split the entry block AFTER all static allocas. Splitting before
        // them (getFirstInsertionPt) moves the allocas into 'tamper.cont', a
        // non-entry block — later passes such as control-flow flattening plus
        // reg2mem demotion then produce uses that the alloca does not dominate.
        Instruction *insertPt = nullptr;
        for (Instruction &I : entry) {
            if (isa<PHINode>(&I) || isa<AllocaInst>(&I) || I.isDebugOrPseudoInst())
                continue;
            insertPt = &I;
            break;
        }
        if (!insertPt)
            continue; // degenerate entry; nothing to protect

        // Split entry
        BasicBlock *cont =
            entry.splitBasicBlock(insertPt, "tamper.cont");

        // Remove default branch
        entry.getTerminator()->eraseFromParent();

        // Hash this function's own bytes at runtime
        auto [runtimeHash, endBlock] =
            createHashLoop(ctx, builder, F,
                           F, &entry);

        IRBuilder<> checkBuilder(endBlock);

        Value *stored =
            checkBuilder.CreateLoad(
                builder.getInt32Ty(),
                expectedHashes[i],
                true);

        LoadInst *seedLd =
            checkBuilder.CreateLoad(builder.getInt64Ty(), seedGV, true);
        Value *seed32 = checkBuilder.CreateTrunc(seedLd, builder.getInt32Ty());
        Value *maskedRuntime = checkBuilder.CreateXor(runtimeHash, seed32);
        Value *valid =
            checkBuilder.CreateICmpEQ(maskedRuntime, stored);

        BasicBlock *trapBlock =
            BasicBlock::Create(ctx, "tamper.trap", F);

        IRBuilder<> trapBuilder(trapBlock);
        trapBuilder.CreateCall(trap);
        trapBuilder.CreateUnreachable();

        checkBuilder.CreateCondBr(valid, cont, trapBlock);

        modified = true;
    }

    return modified
           ? PreservedAnalyses::none()
           : PreservedAnalyses::all();
}

// Plugin registration
PassPluginLibraryInfo getAntiTamperingPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION,
        "EnterpriseAntiTampering",
        "1.0",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, ModulePassManager &MPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                    if (Name == "EnterpriseAntiTampering") {
                        MPM.addPass(AntiTamperingPass());
                        return true;
                    }
                    return false;
                });
            PB.registerPipelineStartEPCallback(
                [](ModulePassManager &MPM,
                   OptimizationLevel) {
                    MPM.addPass(AntiTamperingPass());
                });
        }};
}

extern "C" LLVM_ATTRIBUTE_WEAK
::llvm::PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return getAntiTamperingPluginInfo();
}
