// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Utils.h"

#include "AutoRTFM/Constants.h"
#include "BasicTypes.h"
#include "Diagnostics.h"
#include "ImportedFunctions.h"
#include "ModeStackWalker.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Analysis/MemoryBuiltins.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"

#include "Diagnostics.h"
#include "llvm/IR/IntrinsicsAArch64.h"
#include "llvm/IR/IntrinsicsX86.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/ProfileData/InstrProf.h"

namespace llvm::AutoRTFM {

autortfm_mode GetStampedMode(const Function& Fn)
{
	if (Attribute A = Fn.getFnAttribute(llvm::Attribute::AutoRTFM); A.isValid()) {
		return static_cast<autortfm_mode>(A.getValueAsInt());
	}
	return autortfm_mode_enable;
}

void SetMode(Function& Fn, autortfm_mode Mode)
{
	Fn.removeFnAttr(llvm::Attribute::AutoRTFM);
	Fn.addFnAttr(Attribute::get(Fn.getContext(), llvm::Attribute::AutoRTFM, static_cast<uint64_t>(Mode)));
}

bool HasNoSanitize(const Function& Fn)
{
	return Fn.hasFnAttribute(llvm::Attribute::AutoRTFMNoSanitize);
}

void SetNoSanitize(Function& Fn, bool bSet)
{
	if (bSet)
	{
		Fn.addFnAttr(llvm::Attribute::AutoRTFMNoSanitize);
	}
	else
	{
		Fn.removeFnAttr(llvm::Attribute::AutoRTFMNoSanitize);
	}
}

Function* GetCalledFunctionThroughAliases(CallBase* CB)
{
	if (Function* const CalledF = CB->getCalledFunction())
	{
		return CalledF;
	}
	if (auto* const Alias = dyn_cast<GlobalAlias>(CB->getCalledOperand()))
	{
		return dyn_cast<Function>(Alias->getAliasee());
	}
	return nullptr;
}

Value* MakeInstructionMessageString(Instruction& I, const StringRef Message /* = "" */)
{
	std::string Str;
	Str.reserve(128);
	raw_string_ostream SS(Str);
	SS << Message << I.getOpcodeName();

	IRBuilder<> Builder(&I);
	Type* Ptr = PointerType::getUnqual(I.getContext());
	return Builder.CreateBitCast(Builder.CreateGlobalString(Str), Ptr);
}

// Simplifies an MSVC-demangled name by stripping access specifiers,
// calling conventions, return types, and class/struct/enum keywords.
// Example: "public: static class Foo * __cdecl Bar::Get(void)"
//       -> "Bar::Get(void)"
static std::string SimplifyMSVCDemangledName(std::string Name)
{
	StringRef S{Name};

	// Strip leading access specifiers and storage class.
	for (StringRef Prefix : {"public: ", "private: ", "protected: "})
	{
		S.consume_front(Prefix);
	}
	for (StringRef Prefix : {"static ", "virtual "})
	{
		S.consume_front(Prefix);
	}

	// Find calling convention keyword - everything before it (including the
	// keyword) is the return type decoration.  Take the rest as the
	// function signature.
	for (StringRef CC : {"__cdecl ", "__thiscall ", "__stdcall ",
	                      "__fastcall ", "__vectorcall ", "__clrcall "})
	{
		if (size_t Pos = S.find(CC); Pos != StringRef::npos)
		{
			S = S.substr(Pos + CC.size());
			break;
		}
	}

	// Strip "class ", "struct ", "enum " keywords from type names.
	std::string Result;
	Result.reserve(S.size());
	while (!S.empty())
	{
		bool Stripped = false;
		for (StringRef KW : {"class ", "struct ", "enum "})
		{
			if (S.starts_with(KW))
			{
				S = S.substr(KW.size());
				Stripped = true;
				break;
			}
		}
		if (!Stripped)
		{
			Result.push_back(S.front());
			S = S.substr(1);
		}
	}

	return Result;
}

std::optional<std::string> Demangle(StringRef Mangled)
{
	// Strip RTFM prefix.
	Mangled.consume_front(AutoRTFMPrefix);

	if (Mangled.empty())
	{
		return std::string{"<anonymous>"};
	}
	else if (Mangled.starts_with("?"))
	{
		if (char* Demangled = microsoftDemangle(Mangled, /* n_read */ nullptr, /* status */ nullptr))
		{
			std::string Result = SimplifyMSVCDemangledName(Demangled);
			free(Demangled);
			return Result;
		}
	}
	else if (Mangled.starts_with("_Z"))
	{
		if (char* Demangled = itaniumDemangle(Mangled))
		{
			std::string Result{Demangled};
			free(Demangled);
			return Result;
		}
	}
	return std::nullopt;
}

std::string DemangleOrMangled(StringRef Mangled)
{
	std::optional<std::string> Demangled = Demangle(Mangled);
	return Demangled ? *Demangled : std::string{Mangled};
}

bool IsFromAllocationFn(Value* V, GetTLIFn GetTLI)
{
	SmallPtrSet<Value*, 4> Visited;
	SmallVector<Value*, 4> Worklist;

	auto AddWork = [&](Value* const V)
	{
		if (Visited.insert(V).second)
		{
			Worklist.push_back(V);
		}
	};

	AddWork(V);
	do
	{
		V = Worklist.pop_back_val();

		if (isa<AllocaInst>(V))
		{
			// TODO: Instead of using ValueTracking we could actually combine this check with the IsAlloca check?
			return false;
		}
		else if (CastInst* const CI = dyn_cast<CastInst>(V))
		{
			AddWork(CI->getOperand(0));
		}
		else if (PHINode* const PN = dyn_cast<PHINode>(V))
		{
			for (Value* const IncValue : PN->incoming_values())
			{
				AddWork(IncValue);
			}
		}
		else if (SelectInst* const SI = dyn_cast<SelectInst>(V))
		{
			AddWork(SI->getTrueValue());
			AddWork(SI->getFalseValue());
		}
		else if (GetElementPtrInst* const GEP = dyn_cast<GetElementPtrInst>(V))
		{
			AddWork(GEP->getPointerOperand());
		}
		else if (CallBase* const CB = dyn_cast<CallBase>(V))
		{
			// We only need to keep checking if we don't already have an
			// allocation function at this call. We can't just return true
			// here though because we still need to evaluate each branch of
			// a PHI / select to ensure we are all new allocations.
			if (!IsAllocationFn(CB, GetTLI))
			{
				Value* const Returned = CB->getReturnedArgOperand();
				if (Returned)
				{
					AddWork(Returned);
				}
				else
				{
					return false;
				}
			}
		}
		else
		{
			return false;
		}
	} while (!Worklist.empty());

	return true;
}

bool IsAllocationFn(CallBase* const CB, GetTLIFn GetTLI)
{
	if (llvm::isAllocationFn(CB, GetTLI))
	{
		return true;
	}

	// The AllocSize attribute doesn't *technically* mean new memory, but it
	// effectively does in that its only on allocation-like functions in
	// codebases...
	if (CB->hasFnAttr(Attribute::AllocSize))
	{
		return true;
	}

	return false;
}

// Returns the global variable that Ptr addresses, if any. Besides the pointer
// arithmetic getUnderlyingObject follows, this looks through the integer form
// InstrProf uses for runtime counter relocation: inttoptr(ptrtoint(Counter) + Bias).
// The walk is bounded because an unreachable block may hold a cyclic chain.
static const GlobalVariable* GetUnderlyingGlobal(Value* Ptr)
{
	using namespace PatternMatch;
	for (unsigned Depth = 0; Depth < 6; ++Depth)
	{
		Value* const Object = getUnderlyingObject(Ptr);
		Value* Base = nullptr;
		if (!match(Object, m_IntToPtr(m_c_Add(m_PtrToInt(m_Value(Base)), m_Value()))))
		{
			return dyn_cast<GlobalVariable>(Object);
		}
		Ptr = Base;
	}
	return nullptr;
}

bool IsInstrumentationWrite(const Instruction& I, Value* Ptr)
{
	if (I.getMetadata(LLVMContext::MD_nosanitize))
	{
		return true;
	}

	const GlobalVariable* const GV = GetUnderlyingGlobal(Ptr);
	if (!GV)
	{
		return false;
	}

	const StringRef Name = GV->getName();
	return Name.starts_with(getInstrProfCountersVarPrefix()) || Name.starts_with(getInstrProfBitmapVarPrefix());
}

IntrinsicInstWrites WritesForIntrinsicInst(IntrinsicInst& I, GetTLIFn GetTLI)
{
	if (I.doesNotAccessMemory() || I.onlyReadsMemory())
	{
		return DoesNotWrite{};
	}

	if (I.getIntrinsicID() == Intrinsic::memcpy_element_unordered_atomic ||
		I.getIntrinsicID() == Intrinsic::memmove_element_unordered_atomic ||
		I.getIntrinsicID() == Intrinsic::memset_element_unordered_atomic)
	{
		if (IsInstrumentationWrite(I, cast<AnyMemIntrinsic>(&I)->getRawDest()))
		{
			return DoesNotWrite{};
		}

		return DisallowedAtomicWrite{};
	}

	switch (I.getIntrinsicID())
	{
	case Intrinsic::assume:
	case Intrinsic::dbg_assign:
	case Intrinsic::dbg_declare:
	case Intrinsic::dbg_label:
	case Intrinsic::dbg_value:
	case Intrinsic::debugtrap:
	case Intrinsic::experimental_noalias_scope_decl:
	case Intrinsic::fake_use:
	case Intrinsic::invariant_end:
	case Intrinsic::invariant_start:
	case Intrinsic::lifetime_end:
	case Intrinsic::lifetime_start:
	case Intrinsic::prefetch:
	case Intrinsic::stackrestore:
	case Intrinsic::stacksave:
	case Intrinsic::trap:
	case Intrinsic::vacopy:
	case Intrinsic::vaend:
	case Intrinsic::vastart:
	case Intrinsic::X86Intrinsics::x86_sse2_pause:
		return UninterestingWrite::BenignInstruction;
		
	case Intrinsic::AARCH64Intrinsics::aarch64_neon_st1x2:
		// stores two 16-byte registers
		return FixedSizeWrite{/* Pointer */ I.getOperand(2), /* Size */ 16 * 2};
	case Intrinsic::AARCH64Intrinsics::aarch64_neon_st1x3:
		// stores three 16-byte registers
		return FixedSizeWrite{/* Pointer */ I.getOperand(3), /* Size */ 16 * 3};
	case Intrinsic::AARCH64Intrinsics::aarch64_neon_st1x4:
		// stores four 16-byte registers
		return FixedSizeWrite{/* Pointer */ I.getOperand(4), /* Size */ 16 * 4};
	case Intrinsic::AARCH64Intrinsics::aarch64_neon_st2:
		// stores two 16-byte registers de-interleaving
		return FixedSizeWrite{/* Pointer */ I.getOperand(2), /* Size */ 16 * 2};
	case Intrinsic::AARCH64Intrinsics::aarch64_neon_st3:
		// stores three 16-byte registers de-interleaving
		return FixedSizeWrite{/* Pointer */ I.getOperand(3), /* Size */ 16 * 3};
	case Intrinsic::AARCH64Intrinsics::aarch64_neon_st4:
		// stores four 16-byte registers de-interleaving
		return FixedSizeWrite{/* Pointer */ I.getOperand(4), /* Size */ 16 * 4};

	case Intrinsic::AARCH64Intrinsics::aarch64_neon_st2lane:
	case Intrinsic::AARCH64Intrinsics::aarch64_neon_st3lane:
	case Intrinsic::AARCH64Intrinsics::aarch64_neon_st4lane:
		// the lane intrinsics just store one lane so we need to look at the size of the operand
		return UnsupportedWrite{"unsupported NEON instruction"}; // TODO we don't currently have code that uses these
		
	case Intrinsic::masked_store:
	case Intrinsic::X86Intrinsics::x86_avx_maskstore_pd:
	case Intrinsic::X86Intrinsics::x86_avx_maskstore_pd_256:
	case Intrinsic::X86Intrinsics::x86_avx_maskstore_ps:
	case Intrinsic::X86Intrinsics::x86_avx_maskstore_ps_256:
	case Intrinsic::X86Intrinsics::x86_avx2_maskstore_d:
	case Intrinsic::X86Intrinsics::x86_avx2_maskstore_d_256:
	case Intrinsic::X86Intrinsics::x86_avx2_maskstore_q:
	case Intrinsic::X86Intrinsics::x86_avx2_maskstore_q_256: {
		Value* PointerOperand = nullptr;
		Value* ValueOperand = nullptr;
		Value* MaskOperand = nullptr;

		if (I.getIntrinsicID() == Intrinsic::masked_store)
		{
			// <value>, <ptr>, [<alignment>,] <mask>
			if (I.arg_size() != 3 && I.arg_size() != 4)
				return UnsupportedWrite{"unsupported masked store instruction"};
			ValueOperand = I.getArgOperand(0);
			PointerOperand = I.getArgOperand(1);
			MaskOperand = I.getArgOperand(I.arg_size() - 1);
		}
		else
		{
			// The x86 intrinsics take <ptr>, <mask>, <value>.
			if (I.arg_size() != 3)
				return UnsupportedWrite{"unsupported masked store instruction"};
			PointerOperand = I.getArgOperand(0);
			MaskOperand = I.getArgOperand(1);
			ValueOperand = I.getArgOperand(2);
		}

		if (dyn_cast<PointerType>(PointerOperand->getType())->getAddressSpace() != 0)
		{
			return UninterestingWrite::OtherAddressSpace;
		}

		// Skip any stores to function local allocas.
		if (findAllocaForValue(PointerOperand))
		{
			return UninterestingWrite::StackAllocation;
		}

		// Skip any stores to newly allocated memory.
		if (IsFromAllocationFn(PointerOperand, GetTLI))
		{
			return UninterestingWrite::HeapAllocation;
		}

		Module& M = *I.getModule();
		LLVMContext& C = I.getContext();
		uint64_t const PointerSize = M.getDataLayout().getPointerSize();
		IntegerType* const IntPtrTy = IntegerType::get(C, PointerSize * 8);
		IntegerType* const Int1Ty = Type::getInt1Ty(M.getContext());
		
		VectorType* const VectorTypeToWrite = dyn_cast<VectorType>(ValueOperand->getType());
		VectorType* const MaskOperandType = dyn_cast<VectorType>(MaskOperand->getType());
		if (!VectorTypeToWrite || !MaskOperandType)
		{
			return UnsupportedWrite{"masked store argument type is not a vector"};
		}

		ElementCount VectorWidth = VectorTypeToWrite->getElementCount();
		uint32_t VectorElementSizeInBits = M.getDataLayout().getTypeSizeInBits(VectorTypeToWrite->getElementType()).getFixedValue();

		if (VectorElementSizeInBits > PointerSize * 8)
		{
			return UnsupportedWrite{"vector element size exceeds target pointer size"};
		}

		PointerType* const PtrTy = PointerType::getUnqual(C);
		
		IRBuilder<> Builder(&I);
		Value* const RawPointer = Builder.CreateBitCast(PointerOperand, PtrTy);

		Value* MaskAsVecInt1 = MaskOperand;
		if (unsigned N = MaskOperandType->getScalarSizeInBits(); N > 1)
		{
			// Mask is a vector of iN, where N > 1.
			// The mask only uses the MSB of each vector element.
			// Bitshift the vector to the right and truncate to a vector of i1.
			Type* const MaskElementType = MaskOperandType->getElementType();
			Value* const VecNm1 = ConstantVector::getSplat(VectorWidth, ConstantInt::get(MaskElementType, N - 1));
			Value* const Shift = Builder.CreateLShr(MaskOperand, VecNm1);
			Value* const Trunc = Builder.CreateTrunc(Shift, VectorType::get(Int1Ty, VectorWidth));
			MaskAsVecInt1 = Trunc;
		}

		// first convert, ie <N x i1> to iN
		Value* const MaskPacked = Builder.CreateBitCast(MaskAsVecInt1, IntegerType::get(C, VectorWidth.getFixedValue()));

		// then zero extend to i64
		Value* const MaskPackedInt = Builder.CreateZExt(MaskPacked, IntPtrTy);

		return MaskedWrite
		{
			/* Pointer */ RawPointer,
			/* Mask */ MaskPackedInt,
			/* NumMaskBits */ Builder.getIntN(32, VectorWidth.getFixedValue()),
			/* ValueSizeBytes */ Builder.getIntN(32, VectorElementSizeInBits/8),
		};
	}

	case Intrinsic::AARCH64Intrinsics::aarch64_stxr:
	case Intrinsic::AARCH64Intrinsics::aarch64_stlxr:
	case Intrinsic::AARCH64Intrinsics::aarch64_stxp:
	case Intrinsic::AARCH64Intrinsics::aarch64_stlxp:
		return DisallowedAtomicWrite{};

	default:
		return UnsupportedWrite{"unsupported intrinsic"};
	}
}

SmallVector<CallBase*, 8> GetDirectCallers(Function& F)
{
    SmallVector<CallBase*, 8> Result;
    for (User* const U : F.users())
    {
        if (auto* CB = dyn_cast<CallBase>(U))
        {
            if (CB->getCalledFunction() == &F)
            {
                Result.push_back(CB);
            }
        }
    }
    return Result;
}

void DebugDumpTaggedFunctions(Module& M, StringRef Label, bool bStrip)
{
    Function* DebugDumpF = M.getFunction(ImportedFunctions::Names::DebugDumpIR);
    if (!DebugDumpF)
    {
        return;
    }

    SmallVector<CallBase*, 8> Callers = GetDirectCallers(*DebugDumpF);

    // Collect the set of functions that contain the debug dump call.
    SmallPtrSet<Function*, 4> TaggedFunctions;
    for (CallBase* CB : Callers)
    {
        TaggedFunctions.insert(CB->getFunction());
    }

    for (Function* F : TaggedFunctions)
    {
        errs() << "\n; === autortfm_debug_dump_ir [" << Label << "] === "
               << F->getName()
               << " (mode=" << autortfm_mode_to_string(GetStampedMode(*F)) << ")"
               << " ===\n";
        F->print(errs());
        errs() << "; === end ===\n\n";
    }

    if (bStrip)
    {
        for (CallBase* CB : Callers)
        {
            CB->eraseFromParent();
        }
        if (DebugDumpF->use_empty())
        {
            DebugDumpF->eraseFromParent();
        }
    }
}

DenseSet<BasicBlock*> ComputeOpenOnlyBlocks(Function& F, DominatorTree& DT)
{
    if (F.isDeclaration())
    {
        return {};
    }

    // Track predicates whose result is known in closed code.
    // ClosedWhenTrue predicates fold to true, so their false branch is open-only.
    // OpenWhenTrue predicates fold to false, so their true branch is open-only.
    enum class Polarity { ClosedWhenTrue, OpenWhenTrue };
    DenseMap<Value*, Polarity> KnownPredicates;

    // Seed the analysis with autortfm_is_closed() and constant status queries.
    Function* IsClosedF = F.getParent()->getFunction(ImportedFunctions::Names::IsClosed);
    Function* IsContextStatusF = F.getParent()->getFunction(ImportedFunctions::Names::IsContextStatus);
    if (!IsClosedF && !IsContextStatusF)
    {
        return {};
    }

    // A query that reached F by being inlined out of an open, internal or
    // disabled callee is not a closed-context guard.
    std::optional<InstructionModeSet> NonEnableRegions;
    auto IsInNonEnableRegion = [&](Instruction& I) -> bool
    {
        if (!NonEnableRegions.has_value())
        {
            NonEnableRegions = ComputeInstructionModes(
                F, *F.getParent(), autortfm_mode_enable,
                {autortfm_mode_open, autortfm_mode_internal, autortfm_mode_disable});
        }
        return NonEnableRegions->Contains(&I);
    };

    SmallVector<Value*, 8> Worklist;
    for (BasicBlock& BB : F)
    {
        for (Instruction& I : BB)
        {
            if (auto* CB = dyn_cast<CallBase>(&I))
            {
                if (IsClosedF && CB->getCalledFunction() == IsClosedF)
                {
                    if (IsInNonEnableRegion(I))
                    {
                        continue;
                    }
                    KnownPredicates[CB] = Polarity::ClosedWhenTrue;
                    Worklist.push_back(CB);
                }
                else if (IsContextStatusF && CB->getCalledFunction() == IsContextStatusF)
                {
                    if (auto* Arg = dyn_cast<ConstantInt>(CB->getArgOperand(0)))
                    {
                        if (IsInNonEnableRegion(I))
                        {
                            continue;
                        }
                        KnownPredicates[CB] = Arg->equalsInt(autortfm_status_on_track)
                            ? Polarity::ClosedWhenTrue
                            : Polarity::OpenWhenTrue;
                        Worklist.push_back(CB);
                    }
                }
            }
        }
    }

    if (Worklist.empty())
    {
        return {};
    }

    // Propagate polarity through boolean operations.
    while (!Worklist.empty())
    {
        Value* V = Worklist.pop_back_val();
        Polarity Pol = KnownPredicates[V];
        Polarity Flipped = (Pol == Polarity::ClosedWhenTrue) ? Polarity::OpenWhenTrue : Polarity::ClosedWhenTrue;

        for (User* U : V->users())
        {
            Polarity NewPol;
            bool Derived = false;

            if (auto* Xor = dyn_cast<BinaryOperator>(U))
            {
                // xor %v, true → flip polarity
                if (Xor->getOpcode() == Instruction::Xor)
                {
                    if (auto* RHS = dyn_cast<ConstantInt>(Xor->getOperand(1)))
                    {
                        if (RHS->isOne())
                        {
                            NewPol = Flipped;
                            Derived = true;
                        }
                    }
                    else if (auto* LHS = dyn_cast<ConstantInt>(Xor->getOperand(0)))
                    {
                        if (LHS->isOne())
                        {
                            NewPol = Flipped;
                            Derived = true;
                        }
                    }
                }
            }
            else if (auto* ICmp = dyn_cast<ICmpInst>(U))
            {
                // icmp eq %v, false  →  flip    (true when %v is false)
                // icmp eq %v, true   →  same    (true when %v is true)
                // icmp ne %v, false  →  same    (true when %v is true)
                // icmp ne %v, true   →  flip    (true when %v is false)
                Value* Other = (ICmp->getOperand(0) == V) ? ICmp->getOperand(1) : ICmp->getOperand(0);
                if (auto* C = dyn_cast<ConstantInt>(Other))
                {
                    bool IsZero = C->isZero();
                    bool IsEq = ICmp->getPredicate() == ICmpInst::ICMP_EQ;
                    // flip when (eq && zero) or (ne && non-zero)
                    NewPol = (IsEq == IsZero) ? Flipped : Pol;
                    Derived = true;
                }
            }
            else if (isa<ZExtInst>(U))
            {
                NewPol = Pol;
                Derived = true;
            }
            else if (isa<TruncInst>(U))
            {
                NewPol = Pol;
                Derived = true;
            }
            else if (isa<SExtInst>(U))
            {
                NewPol = Pol;
                Derived = true;
            }

            if (Derived && !KnownPredicates.count(U))
            {
                KnownPredicates[cast<Value>(U)] = NewPol;
                Worklist.push_back(cast<Value>(U));
            }
        }
    }

    // Identify open-only root blocks: successors of branches on tracked predicates
    // where the branch direction guarantees open context.
    SmallVector<BasicBlock*, 8> OpenOnlyRoots;
    for (auto& [V, Pol] : KnownPredicates)
    {
        for (User* U : V->users())
        {
            auto* BI = dyn_cast<CondBrInst>(U);
            if (!BI)
            {
                continue;
            }
            if (BI->getCondition() != V)
            {
                continue;
            }

            // br i1 %pred, %true_succ, %false_succ
            // ClosedWhenTrue: false_succ is open-only
            // OpenWhenTrue:   true_succ is open-only
            BasicBlock* OpenSucc = (Pol == Polarity::ClosedWhenTrue)
                ? BI->getSuccessor(1)   // false branch
                : BI->getSuccessor(0);  // true branch

            // Only mark as open-only if the successor is EXCLUSIVELY reachable
            // from this branch (unique predecessor). Merge blocks that are also
            // reachable from the closed path are NOT open-only.
            if (OpenSucc->getUniquePredecessor() == BI->getParent())
            {
                OpenOnlyRoots.push_back(OpenSucc);
            }
        }
    }

    // Build the set of open-only blocks: each root and all blocks it dominates.
    DenseSet<BasicBlock*> OpenOnly;
    for (BasicBlock* Root : OpenOnlyRoots)
    {
        // Walk the dominator subtree rooted at Root.
        SmallVector<DomTreeNode*, 16> DTWorklist;
        if (DomTreeNode* RootNode = DT.getNode(Root))
        {
            DTWorklist.push_back(RootNode);
        }
        while (!DTWorklist.empty())
        {
            DomTreeNode* Node = DTWorklist.pop_back_val();
            OpenOnly.insert(Node->getBlock());
            for (DomTreeNode* Child : Node->children())
            {
                DTWorklist.push_back(Child);
            }
        }
    }

    return OpenOnly;
}

bool ValueEqualsThroughPhi(Value* V, Value* Target)
{
    if (V == Target)
    {
        return true;
    }
    if (auto* Phi = dyn_cast<PHINode>(V))
    {
        return llvm::is_contained(Phi->incoming_values(), Target);
    }
    return false;
}


bool FunctionHasBeginModeMarkers(Function& F, Function* BeginModeF)
{
    if (!BeginModeF)
    {
        return false;
    }
    for (User* const U : BeginModeF->users())
    {
        if (auto* CB = dyn_cast<CallBase>(U))
        {
            if (CB->getCalledFunction() == BeginModeF && CB->getFunction() == &F)
            {
                return true;
            }
        }
    }
    return false;
}

InstructionModeSet ComputeInstructionModes(
    Function& F, Module& M, autortfm_mode BaseMode,
    ArrayRef<autortfm_mode> TargetModes)
{
    // Declarations have no body to walk, and getEntryBlock() would be UB.
    if (F.isDeclaration())
    {
        return {};
    }

    Function* const BeginModeF = M.getFunction(ImportedFunctions::Names::BeginMode);

    // Fast path: if there are no begin_mode calls in the module, every
    // instruction's effective mode is BaseMode.
    if (!BeginModeF)
    {
        if (llvm::is_contained(TargetModes, BaseMode))
        {
            return {InstructionModeSet::Kind::All, {}};
        }
        return {};
    }

    // Fast path: if this function has no begin_mode calls, every instruction's
    // effective mode is BaseMode.
    if (!FunctionHasBeginModeMarkers(F, BeginModeF))
    {
        if (llvm::is_contained(TargetModes, BaseMode))
        {
            return {InstructionModeSet::Kind::All, {}};
        }
        return {};
    }

    Function* const EndModeF = M.getFunction(ImportedFunctions::Names::EndMode);

    InstructionModeSet Result;
    Result.K = InstructionModeSet::Kind::Partial;

    struct Visitor
    {
        InstructionModeSet& Result;
        autortfm_mode BaseMode;
        ArrayRef<autortfm_mode> TargetModes;

        void OnInstruction(Instruction& I, const ModeStack& Stack)
        {
            autortfm_mode EffectiveMode = Stack.empty() ? BaseMode : Stack.back().Mode;
            if (llvm::is_contained(TargetModes, EffectiveMode))
            {
                Result.Set.insert(&I);
            }
        }
        void OnBeginMode(CallBase*, autortfm_mode, const ModeStack&) {}
        void OnEndMode(CallBase*, autortfm_mode, const ModeStack&) {}
        void OnCall(CallBase*, const ModeStack&) {}
    };

    Visitor V{Result, BaseMode, TargetModes};
    WalkModeStack(F, BeginModeF, EndModeF, V);

    return Result;
}

} // namespace llvm::AutoRTFM

