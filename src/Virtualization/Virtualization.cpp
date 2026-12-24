#include "Virtualization.h"
#include "../Utils/ObfUtils.h"
#include "../Utils/Random.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include <cstdlib>
#include <functional>
#include <map>
#include <vector>

using namespace llvm;

// Opcode encoding: fixed 4 words per instruction [op, dst, a, b].
enum VMOpcodes : uint64_t {
    VM_ADD = 1, VM_SUB, VM_MUL, VM_AND, VM_OR, VM_XOR,
    VM_SHL, VM_LSHR, VM_ASHR, VM_UDIV, VM_SDIV, VM_UREM, VM_SREM,
    VM_NEG, VM_NOT, VM_RET
};

static unsigned getVMMin() {
    if (const char *env = std::getenv("HIDEIR_VM_MIN")) { int v = std::atoi(env); if (v > 0) return (unsigned)v; }
    return 5;
}
static unsigned getVMMax() {
    if (const char *env = std::getenv("HIDEIR_VM_MAX")) { int v = std::atoi(env); if (v > 0) return (unsigned)v; }
    return 40;
}

// Map an LLVM instruction onto a VM opcode. Handles the Neg/Not patterns
// (they are not real LLVM opcodes: Neg == sub 0,a ; Not == xor a,-1).
struct VMOp { unsigned op; bool unary; };
static bool matchVMOp(Instruction &I, VMOp &out) {
    if (auto *BO = dyn_cast<BinaryOperator>(&I)) {
        switch (BO->getOpcode()) {
        case Instruction::Add: out = {VM_ADD, false}; return true;
        case Instruction::Sub:
            if (auto *C0 = dyn_cast<ConstantInt>(BO->getOperand(0)); C0 && C0->isZero()) {
                out = {VM_NEG, true}; return true;
            }
            out = {VM_SUB, false}; return true;
        case Instruction::Mul: out = {VM_MUL, false}; return true;
        case Instruction::And: out = {VM_AND, false}; return true;
        case Instruction::Or:  out = {VM_OR,  false}; return true;
        case Instruction::Xor:
            if (auto *C1 = dyn_cast<ConstantInt>(BO->getOperand(1)); C1 && C1->isMinusOne()) {
                out = {VM_NOT, true}; return true;
            }
            out = {VM_XOR, false}; return true;
        case Instruction::Shl:  out = {VM_SHL,  false}; return true;
        case Instruction::LShr: out = {VM_LSHR, false}; return true;
        case Instruction::AShr: out = {VM_ASHR, false}; return true;
        case Instruction::UDiv: out = {VM_UDIV, false}; return true;
        case Instruction::SDiv: out = {VM_SDIV, false}; return true;
        case Instruction::URem: out = {VM_UREM, false}; return true;
        case Instruction::SRem: out = {VM_SREM, false}; return true;
        default: return false;
        }
    }
    return false;
}

static bool isEligible(Function &F) {
    if (ObfuscatorUtils::shouldSkipFunction(F)) return false;
    if (F.hasFnAttribute(Attribute::OptimizeNone)) return false;
    if (F.size() != 1) return false;
    BasicBlock &BB = F.getEntryBlock();
    for (Argument &A : F.args())
        if (!A.getType()->isIntegerTy(64)) return false;
    if (!F.getReturnType()->isVoidTy() && !F.getReturnType()->isIntegerTy(64))
        return false;
    unsigned count = 0;
    for (Instruction &I : BB) {
        ++count;
        if (isa<PHINode>(&I) || isa<LoadInst>(&I) || isa<StoreInst>(&I) ||
            isa<GetElementPtrInst>(&I) || isa<AllocaInst>(&I) || isa<CallBase>(&I) ||
            isa<InsertValueInst>(&I) || isa<ExtractValueInst>(&I) || isa<FreezeInst>(&I) ||
            isa<CmpInst>(&I)) // v1: no comparisons
            return false;
        if (!I.getType()->isVoidTy() && !I.getType()->isIntegerTy(64))
            return false;
        if (I.getType()->isIntegerTy(64)) {
            VMOp vmop;
            if (!matchVMOp(I, vmop)) return false;
        }
    }
    if (count < getVMMin() || count > getVMMax()) return false;
    for (Instruction &I : BB)
        for (Value *V : I.operands())
            if (auto *CI = dyn_cast<ConstantInt>(V))
                if (!CI->getValue().isIntN(63)) return false;
    return true;
}

