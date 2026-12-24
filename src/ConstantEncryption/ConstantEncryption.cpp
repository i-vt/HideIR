#include "ConstantEncryption.h"
#include "../Utils/ObfUtils.h"
#include "../Utils/Random.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"

using namespace llvm;

// Cap rewrites per function to bound code growth.
static constexpr unsigned kMaxRewritesPerFunction = 256;

static bool isEligibleOpcode(unsigned op) {
    switch (op) {
    case Instruction::Add: case Instruction::FAdd:
    case Instruction::Sub: case Instruction::FSub:
    case Instruction::Mul: case Instruction::FMul:
    case Instruction::UDiv: case Instruction::SDiv: case Instruction::FDiv:
    case Instruction::URem: case Instruction::SRem: case Instruction::FRem:
    case Instruction::Shl: case Instruction::LShr: case Instruction::AShr:
    case Instruction::And: case Instruction::Or: case Instruction::Xor:
    case Instruction::ICmp:
    case Instruction::Select:
    case Instruction::Call:
    case Instruction::Freeze:
    case Instruction::ZExt: case Instruction::SExt: case Instruction::FPToUI:
    case Instruction::FPToSI: case Instruction::UIToFP: case Instruction::SIToFP:
    case Instruction::Trunc:
        return true;
    default:
        return false;
    }
}

PreservedAnalyses ConstantEncryptionPass::run(Function &F, FunctionAnalysisManager &) {
    if (ObfuscatorUtils::shouldSkipFunction(F))
        return PreservedAnalyses::all();

    Module *M = F.getParent();
    LLVMContext &ctx = M->getContext();

    // Runtime seed global: random at compile time, readable only through a
    // volatile load so the XOR below can never be constant-folded.
    uint64_t seedVal = ObfuscatorUtils::Random::generateRandomInt();
    GlobalVariable *seed = M->getGlobalVariable("obf.const_seed");
    if (!seed) {
        seed = new GlobalVariable(*M, Type::getInt64Ty(ctx), false,
                                  GlobalValue::PrivateLinkage,
                                  ConstantInt::get(Type::getInt64Ty(ctx), seedVal),
                                  "obf.const_seed");
    } else {
        seedVal = cast<ConstantInt>(seed->getInitializer())->getZExtValue();
    }

    std::vector<std::pair<Instruction *, unsigned>> targets;
    unsigned budget = kMaxRewritesPerFunction;
    for (BasicBlock &BB : F) {
        for (Instruction &I : BB) {
            if (budget == 0) break;
            if (!isEligibleOpcode(I.getOpcode())) continue;
            if (auto *CI = dyn_cast<CallInst>(&I))
                if (CI->getIntrinsicID() != Intrinsic::not_intrinsic) continue;
            for (unsigned idx = 0; idx < I.getNumOperands(); ++idx) {
                if (budget == 0) break;
                // Skip the called-function operand of calls.
                if (isa<CallBase>(&I) && idx == I.getNumOperands() - 1 &&
                    !cast<CallBase>(&I)->isArgOperand(&I.getOperandUse(idx)))
                    continue;
                auto *C = dyn_cast<ConstantInt>(I.getOperand(idx));
                if (!C) continue;
                unsigned w = C->getBitWidth();
                if (w != 8 && w != 16 && w != 32 && w != 64 && w != 128) continue;
                targets.push_back({&I, idx});
                --budget;
            }
        }
        if (budget == 0) break;
    }

    if (targets.empty()) return PreservedAnalyses::all();

    IRBuilder<> B(ctx);
    bool modified = false;
    for (auto &[I, idx] : targets) {
        auto *C = cast<ConstantInt>(I->getOperand(idx));
        unsigned w = C->getBitWidth();
        APInt seedTrunc = APInt(w, seedVal); // trunc keeps low bits
        APInt enc = C->getValue() ^ seedTrunc;

        B.SetInsertPoint(I);
        LoadInst *ld = B.CreateLoad(B.getInt64Ty(), seed, true, "cenc.seed");
        // Wider (e.g. i128): zero-extend; narrower: truncate. Matches the
        // low-bit APInt truncation used for the encrypted constant.
        Value *t = (w == 64)
                       ? (Value *)ld
                       : (Value *)B.CreateZExtOrTrunc(ld, IntegerType::get(ctx, w), "cenc.cast");
        Value *real = B.CreateXor(t, ConstantInt::get(ctx, enc), "cenc.val");
        I->setOperand(idx, real);
        modified = true;
    }

    return modified ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

PassPluginLibraryInfo getConstantEncryptionPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION, "EnterpriseConstantEncryption", "1.0",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, FunctionPassManager &FPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                    if (Name == "EnterpriseConstantEncryption") {
                        FPM.addPass(ConstantEncryptionPass());
                        return true;
                    }
                    return false;
                });
            PB.registerOptimizerLastEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel) {
                    FunctionPassManager FPM;
                    FPM.addPass(ConstantEncryptionPass());
                    MPM.addPass(createModuleToFunctionPassAdaptor(std::move(FPM)));
                });
        }};
}

extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return getConstantEncryptionPluginInfo();
}
