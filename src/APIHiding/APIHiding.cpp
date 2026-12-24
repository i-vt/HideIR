#include "../Utils/ObfUtils.h"
#include "APIHiding.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/TargetParser/Triple.h"
#include <iterator>
#include <vector>

using namespace llvm;

PreservedAnalyses APIHidingPass::run(Module &M, ModuleAnalysisManager &AM) {
    bool modified = false;
    LLVMContext &ctx = M.getContext();
    IRBuilder<> builder(ctx);
    Triple targetTriple(M.getTargetTriple());

    // Step 1: Declare OS-specific dynamic loading functions
    FunctionCallee resolveFunc;
    if (targetTriple.isOSWindows()) {
        FunctionType *loadLibTy = FunctionType::get(builder.getPtrTy(), {builder.getPtrTy()}, false);
        FunctionCallee loadLib = M.getOrInsertFunction("LoadLibraryA", loadLibTy);
        
        FunctionType *getProcTy = FunctionType::get(builder.getPtrTy(), {builder.getPtrTy(), builder.getPtrTy()}, false);
        resolveFunc = M.getOrInsertFunction("GetProcAddress", getProcTy);
    } else {
        // Unix (Linux/Mac/Solaris): dlsym(void* handle, const char* symbol)
        FunctionType *dlsymTy = FunctionType::get(builder.getPtrTy(), {builder.getPtrTy(), builder.getPtrTy()}, false);
        resolveFunc = M.getOrInsertFunction("dlsym", dlsymTy);
    }

    std::vector<CallInst *> targetCalls;

    for (Function &F : M) {
        if (ObfuscatorUtils::shouldSkipFunction(F)) continue;

        for (BasicBlock &BB : F) {
            for (Instruction &I : BB) {
                if (auto *callInst = dyn_cast<CallInst>(&I)) {
                    Function *callee = callInst->getCalledFunction();
                    
                    // Only target direct calls to external, non-intrinsic functions
                    if (callee && callee->isDeclaration() && !callee->isIntrinsic() && 
                        callee->getName() != "dlsym" && callee->getName() != "GetProcAddress" &&
                        callee->getName() != "LoadLibraryA") {
                        targetCalls.push_back(callInst);
                    }
                }
            }
        }
    }

    // Step 2: Replace direct calls with dynamic resolution
    for (CallInst *CI : targetCalls) {
        Function *callee = CI->getCalledFunction();
        StringRef funcName = callee->getName();
        Function *F = CI->getFunction();

        builder.SetInsertPoint(CI);

        // Create a global string for the function name
        Constant *funcNameStr = builder.CreateGlobalStringPtr(funcName, "obf.api." + funcName.str());

        Value *resolvedPtr = nullptr;
        if (targetTriple.isOSWindows()) {
            // GetProcAddress(GetModuleHandleA(NULL), "funcName")
            FunctionType *getModTy = FunctionType::get(builder.getPtrTy(), {builder.getPtrTy()}, false);
            FunctionCallee getMod = M.getOrInsertFunction("GetModuleHandleA", getModTy);
            Value *hModule = builder.CreateCall(getMod, {ConstantPointerNull::get(builder.getPtrTy())});
            resolvedPtr = builder.CreateCall(resolveFunc, {hModule, funcNameStr});
        } else {
            // dlsym(RTLD_DEFAULT, "funcName")
            // RTLD_DEFAULT is usually 0 on Linux/Solaris, and -2 on macOS
            intptr_t rtld_default_val = targetTriple.isMacOSX() ? -2 : 0;
            // FIXED: Changed getIntToPtr to CreateIntToPtr
            Value *handle = builder.CreateIntToPtr(builder.getInt64(rtld_default_val), builder.getPtrTy());
            resolvedPtr = builder.CreateCall(resolveFunc, {handle, funcNameStr});
        }

        FunctionType *calleeType = callee->getFunctionType();
        std::vector<Value *> args(CI->args().begin(), CI->args().end());

        // Symbols defined in the main executable itself (e.g. Rust's
        // __rust_alloc) are not visible to dlsym(RTLD_DEFAULT) unless the
        // binary is linked with -rdynamic. Fall back to the direct call when
        // resolution fails at runtime instead of jumping through a null
        // pointer.
        Value *isNull = builder.CreateICmpEQ(
            resolvedPtr, ConstantPointerNull::get(PointerType::getUnqual(ctx)));

        BasicBlock *origBB = CI->getParent();
        // contBB := [CI, ...rest]; origBB gets an unconditional branch.
        BasicBlock *contBB = origBB->splitBasicBlock(CI->getIterator(), "api.cont");
        origBB->getTerminator()->eraseFromParent();

        // Indirect (resolved) call lives in contBB; if resolution failed we
        // branch around it to a direct-call block instead.
        builder.SetInsertPoint(CI);
        CallInst *indirectCall = builder.CreateCall(calleeType, resolvedPtr, args);

        // mergeBB := everything after the call site, fed by both paths.
        BasicBlock *mergeBB = contBB->splitBasicBlock(
            std::next(indirectCall->getIterator()), "api.merge");

        BasicBlock *directBB = BasicBlock::Create(ctx, "api.direct", F, contBB);
        IRBuilder<> directBuilder(directBB);
        CallInst *directCall = directBuilder.CreateCall(callee, args);
        directBuilder.CreateBr(mergeBB);

        IRBuilder<> origBuilder(origBB);
        origBuilder.CreateCondBr(isNull, directBB, contBB);

        if (!CI->getType()->isVoidTy()) {
            IRBuilder<> mergeBuilder(&*mergeBB->getFirstInsertionPt());
            PHINode *result = mergeBuilder.CreatePHI(CI->getType(), 2);
            result->addIncoming(indirectCall, contBB);
            result->addIncoming(directCall, directBB);
            CI->replaceAllUsesWith(result);
        }
        CI->eraseFromParent();
        modified = true;
    }

    return modified ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

PassPluginLibraryInfo getAPIHidingPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION, "EnterpriseAPIHiding", "1.0",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, ModulePassManager &MPM, ArrayRef<PassBuilder::PipelineElement>) {
                    if (Name == "EnterpriseAPIHiding") {
                        MPM.addPass(APIHidingPass());
                        return true;
                    }
                    return false;
                });
            PB.registerPipelineStartEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel Level) {
                    MPM.addPass(APIHidingPass());
                });
        }};
}

extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return getAPIHidingPluginInfo();
}