PreservedAnalyses VirtualizationPass::run(Function &F, FunctionAnalysisManager &) {
    if (!isEligible(F)) return PreservedAnalyses::all();

    Module *M = F.getParent();
    LLVMContext &ctx = M->getContext();
    BasicBlock &oldBB = F.getEntryBlock();

    // Slot assignment. Slot 0 = constant 0, slot 1 = constant -1.
    std::map<Value *, unsigned> slotOf;
    std::map<ConstantInt *, unsigned> constSlot;
    unsigned nextSlot = 2;

    auto slotForConst = [&](ConstantInt *CI) -> unsigned {
        if (CI->isZero()) return 0;
        if (CI->isMinusOne()) return 1;
        auto it = constSlot.find(CI);
        if (it != constSlot.end()) return it->second;
        unsigned s = nextSlot++;
        constSlot[CI] = s;
        return s;
    };
    auto slotForValue = [&](Value *V) -> unsigned {
        if (auto *CI = dyn_cast<ConstantInt>(V)) return slotForConst(CI);
        return slotOf[V];
    };

    for (Argument &A : F.args()) slotOf[&A] = nextSlot++;

    std::vector<Instruction *> body;
    ReturnInst *retInst = nullptr;
    for (Instruction &I : oldBB) {
        if (auto *RI = dyn_cast<ReturnInst>(&I)) { retInst = RI; continue; }
        slotOf[&I] = nextSlot++;
        body.push_back(&I);
    }

    // Encode bytecode.
    std::vector<uint64_t> code;
    auto emit = [&](uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
        code.insert(code.end(), {a, b, c, d});
    };
    for (Instruction *I : body) {
        VMOp vmop;
        if (!matchVMOp(*I, vmop)) return PreservedAnalyses::all();
        emit(vmop.op, slotOf[I], slotForValue(I->getOperand(0)),
             slotForValue(I->getOperand(1)));
    }
    if (retInst && retInst->getReturnValue())
        emit(VM_RET, slotForValue(retInst->getReturnValue()), 0, 0);
    else
        emit(VM_RET, 0, 0, 0);

    unsigned numSlots = nextSlot;
    uint64_t xorKey = (uint64_t)ObfuscatorUtils::Random::generateRandomIntInRange(
        1, 0x7FFFFFFFFFFFFFFFULL);

    // Bytecode lives in a private (XOR-encoded) global.
    std::vector<Constant *> words;
    for (uint64_t w : code)
        words.push_back(ConstantInt::get(Type::getInt64Ty(ctx), w ^ xorKey));
    auto *codeArrayTy = ArrayType::get(Type::getInt64Ty(ctx), code.size());
    auto *codeInit = ConstantArray::get(codeArrayTy, words);
    GlobalVariable *codeGV = new GlobalVariable(
        *M, codeArrayTy, true, GlobalValue::PrivateLinkage, codeInit,
        "obf.vm_code." + F.getName().str());

    auto *slotsTy = ArrayType::get(Type::getInt64Ty(ctx), numSlots);

    // Tear down the old body and build the interpreter in a fresh entry.
    for (Instruction &I : make_early_inc_range(oldBB))
        I.dropAllReferences();
    for (Instruction &I : make_early_inc_range(oldBB))
        I.eraseFromParent();
    oldBB.eraseFromParent();

    BasicBlock *entry = BasicBlock::Create(ctx, "vm.entry", &F);
    BasicBlock *loopBB = BasicBlock::Create(ctx, "vm.loop", &F);
    BasicBlock *trapBB = BasicBlock::Create(ctx, "vm.trap", &F);
    IRBuilder<>(trapBB).CreateUnreachable();

    IRBuilder<> B(entry);
    AllocaInst *slots = B.CreateAlloca(slotsTy, nullptr, "vm.slots");
    AllocaInst *pcSlot = B.CreateAlloca(B.getInt64Ty(), nullptr, "vm.pc");

    auto slotPtrIdx = [&](IRBuilder<> &Bld, Value *idx) -> Value * {
        return Bld.CreateInBoundsGEP(slotsTy, slots, {Bld.getInt64(0), idx}, "vm.slot.p");
    };
    auto fetch = [&](IRBuilder<> &Bld, Value *idx, const Twine &nm) -> Value * {
        Value *p = Bld.CreateInBoundsGEP(codeArrayTy, codeGV, {Bld.getInt64(0), idx},
                                         nm + ".p");
        Value *w = Bld.CreateLoad(Bld.getInt64Ty(), p, nm + ".w");
        return Bld.CreateXor(w, Bld.getInt64(xorKey), nm);
    };

    B.CreateStore(B.getInt64(0), pcSlot);
    B.CreateStore(B.getInt64(0), slotPtrIdx(B, B.getInt64(0)));
    B.CreateStore(B.getInt64(-1), slotPtrIdx(B, B.getInt64(1)));
    for (Argument &A : F.args())
        B.CreateStore(&A, slotPtrIdx(B, B.getInt64(slotOf[&A])));
    for (auto &[CI, s] : constSlot)
        B.CreateStore(CI, slotPtrIdx(B, B.getInt64(s)));
    B.CreateBr(loopBB);

    // Dispatch loop.
    IRBuilder<> L(loopBB);
    LoadInst *pc = L.CreateLoad(B.getInt64Ty(), pcSlot, "vm.pc.ld");
    Value *opW = fetch(L, pc, "vm.op");
    SwitchInst *sw = L.CreateSwitch(opW, trapBB, 15);

    auto makeHandler = [&](unsigned op, StringRef nm,
                           const std::function<Value *(IRBuilder<> &, Value *, Value *)> &compute,
                           bool isRet) {
        BasicBlock *h = BasicBlock::Create(ctx, "vm.h." + nm, &F);
        IRBuilder<> H(h);
        Value *pc1 = H.CreateAdd(pc, H.getInt64(1));
        if (isRet) {
            Value *dstW = fetch(H, pc1, "vm.r");
            Value *rv = H.CreateLoad(H.getInt64Ty(), slotPtrIdx(H, dstW), "vm.r.ld");
            if (F.getReturnType()->isVoidTy())
                H.CreateRetVoid();
            else
                H.CreateRet(rv);
            sw->addCase(ConstantInt::get(H.getInt64Ty(), op), h);
            return;
        }
        Value *aW = fetch(H, H.CreateAdd(pc, H.getInt64(2)), "vm.a");
        Value *bW = fetch(H, H.CreateAdd(pc, H.getInt64(3)), "vm.b");
        Value *a = H.CreateLoad(H.getInt64Ty(), slotPtrIdx(H, aW), "vm.a.ld");
        Value *b = H.CreateLoad(H.getInt64Ty(), slotPtrIdx(H, bW), "vm.b.ld");
        Value *r = compute(H, a, b);
        Value *dstW = fetch(H, pc1, "vm.d");
        H.CreateStore(r, slotPtrIdx(H, dstW));
        H.CreateStore(H.CreateAdd(pc, H.getInt64(4)), pcSlot);
        H.CreateBr(loopBB);
        sw->addCase(ConstantInt::get(H.getInt64Ty(), op), h);
    };

    makeHandler(VM_ADD, "add", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateAdd(a, b); }, false);
    makeHandler(VM_SUB, "sub", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateSub(a, b); }, false);
    makeHandler(VM_MUL, "mul", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateMul(a, b); }, false);
    makeHandler(VM_AND, "and", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateAnd(a, b); }, false);
    makeHandler(VM_OR,  "or",  [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateOr(a, b); }, false);
    makeHandler(VM_XOR, "xor", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateXor(a, b); }, false);
    makeHandler(VM_SHL,  "shl",  [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateShl(a, H.CreateAnd(b, H.getInt64(63))); }, false);
    makeHandler(VM_LSHR, "lshr", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateLShr(a, H.CreateAnd(b, H.getInt64(63))); }, false);
    makeHandler(VM_ASHR, "ashr", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateAShr(a, H.CreateAnd(b, H.getInt64(63))); }, false);
    makeHandler(VM_UDIV, "udiv", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateUDiv(a, b); }, false);
    makeHandler(VM_SDIV, "sdiv", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateSDiv(a, b); }, false);
    makeHandler(VM_UREM, "urem", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateURem(a, b); }, false);
    makeHandler(VM_SREM, "srem", [](IRBuilder<> &H, Value *a, Value *b) { return H.CreateSRem(a, b); }, false);
    makeHandler(VM_NEG, "neg", [](IRBuilder<> &H, Value *a, Value *) { return H.CreateSub(H.getInt64(0), a); }, false);
    makeHandler(VM_NOT, "not", [](IRBuilder<> &H, Value *a, Value *) { return H.CreateXor(a, H.getInt64(-1)); }, false);
    makeHandler(VM_RET, "ret", [](IRBuilder<> &, Value *, Value *) -> Value * { return nullptr; }, true);

    return PreservedAnalyses::none();
}

PassPluginLibraryInfo getVirtualizationPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION, "EnterpriseVirtualization", "1.0",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, FunctionPassManager &FPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                    if (Name == "EnterpriseVirtualization") {
                        FPM.addPass(VirtualizationPass());
                        return true;
                    }
                    return false;
                });
            PB.registerOptimizerLastEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel) {
                    FunctionPassManager FPM;
                    FPM.addPass(VirtualizationPass());
                    MPM.addPass(createModuleToFunctionPassAdaptor(std::move(FPM)));
                });
        }};
}

extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return getVirtualizationPluginInfo();
}
