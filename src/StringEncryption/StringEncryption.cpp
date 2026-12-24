#include "StringEncryption.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/ADT/SmallVector.h"
#include "../Utils/Crypto.h"
#include "../Utils/Random.h"
#include <functional>
#include <vector>

using namespace llvm;

// Number of bytes in the rolling XOR key
static constexpr unsigned KEY_LENGTH = 8;

PreservedAnalyses StringEncryptionPass::run(Module &M, ModuleAnalysisManager &AM) {
    bool modified = false;
    LLVMContext &ctx = M.getContext();

    struct EncryptedString {
        GlobalVariable *GV;
        ArrayType *arrTy;
        std::array<uint8_t, KEY_LENGTH> key;
    };
    std::vector<EncryptedString> targetStrings;

    // Globals referenced from llvm.global.annotations / llvm.used must never
    // be mutated: encrypting an annotation string breaks annotation codegen
    // ("Undefined temporary symbol .L.str"), and llvm.used members are pinned
    // for a reason.
    SmallPtrSet<GlobalVariable *, 8> pinned;
    auto pinFrom = [&](StringRef name) {
        GlobalVariable *g = M.getGlobalVariable(name);
        if (!g || !g->hasInitializer()) return;
        std::function<void(Constant *)> collect = [&](Constant *c) {
            for (Value *op : c->operand_values()) {
                auto *cc = dyn_cast<Constant>(op);
                if (!cc) continue;
                if (auto *gv = dyn_cast<GlobalVariable>(cc->stripPointerCasts()))
                    pinned.insert(gv);
                collect(cc);
            }
        };
        collect(g->getInitializer());
    };
    pinFrom("llvm.global.annotations");
    pinFrom("llvm.used");
    pinFrom("llvm.compiler.used");

    // Runtime master seed for the per-string keys. Each stored key byte is
    // XORed with one byte of this seed, so the raw keys never appear in the
    // binary; they only materialise inside the decrypt stub at start-up.
    uint64_t seedVal = static_cast<uint64_t>(ObfuscatorUtils::Random::generateRandomInt());
    GlobalVariable *seedGV = new GlobalVariable(
        M, Type::getInt64Ty(ctx), false, GlobalValue::PrivateLinkage,
        ConstantInt::get(Type::getInt64Ty(ctx), seedVal), "obf.str_seed");

    // Iterate through all global variables
    for (GlobalVariable &GV : M.globals()) {
        // Skip metadata, pinned (annotation/used) and initializer-less globals
        if (GV.getName().starts_with("llvm.") || !GV.hasInitializer()) continue;
        if (pinned.contains(&GV)) continue;

        Constant *init = GV.getInitializer();

        // Unwrap single-element aggregate wrappers. Rust emits string bytes as
        // <{ [N x i8] }> struct globals wrapping the ConstantDataArray, so the
        // CDS is one level (or more) below the initializer.
        Constant *inner = init;
        unsigned wrapperDepth = 0;
        while (auto *CA = dyn_cast<ConstantAggregate>(inner)) {
            if (CA->getNumOperands() != 1) break;
            inner = CA->getOperand(0);
            ++wrapperDepth;
        }

        // ConstantDataSequential is the base class for ConstantDataArray (strings)
        auto *CDS = dyn_cast<ConstantDataSequential>(inner);

        // Only target 8-bit integer sequences (character arrays)
        if (!CDS || !CDS->getElementType()->isIntegerTy(8)) continue;

        StringRef data = CDS->getRawDataValues();
        if (data.empty() || data.size() < 4) continue; // Skip very short strings/padding

        // Generate a multi-byte rolling key for this specific string
        std::array<uint8_t, KEY_LENGTH> key;
        for (unsigned k = 0; k < KEY_LENGTH; ++k) {
            key[k] = static_cast<uint8_t>(ObfuscatorUtils::Random::generateRandomIntInRange(1, 255));
        }
        
        // Perform rolling XOR encryption
        std::vector<uint8_t> encrypted;
        for (size_t i = 0; i < data.size(); ++i) {
            encrypted.push_back(static_cast<uint8_t>(data[i]) ^ key[i % KEY_LENGTH]);
        }

        // Replace the plaintext with encrypted data, rebuilding any wrapper
        // aggregates (Rust <{ [N x i8] }> structs) around the encrypted array.
        Constant *newInner = ConstantDataArray::get(ctx, encrypted);
        if (wrapperDepth == 0) {
            GV.setInitializer(newInner);
        } else {
            std::function<Constant *(Constant *)> rebuild = [&](Constant *C) -> Constant * {
                if (C == CDS) return newInner;
                if (auto *CA = dyn_cast<ConstantAggregate>(C)) {
                    SmallVector<Constant *, 4> ops;
                    for (Value *op : CA->operands())
                        ops.push_back(rebuild(cast<Constant>(op)));
                    if (auto *ST = dyn_cast<StructType>(C->getType()))
                        return ConstantStruct::get(ST, ops);
                    if (auto *AT = dyn_cast<ArrayType>(C->getType()))
                        return ConstantArray::get(AT, ops);
                }
                return C;
            };
            GV.setInitializer(rebuild(init));
        }
        
        // CRITICAL: Global must be mutable so the decryption stub can write to it
        GV.setConstant(false);

        targetStrings.push_back({&GV, cast<ArrayType>(CDS->getType()), key});
        modified = true;
    }

    if (!modified) return PreservedAnalyses::all();

    // Create a decryption function that runs at program startup
    FunctionType *funcType = FunctionType::get(Type::getVoidTy(ctx), false);
    Function *decryptFunc = Function::Create(funcType, GlobalValue::InternalLinkage, "obf.decrypt_strings", &M);
    
    // Prevent the optimizer from removing this logic
    decryptFunc->addFnAttr(Attribute::NoInline);
    decryptFunc->addFnAttr(Attribute::OptimizeNone);

    BasicBlock *entryBlock = BasicBlock::Create(ctx, "entry", decryptFunc);
    IRBuilder<> builder(entryBlock);

    for (size_t i = 0; i < targetStrings.size(); ++i) {
        GlobalVariable *GV = targetStrings[i].GV;
        ArrayType *arrTy = targetStrings[i].arrTy;
        const auto &key = targetStrings[i].key;

        uint64_t arrSize = arrTy->getNumElements();

        // Derive the runtime key bytes from the master seed (volatile load so
        // nothing can be folded away).
        LoadInst *seedLd = builder.CreateLoad(builder.getInt64Ty(), seedGV, true, "str.seed");

        // Decrypt the string in-place using the rolling key. The byte array
        // sits at offset 0 of the global (any single-element wrappers keep it
        // at the start), so a plain i8 GEP with a single byte index reaches
        // every element regardless of wrapper structs.
        for (uint64_t j = 0; j < arrSize; ++j) {
            unsigned kb = static_cast<unsigned>(j % KEY_LENGTH);
            // Key byte as stored: raw key XOR the corresponding seed byte.
            uint8_t storedK = static_cast<uint8_t>(
                key[kb] ^ ((seedVal >> (kb * 8)) & 0xff));
            Value *sh = builder.CreateLShr(seedLd, builder.getInt64(kb * 8),
                                           "str.seed.sh");
            Value *k = builder.CreateTrunc(sh, builder.getInt8Ty(), "str.kb");
            k = builder.CreateXor(k, builder.getInt8(storedK), "str.key");

            Value *gep = builder.CreateInBoundsGEP(
                builder.getInt8Ty(), GV, builder.getInt64(j));

            // CRITICAL FIX: Make the load and store VOLATILE (the 'true' argument).
            // This stops LLVM's GlobalOpt from statically evaluating our decryption routine!
            LoadInst *load = builder.CreateLoad(builder.getInt8Ty(), gep, true);
            Value *xorVal = builder.CreateXor(load, k);
            builder.CreateStore(xorVal, gep, true);
        }
    }
    
    builder.CreateRetVoid();
    
    // Append to global constructors to ensure it runs before main()
    appendToGlobalCtors(M, decryptFunc, 0);

    return PreservedAnalyses::none();
}

PassPluginLibraryInfo getStringEncryptionPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION, "EnterpriseStringEncryption", "1.0",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, ModulePassManager &MPM, ArrayRef<PassBuilder::PipelineElement>) {
                    if (Name == "EnterpriseStringEncryption") {
                        MPM.addPass(StringEncryptionPass());
                        return true;
                    }
                    return false;
                });
            
            // Run at the beginning of the pipeline to guarantee we catch the string
            // before standard optimizations inline or fold it.
            PB.registerPipelineStartEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel Level) {
                    MPM.addPass(StringEncryptionPass());
                });
        }};
}

extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return getStringEncryptionPluginInfo();
}
