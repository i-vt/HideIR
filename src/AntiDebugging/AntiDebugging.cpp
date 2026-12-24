#include "../Utils/ObfUtils.h"
#include "AntiDebugging.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "llvm/TargetParser/Triple.h"
#include "../Utils/Random.h"
#include <string>
#include <vector>
#include <cstdlib>

using namespace llvm;

PreservedAnalyses AntiDebuggingPass::run(Module &M, ModuleAnalysisManager &AM) {
    bool modified = false;
    LLVMContext &ctx = M.getContext();
    IRBuilder<> builder(ctx);

    // ==========================================
    // FEATURE 1: OS-Aware Debugger API Trap
    // ==========================================
    FunctionType *funcType = FunctionType::get(Type::getVoidTy(ctx), false);
    Function *antiDebugFunc = Function::Create(funcType, GlobalValue::InternalLinkage, "obf.anti_debug_init", &M);
    antiDebugFunc->addFnAttr(Attribute::NoInline);
    antiDebugFunc->addFnAttr(Attribute::OptimizeNone);

    BasicBlock *entryBlock = BasicBlock::Create(ctx, "entry", antiDebugFunc);
    BasicBlock *trapBlock = BasicBlock::Create(ctx, "trap", antiDebugFunc);
    BasicBlock *retBlock = BasicBlock::Create(ctx, "ret", antiDebugFunc);

    // Trap Block: Crash the program if a debugger is attached
    builder.SetInsertPoint(trapBlock);
    Function *trapIntrinsic = Intrinsic::getDeclaration(&M, Intrinsic::trap);
    builder.CreateCall(trapIntrinsic);
    builder.CreateUnreachable();

    // Ret Block: Normal execution continues
    builder.SetInsertPoint(retBlock);
    builder.CreateRetVoid();

    builder.SetInsertPoint(entryBlock);
    Triple targetTriple(M.getTargetTriple());

    // Extra checks (Linux x86 only): /proc TracerPid always; the CPUID
    // The hypervisor-bit trap runs only when HIDEIR_VM_DETECT=1. Most
    // production and CI systems run on VMs, so VM detection is an explicit
    // opt-in.
    bool wantVmDetect = false;
    if (const char *env = std::getenv("HIDEIR_VM_DETECT"))
        wantVmDetect = std::string(env) == "1" || std::string(env) == "true";
    bool extraChecks = targetTriple.isOSLinux() && targetTriple.isX86();

    // Check ORDER (Linux): TracerPid FIRST, then ptrace(TRACEME), then the
    // optional CPUID hypervisor bit. TracerPid must run before TRACEME: a
    // successful TRACEME makes the parent this process's tracer, so
    // /proc/self/status would report TracerPid != 0 immediately afterwards
    // and a TracerPid check placed after TRACEME would always fire.
    BasicBlock *tracerBB = nullptr;   // TracerPid check (Linux)
    BasicBlock *ptraceBB = nullptr;   // TRACEME (all Unix)
    BasicBlock *cpuidBB = nullptr;    // CPUID hypervisor bit (opt-in)
    if (!targetTriple.isOSWindows() && extraChecks)
        tracerBB = BasicBlock::Create(ctx, "tracer", antiDebugFunc);
    if (!targetTriple.isOSWindows())
        ptraceBB = BasicBlock::Create(ctx, "ptrace", antiDebugFunc);
    if (extraChecks && wantVmDetect)
        cpuidBB = BasicBlock::Create(ctx, "hyp", antiDebugFunc);
    BasicBlock *afterPtraceBB = cpuidBB ? (BasicBlock *)cpuidBB : retBlock;

    if (targetTriple.isOSWindows()) {
        // Windows: Call IsDebuggerPresent()
        FunctionType *idpType = FunctionType::get(Type::getInt32Ty(ctx), false);
        FunctionCallee idpFunc = M.getOrInsertFunction("IsDebuggerPresent", idpType);
        Value *ret = builder.CreateCall(idpFunc);
        Value *cmp = builder.CreateICmpNE(ret, builder.getInt32(0));
        builder.CreateCondBr(cmp, trapBlock, retBlock);
    } else if (extraChecks) {
        builder.CreateBr(tracerBB);
    } else {
        builder.CreateBr(ptraceBB);
    }

    // ── Check 1: TracerPid in /proc/self/status (before TRACEME!) ─────────
    if (tracerBB) {
        builder.SetInsertPoint(tracerBB);
        // fd = open("/proc/self/status", O_RDONLY)
        FunctionType *openTy = FunctionType::get(builder.getInt32Ty(),
                                                 {builder.getPtrTy(), builder.getInt32Ty()},
                                                 /*isVarArg=*/true);
        FunctionCallee openFn = M.getOrInsertFunction("open", openTy);
        Value *path = builder.CreateGlobalStringPtr("/proc/self/status", "obf.proc_path");
        Value *fd = builder.CreateCall(openFn, {path, builder.getInt32(0)});

        Value *openOk = builder.CreateICmpSGE(fd, builder.getInt32(0));
        BasicBlock *readBB = BasicBlock::Create(ctx, "tracer.read", antiDebugFunc);
        // If /proc is unavailable (hardened environments) skip to TRACEME.
        builder.CreateCondBr(openOk, readBB, ptraceBB);

        builder.SetInsertPoint(readBB);
        AllocaInst *buf = builder.CreateAlloca(ArrayType::get(builder.getInt8Ty(), 4096),
                                               nullptr, "tracer.buf");
        FunctionType *readTy = FunctionType::get(builder.getInt64Ty(),
                                                 {builder.getInt32Ty(), builder.getPtrTy(),
                                                  builder.getInt64Ty()}, false);
        FunctionCallee readFn = M.getOrInsertFunction("read", readTy);
        Value *nread = builder.CreateCall(readFn, {fd, buf, builder.getInt64(4095)});

        // NUL-terminate what we read, then strstr for "TracerPid:".
        Value *endIdx = builder.CreateSExt(nread, builder.getInt64Ty());
        Value *endPtr = builder.CreateInBoundsGEP(builder.getInt8Ty(), buf, endIdx);
        builder.CreateStore(builder.getInt8(0), endPtr);

        FunctionType *strstrTy = FunctionType::get(builder.getPtrTy(),
                                                   {builder.getPtrTy(), builder.getPtrTy()}, false);
        FunctionCallee strstrFn = M.getOrInsertFunction("strstr", strstrTy);
        Value *needle = builder.CreateGlobalStringPtr("TracerPid:", "obf.tracer_key");
        Value *hit = builder.CreateCall(strstrFn, {buf, needle});

        Value *found = builder.CreateICmpNE(hit,
                                            ConstantPointerNull::get(builder.getPtrTy()));
        BasicBlock *parseBB = BasicBlock::Create(ctx, "tracer.parse", antiDebugFunc);
        builder.CreateCondBr(found, parseBB, ptraceBB);

        builder.SetInsertPoint(parseBB);
        // atoi parses the digits after "TracerPid:". It skips the tab and spaces.
        Value *pidPtr = builder.CreateInBoundsGEP(builder.getInt8Ty(), hit,
                                                  builder.getInt64(10));
        FunctionType *atoiTy = FunctionType::get(builder.getInt32Ty(),
                                                 {builder.getPtrTy()}, false);
        FunctionCallee atoiFn = M.getOrInsertFunction("atoi", atoiTy);
        Value *pid = builder.CreateCall(atoiFn, {pidPtr});
        FunctionType *closeTy = FunctionType::get(builder.getInt32Ty(),
                                                  {builder.getInt32Ty()}, false);
        FunctionCallee closeFn = M.getOrInsertFunction("close", closeTy);
        builder.CreateCall(closeFn, {fd});
        Value *traced = builder.CreateICmpNE(pid, builder.getInt32(0));
        builder.CreateCondBr(traced, trapBlock, ptraceBB);
    }

    // Check 2: ptrace(TRACEME). This claims the tracing slot so a debugger
    // cannot attach later. The call fails if the process is already traced.
    if (ptraceBB) {
        builder.SetInsertPoint(ptraceBB);
        // On macOS, PT_DENY_ATTACH is 31. On Linux/Solaris, PTRACE_TRACEME is 0.
        int ptrace_request = targetTriple.isMacOSX() ? 31 : 0;

        FunctionType *ptraceType = FunctionType::get(Type::getInt64Ty(ctx), {Type::getInt32Ty(ctx), Type::getInt32Ty(ctx), builder.getPtrTy(), builder.getPtrTy()}, false);
        FunctionCallee ptraceFunc = M.getOrInsertFunction("ptrace", ptraceType);

        Value *args[] = {
            builder.getInt32(ptrace_request),
            builder.getInt32(0),
            ConstantPointerNull::get(builder.getPtrTy()),
            ConstantPointerNull::get(builder.getPtrTy())
        };
        Value *ret = builder.CreateCall(ptraceFunc, args);

        // If ptrace returns -1, we are already being traced
        Value *cmp = builder.CreateICmpEQ(ret, builder.getInt64(-1));
        builder.CreateCondBr(cmp, trapBlock, afterPtraceBB);
    }

    // ── Check 3: CPUID leaf 1 ECX bit 31 (hypervisor present) ──────────
    if (cpuidBB) {
        builder.SetInsertPoint(cpuidBB);
        // push %rbx; mov $1,%eax; cpuid; mov %ecx,%eax; pop %rbx
        FunctionType *cpuidTy = FunctionType::get(Type::getInt32Ty(ctx), false);
        InlineAsm *cpuidAsm = InlineAsm::get(
            cpuidTy,
            "pushq %rbx\n\tmovl $$1, %eax\n\tcpuid\n\tmovl %ecx, %eax\n\tpopq %rbx",
            "={eax},~{flags}",
            /*hasSideEffects=*/true);
        Value *ecx = builder.CreateCall(cpuidAsm);
        Value *hypBit = builder.CreateAnd(ecx, builder.getInt32(0x80000000u));
        Value *isHyp = builder.CreateICmpNE(hypBit, builder.getInt32(0));
        builder.CreateCondBr(isHyp, trapBlock, retBlock);
    }

    // Append to global constructors to run before main()
    appendToGlobalCtors(M, antiDebugFunc, 0);
    modified = true;

    // ==========================================
    // FEATURE 2: Cross-Platform Timing Checks
    // Only inject on architectures where readcyclecounter lowers to a real
    // instruction (x86 rdtsc, PPC mftb). On ARM/AArch64 and other targets
    // without a cycle counter, LLVM lowers it to constant 0, which would
    // make the check useless or cause false positives.
    // ==========================================
    if (targetTriple.isX86() || targetTriple.isPPC()) {
    Function *cycleCounter = Intrinsic::getDeclaration(&M, Intrinsic::readcyclecounter);
    
    for (Function &F : M) {
        if (ObfuscatorUtils::shouldSkipFunction(F)) continue;

        std::vector<BasicBlock *> blocks;
        for (BasicBlock &BB : F) blocks.push_back(&BB);

        // Injection probability: HIDEIR_TIMING_PROB (default 0.1). Kept low
        // deliberately: a single block doing heavy STRAIGHT-LINE work (no
        // internal back-edge) that exceeds the cycle threshold traps, so
        // aggressive injection risks false positives on legit hot code.
        double timingProb = 0.1;
        if (const char *env = std::getenv("HIDEIR_TIMING_PROB")) {
            double v = std::atof(env);
            if (v >= 0.0 && v <= 1.0) timingProb = v;
        }
        for (BasicBlock *BB : blocks) {
            // Randomly inject timing traps
            if (timingProb < 1.0 &&
                ObfuscatorUtils::Random::generateRandomIntInRange(0, 10000) / 10000.0 > timingProb) continue;
            
            Instruction *firstInst = &*BB->getFirstInsertionPt();
            Instruction *termInst = BB->getTerminator();
            if (!termInst || firstInst == termInst || isa<PHINode>(firstInst)) continue;

            // Start timer
            builder.SetInsertPoint(firstInst);
            Value *startCycles = builder.CreateCall(cycleCounter);

            // End timer before block exits
            builder.SetInsertPoint(termInst);
            Value *endCycles = builder.CreateCall(cycleCounter);
            
            Value *diff = builder.CreateSub(endCycles, startCycles);
            
            // 0xFFFFFFF CPU cycles is roughly a fraction of a second.
            // A human manually stepping through assembly in GDB will trigger this easily.
            Value *isStepping = builder.CreateICmpUGT(diff, builder.getInt64(0xFFFFFFF));

            BasicBlock *timeTrapBB = BasicBlock::Create(ctx, "time_trap", &F);
            BasicBlock *timeContBB = BB->splitBasicBlock(termInst, "time_cont");
            
            IRBuilder<> trapBuilder(timeTrapBB);
            trapBuilder.CreateCall(trapIntrinsic);
            trapBuilder.CreateUnreachable();

            BB->getTerminator()->eraseFromParent();
            IRBuilder<> branchBuilder(BB);
            branchBuilder.CreateCondBr(isStepping, timeTrapBB, timeContBB);
            
            modified = true;
        }
    }
    } // end architecture guard for timing checks

    return modified ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

PassPluginLibraryInfo getAntiDebuggingPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION, "EnterpriseAntiDebugging", "1.0",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, ModulePassManager &MPM, ArrayRef<PassBuilder::PipelineElement>) {
                    if (Name == "EnterpriseAntiDebugging") {
                        MPM.addPass(AntiDebuggingPass());
                        return true;
                    }
                    return false;
                });
            PB.registerPipelineStartEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel Level) {
                    MPM.addPass(AntiDebuggingPass());
                });
        }};
}

extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return getAntiDebuggingPluginInfo();
}
