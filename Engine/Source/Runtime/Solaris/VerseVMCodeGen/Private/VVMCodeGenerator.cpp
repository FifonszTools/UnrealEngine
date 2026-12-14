// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "VVMCodeGenerator.h"

#include "AssetRegistry/PackageReader.h"
#include "AutoRTFM/Defines.h"
#include "HAL/PlatformProperties.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/TVariant.h"
#include "Templates/Casts.h"
#include "Templates/Tuple.h"
#include "ULangUEUtils.h"
#include "UObject/Class.h"
#include "UObject/CoreRedirects.h"
#include "VVMLocationUtil.h"
#include "VVMULangNames.h"
#include "VVMULangUtils.h"
#include "Verse/VersePathRegistry.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/Inline/VVMEnumerationInline.h"
#include "VerseVM/Inline/VVMMapInline.h"
#include "VerseVM/Inline/VVMScopeInline.h"
#include "VerseVM/Inline/VVMShapeInline.h"
#include "VerseVM/VVMAccessor.h"
#include "VerseVM/VVMBytecode.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMDebugger.h"
#include "VerseVM/VVMEngineEnvironment.h"
#include "VerseVM/VVMEnumerator.h"
#include "VerseVM/VVMFloatType.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMInt.h"
#include "VerseVM/VVMIntType.h"
#include "VerseVM/VVMIntrinsics.h"
#include "VerseVM/VVMLocation.h"
#include "VerseVM/VVMLog.h"
#include "VerseVM/VVMMap.h"
#include "VerseVM/VVMMutableArray.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMFunctionReport.h"
#include "VerseVM/VVMProcedure.h"
#include "VerseVM/VVMProgram.h"
#include "VerseVM/VVMTupleType.h"
#include "VerseVM/VVMUnion.h"
#include "VerseVM/VVMUnionVariant.h"
#include "VerseVM/VVMUnionVariantTag.h"
#include "VerseVM/VVMUniqueString.h"
#include "VerseVM/VVMVerse.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/Semantics/AccessLevel.h"
#include "uLang/Semantics/AccessibilityScope.h"
#include "uLang/Semantics/CaptureControlScope.h"
#include "uLang/Semantics/CaptureScope.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticTypes.h"
#include "uLang/Semantics/SemanticUnion.h"
#include "uLang/Semantics/Signature.h"
#include "uLang/Semantics/TypeAlias.h"
#include "uLang/Semantics/TypeVariable.h"

#include <tuple>
#include <type_traits>

// EVerseAccessLevel must stay in sync with uLang::SAccessLevel::EKind (see VVMVerseAccessSpecifier.h).
static_assert(static_cast<int8_t>(uLang::SAccessLevel::EKind::Public) == static_cast<uint8>(EVerseAccessLevel::Public));
static_assert(static_cast<int8_t>(uLang::SAccessLevel::EKind::Internal) == static_cast<uint8>(EVerseAccessLevel::Internal));
static_assert(static_cast<int8_t>(uLang::SAccessLevel::EKind::Protected) == static_cast<uint8>(EVerseAccessLevel::Protected));
static_assert(static_cast<int8_t>(uLang::SAccessLevel::EKind::Private) == static_cast<uint8>(EVerseAccessLevel::Private));
static_assert(static_cast<int8_t>(uLang::SAccessLevel::EKind::Scoped) == static_cast<uint8>(EVerseAccessLevel::Scoped));
static_assert(static_cast<int8_t>(uLang::SAccessLevel::EKind::EpicInternal) == static_cast<uint8>(EVerseAccessLevel::EpicInternal));

namespace Verse
{
AUTORTFM_DISABLE static VUniqueString& ToUniqueString(FAllocationContext Context, const uLang::CUTF8String& Arg)
{
	return VUniqueString::New(Context, FULangConversionUtils::ULangStrToFUtf8StringView(Arg));
}

AUTORTFM_DISABLE static VUniqueString& ToUniqueString(FAllocationContext Context, const uLang::CUTF8StringView Arg)
{
	return VUniqueString::New(Context, FULangConversionUtils::ULangStringViewToFUtf8StringView(Arg));
}

AUTORTFM_DISABLE static VUniqueString& ToUniqueString(FAllocationContext Context, uLang::CSymbol Symbol)
{
	return ToUniqueString(Context, Symbol.AsStringView());
}

static bool CanAccessEpicInternal(const uLang::CScope* Scope)
{
	return Scope != nullptr && Scope->CanAccessEpicInternal();
}

static bool ShouldIncludeInFunctionReport(const uLang::CFunction& Function)
{
	const uLang::CScope* Scope = Function.DefinitionAsLogicalScopeNullable();
	return CVarEnableFunctionReport.GetValueOnAnyThread()
		&& Scope != nullptr
		&& Scope->IsAuthoredByEpic()
		&& !Function.IsBuiltIn();
}

AUTORTFM_DISABLE static uLang::CUTF8String DecoratedName(const uLang::CDefinition& Definition)
{
	using namespace uLang;

	CScope* EnclosingScope = &Definition._EnclosingScope;
	CUTF8String NameStorage;
	const char* Name = Definition.GetName().AsCString();

	const CDefinition::EKind DefinitionKind = Definition.GetKind();
	if (DefinitionKind == CDefinition::EKind::Class)
	{
		if (EnclosingScope->GetKind() == CScope::EKind::Function)
		{
			EnclosingScope = EnclosingScope->GetParentScope();
			Name = Definition._EnclosingScope.GetScopeName().AsCString();
		}
	}
	else if (DefinitionKind == CDefinition::EKind::Function)
	{
		NameStorage = static_cast<const CFunction&>(Definition).GetDecoratedName();
		Name = NameStorage.AsCString();
	}
	return CUTF8String("(%s:)%s", EnclosingScope->GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator).AsCString(), Name);
}

// IR data identifiers preserve the referenced instantiated or overriding definition so their result type is correct.
// Runtime field identity is shared with the base-overridden prototype so use this to normalize before looking up fields, attributes, and symbols.
static const uLang::CDataDefinition& GetBaseOverriddenPrototypeDefinition(const uLang::CExprIdentifierData& Identifier)
{
	return *Identifier._DataDefinition.GetBaseOverriddenDefinition().GetPrototypeDefinition();
}

AUTORTFM_DISABLE static TUtf8StringBuilder<Names::DefaultNameLength> GeneratedDecoratedName(const uLang::CDefinition& Definition, FUtf8StringView DecoratorString)
{
	CUTF8String Path = Definition._EnclosingScope.GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator);

	CUTF8String NameStorage;
	CUTF8StringView Name = Definition.GetName().AsStringView();
	const uLang::CDefinition::EKind DefinitionKind = Definition.GetKind();
	if (DefinitionKind == uLang::CDefinition::EKind::Function)
	{
		NameStorage = static_cast<const uLang::CFunction&>(Definition).GetDecoratedName();
		Name = NameStorage;
	}

	return Names::GetDecoratedName(
		FULangConversionUtils::ULangStrToFUtf8StringView(Path),
		FULangConversionUtils::ULangStrToFUtf8StringView(Name),
		DecoratorString);
}

AUTORTFM_DISABLE static TUtf8StringBuilder<Names::DefaultNameLength> ProcedureDecoratedName(const uLang::CFunction& Function)
{
	return GeneratedDecoratedName(Function, "Procedure");
}

AUTORTFM_DISABLE static TUtf8StringBuilder<Names::DefaultNameLength> NativeProcedureDecoratedName(const uLang::CFunction& NativeProcedure)
{
	// See VNativeProcedure::SetThunk for details on this choice of decorated name.
	V_DIE_UNLESS(NativeProcedure.IsNative());
	return GeneratedDecoratedName(NativeProcedure, VNativeProcedure::DecoratorString);
}

AUTORTFM_DISABLE static TUtf8StringBuilder<Names::DefaultNameLength> ScopeDecoratedName(const uLang::CDefinition& Definition)
{
	return GeneratedDecoratedName(Definition, "Scope");
}

AUTORTFM_DISABLE static TUtf8StringBuilder<Names::DefaultNameLength> ArchetypeDecoratedName(const uLang::CDefinition& Definition)
{
	return GeneratedDecoratedName(Definition, "Archetype");
}

AUTORTFM_DISABLE static TUtf8StringBuilder<Names::DefaultNameLength> ConstructorDecoratedName(const uLang::CDefinition& Definition)
{
	return GeneratedDecoratedName(Definition, "Constructor");
}

AUTORTFM_DISABLE static TUtf8StringBuilder<Names::DefaultNameLength> BlocksDecoratedName(const uLang::CDefinition& Definition)
{
	return GeneratedDecoratedName(Definition, "Blocks");
}

AUTORTFM_DISABLE static CCodeResult GetLiteral(const FVmCodeGeneratorConfig& Config, const uLang::CExpressionBase& IrNode, CSymbolToResult& Env)
{
	if (auto Logic = uLang::AsNullable<uLang::CExprLogic>(&IrNode))
	{
		return Logic->_Value ? VValue(GlobalTrue()) : VValue(GlobalFalse());
	}
	else if (auto Number = uLang::AsNullable<uLang::CExprNumber>(&IrNode))
	{
		return Number->IsFloat() ? VValue(VFloat(Number->GetFloatValue())) : VValue(VInt(Config.Context, Number->GetIntValue()));
	}
	else if (auto String = uLang::AsNullable<uLang::CExprString>(&IrNode))
	{
		return VValue(VArray::New(Config.Context, FULangConversionUtils::ULangStrToFUtf8StringView(String->_String)));
	}
	else if (auto Char = uLang::AsNullable<uLang::CExprChar>(&IrNode))
	{
		return Char->_Type == uLang::CExprChar::EType::UTF8CodeUnit ? VValue::Char(static_cast<uint8>(Char->_CodePoint)) : VValue::Char32(Char->_CodePoint);
	}
	else if (auto Enum = uLang::AsNullable<uLang::CExprEnumLiteral>(&IrNode))
	{
		return Env.Lookup(Enum->_Enumerator);
	}
	else if (auto Variant = uLang::AsNullable<uLang::CExprUnionLiteral>(&IrNode))
	{
		const uLang::CUnionVariant* SemVariant = Variant->_Variant;
		const uLang::CUnionVariant* GeneralizedVariant = SemVariant->_Union->_Generalized->FindVariant(SemVariant->GetName());
		V_DIE_UNLESS(GeneralizedVariant);
		return Env.Lookup(GeneralizedVariant);
	}
	else
	{
		V_DIE("Unhandled literal %s", IrNode.GetErrorDesc().AsCString());
	}
}

// An invocation of a defer block, on the way to an outer jump target.
struct AUTORTFM_DISABLE FDeferThunk
{
	FOpEmitter::FLabel ThunkLabel;
	FRegisterIndex ThunkParam;
	bool bInvoked = false;

	FDeferThunk(FOpEmitter::FLabel Label)
		: ThunkLabel(Label) {}
	FDeferThunk(FOpEmitter::FLabel Label, FRegisterIndex Param)
		: ThunkLabel(Label)
		, ThunkParam(Param) {}
};

struct AUTORTFM_DISABLE FDefer
{
	// The scope exit targets at the point of this defer.
	// Exits across this defer will go to one of these next.
	uLang::TOptional<FDeferThunk> WrappedBreakThunk;
	uLang::TOptional<FDeferThunk> WrappedReturnThunk;
	uLang::TOptional<FDeferThunk> WrappedCancelThunk;

	TFunction<void()> Compile;
};

struct AUTORTFM_DISABLE FForFailLabel
{
	FOpEmitter::FLabel OnFail;
	TOptional<FFailureContextId> Id;
};

struct AUTORTFM_DISABLE FFastFailureContext
{
	FOpEmitter::FLabel OnFail;
	FRegisterIndex LeniencyIndicator;
};

template <typename Op>
AUTORTFM_DISABLE static CCodeResult EmitUnaryOp(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	checkSlow(Arguments.Num() == 1);
	const FRegisterIndex Result = Emitter.AllocateRegister(Location);
	Emitter.EmitOp<Op>(Location, Result, Arguments[0]);
	return Result;
}

template <typename Op>
AUTORTFM_DISABLE static CCodeResult EmitBinaryOp(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	checkSlow(Arguments.Num() == 2);
	const FRegisterIndex Result = Emitter.AllocateRegister(Location);
	Emitter.EmitOp<Op>(Location, Result, Arguments[0], Arguments[1]);
	return Result;
}

AUTORTFM_DISABLE static CCodeResult EmitComparableEqualOp(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	checkSlow(Arguments.Num() == 2);
	const FRegisterIndex Result = Emitter.AllocateRegister(Location);
	Emitter.Move(Location, Result, Arguments[0]);
	Emitter.Move(Location, Result, Arguments[1]);
	return Result;
}

template <typename Op>
AUTORTFM_DISABLE static CCodeResult EmitFastFailBinaryOp(
	FOpEmitter& Emitter,
	FFastFailureContext& Context,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments)
{
	checkSlow(Arguments.Num() == 2);
	const FRegisterIndex Result = Emitter.AllocateRegister(Location);
	Emitter.EmitOp<Op>(Location, Result, Context.LeniencyIndicator, Arguments[0], Arguments[1], Context.OnFail);
	return Result;
}

template <typename Op>
AUTORTFM_DISABLE static CCodeResult EmitFastFailUnaryOp(
	FOpEmitter& Emitter,
	FFastFailureContext& Context,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments)
{
	checkSlow(Arguments.Num() == 1);
	const FRegisterIndex Result = Emitter.AllocateRegister(Location);
	const FRegisterIndex OutLeniencyToken = Emitter.AllocateRegister(Location);
	Emitter.EmitOp<Op>(Location, Result, Context.LeniencyIndicator, Arguments[0], Context.OnFail);
	return Result;
}

AUTORTFM_DISABLE static CCodeResult EmitIntrinsicCall(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics,
	TWriteBarrier<VFunction> VIntrinsics::*Member,
	bool bCalleeYields)
{
	const FRegisterIndex Result = Emitter.AllocateRegister(Location);
	const FConstantIndex FunctionConstant = Emitter.AllocateConstant(*(Intrinsics.*Member).Get());
	Emitter.Call(
		Location,
		Result,
		FunctionConstant,
		TArray<FValueOperand>{MoveTemp(Arguments)},
		TArray<TWriteBarrier<VUniqueString>>{},
		TArray<FValueOperand>{},
		bCalleeYields);
	return Result;
}

AUTORTFM_DISABLE static CCodeResult EmitAbs(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::Abs, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitCeil(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::Ceil, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitFloor(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::Floor, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitBitAnd(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::BitAnd, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitBitOr(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::BitOr, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitBitXor(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::BitXor, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitBitNot(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::BitNot, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitBitShiftLeft(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::BitShiftLeft, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitBitShiftRight(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::BitShiftRight, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitFloatToBits(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::FloatToBits, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitIntBitsToFloat(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::IntBitsToFloat, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitToCharFromInt(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::ToCharFromInt, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitToChar32FromInt(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::ToChar32FromInt, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitToCodeUnitFromChar(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::ToCodeUnitFromChar, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitToCodePointFromChar32(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::ToCodePointFromChar32, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitToAsciiChar32FromChar(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::ToAsciiChar32FromChar, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitToCharsFromChar32(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::ToCharsFromChar32, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitConcatenateMaps(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::ConcatenateMaps, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitRemoveKey(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics&)
{
	checkSlow(Arguments.Num() == 2);
	Emitter.CallRemove(Location, Arguments[0], Arguments[1]);
	return CCodeResult(GlobalFalse());
}

AUTORTFM_DISABLE static CCodeResult EmitWeakMapType(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::WeakMapType, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitFitsInPlayerMap(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::FitsInPlayerMap, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitMakePersistentMap(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::MakePersistentMap, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitMakeSessionVar(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::MakeSessionVar, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitNotifyPersistentMapMutation(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	return EmitIntrinsicCall(Emitter, Location, Arguments, Intrinsics, &VIntrinsics::NotifyPersistentMapMutation, /*bCalleeYields*/ false);
}

AUTORTFM_DISABLE static CCodeResult EmitLength(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	checkSlow(Arguments.Num() == 1);
	const FRegisterIndex Result = Emitter.AllocateRegister(Location);
	Emitter.Length(Location, Result, Arguments[0]);
	return Result;
}

AUTORTFM_DISABLE static CCodeResult EmitLookup(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics&)
{
	checkSlow(Arguments.Num() == 2);
	const FRegisterIndex Result = Emitter.AllocateRegister(Location);
	Emitter.Call(
		Location,
		Result,
		Arguments[0],
		TArray<FValueOperand>{Arguments[1]},
		TArray<TWriteBarrier<VUniqueString>>{},
		TArray<FValueOperand>{},
		/*bCalleeYields*/ false);
	return Result;
}

AUTORTFM_DISABLE static CCodeResult EmitRefLookup(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	checkSlow(Arguments.Num() == 2);
	FRegisterIndex Result = Emitter.AllocateRegister(Location);
	Emitter.Call(
		Location,
		Result,
		Arguments[0],
		TArray<FValueOperand>{Arguments[1]},
		TArray<TWriteBarrier<VUniqueString>>{},
		TArray<FValueOperand>{},
		/*bCalleeYields*/ false);
	return Result;
}

AUTORTFM_DISABLE static CCodeResult EmitUnsafeCast(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	checkSlow(Arguments.Num() == 2);
	FRegisterIndex Result = Emitter.AllocateRegister(Location);
	Emitter.Move(Location, Result, Arguments[0]);
	return Result;
}

AUTORTFM_DISABLE static CCodeResult EmitInitializerSelf(
	FOpEmitter& Emitter,
	const FLocation& Location,
	TArrayView<FValueOperand> Arguments,
	const VIntrinsics& Intrinsics)
{
	// The analyzer checked the type argument against Self (ValidateInitializerSelfType), so only Self is needed.
	checkSlow(Arguments.Num() == 1);
	FRegisterIndex Result = Emitter.AllocateRegister(Location);
	Emitter.InitializerSelf(Location, Result, Emitter.Self());
	return Result;
}

AUTORTFM_DISABLE static bool ShouldCheckIfVariableAllocationIsAllowed(const uLang::CDataDefinition& Definition)
{
	return !Definition._EnclosingScope.AsClass(uLang::EClassKind::Interface)
		|| VerseFN::UploadedAtFNVersion::DisallowGlobalInstancesOfInterfaceVars(Definition._EnclosingScope.GetPackage()->_UploadedAtFNVersion);
}

class AUTORTFM_DISABLE FVmCodeGeneratorImpl
{
private:
	const FVmCodeGeneratorConfig& Config;
	FOpEmitter Emitter;
	CSymbolToResult SymbolToResult;
	VMutableArray& AllProcedures;

	// Variables used when compiling identifiers
	const uLang::CCaptureScope* CaptureScope{nullptr};
	FValueOperand CaptureScopeValue = Emitter.Scope();

	// Variables used when compiling defer blocks
	uLang::TOptional<FDeferThunk> BreakDeferThunk;
	uLang::TOptional<FDeferThunk> ReturnDeferThunk;
	uLang::TOptional<FDeferThunk> CancelDeferThunk;
	TArray<FDefer> Defers;

	// Variables used when compiling loops
	TArray<FForFailLabel> ForFailLabels; // Failure targets for the stack of generators
	const uLang::CExpressionBase* IteratedBody = nullptr;
	uLang::TOptional<FOpEmitter::FLabel> LoopBreakLabel; // Break label for the enclosing loop, if any

	// Variables used when compiling class body constructors and module-level initializers
	// TODO(SOL-7928): Stop tracking this in the compiler. This is a hack for BPVM compatibility.
	const uLang::CScope* CurrentGlobalInitializer = nullptr;
	TMap<const uLang::CScope*, FGlobalInitializer>& GlobalInitializers;

	// NOTE: (yiliang.siew) This is a HACK used to avoid having to emit unwrap instructions for native objects at
	// every single callsite that might make use of `Self`. For more information on what this wrapper object is for,
	// refer to the comment in `VVMNativeConstructorWrapper.h`.
	bool bIsCurrentlyCompilingConstructorBody;

	bool bIsCompilingAttribute = false;

	bool bMustTrailReturn = true;

	TOptional<FFastFailureContext> FastFailureContext{};

	// Verse path data of the definition whose code this generator compiles, stamped on the procedures it makes.
	// Closures and local functions have no Verse path of their own, so nested generators inherit it. This is used
	// by runtime access to know from which scope to validate access against definition.
	// A procedure without a path is taken for a native caller, which runtime access checks never restrict.
	const FVersePathData VersePathData;

	using IntrinsicCallFn = CCodeResult (*)(
		FOpEmitter& Emitter,
		const FLocation&,
		TArrayView<FValueOperand> Arguments,
		const VIntrinsics& Intrinsics);
	TMap<const uLang::CFunction*, IntrinsicCallFn> IntrinsicsMap;

	using FastFailIntrinsicCallFn = CCodeResult (*)(
		FOpEmitter& Emitter,
		FFastFailureContext& FastFailureContext,
		const FLocation& Location,
		TArrayView<FValueOperand> Arguments);
	TMap<const uLang::CFunction*, FastFailIntrinsicCallFn> FastFailureIntrinsicsMap;

public:
	FVmCodeGeneratorImpl(
		const FVmCodeGeneratorConfig& Config,
		VUniqueString& FilePath,
		VUniqueString& ProcedureName,
		VPackage* Package,
		bool bCanAccessEpicInternal,
		uint32 NumPositionalParams,
		uint32 NumNamedParams,
		CSymbolToResult* Outer,
		VMutableArray& AllProcedures,
		TMap<const uLang::CScope*, FGlobalInitializer>& GlobalInitializers,
		const FVersePathData& VersePathData,
		const bool bIsCurrentlyCompilingConstructorBody = false)
		: Config(Config)
		// TODO: Handle optional parameters
		, Emitter(Config.Context, FilePath, ProcedureName, Package, bCanAccessEpicInternal, NumPositionalParams, NumNamedParams)
		, SymbolToResult(Config, Outer)
		, AllProcedures(AllProcedures)
		, GlobalInitializers(GlobalInitializers)
		, bIsCurrentlyCompilingConstructorBody(bIsCurrentlyCompilingConstructorBody)
		, VersePathData(VersePathData)
	{
		if (Config.bAllProceduresNeedHeapFrames)
		{
			Emitter.RequireHeapFrame();
		}
	}

	FVmCodeGeneratorImpl MakeNested(VUniqueString& ProcedureName, FLocation Location, uint32 NumPositionalParams, uint32 NumNamedParams)
	{
		FVmCodeGeneratorImpl Nested{
			Config,
			Emitter.GetFilePath(),
			ProcedureName,
			Emitter.GetPackage(),
			Emitter.CanAccessEpicInternal(),
			NumPositionalParams,
			NumNamedParams,
			&SymbolToResult,
			AllProcedures,
			GlobalInitializers,
			VersePathData,
			bIsCurrentlyCompilingConstructorBody};
		Nested.Emitter.SetDefinitionLocation(Location);
		return Nested;
	}

	FValueOperand AsValueOperand(CCodeResult Value)
	{
		return Value.AsValueOperand(Emitter);
	}

	// The Verse path data for a generator that compiles the code of Definition. Its procedures, and those of the
	// generators nested in it, report Definition's Verse path as their caller path.
	static FVersePathData MakeVersePathData(VPackage& Package, const uLang::CDefinition& Definition)
	{
		FVersePathData Result;
		FName UPackageName(Verse::Names::GetUPackagePath(Package.GetName().AsStringView()));
		if (UE::VersePathRegistry::UVersePathRegistryPayload* PathRegistryPayload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(UPackageName))
		{
			Result.SetVersePathRegistryPayloadAndPath(PathRegistryPayload, Definition.GetVersePath());
		}
		return Result;
	}

	// The Verse path data for a generator whose procedures have no definition to report: the wrappers the compiler
	// generates around native functions and constructors, and the package, module and global initializers. Runtime
	// access checks take a procedure without a path for native code and do not restrict it, so code written inside a
	// definition must get that definition's path instead.
	static FVersePathData NoVersePath()
	{
		return FVersePathData();
	}

	VProcedure& MakeProcedure()
	{
		VProcedure& Code = Emitter.MakeProcedure(Config.Context);
		if (VersePathData.PathRegistryPayload)
		{
			Code.VersePathData = VersePathData;
		}
		AllProcedures.AddValue(Config.Context, VValue(Code));
		return Code;
	}

	static uint32 NumPositionalParams(const uLang::CFunction& Function)
	{
		uint32_t NumParams = Function._Signature.NumParams();
		if (NumParams == 0)
		{
			return 0;
		}
		else if (NumParams == 1 && Function._ExtensionFieldAccessorKind != uLang::EExtensionFieldAccessorKind::ExtensionMethod)
		{
			// Note: semantic analysis should always include an empty tuple for extension methods with 1 arg not accounted for in the CFunction
			//
			// This logic is needed to distinguish between between F2 and F3 here:
			// F2(X:tuple([]int, int))
			// F3(A:[]int, X:int)
			// For F2, we have 1 parameter
			// For F3, we have 2 parameters
			return Function._Signature.GetParams()[0]->_bNamed ? 0 : 1;
		}
		if (const uLang::CTupleType* TupleParamsType = Function._Signature.GetParamsType()->GetNormalType().AsNullable<uLang::CTupleType>())
		{
			return TupleParamsType->NumNonNamedElements();
		}
		V_DIE("Unexpected function type");
	}

	static uint32 NumNamedParams(const uLang::CFunction& Function)
	{
		uint32 NumNamedParams = 0;
		const uLang::TArray<uLang::CDataDefinition*>& Params = Function._Signature.GetParams();
		for (uint32 i = 0; i < Function._Signature.NumParams(); ++i)
		{
			if (Params[i]->_bNamed)
			{
				++NumNamedParams;
			}
		}
		return NumNamedParams;
	}

	// Top-level parameters are the 'positional parameters' and will be unboxed directly into their
	// appropriate registers in the interpreter's `UnboxArguments. We do this so as to avoid an allocation
	// for the parameter 'tuple'.
	//
	// Unnamed nested-parameters are handled by us emitting calls to extract them into registers in the functions bytecode.
	//
	// Named parameters (top-level and nested) are handled separately from unnamed parameters as they are not
	// guaranteed to exist or be in the same order as the named arguments passed in. When compiling arguments
	// in an invocation we put named arguments into a separate array and match them against named parameters by
	// string comparison (VProcedure stores named parameters and their allocated indexes to support this).
	//
	// NOTE:
	//   There is some ongoing debate around the semantics of nested tuple params with 1 unnamed element and N named elements, ie:
	//     ExampleFunc(A:int, (X:int, ?Y:int=0))
	//     call 1: ExampleFunc(1, 2)             --> IRGeneration(BPVM) --> Arguments(1, tuple(2))
	//     call 2: ExampleFunc(1, (2, ?Y:=2)) // no transformation needed
	//
	//   We achieve parity with the BPVM currently by transforming any param which is a tuple with 1 unnamed element and N named elements
	//   as follows:
	//     ExampleFunc(A:int, (X:int, ?Y:int-0)) --> ProcessParameters  --> Parameters(A:int, X:int), VProcedure stores FNamedParam("Y", IndexOfY)
	//     call 2: ExampleFunc(1, (2, ?Y:=2))    --> ProcessArguments   --> Arguments(1, 2), NamedArgs("Y"), NamedArgVals(2)
	//     call 1: ExampleFunc(1, 2) // no transformation needed
	//
	// Example (PositionalParams = 3, NamedParams = 1):
	//   ExampleFunc(A:int, (X:int, Y:int), (B:int, ?C:int=1)):=...
	//   X:=(2, 3)
	//   ExampleFunc(1, X, (4, ?C:=5))
	//
	//   Parameter Logic: (A:int, (X:int, Y:int), (B:int, ?C:int=1)) --> ProcessParameters --> (A:int, (X:int, Y:int), B:int), VProcedure stores FNamedParam("C", IndexOfC)
	//   - A is a positional param and has a register allocated for it
	//   - (X:int, Y:int) is a positional param has a register allocated for it
	//     - A register is allocated for X and a call is emitted to extract its value from the above register
	//     - A register is allocated for Y and a call is emitted to extract its value from the above register
	//   - (B:int, ?C:int=1) is a positional param and has a register allocated for it
	//     - We analyze that B is the only unnamed element in a tuple with N named elements... we expect to be in the register we allocated for (B:int, ?C:int=1)
	//     - A register is allocated for C
	//
	//   Argument unpacking logic: (1, X, (4, ?C:=5)) --> ProcessArguments --> Arguments(1, X, 4), NamedArgs("C"), NamedArgVals(5)
	//   - A is a positional param and is stored directly by 'UnboxArguments'
	//   - (X:int, Y:int) is a positional param and is stored directly by 'UnboxArguments'
	//     - The calls emitted by the parameter logic extract X and Y from it
	//   - B:int is a positional param and is stored directly by 'UnboxArguments'
	//   - The named argument C is matched by name against the procedure's named params.
	//     The register index of C is looked up in the VProcedure upon matching and the value is stored to it.
	void CompileParameters(const uLang::CFunction& Function, uint32 Offset = 0)
	{
		TGuardValue<const uLang::CCaptureScope*> GuardCaptureScope{CaptureScope, &Function};
		// Dig down to the ExpressionInvocation which defines the structure of the parameters ...
		const uLang::CExpressionBase& IrNode = *Function.GetIrNode();
		V_DIE_UNLESS(IrNode.GetNodeType() == uLang::EAstNodeType::Definition_Function);
		const auto& ExprFunctionDefinition = static_cast<const uLang::CExprFunctionDefinition&>(IrNode);
		const uLang::TSPtr<uLang::CExpressionBase>& Element = ExprFunctionDefinition.Element();
		V_DIE_UNLESS(Element && Element->GetNodeType() == uLang::EAstNodeType::Invoke_Invocation);
		const auto& ExprInvocation = static_cast<const uLang::CExprInvocation&>(*Element);

		// ... and use it together with the parameter definitions ...
		const uLang::TArray<uLang::CDataDefinition*>& ParamDefinitions = Function._Signature.GetParams();
		uLang::CDataDefinition* const* ParamIterator = ParamDefinitions.begin();

		if (ExprInvocation.GetArgument()->GetNodeType() == uLang::EAstNodeType::Invoke_MakeTuple)
		{
			const uLang::CExprMakeTuple& MakeTuple = static_cast<const uLang::CExprMakeTuple&>(*ExprInvocation.GetArgument());
			uLang::TArray<uLang::TSRef<uLang::CExpressionBase>> SubExprs = MakeTuple.GetSubExprs();

			for (uint32 Index = 0, End = SubExprs.Num(); Index < End; ++Index)
			{
				const FRegisterIndex SubParameter = Emitter.Argument(Offset + Index);
				ProcessParameter(SubParameter, *SubExprs[Index], ParamIterator);
			}
		}
		else
		{
			ProcessParameter(Emitter.Argument(Offset + 0), *ExprInvocation.GetArgument(), ParamIterator);
		}
	}

	// This ProcessParameter function relies on the same preconditions as the corresponding code in SolarisCodeGenerator.
	// The structure of the arguments are derived from the IrNode, and their definitions are taken from the CDataDefinition iterator.
	void ProcessParameter(FRegisterIndex Parameter, const uLang::CExpressionBase& IrNode, uLang::CDataDefinition* const*& Iterator)
	{
		if (IrNode.GetNodeType() == uLang::EAstNodeType::Invoke_MakeTuple)
		{
			const uLang::CExprMakeTuple& MakeTuple = static_cast<const uLang::CExprMakeTuple&>(IrNode);
			uLang::TArray<uLang::TSRef<uLang::CExpressionBase>> SubExprs = MakeTuple.GetSubExprs();

			uint32 Index = 0;
			if (const uLang::CTupleType* TupleType = MakeTuple.GetTupleType(Config.InProgram);
				TupleType->NumNonNamedElements() == 1 && TupleType->Num() > 1)
			{
				// transform nested param tuples with 1 unnamed element and N named elements
				// ie: (X:int, ?Y:int-0, ...)) --> X:int
				ProcessParameter(Parameter, *SubExprs[Index], Iterator);
				Index++;
			}

			for (; Index < SubExprs.Num(); ++Index)
			{
				FLocation Location = GetLocation(IrNode);
				const FRegisterIndex SubParameter = Emitter.AllocateRegisterNoReset();
				if (!(*Iterator)->_bNamed) // named args are handled separately as we can't presume their existence/order.
				{
					const FConstantIndex IndexConstant = Emitter.AllocateConstant(VInt(Config.Context, Index));
					Emitter.Reset(Location, SubParameter);
					Emitter.Call(
						Location,
						SubParameter,
						Parameter,
						::TArray<FValueOperand>{IndexConstant},
						::TArray<TWriteBarrier<VUniqueString>>{},
						::TArray<FValueOperand>{},
						/*bCalleeYields*/ false);
				}
				ProcessParameter(SubParameter, *SubExprs[Index], Iterator);
			}
		}
		else if (IrNode.GetNodeType() == uLang::EAstNodeType::Definition_Where)
		{
			const uLang::CExprWhere& Where = static_cast<const uLang::CExprWhere&>(IrNode);
			ProcessParameter(Parameter, *Where.Lhs(), Iterator);
		}
		else if (IrNode.GetNodeType() == uLang::EAstNodeType::Definition)
		{
			VUniqueString& ParamName = ToUniqueString(Config.Context, (*Iterator)->GetName());
			Emitter.AddRegisterName(Config.Context, Parameter, ParamName);
			SymbolToResult.Bind(*Iterator, Parameter);
			if ((*Iterator)->_bNamed)
			{
				Emitter.NamedParameters.Emplace(Config.Context, ParamName, Parameter);

				uLang::CExprDefinition* ParamIrNode = (*Iterator)->GetIrNode();
				V_DIE_UNLESS(ParamIrNode->GetNodeType() == uLang::EAstNodeType::Definition);
				uLang::CExprDefinition& ExprDefNode = *static_cast<uLang::CExprDefinition*>(ParamIrNode);
				if (ExprDefNode.Value()) // only add the jump instruction if there's a default value specified
				{
					const FOpEmitter::FLabel AfterOptionalParam = Emitter.AllocateLabel();
					FValueOperand Val(Parameter);
					FLocation Location = GetLocation(*ParamIrNode);
					Emitter.JumpIfInitialized(Location, Val, AfterOptionalParam);
					Emitter.Reset(Location, Parameter);
					CCodeResult Value = CompileExpression(*ExprDefNode.Value());
					Emitter.Move(Location, Parameter, Value.AsValueOperand(Emitter));
					Emitter.BindLabel(AfterOptionalParam);
				}
			}
			++Iterator;
		}
		else
		{
			checkf(false, TEXT("Unexpected parameter expression: %hs"), IrNode.GetErrorDesc().AsCString());
		}
	}

	void EmitReturn(const FLocation& Location, FValueOperand Value)
	{
		if (bMustTrailReturn)
		{
			Emitter.ReturnTrailed(Location, Value);
		}
		else
		{
			Emitter.Return(Location, Value);
		}
	}

	// VNativeProcedures need their nested parameters unpacked and named parameters default initialized just like VFunctions
	// To achieve this, we create a VProcedure which handles all of the parameter logic (if any) and then calls the native function
	//
	// Note: The logic run here is almost identical to the normal 'CompileParameters' logic except we output the
	// definitions found into a flat array for the native thunk and wrap named parameters in optionals as native expects them as such
	void CompileNativeProcedureWrapper(const uLang::CFunction& Function, VNativeProcedure& NativeProcedure)
	{
		Emitter.MarkCompilerGenerated();

		TArray<FValueOperand> UnpackedParams;
		const uLang::TArray<uLang::CDataDefinition*>& Params = Function._Signature.GetParams();
		for (uint32 i = 0, j = Function._Signature.NumParams(); i != j; ++i)
		{
			UnpackedParams.Add(SymbolToResult.Lookup(Params[i]).AsRegisterIndex());
		}

		FLocation Location = GetLocation(Function);
		const FRegisterIndex Result = Emitter.AllocateRegister(Location);
		TArray<TWriteBarrier<VUniqueString>> NamedArguments = TArray<TWriteBarrier<VUniqueString>>{};
		TArray<FValueOperand> NamedArgumentValues = TArray<FValueOperand>{};

		TGuardValue<bool> GuardReturnTrailed(bMustTrailReturn, Function._Signature.GetEffects()[uLang::EEffect::suspends]);
		Emitter.CallWithSelf(
			Location,
			Result,
			AsValueOperand(CCodeResult(NativeProcedure)),
			AsValueOperand(Emitter.Self()),
			MoveTemp(UnpackedParams),
			MoveTemp(NamedArguments),
			MoveTemp(NamedArgumentValues),
			Function._Signature.GetEffects()[uLang::EEffect::suspends]);
		EmitReturn(Location, FValueOperand(Result));
	}

	// Same Name/Qualifier keys as FCodeGenerator::EmitFunctionBody in the BPVM.
	static FReportedFunction& FindOrAddReportedFunction(const uLang::CFunction& Function)
	{
		return FReportedFunctions::FindOrAdd(
			FName(UTF8_TO_TCHAR(Function.GetDecoratedName(static_cast<uint16_t>(uLang::EFunctionStringFlag::Simple)).AsCString())),
			FName(UTF8_TO_TCHAR(Function.GetQualifier().AsCString())));
	}

	void CompileFunctionBody(const uLang::CFunction& Function)
	{
		Emitter.SetDefinitionLocation(GetLocation(Function));
		const bool bFunctionSuspends = Function._Signature.GetEffects()[uLang::EEffect::suspends];
		TGuardValue<bool> GuardReturnTrailed(bMustTrailReturn, bFunctionSuspends);
		TGuardValue<const uLang::CCaptureScope*> GuardCaptureScope{CaptureScope, &Function};
		if (ShouldIncludeInFunctionReport(Function))
		{
			Emitter.SetReportedFunction(FindOrAddReportedFunction(Function));
		}
		const uLang::CExpressionBase* BodyIrNode = Function.GetBodyIr();
		CCodeResult Result = CompileExpression(*BodyIrNode);
		EmitReturn(GetLocation(Function), AsValueOperand(Result));
	}

	// bNotifyWeakMapRefCall is a hack to implement persistence without live variables.
	CCodeResult CompileExpression(const uLang::CExpressionBase& IrNode, bool bNotifyWeakMapRefCall = false)
	{
		switch (IrNode.GetNodeType())
		{
			case uLang::EAstNodeType::Error_: // An expression that could not be analyzed due to an error. Attempts to analyze
											  // should propagate the error.
				V_DIE("Unexpected Error_");
				break;

			case uLang::EAstNodeType::Placeholder_: // Corresponds to a Placeholder Vst node.
				V_DIE("Unexpected Placeholder");
				break;

			case uLang::EAstNodeType::External:
				// `= external{}` is the only proper way to "default-initialize"
				// class var's that have the getter/setter attribute; it doesn't
				// actually affect codegen.
				return CCodeResult(); // Return void, won't be used by anything

			case uLang::EAstNodeType::PathPlusSymbol: // CExprPathPlusSymbol - This node isn't expected to live past analysis
				V_DIE("Unexpected PathPlusSymbol");
				break;

			// Literals
			case uLang::EAstNodeType::Literal_Logic:  // CExprLogic - Logic literal - true/false
			case uLang::EAstNodeType::Literal_Number: // CExprNumber - Integer literal - 42, 0, -123, 123_456_789, 0x12fe, 0b101010
													  //               or Float literal - 42.0, 0.0, -123.0, 123_456.0, 3.14159,
													  //               .5,
													  //               -.33, 4.2e1, -1e6, 7.5e-8
			case uLang::EAstNodeType::Literal_Char:   // CExprChar - Character literal - 'a', '\n'
			case uLang::EAstNodeType::Literal_String: // CExprString - String literal - "Hello, world!", "Line 1\nLine2"
			case uLang::EAstNodeType::Literal_Enum: // CExprEnumLiteral - Enumerator - Color.Red, Size.XXL
				return GetLiteral(Config, IrNode, SymbolToResult);
			case uLang::EAstNodeType::Literal_UnionVariant: // CExprUnionLiteral - Bare union variant reference - shape.Square, shape.Circle
				return GetLiteral(Config, IrNode, SymbolToResult);
			case uLang::EAstNodeType::Literal_Type:
				return CompileLiteralType(static_cast<const uLang::CExprType&>(IrNode));
			case uLang::EAstNodeType::Identifier_Class: // CExprIdentifierClass - class, struct, or interface type identifier
				return CompileIdentifierClass(static_cast<const uLang::CExprIdentifierClass&>(IrNode));
			case uLang::EAstNodeType::Identifier_Union: // CExprUnionType - Union name - 'MyUnion' in MyUnion := union:
				return CompileIdentifierUnion(static_cast<const uLang::CExprUnionType&>(IrNode));
			case uLang::EAstNodeType::Identifier_Enum: // CExprEnumerationType - Enum name
				return CompileIdentifierEnum(static_cast<const uLang::CExprEnumerationType&>(IrNode));
			case uLang::EAstNodeType::Identifier_Data: // CExprIdentifierData - Scoped data-definition (class member, local, etc.)
				return CompileIdentifierData(static_cast<const uLang::CExprIdentifierData&>(IrNode), bNotifyWeakMapRefCall);
			case uLang::EAstNodeType::Identifier_TypeAlias: // CExprIdentifierTypeAlias - Access to type alias
				return CompileIdentifierTypeAlias(static_cast<const uLang::CExprIdentifierTypeAlias&>(IrNode));
			case uLang::EAstNodeType::Identifier_TypeVariable: // CExprIdentifierTypeVariable - Access to a type variable
				return CompileIdentifierTypeVariable(static_cast<const uLang::CExprIdentifierTypeVariable&>(IrNode));
			case uLang::EAstNodeType::Identifier_Function: // CExprIdentifierFunction - Access to functions
				return CompileIdentifierFunction(static_cast<const uLang::CExprIdentifierFunction&>(IrNode));
			case uLang::EAstNodeType::Identifier_Self: // CExprSelf - Access to the instance the current function is being invoked
													   // on.
				return CompileSelf(GetLocation(IrNode));

			// Macro
			case uLang::EAstNodeType::MacroCall: // CExprMacroCall - macro invocations should be resolved by the compiler; the code
												 // generator should never encounter this.
				V_DIE("Unexpected MacroCall");
				break;

			// Invocations
			case uLang::EAstNodeType::Invoke_Invocation: // CExprInvocation - Routine call - expr1.call(expr2, expr3)
				return CompileInvocation(static_cast<const uLang::CExprInvocation&>(IrNode), bNotifyWeakMapRefCall);
			case uLang::EAstNodeType::Invoke_ShortCircuitAnd: // CExprShortCircuitAnd - short-circuit evaluation of logic and
				return CompileShortCircuitAnd(static_cast<const uLang::CExprShortCircuitAnd&>(IrNode));
			case uLang::EAstNodeType::Invoke_ShortCircuitOr: // CExprShortCircuitOr - short-circuit evaluation of logic or
				return CompileShortCircuitOr(static_cast<const uLang::CExprShortCircuitOr&>(IrNode));
			case uLang::EAstNodeType::Invoke_LogicalNot: // CExprLogicalNot - logical not operator
				return CompileLogicalNot(static_cast<const uLang::CExprLogicalNot&>(IrNode));
			case uLang::EAstNodeType::Invoke_QueryValue: // CExprQueryValue - Querying the value of a logic or option.
				return CompileQueryValue(static_cast<const uLang::CExprQueryValue&>(IrNode));
			case uLang::EAstNodeType::Invoke_MakeOption: // CExprMakeOption - Making an option value.
				return CompileMakeOption(static_cast<const uLang::CExprMakeOption&>(IrNode));
			case uLang::EAstNodeType::Invoke_MakeUnion: // CExprMakeUnion - Make a discriminated-union value at runtime (allocates a VUnionVariant cell).
				return CompileMakeUnion(static_cast<const uLang::CExprMakeUnion&>(IrNode));
			case uLang::EAstNodeType::Invoke_UnionPayload: // CExprUnionPayload - Read payload from a union value.
				return CompileUnionPayload(static_cast<const uLang::CExprUnionPayload&>(IrNode));
			case uLang::EAstNodeType::Invoke_UnionTag: // CExprUnionTag - Read variant tag from a union value.
				return CompileUnionTag(static_cast<const uLang::CExprUnionTag&>(IrNode));
			case uLang::EAstNodeType::Invoke_MakeArray: // CExprMakeArray - Making an array value.
				return CompileMakeArray(static_cast<const uLang::CExprMakeArray&>(IrNode));
			case uLang::EAstNodeType::Invoke_MakeMap: // CExprMakeMap - Making a map  value.
				return CompileMakeMap(static_cast<const uLang::CExprMakeMap&>(IrNode));
			case uLang::EAstNodeType::Invoke_MakeTuple: // CExprMakeTuple - Making a tuple value - (1, 2.0f, "three")
				return CompileMakeTuple(static_cast<const uLang::CExprMakeTuple&>(IrNode));
			case uLang::EAstNodeType::Invoke_TupleElement: // CExprTupleElement - Tuple element access `TupleExpr(Idx)`
				return CompileTupleElement(static_cast<const uLang::CExprTupleElement&>(IrNode));
			case uLang::EAstNodeType::Invoke_Type: // CExprInvokeType - Invoke a type as a function on a value.
				return CompileInvokeType(static_cast<const uLang::CExprInvokeType&>(IrNode));
			case uLang::EAstNodeType::Invoke_PointerToReference: // CExprPointerToReference - Access the mutable reference behind
																 // the pointer
				return CompilePointerToReference(static_cast<const uLang::CExprPointerToReference&>(IrNode));
			case uLang::EAstNodeType::Invoke_Set: // CExprSet - Evaluate operand to an l-expression.
				return CompileSet(static_cast<const uLang::CExprSet&>(IrNode));
			case uLang::EAstNodeType::Invoke_ReferenceToValue: // CExprReferenceToValue - Evaluates the value of an expression
															   // yielding a reference type.
				return CompileReferenceToValue(static_cast<const uLang::CExprReferenceToValue&>(IrNode));

			case uLang::EAstNodeType::Assignment: // CExprAssignment - Assignment operation - expr1 = expr2, expr1 := expr2, expr1
												  // += expr2, etc.
				return CompileAssignment(static_cast<const uLang::CExprAssignment&>(IrNode));

			// TypeFormers
			case uLang::EAstNodeType::Invoke_TypeTypeFormer:
				return CompileTypeTypeFormer(static_cast<const uLang::CExprTypeTypeFormer&>(IrNode));
			case uLang::EAstNodeType::Invoke_ArrayFormer: // CExprArrayTypeFormer - Invoke (at compile time) a formation of an
														  // array of another type
				return CompileArrayTypeFormer(static_cast<const uLang::CExprArrayTypeFormer&>(IrNode));

			case uLang::EAstNodeType::Invoke_GeneratorFormer:
				return CompileGeneratorTypeFormer(static_cast<const uLang::CExprGeneratorTypeFormer&>(IrNode));
			case uLang::EAstNodeType::Invoke_MapFormer: // CExprMapTypeFormer - Invoke (at compile time) a formation of a map from
														// a key and value type.
				return CompileMapTypeFormer(static_cast<const uLang::CExprMapTypeFormer&>(IrNode));
			case uLang::EAstNodeType::Invoke_OptionFormer: // CExprOptionTypeFormer - Invoke (at compile time) a formation of an
														   // option of some primitive type
				return CompileOptionTypeFormer(static_cast<const uLang::CExprOptionTypeFormer&>(IrNode));
			case uLang::EAstNodeType::Invoke_Subtype: // CExprSubtype - Invoke (at compile time) a formation of a metaclass type.
				return CompileSubtype(static_cast<const uLang::CExprSubtype&>(IrNode));
			case uLang::EAstNodeType::Invoke_TupleType: // CExprTupleType - Get or create a tuple tuple based on `tuple(type1,
														// type2,
														// ...)`
				return CompileTupleType(static_cast<const uLang::CExprTupleType&>(IrNode));
			case uLang::EAstNodeType::Invoke_Arrow: // CExprArrow - Create a function type from a parameter and return type.
				return CompileArrow(static_cast<const uLang::CExprArrow&>(IrNode));

			case uLang::EAstNodeType::Invoke_ArchetypeInstantiation: // CExprArchetypeInstantiation - Initializer list style
																	 // instantiation - Type{expr1, id=expr2, ...}
				return CompileArchetypeInstantiation(static_cast<const uLang::CExprArchetypeInstantiation&>(IrNode));

			// Flow Control
			case uLang::EAstNodeType::Flow_CodeBlock: // CExprCodeBlock - Code block - block {expr1; expr2}
				return CompileCodeBlock(static_cast<const uLang::CExprCodeBlock&>(IrNode));
			case uLang::EAstNodeType::Flow_Let: // CExprLet -     - let {definition1; definition2}
				return CompileLet(static_cast<const uLang::CExprLet&>(IrNode));
			case uLang::EAstNodeType::Flow_Defer: // CExprDefer     - defer {expr1; expr2}
				return CompileDefer(static_cast<const uLang::CExprDefer&>(IrNode));
			case uLang::EAstNodeType::Flow_If: // CExprIf        - Conditional with failable tests- if (Test[]) {clause1}, if
											   // (Test[]) {clause1} else {else_clause}
				return CompileIf(static_cast<const uLang::CExprIf&>(IrNode));
			case uLang::EAstNodeType::Flow_Loop: // CExprLoop      - Simple loop - loop {DoStuff()}
				return CompileLoop(static_cast<const uLang::CExprLoop&>(IrNode));
			case uLang::EAstNodeType::Flow_Break: // CExprBreak     - Control flow early exit - loop {if (IsEarlyExit[]) {break};
												  // DoLoopStuff()}
				return CompileBreak(static_cast<const uLang::CExprBreak&>(IrNode));
			case uLang::EAstNodeType::Flow_Return: // CExprReturn    - Return statement - return expr
				return CompileReturn(static_cast<const uLang::CExprReturn&>(IrNode));
			case uLang::EAstNodeType::Flow_ProfileBlock:
				return CompileProfileBlock(static_cast<const uLang::CExprProfileBlock&>(IrNode));

			case uLang::EAstNodeType::Ir_AllOne: // CIrAllOne
				return CompileIrAllOne(static_cast<const uLang::CIrAllOne&>(IrNode));
			case uLang::EAstNodeType::Ir_For: // CIrFor
				return CompileIrFor(static_cast<const uLang::CIrFor&>(IrNode));
			case uLang::EAstNodeType::Ir_IteratedBody: // CIrIteratedBody
				return CompileIrIteratedBody(static_cast<const uLang::CIrIteratedBody&>(IrNode));
			case uLang::EAstNodeType::Ir_MapAdd:
				VERSE_UNREACHABLE();

			// Concurrency Primitives
			case uLang::EAstNodeType::Concurrent_Sync: // CExprSync         - sync {Coro1(); Coro2()}
				return CompileSync(static_cast<const uLang::CExprSync&>(IrNode));
			case uLang::EAstNodeType::Concurrent_Rush: // CExprRush         - rush {Coro1(); Coro2()}
				return CompileRush(static_cast<const uLang::CExprRush&>(IrNode));
			case uLang::EAstNodeType::Concurrent_Race: // CExprRace         - race {Coro1(); Coro2()}
				return CompileRace(static_cast<const uLang::CExprRace&>(IrNode));
#if 0
			case EAstNodeType::Concurrent_SyncIterated: // CExprSyncIterated - sync(Item:Container) {Item.Coro1();
											  // Coro2(Item)}
				// No versetest trigger this
				return CompileSyncIterated(static_cast<const CExprSyncIterated&>(IrNode));
			case EAstNodeType::Concurrent_RushIterated: // CExprRushIterated - rush(Item:Container) {Item.Coro1();
														// Coro2(Item)}
				// No versetest trigger this
				return CompileRushIterated(static_cast<const CExprRushIterated&>(IrNode));
			case EAstNodeType::Concurrent_RaceIterated: // CExprRaceIterated - race(Item:Container) {Item.Coro1();
														// Coro2(Item)}
				// No versetest trigger this
				return CompileRaceIterated(static_cast<const CExprRaceIterated&>(IrNode));
#endif
			case uLang::EAstNodeType::Concurrent_Branch: // CExprBranch      - branch {Coro1(); Coro2()}
				return CompileBranch(static_cast<const uLang::CExprBranch&>(IrNode));
			case uLang::EAstNodeType::Concurrent_Spawn: // CExprSpawn        - spawn {Coro()}
				return CompileSpawn(static_cast<const uLang::CExprSpawn&>(IrNode));
			case uLang::EAstNodeType::Concurrent_Await: // CExprAwait        - await {X}
				return CompileAwait(static_cast<const uLang::CExprAwait&>(IrNode));
			case uLang::EAstNodeType::Concurrent_Batch: // CExprBatch        - batch {X}
				return CompileBatch(static_cast<const uLang::CExprBatch&>(IrNode));
			case uLang::EAstNodeType::Concurrent_Upon: // CExprUpon          - upon(E1) {E2}
				return CompileUpon(static_cast<const uLang::CExprUpon&>(IrNode));
			case uLang::EAstNodeType::Concurrent_When: // CExprWhen          - when(E1) {E2}
				return CompileWhen(static_cast<const uLang::CExprWhen&>(IrNode));
			case uLang::EAstNodeType::Definition_Enum: // CExprEnumDefinition
				return CompileEnumDefinition(static_cast<const uLang::CExprEnumDefinition&>(IrNode));
			case uLang::EAstNodeType::Definition_Class:
				return CompileClassDefinition(static_cast<const uLang::CExprClassDefinition&>(IrNode));
			case uLang::EAstNodeType::Definition_Union: // CExprUnionDefinition
				return CompileUnionDefinition(static_cast<const uLang::CExprUnionDefinition&>(IrNode));
			case uLang::EAstNodeType::Definition_Data: // CExprDataDefinition
				return CompileDataDefinition(static_cast<const uLang::CExprDataDefinition&>(IrNode));
			case uLang::EAstNodeType::Definition_Function: // CExprFunctionDefinition
				return CompileFunctionDefinition(static_cast<const uLang::CExprFunctionDefinition&>(IrNode));
			case uLang::EAstNodeType::Definition_Using: // CExprUsing
				return CCodeResult();
			case uLang::EAstNodeType::Invoke_MakeNamed: // CExprMakeNamed
				return CompileMakeNamed(static_cast<const uLang::CExprMakeNamed&>(IrNode));

			case uLang::EAstNodeType::Literal_Function:
			case uLang::EAstNodeType::Definition:
			case uLang::EAstNodeType::Identifier_OverloadedFunction:
			case uLang::EAstNodeType::Identifier_Local:
			case uLang::EAstNodeType::Identifier_BuiltInMacro:
			case uLang::EAstNodeType::Invoke_UnaryArithmetic:
			case uLang::EAstNodeType::Invoke_BinaryArithmetic:
			case uLang::EAstNodeType::Invoke_Comparison:
			case uLang::EAstNodeType::Invoke_MakeRange:
			case uLang::EAstNodeType::Ir_ArrayUnsafeCall:
			case uLang::EAstNodeType::Ir_ConvertToDynamic:
			case uLang::EAstNodeType::Ir_ConvertFromDynamic:
			case uLang::EAstNodeType::Ir_DataOfDynamic:
			case uLang::EAstNodeType::Definition_IterationPair:
			case uLang::EAstNodeType::Definition_TypeAlias:
			case uLang::EAstNodeType::Definition_Import:
			case uLang::EAstNodeType::Definition_Where:
			case uLang::EAstNodeType::Definition_Var:
			case uLang::EAstNodeType::Flow_Iteration:
			case uLang::EAstNodeType::Literal_Path:
			case uLang::EAstNodeType::Identifier_Unresolved:
			case uLang::EAstNodeType::Identifier_Module:
			case uLang::EAstNodeType::Identifier_ModuleAlias:
			case uLang::EAstNodeType::Concurrent_SyncIterated:
			case uLang::EAstNodeType::Concurrent_RushIterated:
			case uLang::EAstNodeType::Concurrent_RaceIterated:
			case uLang::EAstNodeType::Definition_Module:
			case uLang::EAstNodeType::Definition_ScopedAccessLevel:
			case uLang::EAstNodeType::Context_Project:
			case uLang::EAstNodeType::Context_CompilationUnit:
			case uLang::EAstNodeType::Context_Package:
			case uLang::EAstNodeType::Context_Snippet:
			default:
				V_DIE("Unexpected %s", GetAstNodeTypeInfo(IrNode.GetNodeType())._CppClassName);
				break;
		}
		return CCodeResult(); // Get rid of compiler warning
	}

	static const uLang::CExpressionBase* GetIteratedBodyExpression(const uLang::CIrIteratedBody& IrNode)
	{
		if (IrNode._bIsFor)
		{
			V_DIE_UNLESS(IrNode._Body->GetNodeType() == uLang::EAstNodeType::Ir_ArrayAdd);
			const uLang::CIrArrayAdd& ArrayAdd{static_cast<const uLang::CIrArrayAdd&>(*IrNode._Body)};
			return ArrayAdd._Source.Get();
		}
		else
		{
			V_DIE_UNLESS(!IrNode._Body || IrNode._Body->GetNodeType() != uLang::EAstNodeType::Ir_ArrayAdd);
			return IrNode._Body.Get();
		}
	}

	enum class EFailureContextScope
	{
		Expression,
		IterationHeader
	};

	bool DoSubExprsNeedFailureContext(const uLang::CExprCompoundBase& IrNode, EFailureContextScope Scope = EFailureContextScope::Expression)
	{
		const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& SubExprs = IrNode.GetSubExprs();
		for (int32 Index = 0; Index < SubExprs.Num(); ++Index)
		{
			if (DoesExpressionNeedFailureContext(*SubExprs[Index], Scope))
			{
				return true;
			}
		}
		return false;
	}

	// TODO: This should be moved into the semantic analyzer with each expression having an effect set so other, similar optimizations can quickly
	// query it.
	bool DoesExpressionNeedFailureContext(const uLang::CExpressionBase& IrNode, EFailureContextScope Scope = EFailureContextScope::Expression)
	{
		switch (IrNode.GetNodeType())
		{
			case uLang::EAstNodeType::Error_:
				V_DIE("Unexpected Error_");
				return false;

			case uLang::EAstNodeType::Placeholder_:
				V_DIE("Unexpected Placeholder");
				return false;

			case uLang::EAstNodeType::External:
				return false;

			case uLang::EAstNodeType::PathPlusSymbol:
				V_DIE("Unexpected PathPlusSymbol");
				return false;

			case uLang::EAstNodeType::Literal_Logic:
			case uLang::EAstNodeType::Literal_Number:
			case uLang::EAstNodeType::Literal_Char:
			case uLang::EAstNodeType::Literal_String:
			case uLang::EAstNodeType::Literal_Enum:
			case uLang::EAstNodeType::Literal_UnionVariant:
			case uLang::EAstNodeType::Literal_Type:
				return false;

			case uLang::EAstNodeType::Identifier_Class:
			case uLang::EAstNodeType::Identifier_Union:
			case uLang::EAstNodeType::Identifier_Enum:
			case uLang::EAstNodeType::Identifier_TypeAlias:
			case uLang::EAstNodeType::Identifier_TypeVariable:
			case uLang::EAstNodeType::Identifier_Self:
			case uLang::EAstNodeType::Identifier_Module:
			case uLang::EAstNodeType::Identifier_ModuleAlias:
				return false;

			case uLang::EAstNodeType::Identifier_Data:
			{
				if (const uLang::TSPtr<uLang::CExpressionBase> Context = static_cast<const uLang::CExprIdentifierData&>(IrNode).Context())
				{
					return DoesExpressionNeedFailureContext(*Context);
				}
				else
				{
					return false;
				}
			}
			case uLang::EAstNodeType::Identifier_Function:
			{
				if (const uLang::TSPtr<uLang::CExpressionBase> Context = static_cast<const uLang::CExprIdentifierFunction&>(IrNode).Context())
				{
					return DoesExpressionNeedFailureContext(*Context);
				}
				else
				{
					return false;
				}
			}

			case uLang::EAstNodeType::MacroCall:
				V_DIE("Unexpected MacroCall");
				break;

			// <decides> - because functions are compiled with a callconv that assumes they're always in a full failure context (and so, top-level exprs
			// act as if they're in a full failure context),
			// <writes> - because they have side effects that need to be undone,
			// and <suspends> - because task suspend and resumption requires internal failure context machinery
			// functions are always compiled as if they are in a failure context.
			// However, we have special cases for certain intrinsics so we can compile them in fast failure.
			case uLang::EAstNodeType::Invoke_Invocation:
			{
				const uLang::CExprInvocation& Call = static_cast<const uLang::CExprInvocation&>(IrNode);
				const uLang::CExpressionBase& Callee = *Call.GetCallee();
				bool bNeedsFailureContext = DoesExpressionNeedFailureContext(*Call.GetArgument()) || DoesExpressionNeedFailureContext(Callee);
				bool bCalleeNeedsFailureContext = Call.GetResolvedCalleeType()->GetEffects().HasAny(uLang::EEffect::decides | uLang::EEffect::writes | uLang::EEffect::suspends);
				if (Callee.GetNodeType() == uLang::EAstNodeType::Identifier_Function)
				{
					const uLang::CFunction* Fn = &static_cast<const uLang::CExprIdentifierFunction&>(Callee)._Function;
					if (GetFastFailureIntrinsicsMap().Contains(Fn))
					{
						return bNeedsFailureContext;
					}
				}

				return bNeedsFailureContext || bCalleeNeedsFailureContext;
			}

			case uLang::EAstNodeType::Invoke_ShortCircuitAnd:
			{
				const uLang::CExprShortCircuitAnd& Expr = static_cast<const uLang::CExprShortCircuitAnd&>(IrNode);
				return DoesExpressionNeedFailureContext(*Expr.Lhs()) || DoesExpressionNeedFailureContext(*Expr.Rhs());
			}
			case uLang::EAstNodeType::Invoke_ShortCircuitOr:
			{
				const uLang::CExprShortCircuitOr& Expr = static_cast<const uLang::CExprShortCircuitOr&>(IrNode);
				return DoesExpressionNeedFailureContext(*Expr.Lhs()) || DoesExpressionNeedFailureContext(*Expr.Rhs());
			}
			case uLang::EAstNodeType::Invoke_LogicalNot:
				return DoesExpressionNeedFailureContext(*static_cast<const uLang::CExprLogicalNot&>(IrNode).Operand());
			case uLang::EAstNodeType::Invoke_MakeOption:
			{
				const uLang::CExprMakeOption& Expr = static_cast<const uLang::CExprMakeOption&>(IrNode);
				return Expr.Operand() ? DoesExpressionNeedFailureContext(*Expr.Operand()) : false;
			}
			case uLang::EAstNodeType::Invoke_MakeUnion:
			{
				const uLang::CExprMakeUnion& Expr = static_cast<const uLang::CExprMakeUnion&>(IrNode);
				return DoesExpressionNeedFailureContext(*Expr.Tag()) || DoesExpressionNeedFailureContext(*Expr.Payload());
			}
			case uLang::EAstNodeType::Invoke_UnionPayload:
			{
				const uLang::CExprUnionPayload& Expr = static_cast<const uLang::CExprUnionPayload&>(IrNode);
				return DoesExpressionNeedFailureContext(*Expr.Subject());
			}
			case uLang::EAstNodeType::Invoke_UnionTag:
			{
				const uLang::CExprUnionTag& Expr = static_cast<const uLang::CExprUnionTag&>(IrNode);
				return DoesExpressionNeedFailureContext(*Expr.Subject());
			}

			case uLang::EAstNodeType::Invoke_QueryValue:
				return DoesExpressionNeedFailureContext(*static_cast<const uLang::CExprQueryValue&>(IrNode).GetArgument());
			case uLang::EAstNodeType::Invoke_MakeArray:
				return DoSubExprsNeedFailureContext(static_cast<const uLang::CExprMakeArray&>(IrNode));
			case uLang::EAstNodeType::Invoke_MakeMap:
			{
				const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& SubExprs = static_cast<const uLang::CExprMakeMap&>(IrNode).GetSubExprs();
				for (int32 Index = 0; Index < SubExprs.Num(); ++Index)
				{
					const uLang::CExpressionBase& SubExpr = *SubExprs[Index];
					if (SubExpr.GetNodeType() == uLang::EAstNodeType::Literal_Function)
					{
						const uLang::CExprFunctionLiteral& ExprFunctionLiteral = static_cast<const uLang::CExprFunctionLiteral&>(SubExpr);
						if (DoesExpressionNeedFailureContext(*ExprFunctionLiteral.Domain()) || DoesExpressionNeedFailureContext(*ExprFunctionLiteral.Range()))
						{
							return true;
						}
					}
				}
				return false;
			}
			case uLang::EAstNodeType::Invoke_MakeTuple:
				return DoSubExprsNeedFailureContext(static_cast<const uLang::CExprMakeTuple&>(IrNode));
			case uLang::EAstNodeType::Invoke_TupleElement:
				return DoesExpressionNeedFailureContext(*static_cast<const uLang::CExprTupleElement&>(IrNode)._TupleExpr);

			case uLang::EAstNodeType::Invoke_Type:
			{
				const uLang::CExprInvokeType& Invocation = static_cast<const uLang::CExprInvokeType&>(IrNode);
				bool bArgRequiresFailureContext = DoesExpressionNeedFailureContext(*Invocation._Argument);
				if (Invocation._bIsFallible)
				{
					return bArgRequiresFailureContext || DoesExpressionNeedFailureContext(*Invocation._TypeAst);
				}
				else
				{
					return bArgRequiresFailureContext;
				}
			}
			case uLang::EAstNodeType::Invoke_PointerToReference:
				return DoesExpressionNeedFailureContext(*static_cast<const uLang::CExprPointerToReference&>(IrNode).Operand());
			case uLang::EAstNodeType::Invoke_ReferenceToValue:
				return DoesExpressionNeedFailureContext(*static_cast<const uLang::CExprReferenceToValue&>(IrNode).Operand());

			// Mutation requires a failure context so we can rollback.
			case uLang::EAstNodeType::Invoke_Set:
			case uLang::EAstNodeType::Invoke_NewPointer:
			case uLang::EAstNodeType::Assignment:
				return true;

			// TypeFormers
			case uLang::EAstNodeType::Invoke_TypeTypeFormer:
			case uLang::EAstNodeType::Invoke_ArrayFormer:
			case uLang::EAstNodeType::Invoke_GeneratorFormer:
			case uLang::EAstNodeType::Invoke_MapFormer:
			case uLang::EAstNodeType::Invoke_OptionFormer:
			case uLang::EAstNodeType::Invoke_Subtype:
			case uLang::EAstNodeType::Invoke_TupleType:
			case uLang::EAstNodeType::Invoke_Arrow:
				return false;
			case uLang::EAstNodeType::Invoke_ArchetypeInstantiation:
			{
				const uLang::CExprArchetypeInstantiation& Instantiation = static_cast<const uLang::CExprArchetypeInstantiation&>(IrNode);
				if (DoesExpressionNeedFailureContext(*Instantiation._ClassAst))
				{
					return true;
				}
				for (const uLang::TSRef<uLang::CExpressionBase>& Argument : Instantiation.Arguments())
				{
					if (DoesExpressionNeedFailureContext(*Argument))
					{
						return true;
					}
				}

				const uLang::CClass* ClassOrInterface = Instantiation.GetClassOrInterface(Config.InProgram);
				V_DIE_UNLESS_MSG(ClassOrInterface != nullptr, "An archetype instantiation did not have a valid class, struct, or interface type!");
				return ClassOrInterface->_ConstructorEffects.HasAny(uLang::EEffect::decides | uLang::EEffect::writes | uLang::EEffect::suspends);
			}

			// Flow Control
			case uLang::EAstNodeType::Flow_CodeBlock:
				return DoSubExprsNeedFailureContext(static_cast<const uLang::CExprCodeBlock&>(IrNode), Scope);
			case uLang::EAstNodeType::Flow_Let:
				return DoSubExprsNeedFailureContext(static_cast<const uLang::CExprLet&>(IrNode), Scope);
			// TODO: Defer requires more sophisticated analysis to keep track of the defer stack.
			case uLang::EAstNodeType::Flow_Defer:
				return true;
			case uLang::EAstNodeType::Flow_If:
			{
				const uLang::CExprIf& If = static_cast<const uLang::CExprIf&>(IrNode);
				bool bNeedsFailureContext = DoesExpressionNeedFailureContext(*If.GetCondition());
				bNeedsFailureContext = bNeedsFailureContext || (If.GetThenClause() ? DoesExpressionNeedFailureContext(*If.GetThenClause()) : false);
				bNeedsFailureContext = bNeedsFailureContext || (If.GetElseClause() ? DoesExpressionNeedFailureContext(*If.GetElseClause()) : false);
				return bNeedsFailureContext;
			}
			case uLang::EAstNodeType::Flow_Loop:
				return DoesExpressionNeedFailureContext(*static_cast<const uLang::CExprLoop&>(IrNode).Expr());
			case uLang::EAstNodeType::Flow_Break:
				return false;
			case uLang::EAstNodeType::Flow_Return:
			{
				if (uLang::CExpressionBase* Result = static_cast<const uLang::CExprReturn&>(IrNode).Result())
				{
					return DoesExpressionNeedFailureContext(*Result);
				}
				return false;
			}
			case uLang::EAstNodeType::Flow_ProfileBlock:
				return DoesExpressionNeedFailureContext(*static_cast<const uLang::CExprProfileBlock&>(IrNode).Expr());

			case uLang::EAstNodeType::Ir_AllOne:
				return DoesExpressionNeedFailureContext(*static_cast<const uLang::CIrAllOne&>(IrNode)._Iteration);
			case uLang::EAstNodeType::Ir_For:
				// Loop backedges push a full failure context to wait for a concrete index.
				return true;
			case uLang::EAstNodeType::Ir_IteratedBody:
			{
				if (Scope == EFailureContextScope::IterationHeader)
				{
					return false;
				}

				const uLang::CExpressionBase* Body{GetIteratedBodyExpression(static_cast<const uLang::CIrIteratedBody&>(IrNode))};
				return Body && DoesExpressionNeedFailureContext(*Body);
			}
			case uLang::EAstNodeType::Ir_ArrayAdd:
			case uLang::EAstNodeType::Ir_MapAdd:
				VERSE_UNREACHABLE();

			// Concurrency Primitives
			case uLang::EAstNodeType::Concurrent_Sync:
			case uLang::EAstNodeType::Concurrent_Rush:
			case uLang::EAstNodeType::Concurrent_Race:
			case uLang::EAstNodeType::Concurrent_Branch:
			case uLang::EAstNodeType::Concurrent_Spawn:
			case uLang::EAstNodeType::Concurrent_Await:
			case uLang::EAstNodeType::Concurrent_Batch:
			case uLang::EAstNodeType::Concurrent_Upon:
			case uLang::EAstNodeType::Concurrent_When:
				return true;

			case uLang::EAstNodeType::Definition:
			{
				const uLang::CExprDefinition& Definition = static_cast<const uLang::CExprDefinition&>(IrNode);
				const uLang::TSPtr<uLang::CExprIdentifierData>& Element = Definition.Element().As<uLang::CExprIdentifierData>();
				V_DIE_UNLESS(Element);
				bool bNeedsFailureContext = Element->_DataDefinition.IsVar();
				bNeedsFailureContext = bNeedsFailureContext || (Definition.Value() ? DoesExpressionNeedFailureContext(*Definition.Value()) : false);
				return bNeedsFailureContext;
			}
			case uLang::EAstNodeType::Definition_Data:
			{
				const uLang::CExprDataDefinition& Definition = static_cast<const uLang::CExprDataDefinition&>(IrNode);
				return Definition.Value() ? DoesExpressionNeedFailureContext(*Definition.Value()) : false;
			}

			case uLang::EAstNodeType::Definition_Enum:
			case uLang::EAstNodeType::Definition_Class:
			case uLang::EAstNodeType::Definition_Union:
			case uLang::EAstNodeType::Definition_Function:
			case uLang::EAstNodeType::Definition_Using:
			case uLang::EAstNodeType::Invoke_MakeNamed:
				return false;

			case uLang::EAstNodeType::Literal_Function:
			case uLang::EAstNodeType::Identifier_OverloadedFunction:
			case uLang::EAstNodeType::Identifier_Local:
			case uLang::EAstNodeType::Identifier_BuiltInMacro:
			case uLang::EAstNodeType::Invoke_UnaryArithmetic:
			case uLang::EAstNodeType::Invoke_BinaryArithmetic:
			case uLang::EAstNodeType::Invoke_Comparison:
			case uLang::EAstNodeType::Invoke_MakeRange:
			case uLang::EAstNodeType::Ir_ArrayUnsafeCall:
			case uLang::EAstNodeType::Ir_ConvertToDynamic:
			case uLang::EAstNodeType::Ir_ConvertFromDynamic:
			case uLang::EAstNodeType::Ir_DataOfDynamic:
			case uLang::EAstNodeType::Definition_IterationPair:
			case uLang::EAstNodeType::Definition_TypeAlias:
			case uLang::EAstNodeType::Definition_Import:
			case uLang::EAstNodeType::Definition_Where:
			case uLang::EAstNodeType::Definition_Var:
			case uLang::EAstNodeType::Flow_Iteration:
			case uLang::EAstNodeType::Literal_Path:
			case uLang::EAstNodeType::Identifier_Unresolved:
			case uLang::EAstNodeType::Concurrent_SyncIterated:
			case uLang::EAstNodeType::Concurrent_RushIterated:
			case uLang::EAstNodeType::Concurrent_RaceIterated:
			case uLang::EAstNodeType::Definition_Module:
			case uLang::EAstNodeType::Definition_ScopedAccessLevel:
			case uLang::EAstNodeType::Context_Project:
			case uLang::EAstNodeType::Context_CompilationUnit:
			case uLang::EAstNodeType::Context_Package:
			case uLang::EAstNodeType::Context_Snippet:
			default:
				V_DIE("Unexpected %s", GetAstNodeTypeInfo(IrNode.GetNodeType())._CppClassName);
				return false;
		}
	}

	CCodeResult CompileIdentifierClass(const uLang::CExprIdentifierClass& IrNode)
	{
		return CompileClassLiteral(*IrNode.GetClass(Config.InProgram));
	}

	/// Compile a type literal denoting `Class`, whether named directly, through a type alias, or
	/// as a class definition.
	CCodeResult CompileClassLiteral(const uLang::CClass& Class)
	{
		// A class named in a class member default initializer or module level data definition may be
		// instantiated there, through a `concrete_subtype` (see `CompileArchetype`), in which case its
		// default object must be initialized first.  Naming the class being initialized is fine.
		if (CurrentGlobalInitializer && Class._Generalized != CurrentGlobalInitializer)
		{
			GlobalInitializers.FindOrAdd(CurrentGlobalInitializer).ClassLiteralDependencies.AddUnique(Class._Generalized);
		}
		return SymbolToResult.Lookup(Class.Definition());
	}

	CCodeResult CompileIdentifierUnion(const uLang::CExprUnionType& IrNode)
	{
		return SymbolToResult.Lookup(IrNode.GetUnion(Config.InProgram)->Definition());
	}

	CCodeResult CompileIdentifierEnum(const uLang::CExprEnumerationType& IrNode)
	{
		return SymbolToResult.Lookup(IrNode.GetEnumeration(Config.InProgram)->Definition());
	}

	template <typename NodeType>
	CCodeResult GetIdentifierBase(const NodeType& IrNode, bool bNotifyWeakMapRefCall)
	{
		if (const uLang::CExpressionBase* ContextExpr = IrNode.Context().Get())
		{
			return CompileExpression(*ContextExpr, bNotifyWeakMapRefCall);
		}
		else
		{
			return Emitter.Self();
		}
	}

	bool IsCapture(const uLang::CCaptureScope* DefinitionCaptureScope)
	{
		return DefinitionCaptureScope && CaptureScope && DefinitionCaptureScope != CaptureScope;
	}

	CCodeResult CompileCapture(FLocation Location, const uLang::CDefinition& Definition, const uLang::CCaptureScope& DefinitionCaptureScope)
	{
		FValueOperand Scope = CaptureScopeValue;
		auto J = CaptureScope;
		const uLang::CCaptureScope* I;
		for (;;)
		{
			I = J;
			J = J->GetParentCaptureScope();
			V_DIE_UNLESS(J);
			if (J == &DefinitionCaptureScope)
			{
				break;
			}
			if (I->NumCaptures() != 0)
			{
				FRegisterIndex ParentScope = Emitter.AllocateRegister(Location);
				Emitter.LoadParentScope(Location, ParentScope, Scope);
				Scope = ParentScope;
			}
		}
		FRegisterIndex Result = Emitter.AllocateRegister(Location);
		const uint32* Index = I->GetCapture(Definition);
		V_DIE_UNLESS(Index);
		Emitter.LoadCapture(Location, Result, Scope, *Index);
		return Result;
	}

	CCodeResult CompileIdentifierData(const uLang::CExprIdentifierData& Ident, bool bNotifyWeakMapRefCall)
	{
		const uLang::CDataDefinition& Definition = GetBaseOverriddenPrototypeDefinition(Ident);

		if (Definition.HasAttributeClass(Config.InProgram._intrinsicClass, Config.InProgram))
		{
			if (Config.InProgram._NaNDefinition == &Definition)
			{
				return VValue(VFloat::NaN());
			}
			if (Config.InProgram._InfDefinition == &Definition)
			{
				return VValue(VFloat::Infinity());
			}

			VERSE_UNREACHABLE();
		}

		uLang::CScope& DefinitionScope = Definition._EnclosingScope;
		if (DefinitionScope.GetKind() == uLang::CScope::EKind::Class)
		{
			// To support code written before VerseFN::UploadedAtFNVersion::DisallowInstanceInAttributeExpression,
			// <localizes> members are lifted out of their containing class for use by attributes.
			if (bIsCompilingAttribute && Definition.HasAttributeClass(Config.InProgram._localizes, Config.InProgram))
			{
				return SymbolToResult.Lookup(&Definition);
			}

			CCodeResult Object = GetIdentifierBase(Ident, bNotifyWeakMapRefCall);
			FLocation Location = GetLocation(Ident);
			FRegisterIndex Result = Emitter.AllocateRegister(Location);
			Emitter.LoadField(
				Location,
				Config.Context,
				Result,
				AsValueOperand(Object),
				ToUniqueString(Config.Context, DecoratedName(Definition)));
			return CCodeResult(Result);
		}

		// Record module-level data access made in class member default initializers and module level data definitions.
		if (CurrentGlobalInitializer)
		{
			if (DefinitionScope.GetKind() == uLang::Cases<uLang::CScope::EKind::Snippet, uLang::CScope::EKind::ModulePart>)
			{
				GlobalInitializers.FindOrAdd(CurrentGlobalInitializer).Dependencies.AddUnique(DefinitionScope.GetModulePart());
			}
		}

		const uLang::CCaptureScope* DefinitionCaptureScope = Definition._EnclosingScope.GetCaptureScope();
		if (IsCapture(DefinitionCaptureScope))
		{
			return CompileCapture(GetLocation(Ident), Definition, *DefinitionCaptureScope);
		}

		return SymbolToResult.Lookup(&Definition);
	}

	CCodeResult CompileType(VPackage* Package, const uLang::CTypeBase* Type)
	{
		const uLang::CTypeBase& Canonical = uLang::SemanticTypeUtils::Canonicalize(*Type);
		const uLang::CNormalType& NormalType = Canonical.GetNormalType();
		switch (NormalType.GetKind())
		{
			case uLang::ETypeKind::False:
				return CCodeResult(GlobalFalse());
			case uLang::ETypeKind::True:
				return CCodeResult(GlobalTrue());
			case uLang::ETypeKind::Void:
				return CCodeResult(*VVoidType::Singleton);
			case uLang::ETypeKind::Any:
				return CCodeResult(*VAnyType::Singleton);
			case uLang::ETypeKind::Comparable:
				return CCodeResult(*VComparableType::Singleton);
			case uLang::ETypeKind::Logic:
				return CCodeResult(*VLogicType::Singleton);

			case uLang::ETypeKind::Int:
			{
				const uLang::CIntType& IntType = NormalType.AsChecked<uLang::CIntType>();
				return CCodeResult(VIntType::New(Config.Context,
					IntType.GetMin().IsFinite() ? VInt(Config.Context, IntType.GetMin().GetFiniteInt()) : VInt(),
					IntType.GetMax().IsFinite() ? VInt(Config.Context, IntType.GetMax().GetFiniteInt()) : VInt()));
			}

			case uLang::ETypeKind::Rational:
				return CCodeResult(*VRationalType::Singleton);

			case uLang::ETypeKind::Float:
			{
				const uLang::CFloatType& FloatType = NormalType.AsChecked<uLang::CFloatType>();
				return CCodeResult(VFloatType::New(Config.Context, VFloat(FloatType.GetMin()), VFloat(FloatType.GetMax())));
			}

			case uLang::ETypeKind::Char8:
				return CCodeResult(*VChar8Type::Singleton);
			case uLang::ETypeKind::Char32:
				return CCodeResult(*VChar32Type::Singleton);
			case uLang::ETypeKind::Range:
				return CCodeResult(*VRangeType::Singleton);

			case uLang::ETypeKind::Type:
			{
				const uLang::CTypeType& TypeType = NormalType.AsChecked<uLang::CTypeType>();
				CCodeResult UpperBoundResult = CompileType(Package, TypeType.PositiveType());
				return CCodeResult(VTypeType::New(Config.Context, UpperBoundResult.AsValue(), TypeType.Constraints()));
			}

			case uLang::ETypeKind::Class:
				return CompileClassLiteral(NormalType.AsChecked<uLang::CClass>());
			case uLang::ETypeKind::Enumeration:
				return SymbolToResult.Lookup(&NormalType.AsChecked<uLang::CEnumeration>());

			case uLang::ETypeKind::Union:
				return SymbolToResult.Lookup(NormalType.AsChecked<uLang::CUnion>().Definition());

			case uLang::ETypeKind::Array:
			{
				const uLang::CArrayType& ArrayType = NormalType.AsChecked<uLang::CArrayType>();
				CCodeResult ElementType = CompileType(Package, ArrayType.GetElementType());
				return CCodeResult(VArrayType::New(Config.Context, ElementType.AsValue()));
			}
			case uLang::ETypeKind::Generator:
			{
				const uLang::CGeneratorType& GeneratorType = NormalType.AsChecked<uLang::CGeneratorType>();
				CCodeResult ElementType = CompileType(Package, GeneratorType.GetElementType());
				return CCodeResult(VGeneratorType::New(Config.Context, ElementType.AsValue()));
			}
			case uLang::ETypeKind::Map:
			{
				const uLang::CMapType& MapType = NormalType.AsChecked<uLang::CMapType>();
				CCodeResult KeyType = CompileType(Package, MapType.GetKeyType());
				CCodeResult ValueType = CompileType(Package, MapType.GetValueType());
				return CCodeResult(VMapType::New(Config.Context, KeyType.AsValue(), ValueType.AsValue()));
			}
			case uLang::ETypeKind::Pointer:
			{
				const uLang::CPointerType& PointerType = NormalType.AsChecked<uLang::CPointerType>();
				CCodeResult ValueType = CompileType(Package, PointerType.PositiveValueType());
				return CCodeResult(VPointerType::New(Config.Context, ValueType.AsValue()));
			}

			case uLang::ETypeKind::Reference:
				return CCodeResult(*VReferenceType::Singleton);

			case uLang::ETypeKind::Option:
			{
				const uLang::COptionType& OptionType = NormalType.AsChecked<uLang::COptionType>();
				CCodeResult ValueType = CompileType(Package, OptionType.GetValueType());
				return CCodeResult(VOptionType::New(Config.Context, ValueType.AsValue()));
			}

			case uLang::ETypeKind::Tuple:
			{
				const uLang::CTupleType& IrType = NormalType.AsChecked<uLang::CTupleType>();
				VTupleType* TupleType = Config.TupleTypeCache.FindRef(&IrType);
				if (!TupleType)
				{
					uLang::CUTF8String MangledNameString = Private::GenerateQualifiedFNameStringFromType(&IrType);
					VUniqueString& MangledName = VUniqueString::New(Config.Context, FULangConversionUtils::ULangStrToFUtf8StringView(MangledNameString));
					bool bNew = false;
					TupleType = &VTupleType::New(Config.Context, Config.OutProgram, MangledName, IrType.Num(), bNew);
					if (bNew)
					{
						for (uint32 Index = 0; const uLang::CTypeBase* ElementType : IrType.GetElements())
						{
							VValue Element = CompileType(Package, ElementType).AsValue();
							TupleType->GetElements()[Index++].Set(Config.Context, Element);
						}
					}
					Config.TupleTypeCache.Add(&IrType, TupleType);
				}
				if (Package)
				{
					Package->NotifyUsedTupleType(Config.Context, TupleType);
				}
				return CCodeResult(*TupleType);
			}
			case uLang::ETypeKind::Function:
				return CCodeResult(*VFunctionType::Singleton);

			case uLang::ETypeKind::Persistable:
				return CCodeResult(*VPersistableType::Singleton);

			case uLang::ETypeKind::Object:
			case uLang::ETypeKind::Variable:
			case uLang::ETypeKind::Named:
			case uLang::ETypeKind::Unknown:
			case uLang::ETypeKind::Path:
			case uLang::ETypeKind::Module:
				VERSE_UNREACHABLE();
		}
	}

	CCodeResult CompileLiteralType(const uLang::CExprType& IrNode)
	{
		return CompileType(nullptr, IrNode.GetType());
	}

	CCodeResult CompileIdentifierTypeAlias(const uLang::CExprIdentifierTypeAlias& IrNode)
	{
		return CompileType(nullptr, IrNode._TypeAlias.GetType());
	}

	CCodeResult CompileIdentifierTypeVariable(const uLang::CExprIdentifierTypeVariable& IrNode)
	{
		if (const uLang::CDataDefinition* ExplicitParam = IrNode._TypeVariable._ExplicitParam)
		{
			uLang::CCaptureScope* TypeVariableCaptureScope = ExplicitParam->_EnclosingScope.GetCaptureScope();

			// Type parameters do not have useful values, and classes do not make them available
			// in the scope attached to methods. Do not treat them as captures.
			bool bIsTypeParameter = TypeVariableCaptureScope ? TypeVariableCaptureScope->AsScope()->_bIsParametricTypeScope : false;

			if (!bIsTypeParameter && IsCapture(TypeVariableCaptureScope))
			{
				return CompileCapture(GetLocation(IrNode), *ExplicitParam, *TypeVariableCaptureScope);
			}

			return SymbolToResult.Lookup(ExplicitParam);
		}

		// This is a type variable introduced by `where`
		// For now: Return false (= unknown type) and hope that it's not used
		return CCodeResult(GlobalFalse());
	}

	CCodeResult CompileIdentifierFunction(const uLang::CExprIdentifierFunction& IrNode, FValueOperand* OutMethodSelf = nullptr)
	{
		const uLang::CFunction& Function = IrNode._Function;
		const uLang::CScope& DefinitionScope = Function._EnclosingScope;
		if (DefinitionScope.GetKind() == uLang::CScope::EKind::Class)
		{
			CCodeResult Object = GetIdentifierBase(IrNode, /*bNotifyWeakMapRefCall*/ false);
			const uLang::CUTF8String FunctionName = Function.GetBaseOverriddenDefinition().GetPrototypeDefinition()->GetDecoratedName();
			VUniqueString& FieldName = ToUniqueString(Config.Context, FunctionName);
			FLocation Location = GetLocation(IrNode);
			FRegisterIndex Result = Emitter.AllocateRegister(Location);
			if (IrNode._bSuperQualified)
			{
				// NOTE: (yiliang.siew) This will be changed in the future so that `LoadField`/`CallWithSelf` will just work without making any extra `VFunction` allocation.
				Emitter.LoadFieldFromSuper(Location, Config.Context, Result, CaptureScopeValue, AsValueOperand(Object), FieldName);
			}
			else if (OutMethodSelf != nullptr)
			{
				if (!IrNode.Context().Get())
				{
					Object = CompileSelf(Location);
				}
				*OutMethodSelf = AsValueOperand(Object);
				Emitter.LoadFieldForCall(Location, Config.Context, Result, *OutMethodSelf, FieldName);
			}
			else
			{
				Emitter.LoadField(Location, Config.Context, Result, AsValueOperand(Object), FieldName);
			}
			return CCodeResult(Result);
		}

		// Record module-level function calls made in class member default initializers and module level data definitions.
		// TODO: This matches the BPVM, but is insufficient- the function body may reference other modules or classes.
		if (CurrentGlobalInitializer)
		{
			if (DefinitionScope.GetKind() == uLang::Cases<uLang::CScope::EKind::Snippet, uLang::CScope::EKind::ModulePart>)
			{
				GlobalInitializers.FindOrAdd(CurrentGlobalInitializer).Dependencies.AddUnique(DefinitionScope.GetModulePart());
			}
		}

		const uLang::CCaptureScope* FunctionCaptureScope = Function._EnclosingScope.GetCaptureScope();
		if (IsCapture(FunctionCaptureScope))
		{
			return CompileCapture(GetLocation(IrNode), Function, *FunctionCaptureScope);
		}

		return SymbolToResult.Lookup(&IrNode._Function);
	}

	CCodeResult CompileSelf(FLocation Location)
	{
		if (bIsCurrentlyCompilingConstructorBody)
		{
			FRegisterIndex UnwrappedSelf = Emitter.AllocateRegister(Location);
			Emitter.UnwrapNativeConstructorWrapper(Location, UnwrappedSelf, Emitter.Self());
			return UnwrappedSelf;
		}
		else
		{
			return Emitter.Self();
		}
	}

	TMap<const uLang::CFunction*, IntrinsicCallFn>& GetIntrinsicsMap()
	{
		if (IntrinsicsMap.IsEmpty())
		{
			IntrinsicsMap = TMap<const uLang::CFunction*, IntrinsicCallFn>{
				{   Config.InProgram._ComparableEqualOp, &EmitComparableEqualOp},
				{Config.InProgram._ComparableNotEqualOp,  &EmitBinaryOp<FOpNeq>},
				{         Config.InProgram._IntNegateOp,   &EmitUnaryOp<FOpNeg>},
				{            Config.InProgram._IntAddOp,  &EmitBinaryOp<FOpAdd>},
				{       Config.InProgram._IntSubtractOp,  &EmitBinaryOp<FOpSub>},
				{       Config.InProgram._IntMultiplyOp,  &EmitBinaryOp<FOpMul>},
				{         Config.InProgram._IntDivideOp,  &EmitBinaryOp<FOpDiv>},
				{        Config.InProgram._IntGreaterOp,   &EmitBinaryOp<FOpGt>},
				{   Config.InProgram._IntGreaterEqualOp,  &EmitBinaryOp<FOpGte>},
				{           Config.InProgram._IntLessOp,   &EmitBinaryOp<FOpLt>},
				{      Config.InProgram._IntLessEqualOp,  &EmitBinaryOp<FOpLte>},
				{              Config.InProgram._IntAbs,               &EmitAbs},
				{           Config.InProgram._IntBitAnd,            &EmitBitAnd},
				{            Config.InProgram._IntBitOr,             &EmitBitOr},
				{           Config.InProgram._IntBitXor,            &EmitBitXor},
				{           Config.InProgram._IntBitNot,            &EmitBitNot},
				{     Config.InProgram._IntBitShiftLeft,      &EmitBitShiftLeft},
				{    Config.InProgram._IntBitShiftRight,     &EmitBitShiftRight},
				{      Config.InProgram._ToCharFromInt,     &EmitToCharFromInt},
				{    Config.InProgram._ToChar32FromInt,   &EmitToChar32FromInt},
				{   Config.InProgram._ToCodeUnitFromChar,  &EmitToCodeUnitFromChar},
				{ Config.InProgram._ToCodePointFromChar32, &EmitToCodePointFromChar32},
				{ Config.InProgram._ToAsciiChar32FromChar, &EmitToAsciiChar32FromChar},
				{Config.InProgram._ToCharsFromChar32, &EmitToCharsFromChar32},
				{        Config.InProgram._RationalCeil,              &EmitCeil},
				{       Config.InProgram._RationalFloor,             &EmitFloor},
				{       Config.InProgram._FloatNegateOp,   &EmitUnaryOp<FOpNeg>},
				{          Config.InProgram._FloatAddOp,  &EmitBinaryOp<FOpAdd>},
				{     Config.InProgram._FloatSubtractOp,  &EmitBinaryOp<FOpSub>},
				{     Config.InProgram._FloatMultiplyOp,  &EmitBinaryOp<FOpMul>},
				{       Config.InProgram._FloatDivideOp,  &EmitBinaryOp<FOpDiv>},
				{      Config.InProgram._FloatGreaterOp,   &EmitBinaryOp<FOpGt>},
				{ Config.InProgram._FloatGreaterEqualOp,  &EmitBinaryOp<FOpGte>},
				{         Config.InProgram._FloatLessOp,   &EmitBinaryOp<FOpLt>},
				{    Config.InProgram._FloatLessEqualOp,  &EmitBinaryOp<FOpLte>},
				{            Config.InProgram._FloatAbs,               &EmitAbs},
				{         Config.InProgram._FloatToBits,       &EmitFloatToBits},
				{      Config.InProgram._IntBitsToFloat,    &EmitIntBitsToFloat},
				{  Config.InProgram._IntMultiplyFloatOp,  &EmitBinaryOp<FOpMul>},
				{  Config.InProgram._FloatMultiplyIntOp,  &EmitBinaryOp<FOpMul>},
				{        Config.InProgram._LogicQueryOp, &EmitUnaryOp<FOpQuery>},
				{       Config.InProgram._OptionQueryOp, &EmitUnaryOp<FOpQuery>},
				{           Config.InProgram._WeakMapOp,       &EmitWeakMapType},
				{       Config.InProgram._WeakMapCallOp,            &EmitLookup},
				{   Config.InProgram._WeakMapRefCallOp0,         &EmitRefLookup},
				{   Config.InProgram._WeakMapRefCallOp1,         &EmitRefLookup},
				{     Config.InProgram._FitsInPlayerMap,   &EmitFitsInPlayerMap},
				{        Config.InProgram._MapRefCallOp,         &EmitRefLookup},
				{           Config.InProgram._MapLength,            &EmitLength},
				{  Config.InProgram._MapConcatenateMaps,   &EmitConcatenateMaps},
				{        Config.InProgram._MapRemoveKey,         &EmitRemoveKey},
				{          Config.InProgram._ArrayAddOp,  &EmitBinaryOp<FOpAdd>},
				{         Config.InProgram._ArrayLength,            &EmitLength},
				{         Config.InProgram._ArrayCallOp,            &EmitLookup},
				{     Config.InProgram._ArrayRefCallOp0,         &EmitRefLookup},
				{     Config.InProgram._ArrayRefCallOp1,         &EmitRefLookup},
				{          Config.InProgram._UnsafeCast,        &EmitUnsafeCast},
				{     Config.InProgram._InitializerSelf,   &EmitInitializerSelf},
			};
		}

		return IntrinsicsMap;
	}

	TMap<const uLang::CFunction*, FastFailIntrinsicCallFn>& GetFastFailureIntrinsicsMap()
	{
		if (FastFailureIntrinsicsMap.IsEmpty())
		{
			FastFailureIntrinsicsMap = TMap<const uLang::CFunction*, FastFailIntrinsicCallFn>{
				{   Config.InProgram._ComparableEqualOp,         &EmitFastFailBinaryOp<FOpEqFastFail>},
				{Config.InProgram._ComparableNotEqualOp,        &EmitFastFailBinaryOp<FOpNeqFastFail>},
				{        Config.InProgram._IntGreaterOp,         &EmitFastFailBinaryOp<FOpGtFastFail>},
				{   Config.InProgram._IntGreaterEqualOp,        &EmitFastFailBinaryOp<FOpGteFastFail>},
				{           Config.InProgram._IntLessOp,         &EmitFastFailBinaryOp<FOpLtFastFail>},
				{      Config.InProgram._IntLessEqualOp,        &EmitFastFailBinaryOp<FOpLteFastFail>},
				{      Config.InProgram._FloatGreaterOp,         &EmitFastFailBinaryOp<FOpGtFastFail>},
				{ Config.InProgram._FloatGreaterEqualOp,        &EmitFastFailBinaryOp<FOpGteFastFail>},
				{         Config.InProgram._FloatLessOp,         &EmitFastFailBinaryOp<FOpLtFastFail>},
				{    Config.InProgram._FloatLessEqualOp,        &EmitFastFailBinaryOp<FOpLteFastFail>},
				{        Config.InProgram._LogicQueryOp,       &EmitFastFailUnaryOp<FOpQueryFastFail>},
				{       Config.InProgram._OptionQueryOp,       &EmitFastFailUnaryOp<FOpQueryFastFail>},
				{         Config.InProgram._ArrayCallOp, &EmitFastFailBinaryOp<FOpArrayIndexFastFail>},
			};
		}

		return FastFailureIntrinsicsMap;
	}

	uLang::TOptional<CCodeResult> TryCompileIntrinsicInvocation(const uLang::CExprInvocation& Invocation, bool bNotifyWeakMapRefCall)
	{
		if (Invocation.GetCallee()->GetNodeType() != uLang::EAstNodeType::Identifier_Function)
		{
			return {};
		}

		const auto& IdentifierFunction = static_cast<const uLang::CExprIdentifierFunction&>(*Invocation.GetCallee());
		if (!IdentifierFunction._Function.HasAttributeClass(Config.InProgram._intrinsicClass, Config.InProgram))
		{
			return {};
		}

		// Our intrinsics don't have more than 2 arguments
		TArray<uLang::CExpressionBase*, TFixedAllocator<2>> Arguments;

		if (uLang::CExpressionBase* ContextExpr = IdentifierFunction.Context().Get())
		{
			// Yes, prepend the context as the first argument
			Arguments.Add(ContextExpr);
		}

		// Collect the arguments
		{
			uLang::CExpressionBase& Argument = *Invocation.GetArgument();
			if (Argument.GetNodeType() == uLang::EAstNodeType::Invoke_MakeTuple)
			{
				const uLang::CExprMakeTuple& Tuple = static_cast<const uLang::CExprMakeTuple&>(Argument);
				for (const uLang::TSRef<uLang::CExpressionBase>& TupleArgument : Tuple.GetSubExprs())
				{
					Arguments.Add(TupleArgument.Get());
				}
			}
			else
			{
				Arguments.Add(&Argument);
			}
		}

		auto* IntrinsicFunc = &IdentifierFunction._Function;
		FFastFailureContext* Context = FastFailureContext.GetPtrOrNull();
		FastFailIntrinsicCallFn* EmitFastFailIntrinsicFn = Context ? GetFastFailureIntrinsicsMap().Find(IntrinsicFunc) : nullptr;
		IntrinsicCallFn* EmitIntrinsicFn = !EmitFastFailIntrinsicFn ? GetIntrinsicsMap().Find(IntrinsicFunc) : nullptr;
		if (EmitIntrinsicFn || EmitFastFailIntrinsicFn)
		{
			// Our intrinsics don't have more than 2 arguments
			TArray<FValueOperand, TFixedAllocator<2>> ArgumentOperands;

			// Skip Freeze in .Length which is readonly (does not apply to VAccessorRef)
			if ((IntrinsicFunc == Config.InProgram._ArrayLength || IntrinsicFunc == Config.InProgram._MapLength)
				&& Arguments[0]->GetNodeType() == uLang::EAstNodeType::Invoke_ReferenceToValue
				&& static_cast<const uLang::CExprReferenceToValue&>(*Arguments[0]).Operand()->GetNodeType() == uLang::EAstNodeType::Invoke_PointerToReference)
			{
				const auto& ReferenceToValue = static_cast<const uLang::CExprReferenceToValue&>(*Arguments[0]);
				CCodeResult Value = CompileExpression(*ReferenceToValue.Operand());

				FLocation ArgLocation = GetLocation(*Arguments[0]);
				FRegisterIndex Resolved = Emitter.AllocateRegister(ArgLocation);
				Emitter.FreezeIfAccessor(ArgLocation, Resolved, AsValueOperand(Value));

				const FLocation Location = GetLocation(Invocation);
				const FRegisterIndex Result = Emitter.AllocateRegister(Location);
				Emitter.LengthWithEffects(Location, Result, Resolved);
				return CCodeResult(Result);
			}

			// Notify the save service of persistent map writes
			if (EmitIntrinsicFn && *EmitIntrinsicFn == EmitRefLookup)
			{
				ArgumentOperands.Add(AsValueOperand(CompileExpression(*Arguments[0], bNotifyWeakMapRefCall)));
				ArgumentOperands.Add(AsValueOperand(CompileExpression(*Arguments[1])));
				CCodeResult Result = EmitRefLookup(
					Emitter,
					GetLocation(Invocation),
					ArgumentOperands,
					Config.OutProgram.GetIntrinsics());

				if (IntrinsicFunc == Config.InProgram._WeakMapRefCallOp0 && bNotifyWeakMapRefCall)
				{
					EmitNotifyPersistentMapMutation(
						Emitter,
						GetLocation(Invocation),
						ArgumentOperands,
						Config.OutProgram.GetIntrinsics());
				}

				return Result;
			}

			// Evaluate the arguments
			for (const uLang::CExpressionBase* Argument : Arguments)
			{
				ArgumentOperands.Add(AsValueOperand(CompileExpression(*Argument)));
			}

			if (EmitFastFailIntrinsicFn)
			{
				return (**EmitFastFailIntrinsicFn)(
					Emitter,
					*Context,
					GetLocation(Invocation),
					MoveTemp(ArgumentOperands));
			}
			else
			{
				return (**EmitIntrinsicFn)(
					Emitter,
					GetLocation(Invocation),
					MoveTemp(ArgumentOperands),
					Config.OutProgram.GetIntrinsics());
			}
		}

		if (Config.InProgram._ArrayAddAssignOp == IntrinsicFunc)
		{
			return CompileAssignmentImpl<FOpAdd>(*Arguments[0], *Arguments[1], /*bIsArrayAppend*/ true, Invocation.bResultUsed);
		}

		if (Config.InProgram._IntAddAssignOp == IntrinsicFunc
			|| Config.InProgram._FloatAddAssignOp == IntrinsicFunc)
		{
			return CompileAssignmentImpl<FOpAdd>(*Arguments[0], *Arguments[1]);
		}
		if (Config.InProgram._IntSubtractAssignOp == IntrinsicFunc
			|| Config.InProgram._FloatSubtractAssignOp == IntrinsicFunc)
		{
			return CompileAssignmentImpl<FOpSub>(*Arguments[0], *Arguments[1]);
		}
		if (Config.InProgram._IntMultiplyAssignOp == IntrinsicFunc
			|| Config.InProgram._FloatMultiplyAssignOp == IntrinsicFunc)
		{
			return CompileAssignmentImpl<FOpMul>(*Arguments[0], *Arguments[1]);
		}
		if (Config.InProgram._FloatDivideAssignOp == IntrinsicFunc)
		{
			return CompileAssignmentImpl<FOpDiv>(*Arguments[0], *Arguments[1]);
		}

		V_DIE("Unimplemented intrinsic %s", IntrinsicFunc->AsNameCString());
	}

	void CompileInvocationArguments(const uLang::CExprInvocation& Invocation, TArray<FValueOperand>& OutUnnamedArguments, TArray<TWriteBarrier<VUniqueString>>& OutNamedArguments, TArray<FValueOperand>& OutNamedArgumentsValues)
	{
		const uLang::EAstNodeType InvocationArgumentsNodeType = Invocation.GetArgument()->GetNodeType();
		if (InvocationArgumentsNodeType == uLang::EAstNodeType::Invoke_MakeTuple)
		{
			const uLang::CExprMakeTuple& Tuple = static_cast<const uLang::CExprMakeTuple&>(*Invocation.GetArgument());
			V_DIE_UNLESS(Tuple.GetSubExprs().Num() != 1);
			ProcessArguments(Tuple.GetSubExprs(), OutUnnamedArguments, OutNamedArguments, OutNamedArgumentsValues);
		}
		else if (InvocationArgumentsNodeType == uLang::EAstNodeType::Invoke_MakeNamed)
		{
			const uLang::CExprMakeNamed& MakeNamed = static_cast<const uLang::CExprMakeNamed&>(*Invocation.GetArgument());
			CCodeResult NamedResult = CompileExpression(*MakeNamed.GetValue());
			OutNamedArguments.Add({Config.Context, VUniqueString::New(Config.Context, FULangConversionUtils::ULangStringViewToFUtf8StringView(MakeNamed.GetName().AsStringView()))});
			OutNamedArgumentsValues.Add(AsValueOperand(NamedResult));
		}
		else
		{
			CCodeResult Arg = CompileExpression(*Invocation.GetArgument());
			OutUnnamedArguments.Add(AsValueOperand(Arg));
		}
	}

	// Separates named arguments into NamedArgs/NamedArgVals and transforms tuples of (Elem1, N named elements...) --> Elem1
	//
	// Note: This functions logic is currently relying on two assumptions about calls:
	//   a) (3, ?X:=5) cannot be written out of line, ie: Y:=(3, ?X:=5); MyFunc(Y)
	//   b) (3,) cannot be written at all.
	// if these assumptions become invalid then this logic will need to be updated.
	void ProcessArguments(const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& SubExprs, TArray<FValueOperand>& UnnamedArgs, TArray<TWriteBarrier<VUniqueString>>& NamedArgs, TArray<FValueOperand>& NamedArgVals)
	{
		using namespace uLang;
		UnnamedArgs.Reserve(UnnamedArgs.Num() + SubExprs.Num());

		for (int32 Index = 0; Index < SubExprs.Num(); ++Index)
		{
			EAstNodeType NodeType = SubExprs[Index]->GetNodeType();
			if (NodeType == EAstNodeType::Invoke_MakeNamed)
			{
				const CExprMakeNamed& MakeNamed = static_cast<const CExprMakeNamed&>(*SubExprs[Index]);
				CCodeResult Result = CompileExpression(*MakeNamed.GetValue());
				NamedArgs.Add({Config.Context, VUniqueString::New(Config.Context, FULangConversionUtils::ULangStringViewToFUtf8StringView(MakeNamed.GetName().AsStringView()))});
				NamedArgVals.Add(AsValueOperand(Result));
			}
			else if (NodeType == EAstNodeType::Invoke_MakeTuple)
			{
				const CExprMakeTuple& Tuple = static_cast<const CExprMakeTuple&>(*SubExprs[Index]);
				::TArray<FValueOperand> NestedElements;
				ProcessArguments(Tuple.GetSubExprs(), NestedElements, NamedArgs, NamedArgVals);

				if (NestedElements.Num() == 1) // only 1 unnamed element in tuple
				{
					UnnamedArgs.Add(NestedElements[0]);
				}
				else
				{
					FLocation Location = GetLocation(Tuple);
					const FRegisterIndex Result = Emitter.AllocateRegister(Location);
					Emitter.NewArray(Location, Result, MoveTemp(NestedElements));
					UnnamedArgs.Add(AsValueOperand(Result));
				}
			}
			else
			{
				CCodeResult SubExpr = CompileExpression(*SubExprs[Index]);
				UnnamedArgs.Add(AsValueOperand(SubExpr));
			}
		}
	}

	CCodeResult CompileInvocation(const uLang::CExprInvocation& Invocation, bool bNotifyWeakMapRefCall)
	{
		// Record constructor calls made in class member default initializers and module level data definitions.
		if (CurrentGlobalInitializer)
		{
			uLang::CExpressionBase* CalleeExpr = Invocation.GetCallee();
			if (CalleeExpr->GetNodeType() == uLang::EAstNodeType::Identifier_Function)
			{
				const uLang::CFunction& CalleeFunction = static_cast<uLang::CExprIdentifierFunction*>(CalleeExpr)->_Function;
				// clang-format off
				if (CalleeFunction.HasAttributeClass(Config.InProgram._constructorClass, Config.InProgram) ||
					&CalleeFunction == Config.InProgram._MakeMessageInternalFunction.Get() ||
					&CalleeFunction == Config.InProgram._MakeMessageLiteralFunction.Get() ||
					&CalleeFunction == Config.InProgram._MakeAssetFunction.Get() ||
					&CalleeFunction == Config.InProgram._MakeCollisionProfileFunction.Get() ||
					&CalleeFunction == Config.InProgram._MakeProxyListenableFunction.Get())
				// clang-format on
				{
					const uLang::CTypeBase* ReturnType = Invocation.GetResultType(Config.InProgram);
					uLang::CClass* Class = ReturnType->GetNormalType().AsChecked<uLang::CClass>()._Generalized;
					GlobalInitializers.FindOrAdd(CurrentGlobalInitializer).Dependencies.AddUnique(Class);

					if (&CalleeFunction == Config.InProgram._MakeCollisionProfileFunction.Get())
					{
						const uLang::TSRef<uLang::CExpressionBase>& Argument = Invocation.GetArgument();
						V_DIE_UNLESS(Argument->GetNodeType() == uLang::EAstNodeType::Invoke_MakeTuple);
						const uLang::TSRef<uLang::CExprMakeTuple>& MakeTuple = Argument.As<uLang::CExprMakeTuple>();
						V_DIE_UNLESS(MakeTuple->SubExprNum() == 2);
						const uLang::TSRef<uLang::CExpressionBase>& Type = MakeTuple->GetSubExprs()[0];
						const uLang::CTypeBase* ArgumentType = Type->GetResultType(Config.InProgram);
						const uLang::CTypeBase* TypeArgument = ArgumentType->GetNormalType().AsChecked<uLang::CTypeType>().PositiveType();
						uLang::CClass* ClassArgument = TypeArgument->GetNormalType().AsChecked<uLang::CClass>()._Generalized;
						GlobalInitializers.FindOrAdd(CurrentGlobalInitializer).Dependencies.AddUnique(ClassArgument);
					}
				}
			}
		}

		if (uLang::TOptional<CCodeResult> Result = TryCompileIntrinsicInvocation(Invocation, bNotifyWeakMapRefCall))
		{
			return *Result;
		}

		FValueOperand MethodSelf;
		CCodeResult Callee{[this, &Invocation, &MethodSelf]() -> CCodeResult {
			uLang::CExpressionBase* CalleeExpression{Invocation.GetCallee()};
			if (const uLang::CExprIdentifierFunction* Identifier = uLang::AsNullable<uLang::CExprIdentifierFunction>(CalleeExpression))
			{
				return CompileIdentifierFunction(*Identifier, &MethodSelf);
			}
			return CompileExpression(*CalleeExpression);
		}()};

		// We don't have a way to distinguish making a tuple vs taking a single param
		// if we can invoke a function like F(10) where F is defined as F(X:tuple(int))
		// and also another function G(10) and defined as G(X:int). The above example
		// with F is a type error. We strongly rely on this not being an AST that we
		// generate. Right now, single-arg function calls won't go through MakeTuple nodes
		// at all.
		TArray<FValueOperand> UnnamedArguments;
		TArray<TWriteBarrier<VUniqueString>> NamedArguments;
		TArray<FValueOperand> NamedArgumentsValues;
		CompileInvocationArguments(Invocation, UnnamedArguments, NamedArguments, NamedArgumentsValues);

		FLocation Location = GetLocation(Invocation);
		FRegisterIndex Result = Emitter.AllocateRegister(Location);
		const bool bCalleeYields{Invocation.GetResolvedCalleeType()->GetEffects()[uLang::EEffect::suspends]};

		if (MethodSelf)
		{
			Emitter.CallWithSelf(
				Location,
				Result,
				AsValueOperand(Callee),
				MethodSelf,
				MoveTemp(UnnamedArguments),
				MoveTemp(NamedArguments),
				MoveTemp(NamedArgumentsValues),
				bCalleeYields);
		}
		else
		{
			Emitter.Call(
				Location,
				Result,
				AsValueOperand(Callee),
				MoveTemp(UnnamedArguments),
				MoveTemp(NamedArguments),
				MoveTemp(NamedArgumentsValues),
				bCalleeYields);
		}

		return CCodeResult(Result);
	}

	CCodeResult CompileInvokeType(const uLang::CExprInvokeType& Invocation)
	{
		if (Invocation._bIsFallible)
		{
			CCodeResult Callee = CompileExpression(*Invocation._TypeAst);
			CCodeResult Argument = CompileExpression(*Invocation._Argument);
			FLocation Location = GetLocation(Invocation);
			FRegisterIndex Result = Emitter.AllocateRegister(Location);
			if (FFastFailureContext* FailureContext = FastFailureContext.GetPtrOrNull())
			{
				Emitter.TypeCastFastFail(Location, Result, FailureContext->LeniencyIndicator, AsValueOperand(Callee), AsValueOperand(Argument), FailureContext->OnFail);
			}
			else
			{
				Emitter.Call(
					Location,
					Result,
					AsValueOperand(Callee),
					TArray<FValueOperand>{AsValueOperand(Argument)},
					TArray<TWriteBarrier<VUniqueString>>{},
					TArray<FValueOperand>{},
					/*bCalleeYields*/ false);
			}
			return CCodeResult(Result);
		}
		else
		{
			// If the type cast cannot fail, no need to generate code for it
			// i.e. pass the argument straight through
			return CompileExpression(*Invocation._Argument);
		}
	}

	FFailureContextId PushFailureContext(FLocation Location, FOpEmitter::FLabel OnFail)
	{
		V_DIE_IF_MSG(FastFailureContext.IsSet(), "Full failure context nested inside of a fast failure context");
		FFailureContextId Id = Emitter.GetNextFailureContextId();
		Emitter.BeginFailureContext(Location, OnFail, Id);
		return Id;
	}

	void PopFailureContext(FLocation Location, FFailureContextId Id, FOpEmitter::FLabel OnDone)
	{
		Emitter.EndFailureContext(Location, OnDone, Id);
	}

	TOptional<FFastFailureContext> PushFastFailureContext(FLocation Location, FOpEmitter::FLabel OnFail)
	{
		const FRegisterIndex LeniencyToken = Emitter.AllocateRegister(Location);
		TOptional<FFastFailureContext> OldContext = FastFailureContext;
		FastFailureContext = {OnFail, LeniencyToken};
		return OldContext;
	}

	void PopFastFailureContext(FLocation Location, TOptional<FFastFailureContext> OldContext, FOpEmitter::FLabel OnDone)
	{
		V_DIE_UNLESS_MSG(FastFailureContext.IsSet(), "`PopFastFailureContext` called without a failure context pushed");

		FRegisterIndex LeniencyToken = FastFailureContext.GetValue().LeniencyIndicator;
		FastFailureContext = OldContext;
		if (FFastFailureContext* Context = FastFailureContext.GetPtrOrNull())
		{
			FRegisterIndex OuterLeniencyToken = Context->LeniencyIndicator;
			Emitter.EndFastFailureContext(Location, OuterLeniencyToken, LeniencyToken, OnDone);
		}
		else
		{
			FRegisterIndex OuterLeniencyToken = Emitter.AllocateRegister(Location);
			Emitter.EndFastFailureContext(Location, OuterLeniencyToken, LeniencyToken, OnDone);
		}
	}

	template <typename FuncType>
	CCodeResult CompileExprInFailureContext(FLocation Location, const uLang::CExpressionBase& Expr, FuncType&& Compile, FOpEmitter::FLabel OnFail, FOpEmitter::FLabel OnDone, EFailureContextScope Scope = EFailureContextScope::Expression)
	{
		CCodeResult Value;
		if (DoesExpressionNeedFailureContext(Expr, Scope))
		{
			FFailureContextId Id = PushFailureContext(Location, OnFail);
			Value = Compile(Id, Expr);
			PopFailureContext(Location, Id, OnDone);
		}
		else
		{
			TOptional<FFastFailureContext> OldContext = PushFastFailureContext(Location, OnFail);
			Value = Compile(NullOpt, Expr);
			PopFastFailureContext(Location, OldContext, OnDone);
		}
		return Value;
	}

	CCodeResult ExprInFailureContext(FLocation Location, const uLang::CExpressionBase& Expr, FOpEmitter::FLabel OnFail, FOpEmitter::FLabel OnDone)
	{
		auto Compile = [this](TOptional<FFailureContextId> Id, const uLang::CExpressionBase& Expr) {
			return CompileExpression(Expr);
		};
		return CompileExprInFailureContext(Location, Expr, Compile, OnFail, OnDone);
	}

	CCodeResult CompileQueryValue(const uLang::CExprQueryValue& IrNode)
	{
		FLocation Location = GetLocation(IrNode);
		CCodeResult Argument = CompileExpression(*IrNode.GetArgument());
		FRegisterIndex Result = Emitter.AllocateRegister(Location);
		if (FFastFailureContext* FastFail = FastFailureContext.GetPtrOrNull())
		{
			Emitter.QueryFastFail(Location, Result, FastFail->LeniencyIndicator, AsValueOperand(Argument), FastFail->OnFail);
		}
		else
		{
			Emitter.Query(Location, Result, AsValueOperand(Argument));
		}
		return CCodeResult(Result);
	}

	CCodeResult CompileMakeOption(const uLang::CExprMakeOption& IrNode)
	{
		if (IrNode.Operand())
		{
			FLocation Location = GetLocation(IrNode);
			const FRegisterIndex Option = Emitter.AllocateRegister(Location);
			const FOpEmitter::FLabel OnFailureLabel = Emitter.AllocateLabel();
			const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

			CCodeResult Value = ExprInFailureContext(Location, *IrNode.Operand(), OnFailureLabel, Done);

			Emitter.NewOption(Location, Option, AsValueOperand(Value));
			Emitter.EndBranch(Location, Done);

			Emitter.BindLabel(OnFailureLabel);
			Emitter.Move(Location, Option, Emitter.AllocateConstant(GlobalFalse()));
			Emitter.EndBranch(Location, Done);

			Emitter.BindLabel(Done);
			return CCodeResult(Option);
		}
		else
		{
			return CCodeResult(GlobalFalse());
		}
	}

	CCodeResult CompileMakeUnion(const uLang::CExprMakeUnion& IrNode)
	{
		FLocation Location = GetLocation(IrNode);
		CCodeResult TagResult = CompileExpression(*IrNode.Tag());
		CCodeResult PayloadResult = CompileExpression(*IrNode.Payload());
		FRegisterIndex Variant = Emitter.AllocateRegister(Location);
		Emitter.NewUnionVariant(Location, Variant, AsValueOperand(TagResult), AsValueOperand(PayloadResult));
		return CCodeResult(Variant);
	}

	CCodeResult CompileUnionPayload(const uLang::CExprUnionPayload& IrNode)
	{
		FLocation Location = GetLocation(IrNode);
		CCodeResult SubjectResult = CompileExpression(*IrNode.Subject());
		FRegisterIndex Payload = Emitter.AllocateRegister(Location);
		Emitter.GetUnionVariantPayload(Location, Payload, AsValueOperand(SubjectResult));
		return CCodeResult(Payload);
	}

	CCodeResult CompileUnionTag(const uLang::CExprUnionTag& IrNode)
	{
		FLocation Location = GetLocation(IrNode);
		CCodeResult SubjectResult = CompileExpression(*IrNode.Subject());
		FRegisterIndex Tag = Emitter.AllocateRegister(Location);
		Emitter.GetUnionVariantTag(Location, Tag, AsValueOperand(SubjectResult));
		return CCodeResult(Tag);
	}

	CCodeResult CompileShortCircuitAnd(const uLang::CExprShortCircuitAnd& IrNode)
	{
		// NOTE: Since we're replicating how failure contexts function,
		// we only have to care about fast failure in places that emit new contexts or fail.
		CompileExpression(*IrNode.Lhs());
		return CompileExpression(*IrNode.Rhs());
	}

	CCodeResult CompileShortCircuitOr(const uLang::CExprShortCircuitOr& IrNode)
	{
		FLocation Location = GetLocation(IrNode);

		const FRegisterIndex Register = Emitter.AllocateRegister(Location);
		const FOpEmitter::FLabel RhsLabel = Emitter.AllocateLabel();
		const FOpEmitter::FLabel EndOrLabel = Emitter.AllocateLabel();

		CCodeResult Lhs = ExprInFailureContext(Location, *IrNode.Lhs(), RhsLabel, EndOrLabel);
		Emitter.Move(Location, Register, AsValueOperand(Lhs));
		Emitter.EndBranch(Location, EndOrLabel);

		Emitter.BindLabel(RhsLabel);
		CompileEndBranchScope(Location, EndOrLabel, [&] {
			CCodeResult Rhs = CompileExpression(*IrNode.Rhs());
			Emitter.MoveTrailed(Location, Register, AsValueOperand(Rhs));
		});

		Emitter.BindLabel(EndOrLabel);
		return CCodeResult(Register);
	}

	CCodeResult CompileLogicalNot(const uLang::CExprLogicalNot& IrNode)
	{
		FLocation Location = GetLocation(IrNode);

		const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
		ExprInFailureContext(Location, *IrNode.Operand(), DoneLabel, DoneLabel);

		if (FFastFailureContext* Context = FastFailureContext.GetPtrOrNull())
		{
			Emitter.QueryFastFail(Location, Emitter.AllocateRegister(Location), Context->LeniencyIndicator, Emitter.AllocateConstant(GlobalFalse()), Context->OnFail);
		}
		else
		{
			Emitter.Fail(Location);
		}

		Emitter.BindLabel(DoneLabel);
		return CCodeResult(Emitter.AllocateConstant(VValue(GlobalFalse())));
	}

	struct FEscapeThunk
	{
		FRegisterIndex Semaphore;
		FRegisterIndex ThunkParam;
		FRegisterIndex ResumeParam;

		FConstantIndex ResumeLabel;
		FConstantIndex ReturnLabel;

		bool bInvoked = false;
	};

	template <typename CompileFuncType>
	CCodeResult CompileTaskEscapeScope(
		FLocation Location,
		FEscapeThunk& EscapeThunk,
		FRegisterIndex EscapeSemaphore,
		CompileFuncType&& CompileBody)
	{
		TGuardValue<uLang::TOptional<FDeferThunk>> GuardReturnThunk(
			ReturnDeferThunk,
			FDeferThunk(Emitter.AllocateLabel(), Emitter.AllocateRegisterNoReset()));

		CCodeResult Result = CompileBody();

		if (ReturnDeferThunk->bInvoked)
		{
			FOpEmitter::FLabel EndArmLabel = Emitter.AllocateLabel();
			Emitter.Jump(Location, EndArmLabel);

			Emitter.BindLabel(ReturnDeferThunk->ThunkLabel);
			Emitter.EndTask(
				Location,
				EscapeThunk.ThunkParam,
				EscapeThunk.ResumeParam,
				ReturnDeferThunk->ThunkParam,
				EscapeThunk.ReturnLabel,
				EscapeSemaphore);
			EscapeThunk.bInvoked = true;

			Emitter.BindLabel(EndArmLabel);
		}

		return Result;
	}

	template <typename CompileFuncType>
	CCodeResult CompileEscapeScope(FLocation Location, CompileFuncType&& CompileBody)
	{
		FEscapeThunk EscapeThunk;

		EscapeThunk.Semaphore = Emitter.AllocateRegister(Location);
		Emitter.NewSemaphore(Location, EscapeThunk.Semaphore);

		EscapeThunk.ThunkParam = Emitter.AllocateRegister(Location);
		Emitter.Move(Location, EscapeThunk.ThunkParam, FValueOperand());

		EscapeThunk.ResumeParam = Emitter.AllocateRegister(Location);
		Emitter.Move(Location, EscapeThunk.ResumeParam, FValueOperand());

		TArray<FOpEmitter::FLabel, TInlineAllocator<2>> SwitchLabels;
		auto AllocateSwitchIndex = [&](FOpEmitter::FLabel Label) {
			int32 Index = SwitchLabels.Num();
			SwitchLabels.Add(Label);
			return Emitter.AllocateConstant(VValue::FromInt32(Index));
		};

		FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
		EscapeThunk.ResumeLabel = AllocateSwitchIndex(ResumeLabel);
		FOpEmitter::FLabel ReturnLabel = Emitter.AllocateLabel();
		EscapeThunk.ReturnLabel = AllocateSwitchIndex(ReturnLabel);

		CompileBody(EscapeThunk);

		Emitter.WaitSemaphore(Location, EscapeThunk.Semaphore, 1);
		if (EscapeThunk.bInvoked)
		{
			Emitter.Switch(Location, EscapeThunk.ResumeParam, SwitchLabels);

			Emitter.BindLabel(ReturnLabel);
			if (ReturnDeferThunk)
			{
				ReturnDeferThunk->bInvoked = true;
				Emitter.Reset(Location, ReturnDeferThunk->ThunkParam);
				Emitter.Move(Location, ReturnDeferThunk->ThunkParam, EscapeThunk.ThunkParam);
				Emitter.Jump(Location, ReturnDeferThunk->ThunkLabel);
			}
			else
			{
				EmitReturn(Location, EscapeThunk.ThunkParam);
			}

			Emitter.BindLabel(ResumeLabel);
		}

		FRegisterIndex Result = Emitter.AllocateRegister(Location);
		Emitter.Move(Location, Result, EscapeThunk.ThunkParam);
		return CCodeResult(Result);
	}

	CCodeResult CompileSync(const uLang::CExprSync& IrNode)
	{
		using namespace uLang;

		FLocation Location = GetLocation(IrNode);

		uLang::TArray<uLang::TSRef<uLang::CExpressionBase>> SubExprs = IrNode.GetSubExprs();

		::TArray<FValueOperand> Results;
		Results.Reserve(SubExprs.Num());

		CompileEscapeScope(Location, [&](FEscapeThunk& EscapeThunk) {
			FRegisterIndex Parent = Emitter.AllocateRegister(Location);
			Emitter.SelfTask(Location, Parent);
			CompileTaskScope(Location, Parent, EscapeThunk.ThunkParam, EscapeThunk.ResumeParam, EscapeThunk.ResumeLabel, EscapeThunk.Semaphore, [&] {
				FRegisterIndex Parent = Emitter.AllocateRegister(Location);
				Emitter.SelfTask(Location, Parent);

				FRegisterIndex Semaphore = Emitter.AllocateRegister(Location);
				Emitter.NewSemaphore(Location, Semaphore);

				FRegisterIndex ResultSemaphore = Emitter.AllocateRegister(Location);
				Emitter.NewSemaphore(Location, ResultSemaphore);

				FOpEmitter::FLabel Wait = Emitter.AllocateLabel();
				for (TSPtr<CExpressionBase> SubExpr : SubExprs)
				{
					FLocation SubLocation = GetLocation(*SubExpr);
					Emitter.JumpIfInitialized(SubLocation, EscapeThunk.ThunkParam, Wait);
					FRegisterIndex Result = Emitter.AllocateRegister(SubLocation);
					Emitter.Move(SubLocation, Result, FValueOperand());
					CompileTaskScope(
						SubLocation,
						Parent,
						Result,
						Emitter.NoRegister(),
						FValueOperand(),
						ResultSemaphore,
						[&] {
							return CompileTaskEscapeScope(
								SubLocation, EscapeThunk, Semaphore, [&] { return CompileExpression(*SubExpr); });
						});
					Results.Add(Result);
				}

				Emitter.BindLabel(Wait);
				if (EscapeThunk.bInvoked)
				{
					CompileTaskScope(Location, Parent, Emitter.NoRegister(), Emitter.NoRegister(), FValueOperand(), Semaphore, [&] {
						Emitter.WaitSemaphore(Location, ResultSemaphore, Results.Num());
						return CCodeResult();
					});
					Emitter.WaitSemaphore(Location, Semaphore, 1);
				}
				else
				{
					Emitter.WaitSemaphore(Location, ResultSemaphore, Results.Num());
				}

				return CCodeResult();
			});
		});

		FRegisterIndex Result = Emitter.AllocateRegister(Location);
		Emitter.NewArray(Location, Result, ::MoveTemp(Results));
		return Result;
	}

	CCodeResult CompileRush(const uLang::CExprRush& IrNode)
	{
		using namespace uLang;

		FLocation Location = GetLocation(IrNode);

		uLang::TArray<uLang::TSRef<uLang::CExpressionBase>> SubExprs = IrNode.GetSubExprs();

		return CompileEscapeScope(Location, [&](FEscapeThunk& EscapeThunk) {
			FRegisterIndex Parent = Emitter.AllocateRegister(Location);
			Emitter.SelfTask(Location, Parent);
			for (TSPtr<CExpressionBase> SubExpr : SubExprs)
			{
				FLocation SubLocation = GetLocation(*SubExpr);
				CompileTaskScope(
					SubLocation,
					Parent,
					EscapeThunk.ThunkParam,
					EscapeThunk.ResumeParam,
					EscapeThunk.ResumeLabel,
					EscapeThunk.Semaphore,
					[&] {
						return CompileTaskEscapeScope(
							SubLocation, EscapeThunk, EscapeThunk.Semaphore, [&] { return CompileExpression(*SubExpr); });
					});
			}
		});
	}

	CCodeResult CompileRace(const uLang::CExprRace& IrNode)
	{
		using namespace uLang;

		FLocation Location = GetLocation(IrNode);

		uLang::TArray<uLang::TSRef<uLang::CExpressionBase>> SubExprs = IrNode.GetSubExprs();

		return CompileEscapeScope(Location, [&](FEscapeThunk& EscapeThunk) {
			FRegisterIndex Parent = Emitter.AllocateRegister(Location);
			Emitter.SelfTask(Location, Parent);
			CompileTaskScope(Location, Parent, Emitter.NoRegister(), Emitter.NoRegister(), FValueOperand(), EscapeThunk.Semaphore, [&] {
				FRegisterIndex Parent = Emitter.AllocateRegister(Location);
				Emitter.SelfTask(Location, Parent);

				FRegisterIndex Semaphore = Emitter.AllocateRegister(Location);
				Emitter.NewSemaphore(Location, Semaphore);

				FOpEmitter::FLabel Wait = Emitter.AllocateLabel();
				for (TSPtr<CExpressionBase> SubExpr : SubExprs)
				{
					FLocation SubLocation = GetLocation(*SubExpr);
					Emitter.JumpIfInitialized(SubLocation, EscapeThunk.ThunkParam, Wait);
					CompileTaskScope(
						SubLocation,
						Parent,
						EscapeThunk.ThunkParam,
						EscapeThunk.ResumeParam,
						EscapeThunk.ResumeLabel,
						Semaphore,
						[&] {
							return CompileTaskEscapeScope(
								SubLocation, EscapeThunk, Semaphore, [&] { return CompileExpression(*SubExpr); });
						});
				}

				Emitter.BindLabel(Wait);
				Emitter.WaitSemaphore(Location, Semaphore, 1);

				return CCodeResult();
			});
		});
	}

	CCodeResult CompileSpawn(FLocation Location, FValueOperand Parent, const uLang::CCaptureControlScope* Scope, const uLang::CExpressionBase& Expr)
	{
		if (Scope)
		{
			return CompileTaskClosure(
				Location,
				Parent,
				*Scope,
				[&](FVmCodeGeneratorImpl& This) { return This.CompileExpression(Expr); });
		}
		else
		{
			return CompileTaskScope(
				Location,
				Parent,
				Emitter.NoRegister(),
				Emitter.NoRegister(),
				FValueOperand(),
				FValueOperand(),
				[&] { return CompileExpression(Expr); });
		}
	}

	CCodeResult CompileBranch(const uLang::CExprBranch& IrNode)
	{
		FLocation Location = GetLocation(IrNode);
		FRegisterIndex Parent = Emitter.AllocateRegister(Location);
		Emitter.SelfTask(Location, Parent);
		CompileSpawn(Location, Parent, IrNode._Scope, *IrNode.Expr());
		return {};
	}

	CCodeResult CompileSpawn(const uLang::CExprSpawn& IrNode)
	{
		return CompileSpawn(GetLocation(IrNode), FValueOperand(), IrNode._Scope, *IrNode.Expr());
	}

	// Set up `CompileBody` as the body of a task, to be run after `BeginTask` or `CallTask`.
	template <typename FuncType>
	void CompileTaskBody(
		FLocation Location,
		FRegisterIndex Write,
		FRegisterIndex Switch,
		FValueOperand Which,
		FValueOperand Signal,
		FuncType&& CompileBody)
	{
		TGuardValue<uLang::TOptional<FDeferThunk>> GuardCancelThunk(CancelDeferThunk, FDeferThunk(Emitter.AllocateLabel()));
		Emitter.EnterUnwindRegion(CancelDeferThunk->ThunkLabel);
		CCodeResult Result = CompileBody();
		// If EndTask suspends, it resumes here.
		{
			Emitter.NoteUnwind();
			CancelDeferThunk->bInvoked = true;
		}
		Emitter.LeaveUnwindRegion(); // This unwind region is inclusive of the EndTask instruction.
		Emitter.BindLabel(CancelDeferThunk->ThunkLabel);
		Emitter.EndTask(Location, Write, Switch, AsValueOperand(Result), Which, Signal);
	}

	// Wrap `CompileBody` in a new task, handling the task's result and cancellation.
	//
	// Structured parent/child task synchronization uses a combination of a register `Write` and a semaphore `Signal`.
	// The EndTask instruction synchronizes with the parent task after canceling any remaining child tasks:
	// First, if `Write` holds an uninitialized VValue, it is overwritten with the task result.
	// Second, if `Signal` is present, it is signaled once, potentially resuming the parent.
	//
	// To support control flow that escapes the task, the `Write` register is paired with an optional `Switch`,
	// by convention used to specify a jump target in the parent task.
	template <typename FuncType>
	FRegisterIndex CompileTaskScope(
		FLocation Location,
		FValueOperand Parent,
		FRegisterIndex Write,
		FRegisterIndex Switch,
		FValueOperand Which,
		FValueOperand Signal,
		FuncType&& CompileBody)
	{
		FRegisterIndex Task = Emitter.AllocateRegister(Location);
		FOpEmitter::FLabel Yield = Emitter.AllocateLabel();
		Emitter.BeginTask(Location, Task, Parent, /*bAddToTaskGroup*/ true, Yield);
		CompileTaskBody(Location, Write, Switch, Which, Signal, CompileBody);
		Emitter.BindLabel(Yield);
		return Task;
	}

	template <typename FuncType>
	FRegisterIndex CompileTaskClosure(
		FLocation Location,
		FValueOperand Parent,
		const uLang::CCaptureControlScope& Scope,
		FuncType&& CompileBody)
	{
		FRegisterIndex Callee = CompileClosure(Location, Scope, [&](FVmCodeGeneratorImpl& This) {
			This.CompileTaskBody(Location, This.Emitter.NoRegister(), This.Emitter.NoRegister(), FValueOperand(), FValueOperand(), [&] {
				return CompileBody(This);
			});
		});
		FRegisterIndex Task = Emitter.AllocateRegister(Location);
		Emitter.CallTask(Location, Task, Parent, Callee, TArray<FValueOperand>{});
		return Task;
	}

	CCodeResult CompileAwait(const uLang::CExprAwait& IrNode)
	{
		return CompileAwaitImpl(GetLocation(IrNode), /*bArmAndSuspend*/ false, [&] {
			CCodeResult Result;
			for (const auto& SubExpr : IrNode.GetSubExprs())
			{
				Result = CompileExpression(*SubExpr);
			}
			return Result;
		});
	}

	template <typename TBody>
	CCodeResult CompileAwaitImpl(FLocation Location, bool bArmAndSuspend, TBody Body)
	{
		using namespace uLang;
		Emitter.BeginAwait(Location);
		FOpEmitter::FLabel BeginLabel = Emitter.AllocateAndBindLabel();
		// The Yield instruction resumes here, so that is where it will unwind from.
		Emitter.NoteUnwind();
		FOpEmitter::FLabel ElseLabel = Emitter.AllocateLabel();
		FOpEmitter::FLabel EndLabel = Emitter.AllocateLabel();
		CCodeResult Result = CompileDeferScope(Location, [&] {
			auto OldContext = PushFailureContext(Location, ElseLabel);
			CCodeResult Result = Body();
			Emitter.AwaitSuccess(Location, /*bArmAndFail*/ bArmAndSuspend);
			PopFailureContext(Location, OldContext, EndLabel);
			return Result;
		});
		Emitter.EndBranch(Location, EndLabel);
		Emitter.BindLabel(ElseLabel);
		Emitter.EndAwait(Location);
		Emitter.Yield(Location, BeginLabel);
		Emitter.BindLabel(EndLabel);
		return Result;
	}

	CCodeResult CompileBatch(const uLang::CExprBatch& IrNode)
	{
		FLocation Location = GetLocation(IrNode);
		Emitter.BeginBatch(Location);
		CCodeResult Result = CompileDeferScope(Location, [&] {
			CCodeResult Result;
			for (const auto& SubExpr : IrNode.GetSubExprs())
			{
				Result = CompileExpression(*SubExpr);
			}
			return Result;
		});
		Emitter.EndBatch(Location);
		return Result;
	}

	template <typename TCompileDomain, typename TCompileRange>
	CCodeResult CompileUpon(FLocation Location, const uLang::CCaptureControlScope& Scope, TCompileDomain CompileDomain, TCompileRange CompileRange)
	{
		using namespace uLang;
		return CompileTaskClosure(Location, FValueOperand(), Scope, [&](FVmCodeGeneratorImpl& This) {
			return This.CompileDeferScope(Location, [&] {
				This.CompileAwaitImpl(Location, /*bArmAndSuspend*/ false, [&] {
					CompileDomain(This);
					return CCodeResult{};
				});
				return CompileRange(This);
			});
		});
	}

	CCodeResult CompileUpon(const uLang::CExprUpon& IrNode)
	{
		using namespace uLang;
		FLocation Location = GetLocation(IrNode);
		return CompileUpon(
			Location,
			*IrNode._DomainScope,
			[&](FVmCodeGeneratorImpl& This) {
				for (const auto& SubExpr : IrNode.GetDomainExprs())
				{
					This.CompileExpression(*SubExpr);
				}
			},
			[&](FVmCodeGeneratorImpl& This) {
				CCodeResult Result;
				for (const auto& SubExpr : IrNode.GetRangeExprs())
				{
					Result = This.CompileExpression(*SubExpr);
				}
				return Result;
			});
	}

	// Loop(Loop, Task, AwaitedOutcome) :=
	//   await. logic{Domain} = AwaitedOutcome
	//   branch(Task). Loop(Loop, Task, logic{not AwaitedOutcome?})
	//   if(AwaitedOutcome?). Body
	// spawn:
	//   Task := SelfTask
	//   branch(Task). Loop(Loop, Task, true)
	//   yield
	CCodeResult CompileWhen(const uLang::CExprWhen& IrNode)
	{
		FLocation Location = GetLocation(IrNode);
		FValueOperand ParentScope = CompileParentScope(Location, *IrNode._DomainScope);
		FRegisterIndex LoopFunction = Emitter.AllocateRegister(Location);
		{
			VUniqueString& EnclosingName = Emitter.GetProcedureName();
			FVmCodeGeneratorImpl LoopCodeGenerator = MakeNested(EnclosingName, Location, 3, 0);
			TGuardValue<const uLang::CCaptureScope*> GuardCaptureScope(LoopCodeGenerator.CaptureScope, IrNode._DomainScope);
			FRegisterIndex NoRegister = LoopCodeGenerator.Emitter.NoRegister();
			LoopCodeGenerator.CompileTaskBody(Location, NoRegister, NoRegister, FValueOperand(), FValueOperand(), [&] {
				LoopCodeGenerator.CompileAwaitImpl(Location, /*bArmAndSuspend*/ false, [&] {
					FOpEmitter::FLabel DomainFailedLabel = LoopCodeGenerator.Emitter.AllocateLabel();
					FOpEmitter::FLabel GuardEndLabel = LoopCodeGenerator.Emitter.AllocateLabel();
					auto OldContext = LoopCodeGenerator.PushFailureContext(Location, DomainFailedLabel);
					for (const auto& SubExpr : IrNode.GetDomainExprs())
					{
						LoopCodeGenerator.CompileExpression(*SubExpr);
					}
					LoopCodeGenerator.PopFailureContext(Location, OldContext, GuardEndLabel);
					LoopCodeGenerator.Emitter.Move(Location, LoopCodeGenerator.Emitter.Argument(2), LoopCodeGenerator.Emitter.AllocateConstant(GlobalTrue()));
					LoopCodeGenerator.Emitter.EndBranch(Location, GuardEndLabel);
					LoopCodeGenerator.Emitter.BindLabel(DomainFailedLabel);
					LoopCodeGenerator.Emitter.Move(Location, LoopCodeGenerator.Emitter.Argument(2), LoopCodeGenerator.Emitter.AllocateConstant(GlobalFalse()));
					LoopCodeGenerator.Emitter.EndBranch(Location, GuardEndLabel);
					LoopCodeGenerator.Emitter.BindLabel(GuardEndLabel);
					return CCodeResult{};
				});
				auto SpawnSuccessor = [&](VValue NextAwaitedOutcome) {
					LoopCodeGenerator.Emitter.CallTask(
						Location,
						LoopCodeGenerator.Emitter.AllocateRegister(Location),
						/*Parent*/ LoopCodeGenerator.Emitter.Argument(1),
						/*Callee*/ LoopCodeGenerator.Emitter.Argument(0),
						/*Arguments*/ TArray<FValueOperand>{LoopCodeGenerator.Emitter.Argument(0), LoopCodeGenerator.Emitter.Argument(1), LoopCodeGenerator.Emitter.AllocateConstant(NextAwaitedOutcome)});
				};
				FOpEmitter::FLabel FalsePhaseLabel = LoopCodeGenerator.Emitter.AllocateLabel();
				FOpEmitter::FLabel EndLabel = LoopCodeGenerator.Emitter.AllocateLabel();
				auto OldContext = LoopCodeGenerator.PushFailureContext(Location, FalsePhaseLabel);
				LoopCodeGenerator.Emitter.Query(Location, LoopCodeGenerator.Emitter.AllocateRegister(Location), LoopCodeGenerator.Emitter.Argument(2));
				LoopCodeGenerator.PopFailureContext(Location, OldContext, EndLabel);
				SpawnSuccessor(GlobalFalse());
				for (const auto& SubExpr : IrNode.GetRangeExprs())
				{
					LoopCodeGenerator.CompileExpression(*SubExpr);
				}
				LoopCodeGenerator.Emitter.EndBranch(Location, EndLabel);
				LoopCodeGenerator.Emitter.BindLabel(FalsePhaseLabel);
				SpawnSuccessor(GlobalTrue());
				LoopCodeGenerator.Emitter.EndBranch(Location, EndLabel);
				LoopCodeGenerator.Emitter.BindLabel(EndLabel);
				return CCodeResult{};
			});
			Emitter.NewFunction(
				Location,
				LoopFunction,
				Emitter.AllocateConstant(LoopCodeGenerator.MakeProcedure()),
				AsValueOperand(Emitter.Self()),
				ParentScope);
		}
		FRegisterIndex Task = Emitter.AllocateRegister(Location);
		auto GetSpawnedFunction = [&]() -> VFunction& {
			const uint32 NumParams = 2;
			const uint32 NumNamedParams = 0;
			FVmCodeGeneratorImpl SpawnCodeGenerator = MakeNested(VUniqueString::New(Config.Context, "__SpawnedFunction__"), Location, NumParams, NumNamedParams);
			SpawnCodeGenerator.Emitter.MarkCompilerGenerated();

			FRegisterIndex NoRegister = SpawnCodeGenerator.Emitter.NoRegister();
			SpawnCodeGenerator.CompileTaskBody(Location, NoRegister, NoRegister, FValueOperand(), FValueOperand(), [&] {
				FRegisterIndex InnerLoopFunction = SpawnCodeGenerator.Emitter.Argument(0);
				FRegisterIndex InnerTask = SpawnCodeGenerator.Emitter.Argument(1);
				SpawnCodeGenerator.Emitter.SelfTask(Location, InnerTask);

				SpawnCodeGenerator.Emitter.CallTask(
					Location,
					SpawnCodeGenerator.Emitter.AllocateRegister(Location),
					/*Parent*/ InnerTask,
					InnerLoopFunction,
					TArray<FValueOperand>{InnerLoopFunction, InnerTask, SpawnCodeGenerator.Emitter.AllocateConstant(GlobalTrue())});
				FOpEmitter::FLabel ResumeLabel = SpawnCodeGenerator.Emitter.AllocateLabel();
				SpawnCodeGenerator.Emitter.Yield(Location, ResumeLabel);
				SpawnCodeGenerator.Emitter.BindLabel(ResumeLabel);
				return CCodeResult{};
			});

			return VFunction::New(Config.Context, VValue(SpawnCodeGenerator.MakeProcedure()), /*Self*/ VValue());
		};

		Emitter.CallTask(
			Location,
			Emitter.AllocateRegister(Location),
			/*Parent*/ FValueOperand(),
			Emitter.AllocateConstant(GetSpawnedFunction()),
			/*Arguments*/ TArray<FValueOperand>{LoopFunction, Task});
		return Task;
	}

	CCodeResult CompileEnumDefinition(const uLang::CExprEnumDefinition& IrNode)
	{
		return SymbolToResult.Lookup(&IrNode._Enum);
	}

	CCodeResult CompileClassDefinition(const uLang::CExprClassDefinition& IrNode)
	{
		return SymbolToResult.Lookup(IrNode._Class._Generalized);
	}

	CCodeResult CompileUnionDefinition(const uLang::CExprUnionDefinition& IrNode)
	{
		return SymbolToResult.Lookup(IrNode._Union._Generalized);
	}

	FValueOperand CompileValueDomain(const uLang::CDataDefinition& Definition)
	{
		const uLang::CExprDefinition* Expression = Definition.GetIrNode();
		const uLang::CExpressionBase* ValueDomain = Expression->ValueDomain();
		if (!ValueDomain)
		{
			return {};
		}
		const uLang::CNormalType& NormalType = ValueDomain->GetResultType(Config.InProgram)->GetNormalType();
		if (NormalType.IsA<uLang::CTypeType>())
		{
			return {};
		}
		return AsValueOperand(CompileExpression(*ValueDomain));
	}

	CCodeResult CompileCallValueDomain(FLocation Location, FValueOperand Domain, CCodeResult Arg)
	{
		if (!Domain)
		{
			return Arg;
		}
		FRegisterIndex ResultRegister = Emitter.AllocateRegister(Location);
		Emitter.Call(
			Location,
			ResultRegister,
			Domain,
			TArray<FValueOperand>{AsValueOperand(Arg)},
			TArray<TWriteBarrier<VUniqueString>>{},
			TArray<FValueOperand>{},
			/*bCalleeYields*/ false);
		return ResultRegister;
	}

	CCodeResult CompileDataDefinition(const uLang::CExprDataDefinition& IrNode)
	{
		const uLang::CDataDefinition& DataMember = *IrNode._DataMember;

		// HACK: Emulate bug SOL-8410 for code written before VerseFN::UploadedAtFNVersion::DisallowInstanceInAttributeExpression.
		//
		// When a <localizes> definition is nested in a member initializer, SOL-8410 adds it to the class body scope,
		// and !DisallowInstanceInAttributeExpression then lifts it out of the containing class. For example:
		//
		// c := class{ A:[]message = array{ M<localizes>:message = "..." } }
		// =>
		// M_lifted<localizes>:message = "..." # lifted for !DisallowInstanceInAttributeExpression
		// c := class:
		//     M:message = M_lifted # added to class body for SOL-8410
		//     A:[]message = array{ M<localizes>:message = "..." } # original definition duplicates the initializer
		//
		// Both the lifted and original definitions use the same SymbolToResult key. This call to Prepare forces the
		// inner block scope to hold its own distinct entry for this key, so the call to Bind below does not overwrite
		// the entry in the outer scope.
		if (DataMember.HasAttributeClass(Config.InProgram._localizes, Config.InProgram))
		{
			SymbolToResult.Prepare(&DataMember, VValue());
		}

		FLocation Location = GetLocation(IrNode);
		uLang::CSymbol NameSymbol = DataMember.GetName();
		FRegisterIndex Register;
		if (NameSymbol.IsNull())
		{
			Register = Emitter.AllocateRegisterNoReset();
		}
		else
		{
			VUniqueString& NameString = ToUniqueString(Config.Context, NameSymbol);
			Register = Emitter.AllocateRegisterNoReset(Config.Context, NameString);
		}

		CCodeResult Result = Register;
		if (uLang::CExpressionBase* Value = IrNode.Value())
		{
			FValueOperand ValueDomainOperand = CompileValueDomain(DataMember);
			if (DataMember.IsVar() || DataMember.IsLive())
			{
				V_DIE_UNLESS(Value->GetNodeType() == uLang::EAstNodeType::Invoke_NewPointer);
				const uLang::CExprNewPointer& NewPointer = static_cast<const uLang::CExprNewPointer&>(*Value);
				V_DIE_UNLESS(NewPointer._Value);

				FLocation RefLocation = GetLocation(NewPointer);
				Emitter.Reset(Location, Register);
				Emitter.NewRef(RefLocation, Register, ValueDomainOperand);

				auto CompileRight = [&](FVmCodeGeneratorImpl& This) {
					return This.CompileExpression(*NewPointer._Value);
				};
				auto CompileCallDomain = [&](FVmCodeGeneratorImpl& This, FValueOperand Left, FValueOperand Right) {
					FRegisterIndex Result = This.Emitter.AllocateRegister(RefLocation);
					This.Emitter.RefCallDomain(RefLocation, Result, Left, Right);
					return Result;
				};
				if (NewPointer._LiveScope)
				{
					Emitter.RefSet(RefLocation, Register, Emitter.AllocateConstant(VValue()));
					Result = CompileRefSetLive(
						RefLocation, NewPointer._LiveScope, [&](FVmCodeGeneratorImpl& This, FValueOperand Left) {
							return CompileCallDomain(This, Left, This.AsValueOperand(CompileRight(This)));
						},
						Register);
				}
				else if (DataMember.IsLiveValueDomain())
				{
					CCodeResult Right = CompileRight(*this);
					Result = CompileRefSetLive(
						RefLocation, nullptr, [&](FVmCodeGeneratorImpl& This, FValueOperand Register, FValueOperand Right) {
							return CompileCallDomain(This, Register, Right);
						},
						Register, AsValueOperand(Right));
				}
				else
				{
					Result = CompileCallDomain(*this, Register, AsValueOperand(CompileRight(*this)));
					FRegisterIndex MeltedRight = Emitter.AllocateRegister(RefLocation);
					Emitter.Melt(RefLocation, MeltedRight, AsValueOperand(Result));
					Emitter.RefSet(RefLocation, Register, MeltedRight);
				}
			}
			else
			{
				CCodeResult ValueResult = CompileExpression(*Value);
				Result = CompileCallValueDomain(Location, ValueDomainOperand, ValueResult);
				Emitter.Reset(Location, Register);
				Emitter.Move(Location, Register, AsValueOperand(Result));
			}
		}
		else
		{
			Emitter.Reset(Location, Register);
		}

		SymbolToResult.Bind(&DataMember, Register);
		return Result;
	}

	CCodeResult CompileFunctionDefinition(const uLang::CExprFunctionDefinition& IrNode)
	{
		const uLang::CFunction& Function = *IrNode._Function;
		VUniqueString& Name = ToUniqueString(Config.Context, Function.GetName());
		FLocation Location = GetLocation(IrNode);
		FRegisterIndex Result = Emitter.AllocateRegister(Config.Context, Name, Location);
		SymbolToResult.Bind(&Function, Result);
		FVmCodeGeneratorImpl CodeGenerator(
			Config,
			GetPath(Config.Context, Function),
			ToUniqueString(Config.Context, Function.GetDecoratedName()),
			Emitter.GetPackage(),
			CanAccessEpicInternal(Function.DefinitionAsLogicalScopeNullable()),
			FVmCodeGeneratorImpl::NumPositionalParams(Function),
			FVmCodeGeneratorImpl::NumNamedParams(Function),
			&SymbolToResult,
			AllProcedures,
			GlobalInitializers,
			// A local function has no Verse path, the compiler checks its code from the definition that contains it
			VersePathData);
		CodeGenerator.CompileParameters(Function);
		CodeGenerator.CompileFunctionBody(Function);
		CompileClosure(Location, Result, CodeGenerator.MakeProcedure(), CompileSelf(Location), Function);
		return Result;
	}

	template <typename TCompileBody>
		requires(std::is_void_v<decltype(std::declval<TCompileBody&>()(std::declval<FVmCodeGeneratorImpl&>()))>)
	FRegisterIndex CompileClosure(FLocation Location, const uLang::CCaptureScope& NestedCaptureScope, TCompileBody CompileBody)
	{
		VUniqueString& EnclosingName = Emitter.GetProcedureName();
		FVmCodeGeneratorImpl CodeGenerator = MakeNested(EnclosingName, Location, 0, 0);
		TGuardValue<const uLang::CCaptureScope*> GuardCaptureScope(CodeGenerator.CaptureScope, &NestedCaptureScope);
		CompileBody(CodeGenerator);
		FRegisterIndex Closure = Emitter.AllocateRegister(Location);
		CompileClosure(Location, Closure, CodeGenerator.MakeProcedure(), Emitter.Self(), NestedCaptureScope);
		return Closure;
	}

	FValueOperand CompileParentScope(FLocation Location, const uLang::CCaptureScope& Scope)
	{
		TArray<FValueOperand> Captures;
		Captures.Reserve(Scope.NumCaptures());
		for (const uLang::CDefinition* Capture : Scope.GetCaptures())
		{
			Captures.Emplace(AsValueOperand(SymbolToResult.Lookup(Capture)));
		}
		FValueOperand ParentScope;
		if (Scope.HasEmptyTransitiveCaptures())
		{
			ParentScope = Emitter.AllocateConstant(GlobalFalse());
		}
		else if (Scope.NumCaptures() == 0)
		{
			ParentScope = CaptureScopeValue;
		}
		else
		{
			FRegisterIndex Dest = Emitter.AllocateRegister(Location);
			Emitter.NewScope(Location, Dest, CaptureScopeValue, MoveTemp(Captures));
			ParentScope = Dest;
		}
		return ParentScope;
	}

	void CompileClosure(FLocation Location, FRegisterIndex Result, VProcedure& Procedure, CCodeResult Self, const uLang::CCaptureScope& Scope)
	{
		FValueOperand ParentScope = CompileParentScope(Location, Scope);
		Emitter.NewFunction(Location, Result, Emitter.AllocateConstant(Procedure), AsValueOperand(Self), ParentScope);
	}

	::TArray<FValueOperand> CompileSubExprs(const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& SubExprs)
	{
		using namespace uLang;
		::TArray<FValueOperand> Elements;
		Elements.Reserve(SubExprs.Num());

		for (int32 Index = 0; Index < SubExprs.Num(); ++Index)
		{
			CCodeResult SubExpr = CompileExpression(*SubExprs[Index]);
			Elements.Add(AsValueOperand(SubExpr));
		}
		return Elements;
	}

	CCodeResult CompileMakeArray(const uLang::CExprMakeArray& IrNode)
	{
		using namespace uLang;
		::TArray<FValueOperand> Elements = CompileSubExprs(IrNode.GetSubExprs());
		FLocation Location = GetLocation(IrNode);
		const FRegisterIndex Array = Emitter.AllocateRegister(Location);
		Emitter.NewArray(Location, Array, MoveTemp(Elements));
		return CCodeResult(Array);
	}

	std::tuple<::TArray<FValueOperand>, ::TArray<FValueOperand>> CompileKeyValueExprs(const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& SubExprs)
	{
		::TArray<FValueOperand> KeyElements;
		::TArray<FValueOperand> ValueElements;
		KeyElements.Reserve(SubExprs.Num());
		ValueElements.Reserve(SubExprs.Num());

		for (int32 Index = 0; Index < SubExprs.Num(); ++Index)
		{
			const uLang::CExpressionBase& SubExpr = *SubExprs[Index];
			if (SubExpr.GetNodeType() == uLang::EAstNodeType::Literal_Function)
			{
				const uLang::CExprFunctionLiteral& ExprFunctionLiteral = static_cast<const uLang::CExprFunctionLiteral&>(SubExpr);
				CCodeResult KeyExpr = CompileExpression(*ExprFunctionLiteral.Domain());
				KeyElements.Add(AsValueOperand(KeyExpr));
				CCodeResult ValueExpr = CompileExpression(*ExprFunctionLiteral.Range());
				ValueElements.Add(AsValueOperand(ValueExpr));
			}
			else
			{
				V_DIE("Unexpected NodeType %s, expected function literal", SubExpr.GetErrorDesc().AsCString());
			}
		}
		return {KeyElements, ValueElements};
	}

	CCodeResult CompileMakeMap(const uLang::CExprMakeMap& IrNode)
	{
		using namespace uLang;

		auto [KeyElements, ValueElements] = CompileKeyValueExprs(IrNode.GetSubExprs());
		FLocation Location = GetLocation(IrNode);
		const FRegisterIndex Map = Emitter.AllocateRegister(Location);
		Emitter.NewMap(Location, Map, MoveTemp(KeyElements), MoveTemp(ValueElements));
		return CCodeResult(Map);
	}

	CCodeResult CompileMakeTuple(const uLang::CExprMakeTuple& Tuple)
	{
		using namespace uLang;

		::TArray<FValueOperand> Elements = CompileSubExprs(Tuple.GetSubExprs());
		FLocation Location = GetLocation(Tuple);
		const FRegisterIndex Result = Emitter.AllocateRegister(Location);
		Emitter.NewArray(Location, Result, MoveTemp(Elements));
		return CCodeResult(Result);
	}

	CCodeResult CompileMakeNamed(const uLang::CExprMakeNamed& MakeNamed)
	{
		V_DIE("MakeNamed should be handled by ProcessNamedArguments!");
		return CCodeResult();
	}

	CCodeResult CompileTupleElement(const uLang::CExprTupleElement& Tuple)
	{
		CCodeResult Base = CompileExpression(*Tuple._TupleExpr);
		FLocation Location = GetLocation(Tuple);
		const FRegisterIndex Result = Emitter.AllocateRegister(Location);
		V_DIE_UNLESS(static_cast<int64>(static_cast<int32>(Tuple._ElemIdx)) == Tuple._ElemIdx);
		const FValueOperand Index = Emitter.AllocateConstant(VInt(static_cast<int32>(Tuple._ElemIdx)));
		Emitter.Call(
			Location,
			Result,
			AsValueOperand(Base),
			TArray<FValueOperand>{Index},
			TArray<TWriteBarrier<VUniqueString>>{},
			TArray<FValueOperand>{},
			/*bCalleeYields*/ false);
		return CCodeResult(Result);
	}

	CCodeResult CompilePointerToReference(const uLang::CExprPointerToReference& IrNode)
	{
		CCodeResult Pointer = CompileExpression(*IrNode.Operand());
		FLocation Location = GetLocation(IrNode);
		FRegisterIndex Reference = Emitter.AllocateRegister(Location);
		Emitter.RefGet(Location, Reference, AsValueOperand(Pointer));
		return CCodeResult(Reference);
	}

	CCodeResult CompileSet(const uLang::CExprSet& IrNode)
	{
		CCodeResult Value = CompileExpression(*IrNode.Operand());
		return Value;
	}

	// loop:
	//   X := await_next_set{Right()}
	//   Y := Freeze(Get())
	//   if (Y <> X):
	//     break
	// Set(Melt(X))
	template <typename TCompileGet, typename TCompileSet, typename TCompileRight>
	CCodeResult CompileShallowSetLive(FLocation Location, TCompileGet CompileGet, TCompileSet CompileSet, TCompileRight CompileRight)
	{
		FOpEmitter::FLabel BeginLabel = Emitter.AllocateAndBindLabel();
		CCodeResult FrozenRight = CompileAwaitImpl(Location, /*bArmAndSuspend*/ true, [&] {
			FRegisterIndex FrozenRight = Emitter.AllocateRegister(Location);
			Emitter.Move(Location, FrozenRight, AsValueOperand(CompileRight()));
			return FrozenRight;
		});
		FRegisterIndex MeltedLeft = Emitter.AllocateRegister(Location);
		CompileGet(MeltedLeft);
		FRegisterIndex FrozenLeft = Emitter.AllocateRegister(Location);
		Emitter.Freeze(Location, FrozenLeft, MeltedLeft);
		FOpEmitter::FLabel ElseLabel = Emitter.AllocateLabel();
		auto OldContext = PushFailureContext(Location, ElseLabel);
		Emitter.MoveNonComparable(Location, FrozenLeft, AsValueOperand(FrozenRight));
		FOpEmitter::FLabel EndLabel = Emitter.AllocateLabel();
		PopFailureContext(Location, OldContext, EndLabel);
		Emitter.Jump(Location, BeginLabel);
		Emitter.BindLabel(ElseLabel);
		FRegisterIndex MeltedRight = Emitter.AllocateRegister(Location);
		Emitter.Melt(Location, MeltedRight, AsValueOperand(FrozenRight));
		CompileSet(MeltedRight);
		Emitter.EndBranch(Location, EndLabel);
		Emitter.BindLabel(EndLabel);
		return CCodeResult{};
	}

	template <typename TFunction, uint32... Offsets, typename... TArgs>
	decltype(auto) InvokeWithArguments(TFunction F, uint32 FirstIndex, std::integer_sequence<uint32, Offsets...>, TArgs&&... Args)
	{
		return F(::Forward<TArgs>(Args)..., Emitter.Argument(FirstIndex + Offsets)...);
	}

	// F(ExtraArgs...) := Right(ExtraArgs...)
	// Loop(Loop, F, Task, ExtraArgs...) :=
	//   loop:
	//     X := await_next_set. F(ExtraArgs...)
	//     Y := Freeze(Get(ExtraArgs...))
	//     if (Y <> X):
	//       break
	//   branch(Task). Loop(Loop, F, Task, ExtraArgs...)
	//   Set(Melt(X), Task, ExtraArgs...)
	// X := F()
	// spawn:
	//   Task := SelfTask
	//   branch(Task). Loop(Loop, F, Task, ExtraArgs...)
	//   yield
	// Set(Melt(X), Task, ExtraArgs...)
	// X
	template <typename TCompileGet, typename TCompileSet, typename TCompileRight, typename... TExtraArgs>
	CCodeResult CompileSetLive(
		FLocation Location,
		TCompileGet CompileGet,
		TCompileSet CompileSet,
		const uLang::CCaptureScope* NestedCaptureScope,
		TCompileRight CompileRight,
		TExtraArgs... ExtraArgs)
	{
		VUniqueString& EnclosingName = Emitter.GetProcedureName();
		FRegisterIndex RightFunction = Emitter.AllocateRegister(Location);
		{
			FVmCodeGeneratorImpl RightCodeGenerator = MakeNested(EnclosingName, Location, sizeof...(TExtraArgs), 0);
			TGuardValue<const uLang::CCaptureScope*> GuardCaptureScope(
				RightCodeGenerator.CaptureScope,
				NestedCaptureScope ? NestedCaptureScope : RightCodeGenerator.CaptureScope);
			CCodeResult Result = RightCodeGenerator.InvokeWithArguments(
				CompileRight,
				0,
				std::make_integer_sequence<uint32, sizeof...(TExtraArgs)>{},
				RightCodeGenerator);
			RightCodeGenerator.Emitter.Return(Location, RightCodeGenerator.AsValueOperand(Result));
			FValueOperand ParentScope;
			if (NestedCaptureScope)
			{
				ParentScope = CompileParentScope(Location, *NestedCaptureScope);
			}
			Emitter.NewFunction(
				Location,
				RightFunction,
				Emitter.AllocateConstant(RightCodeGenerator.MakeProcedure()),
				Emitter.Self(),
				ParentScope);
		}
		FRegisterIndex LoopFunction = Emitter.AllocateRegister(Location);
		{
			FVmCodeGeneratorImpl LoopCodeGenerator = MakeNested(EnclosingName, Location, 3 + sizeof...(TExtraArgs), 0);
			FRegisterIndex NoRegister = LoopCodeGenerator.Emitter.NoRegister();
			LoopCodeGenerator.CompileTaskBody(Location, NoRegister, NoRegister, FValueOperand(), FValueOperand(), [&] {
				LoopCodeGenerator.CompileShallowSetLive(
					Location,
					[&](FRegisterIndex MeltedLeft) {
						return LoopCodeGenerator.InvokeWithArguments(
							CompileGet,
							3,
							std::make_integer_sequence<uint32, sizeof...(TExtraArgs)>{},
							LoopCodeGenerator,
							MeltedLeft);
					},
					[&](FRegisterIndex MeltedRight) {
						TArray<FValueOperand> Arguments;
						auto NumPositionalParameters = LoopCodeGenerator.Emitter.GetNumPositionalParameters();
						Arguments.Reserve(NumPositionalParameters);
						for (uint32 I = 0; I != NumPositionalParameters; ++I)
						{
							Arguments.Emplace(LoopCodeGenerator.Emitter.Argument(I));
						}
						LoopCodeGenerator.Emitter.CallTask(
							Location,
							LoopCodeGenerator.Emitter.AllocateRegister(Location),
							/*Parent*/ LoopCodeGenerator.Emitter.Argument(2),
							/*Callee*/ LoopCodeGenerator.Emitter.Argument(0),
							::MoveTemp(Arguments));
						LoopCodeGenerator.InvokeWithArguments(
							CompileSet,
							3,
							std::make_integer_sequence<uint32, sizeof...(TExtraArgs)>{},
							LoopCodeGenerator,
							MeltedRight,
							LoopCodeGenerator.Emitter.Argument(2));
					},
					[&] {
						TArray<FValueOperand> Arguments;
						auto NumArguments = LoopCodeGenerator.Emitter.GetNumPositionalParameters() - 3;
						Arguments.Reserve(NumArguments);
						for (uint32 I = 0; I != NumArguments; ++I)
						{
							Arguments.Emplace(LoopCodeGenerator.Emitter.Argument(3 + I));
						}
						FRegisterIndex Result = LoopCodeGenerator.Emitter.AllocateRegister(Location);
						LoopCodeGenerator.Emitter.Call(
							Location,
							Result,
							LoopCodeGenerator.Emitter.Argument(1),
							Arguments,
							/*NamedArguments*/ TArray<TWriteBarrier<VUniqueString>>{},
							/*NamedArgumentValues*/ TArray<FValueOperand>{},
							/*bCalleeYields*/ false);
						return Result;
					});
				return CCodeResult{};
			});
			Emitter.NewFunction(
				Location,
				LoopFunction,
				Emitter.AllocateConstant(LoopCodeGenerator.MakeProcedure()),
				/*Self*/ FValueOperand{},
				/*ParentScope*/ FValueOperand{});
		}
		FRegisterIndex Task = Emitter.AllocateRegister(Location);

		// F(ExtraArgs...) := Right(ExtraArgs...)
		// Loop(Loop, F, Task, ExtraArgs...) :=
		//   loop:
		//     X := await. F(ExtraArgs...)
		//     Y := Freeze(Get(ExtraArgs...))
		//     if (Y <> X):
		//       break
		//   branch(Task). Loop(Loop, F, Task, ExtraArgs...)
		//   Set(Melt(X), Task, ExtraArgs...)
		// X := F()
		// spawn:
		//   Task := SelfTask
		//   branch(Task). Loop(Loop, F, Task, ExtraArgs...)
		//   yield
		// Set(Melt(X), Task, ExtraArgs...)
		// X

		auto GetSpawnedFunction = [&]() -> VFunction& {
			const uint32 NumParams = 3 + sizeof...(TExtraArgs);
			const uint32 NumNamedParams = 0;
			FVmCodeGeneratorImpl SpawnCodeGenerator = MakeNested(VUniqueString::New(Config.Context, "__SpawnedFunction__"), Location, NumParams, NumNamedParams);
			SpawnCodeGenerator.Emitter.MarkCompilerGenerated();
			FRegisterIndex NoRegister = SpawnCodeGenerator.Emitter.NoRegister();
			SpawnCodeGenerator.CompileTaskBody(Location, NoRegister, NoRegister, FValueOperand(), FValueOperand(), [&] {
				FRegisterIndex InnerLoopFunction = SpawnCodeGenerator.Emitter.Argument(0);
				FRegisterIndex InnerTask = SpawnCodeGenerator.Emitter.Argument(2);
				SpawnCodeGenerator.Emitter.SelfTask(Location, InnerTask);
				TArray<FValueOperand> Arguments;
				for (uint32 I = 0; I < NumParams; ++I)
				{
					Arguments.Push(SpawnCodeGenerator.Emitter.Argument(I));
				}

				SpawnCodeGenerator.Emitter.CallTask(
					Location,
					SpawnCodeGenerator.Emitter.AllocateRegister(Location),
					/*Parent*/ InnerTask,
					InnerLoopFunction,
					Arguments);
				FOpEmitter::FLabel ResumeLabel = SpawnCodeGenerator.Emitter.AllocateLabel();
				SpawnCodeGenerator.Emitter.Yield(Location, ResumeLabel);
				SpawnCodeGenerator.Emitter.BindLabel(ResumeLabel);
				return CCodeResult{};
			});

			return VFunction::New(Config.Context, VValue(SpawnCodeGenerator.MakeProcedure()), /*Self*/ VValue());
		};

		Emitter.CallTask(
			Location,
			Emitter.AllocateRegister(Location),
			/*Parent*/ FValueOperand(),
			Emitter.AllocateConstant(GetSpawnedFunction()),
			/*Arguments*/ TArray<FValueOperand>{LoopFunction, RightFunction, Task, ExtraArgs...});
		FRegisterIndex FrozenRight = Emitter.AllocateRegister(Location);
		Emitter.Call(
			Location,
			FrozenRight,
			RightFunction,
			/*Arguments*/ TArray<FValueOperand>{ExtraArgs...},
			/*NamedArguments*/ TArray<TWriteBarrier<VUniqueString>>{},
			/*NamedArgumentValues*/ TArray<FValueOperand>{},
			/*bCalleeYields*/ false);
		FRegisterIndex MeltedRight = Emitter.AllocateRegister(Location);
		Emitter.Melt(Location, MeltedRight, AsValueOperand(FrozenRight));
		CompileSet(*this, MeltedRight, Task, ExtraArgs...);
		return FrozenRight;
	}

	template <typename TCompileRight, typename... TExtraArgs>
	CCodeResult CompileRefSetLive(
		FLocation Location,
		const uLang::CCaptureScope* NestedCaptureScope,
		TCompileRight CompileRight,
		FValueOperand Left,
		TExtraArgs... ExtraArgs)
	{
		return CompileSetLive(
			Location,
			[&](FVmCodeGeneratorImpl& This, FRegisterIndex MeltedLeft, FValueOperand Left, auto...) {
				This.Emitter.RefGet(
					Location,
					MeltedLeft,
					Left);
			},
			[&](FVmCodeGeneratorImpl& This, FRegisterIndex MeltedRight, FRegisterIndex Task, FValueOperand Left, auto...) {
				This.Emitter.RefSetLive(
					Location,
					Left,
					MeltedRight,
					Task);
			},
			NestedCaptureScope,
			CompileRight,
			Left,
			ExtraArgs...);
	}

	template <typename TCompileRight>
	CCodeResult CompileCallSetLive(
		FLocation Location,
		FValueOperand Base,
		FValueOperand Key,
		const uLang::CCaptureScope& NestedCaptureScope,
		TCompileRight CompileRight)
	{
		return CompileSetLive(
			Location,
			[&](FVmCodeGeneratorImpl& This, FRegisterIndex MeltedLeft, FValueOperand Base, FValueOperand Key) {
				This.Emitter.Call(
					Location,
					MeltedLeft,
					Base,
					TArray<FValueOperand>{Key},
					TArray<TWriteBarrier<VUniqueString>>{},
					TArray<FValueOperand>{},
					/*bCalleeYields*/ false);
			},
			[&](FVmCodeGeneratorImpl& This, FRegisterIndex MeltedRight, FRegisterIndex Task, FValueOperand Base, FValueOperand Key) {
				This.Emitter.CallSetLive(
					Location,
					Base,
					Key,
					MeltedRight,
					Task);
			},
			&NestedCaptureScope,
			CompileRight,
			Base,
			Key);
	}

	template <typename TCompileRight>
	CCodeResult CompileFieldSetLive(
		FLocation Location,
		FValueOperand Base,
		VUniqueString& FieldName,
		const uLang::CCaptureScope& NestedCaptureScope,
		TCompileRight CompileRight)
	{
		return CompileSetLive(
			Location,
			[&](FVmCodeGeneratorImpl& This, FRegisterIndex MeltedLeft, FValueOperand Base) {
				This.Emitter.LoadField(
					Location,
					Config.Context,
					MeltedLeft,
					Base,
					FieldName);
			},
			[&](FVmCodeGeneratorImpl& This, FRegisterIndex MeltedRight, FRegisterIndex Task, FValueOperand Base) {
				This.Emitter.SetFieldLive(
					Location,
					Config.Context,
					Base,
					FieldName,
					MeltedRight,
					Task);
			},
			&NestedCaptureScope,
			CompileRight,
			Base);
	}

	CCodeResult CompileReferenceToValue(const uLang::CExprReferenceToValue& IrNode)
	{
		FLocation Location = GetLocation(IrNode);
		CCodeResult Reference = CompileExpression(*IrNode.Operand());
		FRegisterIndex Value = Emitter.AllocateRegister(Location);
		Emitter.Freeze(Location, Value, AsValueOperand(Reference));
		return CCodeResult(Value);
	}

	// Compiles the rest of `set A += E` on an array, once E has been evaluated into `Right` and the array A holds loaded,
	// melted, into `MeltedArray`. E's elements are appended to that array in place, keeping the identities of A's
	// elements (a reference held into A stays valid), whether or not E writes or the result is used. Only a var with a
	// domain, or one not holding a mutable array, rebinds A to the concatenation instead: `Ref` is the var's ref, which
	// the fast path checks for a domain, `CallDomain` passes the concatenation through that domain, and `Store` writes
	// an array to A. `bResultUsed` says whether the appended array is needed as the expression's value.
	template <typename StoreType, typename CallDomainType>
	CCodeResult CompileArrayAppend(FLocation Location, FValueOperand Ref, FRegisterIndex MeltedArray, FValueOperand Right, bool bResultUsed, StoreType Store, CallDomainType CallDomain)
	{
		FRegisterIndex Result = bResultUsed ? Emitter.AllocateRegister(Location) : FRegisterIndex{};

		FOpEmitter::FLabel SlowPathLabel = Emitter.AllocateLabel();
		FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
		auto OldContext = PushFastFailureContext(Location, SlowPathLabel);
		Emitter.CanFastAppendToArrayFastFail(Location, FastFailureContext->LeniencyIndicator, Ref, MeltedArray, SlowPathLabel);
		PopFastFailureContext(Location, OldContext, DoneLabel);

		Emitter.FastAppendToArray(Location, MeltedArray, Right);
		// The result is the array this append produced, so it is frozen before the store, which can resume tasks
		// awaiting A that change the array before the store returns.
		if (bResultUsed)
		{
			Emitter.Freeze(Location, Result, MeltedArray);
		}
		// We need this to fire off the live variable awaiters codepath
		// and cancel any live task.
		// TODO: We can create a specialized opcode just for that.
		Store(MeltedArray);
		Emitter.EndBranch(Location, DoneLabel);

		Emitter.BindLabel(SlowPathLabel);

		FRegisterIndex FrozenArray = Emitter.AllocateRegister(Location);
		Emitter.Freeze(Location, FrozenArray, MeltedArray);
		FRegisterIndex AppendedArray = Emitter.AllocateRegister(Location);
		Emitter.Add(Location, AppendedArray, FrozenArray, Right);
		FValueOperand NewArray = CallDomain(AppendedArray);
		FRegisterIndex MeltedResult = Emitter.AllocateRegister(Location);
		Emitter.Melt(Location, MeltedResult, NewArray);
		Store(MeltedResult);
		if (bResultUsed)
		{
			Emitter.Move(Location, Result, NewArray);
		}
		Emitter.EndBranch(Location, DoneLabel);

		Emitter.BindLabel(DoneLabel);
		return bResultUsed ? CCodeResult(Result) : CCodeResult(GlobalFalse());
	}

	// This is used to compile both '=' and things like '+=' or '*='.
	// OpKind tells us what kind of assignment we are.
	// `bIsArrayAppend` marks `set A += E` on an array (see CompileArrayAppend), and `bResultUsed` says whether the
	// appended array is needed as the expression's value.
	template <typename OpKind>
	CCodeResult CompileAssignmentImpl(const uLang::CExpressionBase& Lhs, const uLang::CExpressionBase& Rhs, bool bIsArrayAppend = false, bool bResultUsed = true)
	{
		// true if we are '='
		constexpr bool bIsPlainAssignment = std::is_same_v<OpKind, FOpMove>;

		V_DIE_UNLESS(Lhs.GetNodeType() == uLang::EAstNodeType::Invoke_Set);
		const uLang::CExprSet& Set = static_cast<const uLang::CExprSet&>(Lhs);

		if (Set.Operand()->GetNodeType() == uLang::EAstNodeType::Invoke_PointerToReference)
		{
			const uLang::CExprPointerToReference& Deref = static_cast<const uLang::CExprPointerToReference&>(*Set.Operand());
			FLocation DerefLocation = GetLocation(Deref);

			V_DIE_UNLESS(Deref.Operand()->GetNodeType() == uLang::EAstNodeType::Identifier_Data);
			const uLang::CExprIdentifierData& Data = static_cast<const uLang::CExprIdentifierData&>(*Deref.Operand());

			FValueOperand Left = AsValueOperand(CompileExpression(Data));

			auto CompileRight = [&](FVmCodeGeneratorImpl& This, FValueOperand Left) {
				CCodeResult Right = This.CompileExpression(Rhs);
				if constexpr (!bIsPlainAssignment)
				{
					FRegisterIndex MeltedLeft = This.Emitter.AllocateRegister(DerefLocation);
					This.Emitter.RefGet(DerefLocation, MeltedLeft, Left);
					FRegisterIndex FrozenLeft = This.Emitter.AllocateRegister(DerefLocation);
					This.Emitter.Freeze(DerefLocation, FrozenLeft, MeltedLeft);
					FRegisterIndex NewRight = This.Emitter.AllocateRegister(DerefLocation);
					This.Emitter.EmitOp<OpKind>(DerefLocation, NewRight, FrozenLeft, This.AsValueOperand(Right));
					Right = NewRight;
				}
				return Right;
			};
			auto CompileCallDomain = [&](FVmCodeGeneratorImpl& This, FValueOperand Left, FValueOperand Right) {
				FRegisterIndex Result = This.Emitter.AllocateRegister(DerefLocation);
				This.Emitter.RefCallDomain(DerefLocation, Result, Left, Right);
				return Result;
			};
			if (Set._LiveScope)
			{
				return CompileRefSetLive(
					DerefLocation, Set._LiveScope, [&](FVmCodeGeneratorImpl& This, FValueOperand Left) {
						return CompileCallDomain(This, Left, This.AsValueOperand(CompileRight(This, Left)));
					},
					Left);
			}
			else if (GetBaseOverriddenPrototypeDefinition(Data).IsLiveValueDomain())
			{
				CCodeResult Right = CompileRight(*this, Left);
				return CompileRefSetLive(
					DerefLocation, nullptr, [&](FVmCodeGeneratorImpl& This, FValueOperand Left, FValueOperand Right) {
						return CompileCallDomain(This, Left, Right);
					},
					Left, AsValueOperand(Right));
			}

			if (bIsArrayAppend)
			{
				CCodeResult Right = CompileExpression(Rhs);
				FRegisterIndex MeltedLeft = Emitter.AllocateRegister(DerefLocation);
				Emitter.RefGet(DerefLocation, MeltedLeft, Left);
				return CompileArrayAppend(
					DerefLocation, Left, MeltedLeft, AsValueOperand(Right), bResultUsed,
					[&](FRegisterIndex Value) { Emitter.RefSet(DerefLocation, Left, Value); },
					[&](FRegisterIndex Value) -> FValueOperand { return CompileCallDomain(*this, Left, Value); });
			}

			CCodeResult Right = CompileCallDomain(*this, Left, AsValueOperand(CompileRight(*this, Left)));
			FRegisterIndex MeltedRight = Emitter.AllocateRegister(DerefLocation);
			Emitter.Melt(DerefLocation, MeltedRight, AsValueOperand(Right));
			Emitter.RefSet(DerefLocation, Left, MeltedRight);
			return Right;
		}
		else if (Set.Operand()->GetNodeType() == uLang::EAstNodeType::Identifier_Data)
		{
			// This branch is for structs as they are the only thing which can have non-var (ie: not Invoke_PointerToReference)
			// data set directly via a `set <struct>.<data> = <value>`
			const uLang::CExprIdentifierData& Identifier = static_cast<const uLang::CExprIdentifierData&>(*Set.Operand());
			FLocation IdentifierLocation = GetLocation(Identifier);

			V_DIE_UNLESS(Identifier.Context().Get());
			uLang::CExpressionBase& BaseExpr = *Identifier.Context();
			FValueOperand Base = AsValueOperand(CompileExpression(BaseExpr, /*bNotifyWeakMapRefCall*/ true));

			VUniqueString& FieldName = ToUniqueString(Config.Context, DecoratedName(GetBaseOverriddenPrototypeDefinition(Identifier)));

			auto CompileRight = [&](FVmCodeGeneratorImpl& This, FValueOperand Base) {
				CCodeResult Right = This.CompileExpression(Rhs);
				if constexpr (!bIsPlainAssignment)
				{
					FRegisterIndex Left = This.Emitter.AllocateRegister(IdentifierLocation);
					This.Emitter.LoadField(IdentifierLocation, Config.Context, Left, Base, FieldName);
					FRegisterIndex FrozenLeft = This.Emitter.AllocateRegister(IdentifierLocation);
					This.Emitter.Freeze(IdentifierLocation, FrozenLeft, Left);
					FRegisterIndex NewValue = This.Emitter.AllocateRegister(IdentifierLocation);
					This.Emitter.EmitOp<OpKind>(IdentifierLocation, NewValue, This.AsValueOperand(FrozenLeft), This.AsValueOperand(Right));
					Right = NewValue;
				}
				return Right;
			};
			if (Set._LiveScope)
			{
				return CompileFieldSetLive(IdentifierLocation, Base, FieldName, *Set._LiveScope, CompileRight);
			}

			if (bIsArrayAppend)
			{
				CCodeResult Right = CompileExpression(Rhs);
				FRegisterIndex MeltedLHSArray = Emitter.AllocateRegister(IdentifierLocation);
				Emitter.LoadField(IdentifierLocation, Config.Context, MeltedLHSArray, Base, FieldName);
				// We pass VValue() for the "Ref" because the check ignores non-VRefs.
				// This is sound because you can't have a domain function on a struct field.
				return CompileArrayAppend(
					IdentifierLocation, Emitter.AllocateConstant(VValue()), MeltedLHSArray, AsValueOperand(Right), bResultUsed,
					[&](FRegisterIndex Value) { Emitter.SetField(IdentifierLocation, Config.Context, Base, FieldName, Value); },
					[](FRegisterIndex Value) -> FValueOperand { return Value; });
			}

			CCodeResult Right = CompileRight(*this, Base);
			FRegisterIndex MeltedRight = Emitter.AllocateRegister(IdentifierLocation);
			Emitter.Melt(IdentifierLocation, MeltedRight, AsValueOperand(Right));
			Emitter.SetField(IdentifierLocation, Config.Context, Base, FieldName, MeltedRight);

			return Right;
		}
		else if (Set.Operand()->GetNodeType() == uLang::EAstNodeType::Invoke_Invocation)
		{
			const uLang::CExprInvocation& Invocation = static_cast<const uLang::CExprInvocation&>(*Set.Operand());
			FLocation InvocationLocation = GetLocation(Invocation);

			V_DIE_UNLESS(Invocation.GetCallee()->GetNodeType() == uLang::EAstNodeType::Identifier_Function);
			const uLang::CExprIdentifierFunction& Callee = static_cast<const uLang::CExprIdentifierFunction&>(*Invocation.GetCallee());
			V_DIE_UNLESS(*GetIntrinsicsMap().Find(&Callee._Function) == EmitRefLookup);
			V_DIE_UNLESS(Invocation.GetArgument()->GetNodeType() == uLang::EAstNodeType::Invoke_MakeTuple);
			const uLang::CExprMakeTuple& Argument = static_cast<const uLang::CExprMakeTuple&>(*Invocation.GetArgument());
			const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& SubExprs = Argument.GetSubExprs();
			V_DIE_UNLESS(SubExprs.Num() == 2);

			uLang::CExpressionBase& BaseExpr = *SubExprs[0];
			FValueOperand Base = AsValueOperand(CompileExpression(BaseExpr, /*bNotifyWeakMapRefCall*/ true));

			uLang::CExpressionBase& KeyExpr = *SubExprs[1];
			FValueOperand Key = AsValueOperand(CompileExpression(KeyExpr));

			auto CompileRight = [&](FVmCodeGeneratorImpl& This, FValueOperand Base, FValueOperand Key) {
				CCodeResult Value = This.CompileExpression(Rhs);
				if constexpr (!bIsPlainAssignment)
				{
					TArray<FValueOperand, TFixedAllocator<2>> LookupOperands;
					LookupOperands.Push(Base);
					LookupOperands.Push(Key);
					CCodeResult Ref = EmitRefLookup(Emitter, InvocationLocation, LookupOperands, This.Config.OutProgram.GetIntrinsics());
					FRegisterIndex LhsValue = This.Emitter.AllocateRegister(InvocationLocation);
					This.Emitter.Freeze(InvocationLocation, LhsValue, This.AsValueOperand(Ref));
					FRegisterIndex NewValue = This.Emitter.AllocateRegister(InvocationLocation);
					This.Emitter.EmitOp<OpKind>(InvocationLocation, NewValue, This.AsValueOperand(LhsValue), This.AsValueOperand(Value));
					Value = NewValue;
				}
				return Value;
			};

			if (Set._LiveScope)
			{
				// Live variable re-evaluation won't know to notify persistence.
				V_DIE_IF(&Callee._Function == Config.InProgram._WeakMapRefCallOp0);
				return CompileCallSetLive(InvocationLocation, Base, Key, *Set._LiveScope, CompileRight);
			}

			if (bIsArrayAppend)
			{
				CCodeResult Right = CompileExpression(Rhs);

				TArray<FValueOperand, TFixedAllocator<2>> LookupOperands;
				LookupOperands.Push(Base);
				LookupOperands.Push(Key);
				FRegisterIndex MeltedLHSArray = EmitRefLookup(Emitter, InvocationLocation, LookupOperands, Config.OutProgram.GetIntrinsics()).AsRegisterIndex();
				// We pass VValue() for the "Ref" because the check ignores non-VRefs.
				// This is sound because you can't have a domain function for array elements.
				return CompileArrayAppend(
					InvocationLocation, Emitter.AllocateConstant(VValue()), MeltedLHSArray, AsValueOperand(Right), bResultUsed,
					[&](FRegisterIndex Value) {
						Emitter.CallSet(InvocationLocation, Base, Key, Value);
						if (&Callee._Function == Config.InProgram._WeakMapRefCallOp0)
						{
							TArray<FValueOperand, TFixedAllocator<2>> ArgumentOperands{Base, Key};
							EmitNotifyPersistentMapMutation(
								Emitter,
								GetLocation(Invocation),
								ArgumentOperands,
								Config.OutProgram.GetIntrinsics());
						}
					},
					[](FRegisterIndex Value) -> FValueOperand { return Value; });
			}

			CCodeResult Right = CompileRight(*this, Base, Key);
			FRegisterIndex MeltedRight = Emitter.AllocateRegister(InvocationLocation);
			Emitter.Melt(InvocationLocation, MeltedRight, AsValueOperand(Right));
			Emitter.CallSet(InvocationLocation, Base, Key, MeltedRight);
			if (&Callee._Function == Config.InProgram._WeakMapRefCallOp0)
			{
				TArray<FValueOperand, TFixedAllocator<2>> ArgumentOperands{Base, Key};
				EmitNotifyPersistentMapMutation(
					Emitter,
					GetLocation(Invocation),
					ArgumentOperands,
					Config.OutProgram.GetIntrinsics());
			}

			return Right;
		}
		else
		{
			VERSE_UNREACHABLE();
		}
	}

	CCodeResult CompileAssignment(const uLang::CExprAssignment& IrNode)
	{
		// Only assign here, all the other are replaced with invocations by SemanticAnalyzer
		ULANG_ASSERT(IrNode.Op() == uLang::CExprAssignment::EOp::assign);

		return CompileAssignmentImpl<FOpMove>(*IrNode.Lhs(), *IrNode.Rhs());
	}

	CCodeResult CompileTypeTypeFormer(const uLang::CExprTypeTypeFormer&)
	{
		return CCodeResult();
	}

	CCodeResult CompileArrayTypeFormer(const uLang::CExprArrayTypeFormer& IrNode)
	{
		return CCodeResult();
	}

	CCodeResult CompileGeneratorTypeFormer(const uLang::CExprGeneratorTypeFormer& IrNode)
	{
		return CCodeResult();
	}

	CCodeResult CompileMapTypeFormer(const uLang::CExprMapTypeFormer& IrNode)
	{
		return CCodeResult();
	}

	CCodeResult CompileOptionTypeFormer(const uLang::CExprOptionTypeFormer& IrNode)
	{
		return CCodeResult();
	}

	CCodeResult CompileSubtype(const uLang::CExprSubtype& IrNode)
	{
		return CCodeResult();
	}

	CCodeResult CompileTupleType(const uLang::CExprTupleType& IrNode)
	{
		return CCodeResult();
	}

	CCodeResult CompileArrow(const uLang::CExprArrow& IrNode)
	{
		return CCodeResult();
	}

	const uLang::CClass* GetConcreteSubtypeAliasTargetClass(const uLang::CExprArchetypeInstantiation& ArchetypeInstantiation) const
	{
		if (ArchetypeInstantiation._ClassAst->GetNodeType() != uLang::EAstNodeType::Identifier_Data)
		{
			return nullptr;
		}

		const uLang::CDataDefinition& AliasDefinition =
			static_cast<const uLang::CExprIdentifierData&>(*ArchetypeInstantiation._ClassAst)._DataDefinition;
		if (AliasDefinition.IsVar()
			|| AliasDefinition._EnclosingScope.GetKind() != uLang::Cases<uLang::CScope::EKind::Snippet, uLang::CScope::EKind::ModulePart>)
		{
			return nullptr;
		}

		const uLang::CExprDefinition* AliasIrNode = AliasDefinition.GetIrNode();
		if (!AliasIrNode)
		{
			return nullptr;
		}

		const uLang::TSPtr<uLang::CExpressionBase>& AliasValueDomain = AliasIrNode->ValueDomain();
		if (AliasValueDomain && !AliasValueDomain->GetResultType(Config.InProgram)->GetNormalType().IsA<uLang::CTypeType>())
		{
			return nullptr;
		}

		const uLang::TSPtr<uLang::CExpressionBase>& AliasValue = AliasIrNode->Value();
		if (!AliasValue || AliasValue->GetNodeType() != uLang::EAstNodeType::Identifier_Class)
		{
			return nullptr;
		}

		const uLang::CClass* AliasTargetClass = static_cast<const uLang::CExprIdentifierClass&>(*AliasValue).GetClass(Config.InProgram);
		return AliasTargetClass ? AliasTargetClass->_Generalized : nullptr;
	}

	/// Compile the body of an archetype expression, operating on a pre-existing object.
	VArchetype& CompileArchetype(const uLang::CExprArchetypeInstantiation& ArchetypeInstantiation, CCodeResult ArchetypeClass, FRegisterIndex ObjectRegister, FRegisterIndex CreateFieldToken)
	{
		// For a dynamic instantiation (see `CExprArchetypeInstantiation::_bIsDynamicConcreteType`), the
		// result type is the upper bound of the instantiated class (or a type parameter so bounded), whose
		// constructor is looked up at runtime from the class value.
		const uLang::CTypeBase* ResultType = ArchetypeInstantiation.GetResultType(Config.InProgram);
		const uLang::CClass* Class = uLang::SemanticTypeUtils::StripTypeVariables(ResultType->GetNormalType()).AsChecked<uLang::CClass>()._Generalized;
		const uLang::CDefinition* ClassDefinition = ArchetypeInstantiation._bIsDynamicConcreteType ? nullptr : Class;

		// Record archetype instantiations in class member default initializers and module level data definitions.
		// For a dynamic instantiation, the class value names its class elsewhere in the initializer (see
		// `CompileIdentifierClass`), or is imported from another module, which record their own dependencies;
		// the upper bound covers the classes it inherits from.  A module level alias names its class in its
		// own initializer, which does not instantiate it, so the class is depended on here (UE-406069).
		if (CurrentGlobalInitializer)
		{
			FGlobalInitializer& GlobalInitializer = GlobalInitializers.FindOrAdd(CurrentGlobalInitializer);
			GlobalInitializer.Dependencies.AddUnique(Class);
			if (ArchetypeInstantiation._bIsDynamicConcreteType)
			{
				GlobalInitializer.bInstantiatesDynamically = true;
				if (const uLang::CClass* AliasTargetClass = GetConcreteSubtypeAliasTargetClass(ArchetypeInstantiation))
				{
					GlobalInitializer.Dependencies.AddUnique(AliasTargetClass);
				}
			}
		}

		uLang::CExprInvocation* const DelegatingConstructorRequiringBPVMEmulation =
			FindDelegatingConstructorRequiringBPVMEmulation(ArchetypeInstantiation);

		TArray<VArchetype::VEntry> Entries;
		Entries.Reserve(ArchetypeInstantiation.Arguments().Num());
		VValue ConstructorArchetype;
		for (const uLang::TSRef<uLang::CExpressionBase>& Argument : ArchetypeInstantiation.Arguments())
		{
			const uLang::EAstNodeType ArgumentNodeType = Argument->GetNodeType();
			if (ArgumentNodeType == uLang::EAstNodeType::Definition)
			{
				VArchetype::VEntry Entry = CompileArchetypeFieldInitializer(
					static_cast<uLang::CExprDefinition&>(*Argument),
					ObjectRegister,
					CreateFieldToken);
				Entries.Add(Entry);
			}
			else if (ArgumentNodeType == uLang::EAstNodeType::Flow_Let || ArgumentNodeType == uLang::EAstNodeType::Flow_CodeBlock)
			{
				// Expressions in `let` blocks cannot initialize fields, and they can't affect the shape of the
				// object, so we don't need to worry about having them add entries at this point.
				CompileExpression(*Argument);
			}
			else if (ArgumentNodeType == uLang::EAstNodeType::Invoke_Invocation)
			{
				if (!DelegatingConstructorRequiringBPVMEmulation)
				{
					V_DIE_IF_MSG(ConstructorArchetype, "Encountered multiple delegating constructor invocations in an archetype");
					ConstructorArchetype = CompileArchetypeDelegatingConstructorCall(
						ArchetypeInstantiation,
						static_cast<uLang::CExprInvocation&>(*Argument),
						ClassDefinition,
						ObjectRegister,
						CreateFieldToken);
				}
			}
			else
			{
				// Currently, you can't just have a standalone function call in a constructor without it being inside of a `block`.
				// Constructors can't define new fields for the class - they can only initialize existing fields so they would fall under the `Definition` case above.
				V_DIE("Unexpected constructor archetype kind: %s", Argument->GetErrorDesc().AsCString());
			}
		}

		// If we have a delegating constructor that occurs before a field
		// initializer, then call the delegating constructor after all other
		// initializers to emulate BPVM behavior.
		if (DelegatingConstructorRequiringBPVMEmulation)
		{
			V_DIE_IF(ConstructorArchetype);
			ConstructorArchetype = CompileArchetypeDelegatingConstructorCall(
				ArchetypeInstantiation,
				*DelegatingConstructorRequiringBPVMEmulation,
				ClassDefinition,
				ObjectRegister,
				CreateFieldToken);
		}

		// If there was no delegating constructor call, then we still need to finish constructing the current class.
		if (!ConstructorArchetype)
		{
			FLocation Location = GetLocation(ArchetypeInstantiation);
			CCodeResult ConstructorFunction;
			if (!ArchetypeInstantiation._bIsDynamicConcreteType)
			{
				ConstructorFunction = SymbolToResult.Lookup({ClassDefinition, ESymbolEntryType::Constructor});
			}
			else
			{
				FRegisterIndex ConstructorRegister = Emitter.AllocateRegister(Location);
				Emitter.LoadConstructor(Location, ConstructorRegister, AsValueOperand(ArchetypeClass));
				ConstructorFunction = ConstructorRegister;
			}

			FRegisterIndex IncomingToken = Emitter.AllocateRegister(Location);
			Emitter.Move(Location, IncomingToken, CreateFieldToken);
			Emitter.Reset(Location, CreateFieldToken);

			FConstantIndex SkipBlocks = Emitter.AllocateConstant(VValue());
			FConstantIndex InitSuper = Emitter.AllocateConstant(VValue());
			Emitter.CallWithSelf(
				Location,
				CreateFieldToken,
				AsValueOperand(ConstructorFunction),
				ObjectRegister,
				TArray<FValueOperand>{IncomingToken, SkipBlocks, InitSuper},
				TArray<TWriteBarrier<VUniqueString>>{},
				TArray<FValueOperand>{},
				/*bCalleeYields*/ false);
		}

		return VArchetype::New(Config.Context, ConstructorArchetype, Entries);
	}

	// Scans the arguments of the archetype instantiation for delegating
	// constructor calls that come after field initializers. This is a
	// validation error for content published from 37.50, but for content
	// published before 37.50, we need to emulate the old BPVM behaviour
	// where the call occurs after all other initializers.
	// Returns the delegating constructor call CExprInvocation if the archetype
	// requires BPVM emulation, otherwise nullptr.
	uLang::CExprInvocation* FindDelegatingConstructorRequiringBPVMEmulation(const uLang::CExprArchetypeInstantiation& ArchetypeInstantiation)
	{
		uLang::CExprInvocation* DelegatingConstructor = nullptr;
		for (const uLang::TSRef<uLang::CExpressionBase>& Argument : ArchetypeInstantiation.Arguments())
		{
			const uLang::EAstNodeType ArgumentNodeType = Argument->GetNodeType();
			if (ArgumentNodeType == uLang::EAstNodeType::Invoke_Invocation)
			{
				V_DIE_IF_MSG(DelegatingConstructor, "Encountered multiple delegating constructor invocations in an archetype");
				DelegatingConstructor = static_cast<uLang::CExprInvocation*>(&*Argument);
			}
			else if (ArgumentNodeType == uLang::EAstNodeType::Definition)
			{
				if (DelegatingConstructor)
				{
					// Field initializer comes after delegating constructor.
					return DelegatingConstructor;
				}
			}
		}
		return nullptr;
	}

	// Compiles a field initializer for an archetype constructor expression.
	// Returns the VArchetype::VEntry for the initialized field.
	VArchetype::VEntry CompileArchetypeFieldInitializer(
		const uLang::CExprDefinition& DefinitionExpr,
		const FRegisterIndex ObjectRegister,
		const FRegisterIndex CreateFieldToken)
	{
		FLocation Location = GetLocation(DefinitionExpr);

		const uLang::TSPtr<uLang::CExprIdentifierData>& Element = DefinitionExpr.Element().As<uLang::CExprIdentifierData>();
		V_DIE_UNLESS(Element);
		const uLang::CDataDefinition& DataDefinition = Element->_DataDefinition;
		const uLang::CDataDefinition* BaseDataDefinition = DataDefinition.GetBaseOverriddenDefinition().GetPrototypeDefinition();
		VUniqueString& FieldName = ToUniqueString(Config.Context, DecoratedName(*BaseDataDefinition));

		FRegisterIndex IncomingToken = Emitter.AllocateRegister(Location);
		Emitter.Move(Location, IncomingToken, CreateFieldToken);
		Emitter.Reset(Location, CreateFieldToken);

		// If the field is already initialized, jump past the initialization block.
		const FOpEmitter::FLabel ElseLabel = Emitter.AllocateLabel();
		const FOpEmitter::FLabel AfterDefinitionLabel = Emitter.AllocateLabel();
		auto OldContext = PushFastFailureContext(Location, ElseLabel);
		Emitter.CreateField(Location, Config.Context, FastFailureContext->LeniencyIndicator, IncomingToken, ObjectRegister, FieldName, ElseLabel);
		PopFastFailureContext(Location, OldContext, AfterDefinitionLabel);

		const uLang::TSPtr<uLang::CExpressionBase>& DefaultValue = DefinitionExpr.Value();
		V_DIE_UNLESS_MSG(DefaultValue, "Constructor definitions should have default values; they cannot introduce new fields into the archetype!");

		FValueOperand ValueDomainOperand = CompileValueDomain(DataDefinition);

		// TODO: Update semantic analysis to wrap these in CExprNewPointer (for consistency with locals),
		// and/or update assignment codegen to track l-expressions and avoid the separate VRef.
		CCodeResult ValueResult = CompileCallValueDomain(Location, ValueDomainOperand, CompileExpression(*DefaultValue));

		if (DataDefinition.IsVar() || DataDefinition.IsLiveValueDomain())
		{
			FLocation ValueLocation = GetLocation(*DefaultValue);
			FRegisterIndex MeltedValue = Emitter.AllocateRegister(ValueLocation);
			Emitter.Melt(ValueLocation, MeltedValue, AsValueOperand(ValueResult));

			const bool bCheckIfVariableAllocationIsAllowed = ShouldCheckIfVariableAllocationIsAllowed(*BaseDataDefinition);
			if (CVarUObjectLeniency.GetValueOnAnyThread())
			{
				Emitter.InitializeVar(Location, Config.Context, Emitter.AllocateRegister(Location), IncomingToken, ObjectRegister, FieldName, MeltedValue, ValueDomainOperand, bCheckIfVariableAllocationIsAllowed);
				Emitter.Move(Location, CreateFieldToken, IncomingToken);
			}
			else
			{
				Emitter.InitializeVar(Location, Config.Context, CreateFieldToken, IncomingToken, ObjectRegister, FieldName, MeltedValue, ValueDomainOperand, bCheckIfVariableAllocationIsAllowed);
			}
		}
		else
		{
			Emitter.UnifyField(Location, Config.Context, ObjectRegister, FieldName, AsValueOperand(ValueResult));
			Emitter.Move(Location, CreateFieldToken, IncomingToken);
		}

		Emitter.EndBranch(Location, AfterDefinitionLabel);
		Emitter.BindLabel(ElseLabel);
		Emitter.Move(Location, CreateFieldToken, IncomingToken);
		Emitter.EndBranch(Location, AfterDefinitionLabel);

		Emitter.BindLabel(AfterDefinitionLabel);
		return VArchetype::VEntry::ObjectField(Config.Context, FieldName);
	}

	// Compiles a call to a constructor function in a archetype constructor
	// expression, e.g.
	//
	//     MakeSubclass<constructor>() := subclass:
	//         # some code here
	//         MakeBaseClass<constructor>() # We are here
	//
	// Returns the constructor archetype value
	VValue CompileArchetypeDelegatingConstructorCall(
		const uLang::CExprArchetypeInstantiation& ArchetypeInstantiation,
		const uLang::CExprInvocation& Invocation,
		const uLang::CDefinition* ClassDefinition,
		const FRegisterIndex ObjectRegister,
		const FRegisterIndex CreateFieldToken)
	{
		// Constructor delegation can only be used when the class is statically known.
		V_DIE_UNLESS(!ArchetypeInstantiation._bIsDynamicConcreteType);

		FLocation Location = GetLocation(Invocation);

		V_DIE_UNLESS(Invocation.GetCallee() && Invocation.GetCallee()->GetNodeType() == uLang::EAstNodeType::Identifier_Function);
		const uLang::CExprIdentifierFunction& Callee = static_cast<const uLang::CExprIdentifierFunction&>(*Invocation.GetCallee());
		V_DIE_UNLESS(Callee._Function.IsConstructor());
		V_DIE_UNLESS(Callee._Function._Signature.GetReturnType() && Callee._Function._Signature.GetReturnType()->GetNormalType().GetKind() == uLang::ETypeKind::Class);
		const uLang::CClass& NextArchetypeClass = static_cast<const uLang::CClass&>(Callee._Function._Signature.GetReturnType()->GetNormalType());

		if (NextArchetypeClass.Definition() != ClassDefinition)
		{
			// We are calling a superclass constructor, so we need to finish constructing the current class first.
			// Wrap the constructor call in a closure and pass it to the current class's body as InitSuper,
			// which will then invoke it after initializing its fields and before initializing its interfaces.
			FRegisterIndex InitSuper = Emitter.AllocateRegister(Location);
			{
				FVmCodeGeneratorImpl InitSuperCodeGenerator(
					Config,
					GetPath(Config.Context, ArchetypeInstantiation),
					VUniqueString::New(Config.Context, "InitSuper"),
					Emitter.GetPackage(),
					Emitter.CanAccessEpicInternal(),
					NumInitSuperParams,
					0,
					&SymbolToResult,
					AllProcedures,
					GlobalInitializers,
					VersePathData,
					bIsCurrentlyCompilingConstructorBody);
				InitSuperCodeGenerator.Emitter.SetDefinitionLocation(Location);

				TGuardValue<const uLang::CCaptureScope*> GuardCaptureScope(InitSuperCodeGenerator.CaptureScope, Callee._ConstructorCaptureScope);
				FRegisterIndex InitSuperObjectRegister = InitSuperCodeGenerator.Emitter.Argument(InitSuperObjectParam);
				FRegisterIndex InitSuperCreateFieldToken = InitSuperCodeGenerator.Emitter.Argument(CreateFieldTokenParam);
				InitSuperCodeGenerator.CompileConstructorDelegation(Invocation, Callee, InitSuperObjectRegister, InitSuperCreateFieldToken);
				InitSuperCodeGenerator.Emitter.Return(Location, InitSuperCreateFieldToken);

				CompileClosure(Location, InitSuper, InitSuperCodeGenerator.MakeProcedure(), Emitter.Self(), *Callee._ConstructorCaptureScope);
			}

			const CCodeResult& ConstructorFunction = SymbolToResult.Lookup({ClassDefinition, ESymbolEntryType::Constructor});
			FRegisterIndex IncomingToken = Emitter.AllocateRegister(Location);
			Emitter.Move(Location, IncomingToken, CreateFieldToken);
			Emitter.Reset(Location, CreateFieldToken);
			FConstantIndex SkipBlocks = Emitter.AllocateConstant(VValue());
			Emitter.CallWithSelf(
				Location,
				CreateFieldToken,
				AsValueOperand(ConstructorFunction),
				ObjectRegister,
				TArray<FValueOperand>{IncomingToken, SkipBlocks, InitSuper},
				TArray<TWriteBarrier<VUniqueString>>{},
				TArray<FValueOperand>{},
				/*bCalleeYields*/ false);
		}
		else
		{
			TGuardValue<const uLang::CCaptureScope*> GuardCaptureScope(CaptureScope, Callee._ConstructorCaptureScope);

			FValueOperand Scope = CompileParentScope(Location, *Callee._ConstructorCaptureScope);
			TGuardValue<FValueOperand> GuardCaptureScopeValue(CaptureScopeValue, Scope);

			CompileConstructorDelegation(Invocation, Callee, ObjectRegister, CreateFieldToken);
		}

		return SymbolToResult.Lookup({&Callee._Function, ESymbolEntryType::Archetype}).AsValue();
	}

	void CompileConstructorDelegation(const uLang::CExprInvocation& IrNode, const uLang::CExprIdentifierFunction& Callee, FRegisterIndex ObjectRegister, FRegisterIndex CreateFieldToken)
	{
		FLocation Location = GetLocation(IrNode);

		FRegisterIndex IncomingToken = Emitter.AllocateRegister(Location);
		Emitter.Move(Location, IncomingToken, CreateFieldToken);
		Emitter.Reset(Location, CreateFieldToken);

		CCodeResult NextConstructor = SymbolToResult.Lookup({&Callee._Function, ESymbolEntryType::Constructor});
		TArray<FValueOperand> UnnamedArguments = TArray<FValueOperand>{IncomingToken};
		TArray<TWriteBarrier<VUniqueString>> NamedArguments = TArray<TWriteBarrier<VUniqueString>>{};
		TArray<FValueOperand> NamedArgumentsValues = TArray<FValueOperand>{};
		CompileInvocationArguments(IrNode, UnnamedArguments, NamedArguments, NamedArgumentsValues);
		Emitter.CallWithSelf(
			Location,
			CreateFieldToken,
			AsValueOperand(NextConstructor),
			ObjectRegister,
			MoveTemp(UnnamedArguments),
			MoveTemp(NamedArguments),
			MoveTemp(NamedArgumentsValues),
			/*bCalleeYields*/ false);
	}

	CCodeResult CompileArchetypeInstantiation(const uLang::CExprArchetypeInstantiation& ArchetypeInstantiation)
	{
		/*
		  This compiles the bytecode for something like:
		  i.e.
		  Test:c = c{A := 5, B := 6}
		 */
		const FLocation Location = GetLocation(ArchetypeInstantiation);
		CCodeResult ArchetypeClass = CompileExpression(*ArchetypeInstantiation._ClassAst);
		FConstantIndex ArchetypeConstant = Emitter.AllocateConstant(VValue());
		FRegisterIndex ObjectRegister = Emitter.AllocateRegister(Location);
		Emitter.NewObject(Location, ObjectRegister, ArchetypeConstant, AsValueOperand(ArchetypeClass));
		FRegisterIndex CreateFieldToken = Emitter.AllocateRegister(Location);
		Emitter.Move(Location, CreateFieldToken, Emitter.AllocateConstant(VValue::CreateFieldMarker()));
		VArchetype& Archetype = CompileArchetype(ArchetypeInstantiation, ArchetypeClass, ObjectRegister, CreateFieldToken);
		Emitter.BindConstant(ArchetypeConstant, Archetype);

		Emitter.UnifyNativeObject(Location, CreateFieldToken, ObjectRegister);
		FRegisterIndex UnwrappedObjectRegister = Emitter.AllocateRegister(Location);
		Emitter.UnwrapNativeConstructorWrapper(Location, UnwrappedObjectRegister, ObjectRegister);

		return UnwrappedObjectRegister;
	}

	CCodeResult CompileCodeBlock(const uLang::CExprCodeBlock& IrNode)
	{
		return CompileDeferScope(GetLocation(IrNode), [&] {
			using namespace uLang;
			CCodeResult Result;
			uLang::TArray<uLang::TSRef<uLang::CExpressionBase>> SubExprs = IrNode.GetSubExprs();
			for (auto SubExpr : SubExprs)
			{
				Result = CompileExpression(*SubExpr);
			}
			return Result;
		});
	}

	CCodeResult CompileLet(const uLang::CExprLet& IrNode)
	{
		CCodeResult Result;
		const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& SubExprs = IrNode.GetSubExprs();
		for (const uLang::TSRef<uLang::CExpressionBase>& SubExpr : SubExprs)
		{
			Result = CompileExpression(*SubExpr);
		}
		return Result;
	}

	template <typename FuncType>
	CCodeResult CompileDeferScope(FLocation Location, FuncType&& CompileBody)
	{
		int32 NumOuterDefers = Defers.Num();

		CCodeResult Result = CompileBody();

		while (Defers.Num() > NumOuterDefers)
		{
			// This unwind region is inclusive of the instruction right after this.
			if (Emitter.LeaveUnwindRegion())
			{
				CancelDeferThunk->bInvoked = true;
			}

			FDefer Defer = Defers.Pop();

			if (BreakDeferThunk->bInvoked || ReturnDeferThunk->bInvoked || CancelDeferThunk->bInvoked)
			{
				FOpEmitter::FLabel DeferLabel = Emitter.AllocateLabel();
				FRegisterIndex ResumeParam = Emitter.AllocateRegister(Location);

				TArray<FOpEmitter::FLabel, TInlineAllocator<3>> SwitchLabels;
				auto AllocateSwitchIndex = [&](FOpEmitter::FLabel Label) {
					int32 Index = SwitchLabels.Num();
					SwitchLabels.Add(Label);
					return Emitter.AllocateConstant(VValue::FromInt32(Index));
				};

				FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
				Emitter.Move(Location, ResumeParam, AllocateSwitchIndex(ResumeLabel));
				Emitter.Jump(Location, DeferLabel);

				auto CompileDeferThunk = [&](FDeferThunk& Thunk, FDeferThunk* NextThunk, auto&& CompileJump) {
					if (Thunk.bInvoked)
					{
						Emitter.BindLabel(Thunk.ThunkLabel);
						Emitter.Reset(Location, ResumeParam);
						if (NextThunk)
						{
							Emitter.Move(Location, ResumeParam, AllocateSwitchIndex(NextThunk->ThunkLabel));
							Emitter.Jump(Location, DeferLabel);
							NextThunk->bInvoked = true;
						}
						else
						{
							FOpEmitter::FLabel ThunkResumeLabel = Emitter.AllocateLabel();
							Emitter.Move(Location, ResumeParam, AllocateSwitchIndex(ThunkResumeLabel));
							Emitter.Jump(Location, DeferLabel);
							Emitter.BindLabel(ThunkResumeLabel);
							CompileJump();
						}
					}
				};
				CompileDeferThunk(*BreakDeferThunk, Defer.WrappedBreakThunk, [&] { Emitter.Jump(Location, *LoopBreakLabel); });
				CompileDeferThunk(*ReturnDeferThunk, Defer.WrappedReturnThunk, [&] { EmitReturn(Location, ReturnDeferThunk->ThunkParam); });
				CompileDeferThunk(*CancelDeferThunk, Defer.WrappedCancelThunk, [&] { Emitter.ResumeUnwind(Location); });

				Emitter.BindLabel(DeferLabel);
				Defer.Compile();
				Emitter.Switch(Location, ResumeParam, SwitchLabels);

				Emitter.BindLabel(ResumeLabel);
			}
			else
			{
				Defer.Compile();
			}

			BreakDeferThunk = Defer.WrappedBreakThunk;
			ReturnDeferThunk = Defer.WrappedReturnThunk;
			CancelDeferThunk = Defer.WrappedCancelThunk;
		}

		return Result;
	}

	CCodeResult CompileDefer(TFunction<void()> DeferredCompileFunc)
	{
		Defers.Add({.WrappedBreakThunk = BreakDeferThunk,
			.WrappedReturnThunk = ReturnDeferThunk,
			.WrappedCancelThunk = CancelDeferThunk,
			.Compile = MoveTemp(DeferredCompileFunc)});

		BreakDeferThunk = FDeferThunk(Emitter.AllocateLabel());

		FRegisterIndex ReturnParam = ReturnDeferThunk ? ReturnDeferThunk->ThunkParam : Emitter.AllocateRegisterNoReset();
		ReturnDeferThunk = FDeferThunk(Emitter.AllocateLabel(), ReturnParam);

		CancelDeferThunk = FDeferThunk(Emitter.AllocateLabel());
		Emitter.EnterUnwindRegion(CancelDeferThunk->ThunkLabel);

		return CCodeResult();
	}

	CCodeResult CompileDefer(const uLang::CExprDefer& IrNode)
	{
		return CompileDefer([this, &IrNode]() { CompileExpression(*IrNode.Expr()); });
	}

	// Wraps a failure context's then/else branch so early exits (break/return/cancel) pass through
	// an EndBranch thunk, and normal exits emit EndBranch(DoneLabel).
	template <typename FuncType>
	void CompileEndBranchScope(FLocation Location, FOpEmitter::FLabel DoneLabel, FuncType&& CompileBody)
	{
		uLang::TOptional<FDeferThunk> OuterBreakThunk = BreakDeferThunk;
		uLang::TOptional<FDeferThunk> OuterReturnThunk = ReturnDeferThunk;
		uLang::TOptional<FDeferThunk> OuterCancelThunk = CancelDeferThunk;

		BreakDeferThunk = FDeferThunk(Emitter.AllocateLabel());

		FRegisterIndex ReturnParam = ReturnDeferThunk ? ReturnDeferThunk->ThunkParam : Emitter.AllocateRegisterNoReset();
		ReturnDeferThunk = FDeferThunk(Emitter.AllocateLabel(), ReturnParam);

		CancelDeferThunk = FDeferThunk(Emitter.AllocateLabel());
		Emitter.EnterUnwindRegion(CancelDeferThunk->ThunkLabel);

		CompileBody();

		if (Emitter.LeaveUnwindRegion())
		{
			CancelDeferThunk->bInvoked = true;
		}

		Emitter.EndBranch(Location, DoneLabel);

		auto EmitThunk = [&](FDeferThunk& Thunk, uLang::TOptional<FDeferThunk>& NextThunk, auto&& CompileExit) {
			if (Thunk.bInvoked)
			{
				Emitter.BindLabel(Thunk.ThunkLabel);
				if (NextThunk)
				{
					Emitter.EndBranch(Location, NextThunk->ThunkLabel);
					NextThunk->bInvoked = true;
				}
				else
				{
					CompileExit();
				}
			}
		};
		EmitThunk(*BreakDeferThunk, OuterBreakThunk, [&] { Emitter.EndBranch(Location, *LoopBreakLabel); });
		EmitThunk(*ReturnDeferThunk, OuterReturnThunk, [&] { EmitReturn(Location, ReturnDeferThunk->ThunkParam); });
		EmitThunk(*CancelDeferThunk, OuterCancelThunk, [&] { Emitter.ResumeUnwind(Location); });

		BreakDeferThunk = OuterBreakThunk;
		ReturnDeferThunk = OuterReturnThunk;
		CancelDeferThunk = OuterCancelThunk;
	}

	CCodeResult CompileIf(const uLang::CExprIf& IrNode)
	{
		bool HasElse = IrNode.GetElseClause();

		const FOpEmitter::FLabel EndIfLabel = Emitter.AllocateLabel();
		const FOpEmitter::FLabel ElseLabel = HasElse ? Emitter.AllocateLabel() : EndIfLabel;
		bool bHasResult = !IrNode.GetResultType(Config.InProgram)->GetNormalType().IsA<uLang::CVoidType>();
		FLocation Location = GetLocation(IrNode);
		CCodeResult Result = bHasResult ? CCodeResult(Emitter.AllocateRegister(Location)) : CCodeResult();
		const uLang::CExpressionBase& Condition = *IrNode.GetCondition();

		// The expression tree is not shaped this way, but the condition clause should wrap the `then` clause,
		// so that defer blocks in the condition clause run after the `then` clause.
		CompileEndBranchScope(Location, EndIfLabel, [&] {
			CompileDeferScope(Location, [&] {
				auto Compile = [&](TOptional<FFailureContextId> Id, const uLang::CExpressionBase& Condition) {
					using namespace uLang;
					// A block condition re-uses the outer defer scope.
					if (Condition.GetNodeType() == EAstNodeType::Flow_CodeBlock)
					{
						const CExprCodeBlock& Block = static_cast<const CExprCodeBlock&>(Condition);
						const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& SubExprs = Block.GetSubExprs();
						for (auto SubExpr : SubExprs)
						{
							CompileExpression(*SubExpr);
						}
					}
					else
					{
						CompileExpression(Condition);
					}
					return CCodeResult();
				};
				CompileExprInFailureContext(Location, Condition, Compile, ElseLabel, EndIfLabel);

				if (IrNode.GetThenClause())
				{
					CCodeResult Then = CompileExpression(*IrNode.GetThenClause());
					if (bHasResult)
					{
						Emitter.MoveTrailed(Location, Result.AsRegisterIndex(), AsValueOperand(Then));
					}
				}
				return CCodeResult();
			});
		});
		if (HasElse)
		{
			Emitter.BindLabel(ElseLabel);
			CompileEndBranchScope(Location, EndIfLabel, [&] {
				CCodeResult Else = CompileExpression(*IrNode.GetElseClause());
				if (bHasResult)
				{
					Emitter.MoveTrailed(Location, Result.AsRegisterIndex(), AsValueOperand(Else));
				}
			});
		}
		Emitter.BindLabel(EndIfLabel);
		return Result;
	}

	CCodeResult CompileLoop(const uLang::CExprLoop& IrNode)
	{
		FLocation Location = GetLocation(IrNode);
		TGuardValue<uLang::TOptional<FDeferThunk>> GuardBreakThunk(BreakDeferThunk, uLang::TOptional<FDeferThunk>{});
		TGuardValue<uLang::TOptional<FOpEmitter::FLabel>> GuardLoopBreakLabel(LoopBreakLabel, uLang::TOptional<FOpEmitter::FLabel>(Emitter.AllocateLabel()));
		const FOpEmitter::FLabel Loop = Emitter.AllocateAndBindLabel();

		CompileExpression(*IrNode.Expr());

		Emitter.Jump(GetLocation(IrNode), Loop);
		Emitter.BindLabel(*LoopBreakLabel);
		return CCodeResult();
	}

	CCodeResult CompileBreak(const uLang::CExprBreak& IrNode)
	{
		FLocation Location = GetLocation(IrNode);

		// This code only works for break inside loops.
		// If it's possible to break out of, e.g., for or failure contexts, then we need other code.
		if (BreakDeferThunk)
		{
			Emitter.Jump(Location, BreakDeferThunk->ThunkLabel);
			BreakDeferThunk->bInvoked = true;
		}
		else
		{
			Emitter.Jump(Location, *LoopBreakLabel);
		}
		return CCodeResult();
	}

	CCodeResult CompileReturn(const uLang::CExprReturn& IrNode)
	{
		using namespace uLang;

		FLocation Location = GetLocation(IrNode);

		CCodeResult Value;
		if (uLang::CExpressionBase* Result = IrNode.Result())
		{
			Value = CompileExpression(*Result);
		}

		if (ReturnDeferThunk)
		{
			Emitter.Reset(Location, ReturnDeferThunk->ThunkParam);
			Emitter.Move(Location, ReturnDeferThunk->ThunkParam, AsValueOperand(Value));
			Emitter.Jump(Location, ReturnDeferThunk->ThunkLabel);
			ReturnDeferThunk->bInvoked = true;
		}
		else
		{
			EmitReturn(Location, AsValueOperand(Value));
		}
		return CCodeResult();
	}

	CCodeResult CompileProfileBlock(const uLang::CExprProfileBlock& IrNode)
	{
		CCodeResult UserTag = IrNode._UserTag.IsValid()
								? CompileExpression(*IrNode._UserTag)
								: CCodeResult(ToUniqueString(Config.Context, uLang::CUTF8String("")));

		uint32_t BeginRow = 0;
		uint32_t BeginColumn = 0;
		uint32_t EndRow = 0;
		uint32_t EndColumn = 0;

		Verse::CUTF8String SnippetPath;

		if (const Verse::Vst::Node* VstProfileNode = IrNode.GetMappedVstNode())
		{
			// Add 1 everywhere for human consumption
			const uLang::STextRange VstProfileWhence = VstProfileNode->Whence();
			const uLang::STextPosition& Begin = VstProfileWhence.GetBegin();
			BeginRow = Begin._Row + 1;
			BeginColumn = Begin._Column + 1;

			const uLang::STextPosition& End = VstProfileWhence.GetEnd();
			EndRow = End._Row + 1;
			EndColumn = End._Column + 1;

			SnippetPath = uLang::FilePathUtils::NormalizePath(VstProfileNode->GetSnippetPath());

			if (const Verse::Vst::Package* VstPackage = VstProfileNode->GetParentOfType<Verse::Vst::Package>())
			{
				uLang::CUTF8String RelativeSnippetPath = uLang::FilePathUtils::ConvertFullPathToRelative(SnippetPath, VstPackage->GetDirPath());
				if (RelativeSnippetPath.IsFilled())
				{
					SnippetPath = RelativeSnippetPath;
				}
			}

			if (SnippetPath.IsEmpty())
			{
				SnippetPath = "/Unknown";
			}

			// Enforce the leading slash so this won't get culled later
			if (SnippetPath.IsFilled() && SnippetPath[0] != '/')
			{
				SnippetPath = uLang::CUTF8String("/") + SnippetPath;
			}
		}

		FLocation Location = GetLocation(IrNode);

		CCodeResult Result = CompileDeferScope(Location, [&]() {
			FConstantIndex BeginRowConst = Emitter.AllocateConstant(VInt(Config.Context, BeginRow));
			FConstantIndex BeginColumnConst = Emitter.AllocateConstant(VInt(Config.Context, BeginColumn));
			FConstantIndex EndRowConst = Emitter.AllocateConstant(VInt(Config.Context, EndRow));
			FConstantIndex EndColumnConst = Emitter.AllocateConstant(VInt(Config.Context, EndColumn));
			VUniqueString& UniqueSnippetPath = ToUniqueString(Config.Context, SnippetPath);

			FRegisterIndex WallTimeStart = Emitter.AllocateRegister(Location);
			Emitter.BeginProfileBlock(Location, WallTimeStart);

			CompileDefer([this, Location, WallTimeStart, &UserTag, &UniqueSnippetPath, BeginRowConst, BeginColumnConst, EndRowConst, EndColumnConst]() {
				Emitter.EndProfileBlock(Location, Config.Context, WallTimeStart, AsValueOperand(UserTag), UniqueSnippetPath, BeginRowConst, BeginColumnConst, EndRowConst, EndColumnConst);
			});

			return CompileExpression(*IrNode.Expr());
		});

		return Result;
	}

	CCodeResult CompileIrAllOne(const uLang::CIrAllOne& IrNode)
	{
		CCodeResult Result;
		FRegisterIndex ResultRegister;
		FRegisterIndex MutableResult;

		FLocation Location = GetLocation(IrNode);
		ResultRegister = Emitter.AllocateRegister(Location);
		Result = ResultRegister;

		if (IrNode._bAll)
		{
			// If all then need a mutable result.
			V_DIE_UNLESS(IrNode._bGenerateResult);
			MutableResult = Emitter.AllocateRegister(Location);
			Emitter.NewMutableArray(Location, MutableResult, TArray<FValueOperand>{});
		}

		// Compile the generators and filters in a stack of nested failure contexts.
		TGuardValue<TArray<FForFailLabel>> GuardForFailLabels(ForFailLabels, {});
		TGuardValue<const uLang::CExpressionBase*> GuardIteratedBody(IteratedBody, nullptr);
		FOpEmitter::FLabel LoopExitLabel = Emitter.AllocateLabel();
		FOpEmitter::FLabel LoopDoneLabel = Emitter.AllocateLabel();
		auto Compile = [this, LoopExitLabel](TOptional<FFailureContextId> Id, const uLang::CExpressionBase& Expr) {
			ForFailLabels.Emplace(LoopExitLabel, Id);
			return CompileExpression(Expr);
		};
		CompileExprInFailureContext(Location, *IrNode._Iteration, Compile, LoopExitLabel, LoopDoneLabel, EFailureContextScope::IterationHeader);
		V_DIE_UNLESS(ForFailLabels.Num() >= 1);
		V_DIE_UNLESS(!IrNode._bAll || IteratedBody);

		// Compile the loop body
		if (IrNode._bAll)
		{
			FOpEmitter::FLabel AfterBodyLabel = Emitter.AllocateLabel();
			CCodeResult Value;
			CompileEndBranchScope(Location, AfterBodyLabel, [&] {
				Value = IteratedBody ? CompileExpression(*IteratedBody) : CCodeResult();
			});
			Emitter.BindLabel(AfterBodyLabel);

			// If all then add the result to the in-progress array.
			FRegisterIndex IncomingResult = Emitter.AllocateRegister(Location);
			Emitter.Move(Location, IncomingResult, MutableResult);
			Emitter.Reset(Location, MutableResult);
			// If the loop body can suspend, the Add may run in a different transaction
			// than the one the array was allocated in, and that transaction may begin,
			// run, then abort. If the body is not <suspends> then the array is allocated
			// and filled in a single transaction, and therefore, we don't need to add to
			// it transactionally.
			bool bTransactional = IteratedBody->Effects[uLang::EEffect::suspends];
			Emitter.ArrayAdd(GetLocation(*IteratedBody), MutableResult, IncomingResult, AsValueOperand(Value), bTransactional);

			// Re-enter the stack of nested failure contexts and continue the innermost loop.
			for (int32 Index = 0; Index < ForFailLabels.Num() - 1; ++Index)
			{
				FForFailLabel& Label = ForFailLabels[Index];
				if (FFailureContextId* Id = Label.Id.GetPtrOrNull())
				{
					Emitter.BeginFailureContext(Location, Label.OnFail, *Id);
				}
			}
			Emitter.Jump(Location, ForFailLabels.Last().OnFail);
		}
		else
		{
			CompileEndBranchScope(Location, LoopDoneLabel, [&] {
				CCodeResult Value = IteratedBody ? CompileExpression(*IteratedBody) : CCodeResult();
				if (!Value.IsVoid())
				{
					Emitter.Move(Location, Result.AsRegisterIndex(), AsValueOperand(Value));
				}
			});
		}

		Emitter.BindLabel(LoopExitLabel);
		if (IrNode._bAll)
		{
			FRegisterIndex ImmutableResult = Emitter.AllocateRegister(Location);
			Emitter.InPlaceMakeImmutable(Location, ImmutableResult, MutableResult);
			Emitter.MoveTrailed(Location, ResultRegister, ImmutableResult);
			Emitter.EndBranch(Location, LoopDoneLabel);
		}
		else
		{
			if (FFastFailureContext* Context = FastFailureContext.GetPtrOrNull())
			{
				Emitter.QueryFastFail(Location, Emitter.AllocateRegister(Location), Context->LeniencyIndicator, Emitter.AllocateConstant(GlobalFalse()), Context->OnFail);
			}
			else
			{
				Emitter.Fail(Location);
			}
		}
		Emitter.BindLabel(LoopDoneLabel);

		return Result;
	}

	CCodeResult CompileIrFor(const uLang::CIrFor& IrNode)
	{
		FLocation Location = GetLocation(IrNode);

		FRegisterIndex IncomingIndex = Emitter.AllocateRegisterNoReset();
		FRegisterIndex Index = Emitter.AllocateRegisterNoReset();

		FOpEmitter::FLabel LoopCondLabel = Emitter.AllocateLabel();
		FOpEmitter::FLabel LoopExitLabel = Emitter.AllocateLabel();
		FOpEmitter::FLabel LoopDoneLabel = Emitter.AllocateLabel();
		auto CompileLoop = [&](auto CompileGenerator, auto CompileCondition, auto CompileKey, auto CompileValue) {
			// Evaluate the generator, and continue the containing loop on failure.
			CompileGenerator();

			// Continue the containing loop when the condition fails and this loop ends.
			Emitter.BindLabel(LoopCondLabel);
			Emitter.Reset(Location, Index);
			CompileCondition();

			// Create local variables for the item.
			if (uLang::CDataDefinition* KeyDefinition = IrNode._KeyMember.Get())
			{
				FRegisterIndex KeyRegister = CompileKey();
				Emitter.AddRegisterName(Config.Context, KeyRegister, ToUniqueString(Config.Context, KeyDefinition->GetName()));
				SymbolToResult.Bind(KeyDefinition, KeyRegister);
			}
			uLang::CDataDefinition* ValueDefinition = IrNode._DataMember.Get();
			FRegisterIndex ValueRegister = CompileValue();
			Emitter.AddRegisterName(Config.Context, ValueRegister, ToUniqueString(Config.Context, ValueDefinition->GetName()));
			SymbolToResult.Bind(ValueDefinition, ValueRegister);

			// Compile nested generators and filters. This recursion will stop at the nested CIrIteratedBody.
			auto Compile = [this, LoopExitLabel](TOptional<FFailureContextId> Id, const uLang::CExpressionBase& Expr) {
				ForFailLabels.Emplace(LoopExitLabel, Id);
				return CompileExpression(Expr);
			};
			CompileExprInFailureContext(Location, *IrNode._Body, Compile, LoopExitLabel, LoopDoneLabel, EFailureContextScope::IterationHeader);
			Emitter.EndBranch(Location, LoopDoneLabel);

			// Continue this loop if any nested generator or filter fails.
			// Wrap the index increment in a failure context to ensure the index is concrete before the jump.
			// Because IncomingIndex is the output of the last comparison, this also ensures Bound is concrete.
			//
			// TODO: This can become a fast failure context once those run in the right parent context, and
			// the Add instruction is hooked up to increment the fast failure context's suspension count.
			Emitter.BindLabel(LoopExitLabel);
			FOpEmitter::FLabel AddDoneLabel = Emitter.AllocateLabel();
			FFailureContextId Id = PushFailureContext(Location, AddDoneLabel);
			Emitter.Reset(Location, IncomingIndex);
			Emitter.Add(Location, IncomingIndex, Index, Emitter.AllocateConstant(VInt(1)));
			PopFailureContext(Location, Id, AddDoneLabel);
			Emitter.Jump(Location, LoopCondLabel);
			Emitter.BindLabel(AddDoneLabel);
			Emitter.EndBranch(Location, LoopDoneLabel);
			Emitter.BindLabel(LoopDoneLabel);
		};

		const uLang::CExpressionBase* GeneratorExpr = !IrNode._Definition->Value() ? IrNode._Definition->ValueDomain() : IrNode._Definition->Value();
		const uLang::CNormalType& GeneratorType = GeneratorExpr->GetResultType(Config.InProgram)->GetNormalType();
		if (GeneratorType.IsA<uLang::CRangeType>())
		{
			FValueOperand Bound;
			CompileLoop(
				[&] {
					auto Range = static_cast<const uLang::CExprMakeRange*>(GeneratorExpr);
					CCodeResult Lhs = CompileExpression(*Range->_Lhs);
					Emitter.Reset(Location, IncomingIndex);
					Emitter.Move(Location, IncomingIndex, AsValueOperand(Lhs));
					Bound = AsValueOperand(CompileExpression(*Range->_Rhs));
				},
				[&] {
					if (FFastFailureContext* Context = FastFailureContext.GetPtrOrNull())
					{
						Emitter.LteFastFail(Location, Index, Context->LeniencyIndicator, IncomingIndex, Bound, Context->OnFail);
					}
					else
					{
						Emitter.Lte(Location, Index, IncomingIndex, Bound);
					}
				},
				[&]() -> FRegisterIndex { VERSE_UNREACHABLE(); },
				[&] { return Index; });
		}
		else
		{
			FValueOperand Collection;
			FRegisterIndex Bound;

			auto Generator = [&] {
				Collection = AsValueOperand(CompileExpression(*GeneratorExpr));
				Bound = Emitter.AllocateRegister(Location);
				Emitter.Length(Location, Bound, Collection);
				Emitter.Reset(Location, IncomingIndex);
				Emitter.Move(Location, IncomingIndex, Emitter.AllocateConstant(VInt(0)));
			};
			auto Condition = [&] {
				if (FFastFailureContext* Context = FastFailureContext.GetPtrOrNull())
				{
					Emitter.LtFastFail(Location, Index, Context->LeniencyIndicator, IncomingIndex, Bound, Context->OnFail);
				}
				else
				{
					Emitter.Lt(Location, Index, IncomingIndex, Bound);
				}
			};
			auto GetIndexedItem = [&] {
				const FRegisterIndex Item = Emitter.AllocateRegister(Location);
				Emitter.Call(
					Location,
					Item,
					Collection,
					TArray<FValueOperand>{Index},
					TArray<TWriteBarrier<VUniqueString>>{},
					TArray<FValueOperand>{},
					/*bCalleeYields*/ false);
				return Item;
			};

			if (GeneratorType.IsA<uLang::CGeneratorType>())
			{
				CompileLoop(Generator, Condition, GetIndexedItem, GetIndexedItem);
			}
			else if (GeneratorType.IsA<uLang::CArrayType>())
			{
				CompileLoop(
					Generator,
					Condition,
					[&] { return Index; },
					[&] {
						if (FFastFailureContext* Context = FastFailureContext.GetPtrOrNull())
						{
							FRegisterIndex Item = Emitter.AllocateRegister(Location);
							Emitter.ArrayIndexFastFail(Location, Item, Context->LeniencyIndicator, Collection, Index, Context->OnFail);
							return Item;
						}
						else
						{
							return GetIndexedItem();
						}
					});
			}
			else if (GeneratorType.IsA<uLang::CMapType>())
			{
				CompileLoop(
					Generator,
					Condition,
					[&] {
						const FRegisterIndex Key = Emitter.AllocateRegister(Location);
						Emitter.MapKey(Location, Key, Collection, Index);
						return Key;
					},
					[&] {
						const FRegisterIndex Item = Emitter.AllocateRegister(Location);
						Emitter.MapValue(Location, Item, Collection, Index);
						return Item;
					});
			}
			else
			{
				V_DIE("Unknown type for iterable");
			}
		}

		return CCodeResult();
	}

	CCodeResult CompileIrIteratedBody(const uLang::CIrIteratedBody& IrNode)
	{
		V_DIE_IF(IteratedBody);
		IteratedBody = GetIteratedBodyExpression(IrNode);

		return CCodeResult();
	}

	void CompileAttributes(const uLang::CDefinition& Definition, TArray<CCodeResult>& OutResults)
	{
		TGuardValue<bool> GuardIsCompilingAttribute(bIsCompilingAttribute, true);

		uLang::TArray<const uLang::CExpressionBase*> Attributes = Definition.GetAttributes().GetAttributesWithAttribute(Config.InProgram._customAttributeHandler, Config.InProgram);
		for (const uLang::CExpressionBase* Attribute : Attributes)
		{
			OutResults.Add(CompileExpression(*Attribute));
		}
	}

	void CompileClassOrInterface(const uLang::CDefinition& Definition, CSymbolToResult* Outer, VPackage& Package)
	{
		uLang::CUTF8String RelativePath;
		uLang::CSymbol ClassSymbol;

		VClass::EKind Kind;
		VClass::EFlags Flags = VClass::EFlags::None;
		VClass::EExtraFlags ExtraFlags = VClass::EExtraFlags::None;

		if (Definition.IsDeprecated())
		{
			EnumAddFlags(Flags, VClass::EFlags::Deprecated);
		}

		// The following flags are more editor than cooked runtime.  If the BPVM is never eliminated, then we might can remove these.
		const bool bIsPublicScope = uLang::IsPublicScope(Definition._EnclosingScope.GetPackage()->_VerseScope);
		uLang::SAccessibilityScope AccessibilityScope = GetAccessibilityScope(Definition);
		if (AccessibilityScope.IsUniversal() && bIsPublicScope)
		{
			EnumAddFlags(Flags, VClass::EFlags::UniversallyAccessible);
		}
		if (AccessibilityScope.IsEpicInternal() || !bIsPublicScope)
		{
			EnumAddFlags(Flags, VClass::EFlags::EpicInternal);
		}

		Verse::uLangUtils::TImportAs<UStruct> ImportAs;
		bool bNativeBound = Definition.IsNative();

		// The task/awaitable class has the native attribute, but is handled specially as part of the VM implementation.
		if (bNativeBound)
		{
			bNativeBound = !uLangUtils::IsHybridNativeDefinition(&Config.InProgram, &Definition);
		}

		const uLang::TArray<uLang::STypeVariableSubstitution> NoTypeVariableSubstitutions;
		const uLang::TArray<uLang::STypeVariableSubstitution>* TypeVariableSubstitutions = &NoTypeVariableSubstitutions;
		const uLang::CScope* Scope = nullptr;
		uLang::CClass* SuperClass = nullptr;
		const uLang::TArray<uLang::CClass*>* SuperInterfaces = nullptr;
		uLang::TArray<uLang::CExpressionBase*> Members;

		V_DIE_UNLESS(Definition.GetKind() == uLang::CDefinition::EKind::Class);
		const uLang::CClass& Class = static_cast<const uLang::CClass&>(Definition);
		RelativePath = Class.GetParametricTypeScope().GetParentScope()->GetScopePath('/', uLang::CScope::EPathMode::PackageRelative);
		ClassSymbol = Class.GetParametricTypeScope().GetScopeName();

		ImportAs = Verse::uLangUtils::TImportAs<UStruct>(Config.Diagnostics, &Config.InProgram, &Class, &Class, &Class.GetParametricTypeScope());

		if (Class.IsInterface())
		{
			Kind = VClass::EKind::Interface;
		}
		else
		{
			Kind = Class.IsStruct() ? VClass::EKind::Struct : VClass::EKind::Class;

			if (Class.HasAttributeClass(Config.InProgram._customAttributeHandler, Config.InProgram))
			{
				EnumAddFlags(Flags, VClass::EFlags::CustomAttribute);
			}

			if (Class.IsConcrete())
			{
				EnumAddFlags(Flags, VClass::EFlags::Concrete);
			}
			if (Class.HasFinalSuperAttribute())
			{
				EnumAddFlags(Flags, VClass::EFlags::FinalSuper);
			}
			if (Class.IsParametric())
			{
				EnumAddFlags(Flags, VClass::EFlags::Parametric);
			}
			if (Class.IsPersonaConstructible())
			{
				EnumAddFlags(Flags, VClass::EFlags::PersonaConstructible);
			}
			if (Class.IsUnique())
			{
				EnumAddFlags(Flags, VClass::EFlags::Unique);
			}
			if (Class.IsPersistable())
			{
				EnumAddFlags(ExtraFlags, VClass::EExtraFlags::Persistable);
			}
			if (Class.IsAbstract())
			{
				EnumAddFlags(ExtraFlags, VClass::EExtraFlags::Abstract);
			}

			if (!VerseFN::UploadedAtFNVersion::RejectCaseInsensitiveOverrides(Definition._EnclosingScope.GetPackage()->_UploadedAtFNVersion))
			{
				EnumAddFlags(Flags, VClass::EFlags::EmulateCaseInsensitiveOverrides);
			}
		}

		if (Class.IsCastable())
		{
			EnumAddFlags(Flags, VClass::EFlags::Castable);
		}
		if (uLangUtils::DoesClassOverrideSceneEventOnReceive(Class))
		{
			EnumAddFlags(Flags, VClass::EFlags::OverridesSceneEventOnReceive);
		}
		if (uLangUtils::IsSceneEventOnReceiveClientRunnable(Class))
		{
			EnumAddFlags(Flags, VClass::EFlags::SceneEventOnReceiveClientRunnable);
		}
		if (Class.IsPredictsCompatible())
		{
			EnumAddFlags(ExtraFlags, VClass::EExtraFlags::PredictsCompatible);
		}

		TypeVariableSubstitutions = &Class._TypeVariableSubstitutions;
		Scope = &Class;
		SuperClass = Class._Superclass;
		SuperInterfaces = &Class._SuperInterfaces;
		// Built-in classes have no corresponding list of members.
		if (uLang::CExprClassDefinition* ClassExpr = Class.GetIrNode())
		{
			Members = GetClassMembers(Class, ClassExpr->Members());
		}

		bool bDelayedImport = ImportAs.Results == uLangUtils::EImportAsResults::ScriptDelay;
		bool bImported = bDelayedImport || ImportAs.Results == uLangUtils::EImportAsResults::ScriptSuccess || ImportAs.Results == uLangUtils::EImportAsResults::UHTSuccess;
		VRestValue ImportStruct(0);
		if (bDelayedImport)
		{
			// Allocate the placeholder that the interpreter will suspend on in the top level, and will be resolved by link.
			ImportStruct.Get(Config.Context);
			FGlobalInitializer& GlobalInitializer = GlobalInitializers.FindOrAdd(Scope);
			GlobalInitializer.ImportPath = FTopLevelAssetPath(ImportAs.ImportPath);
			GlobalInitializer.Package = &Package;
		}
		else if (bImported)
		{
			ImportStruct.Set(Config.Context, ImportAs.Type);
		}
		else
		{
			ImportStruct.Set(Config.Context, VValue());
		}

		TArray<VValue> Inherited;
		if (SuperClass && !SuperClass->IsBuiltIn())
		{
			CCodeResult Entry = Outer->Lookup(SuperClass->_Generalized);
			Inherited.Add(Entry.AsValue().Follow());

			GlobalInitializers.FindOrAdd(Scope).Dependencies.AddUnique(SuperClass->_Generalized);
		}
		for (uLang::CClass* SuperInterface : *SuperInterfaces)
		{
			CCodeResult Entry = Outer->Lookup(SuperInterface->_Generalized);
			Inherited.Add(Entry.AsValue().Follow());

			GlobalInitializers.FindOrAdd(Scope).Dependencies.AddUnique(SuperInterface->_Generalized);
		}

		// Note: see VNamedType::Attributes for the way these arrays are laid out.
		TArray<int32> AttributeIndices;
		TArray<CCodeResult> Attributes;
		AttributeIndices.Reserve(1 + Members.Num() + 1);

		AttributeIndices.Add(Attributes.Num());
		CompileAttributes(Definition, Attributes);

		// This archetype is a "template" to be used as an operand of NewClass, which will specialize it to bind
		// its methods to (super:). The result is what will be unified with the placeholder in the symbol table,
		// for other parts of the program to refer to.
		VArchetype* Archetype = nullptr;
		VProcedure* Constructor = nullptr;
		VProcedure* Blocks = nullptr;
		{
			TGuardValue<bool> GuardIsCurrentlyCompilingConstructorBody(bIsCurrentlyCompilingConstructorBody, true);

			// Stamp the class-body constructor procedure with the class's Verse path data. The VClass
			// constructor adopts this, so the class resolves its path from the stamped blob index on
			// both creation paths(VClass::New below and NewClass interpreter op).
			const FVersePathData ClassVersePathData = MakeVersePathData(Package, Definition);

			const FUtf8String ConstructorProcedure = FUtf8String::Printf("%s_ConstructorProcedure", Definition.GetName().AsCString());
			FVmCodeGeneratorImpl CodeGenerator(
				Config,
				GetPath(Config.Context, Definition),
				VUniqueString::New(Config.Context, ConstructorProcedure),
				&Package,
				CanAccessEpicInternal(Definition.DefinitionAsLogicalScopeNullable()),
				NumClassParams,
				0,
				Outer,
				AllProcedures,
				GlobalInitializers,
				ClassVersePathData,
				bIsCurrentlyCompilingConstructorBody);
			CodeGenerator.Emitter.SetDefinitionLocation(GetLocation(Definition));
			TOptional<FVmCodeGeneratorImpl> BlocksCodeGenerator;
			if (!CVarUObjectLeniency.GetValueOnAnyThread())
			{
				if (Kind == VClass::EKind::Class)
				{
					const FUtf8String BlocksProcedure = FUtf8String::Printf("%s_BlocksProcedure", Definition.GetName().AsCString());
					BlocksCodeGenerator.Emplace(
						Config,
						GetPath(Config.Context, Definition),
						VUniqueString::New(Config.Context, BlocksProcedure),
						&Package,
						CanAccessEpicInternal(Definition.DefinitionAsLogicalScopeNullable()),
						0,
						0,
						Outer,
						AllProcedures,
						GlobalInitializers,
						// Blocks run in the class's scope, and runtime access checks take the calling procedure's path as the caller's identity.
						ClassVersePathData,
						bIsCurrentlyCompilingConstructorBody);
					BlocksCodeGenerator->Emitter.SetDefinitionLocation(GetLocation(Definition));
				}
			}
			Archetype = &CodeGenerator.CompileClassConstructor(
				Definition,
				Outer,
				Package,
				TypeVariableSubstitutions,
				Kind,
				SuperClass,
				SuperInterfaces,
				Members,
				BlocksCodeGenerator.GetPtrOrNull(),
				*this,
				AttributeIndices,
				Attributes);
			Constructor = &CodeGenerator.MakeProcedure();

			if (!CVarUObjectLeniency.GetValueOnAnyThread())
			{
				if (Kind == VClass::EKind::Class)
				{
					Blocks = &BlocksCodeGenerator->MakeProcedure();
				}
			}
		}

		AttributeIndices.Add(Attributes.Num());

		CCodeResult ClassResult;
		FLocation DefinitionLocation = GetLocation(Definition);
		VUniqueString& ClassName = ToUniqueString(Config.Context, ClassSymbol);

		// Make classes available before running module top levels when possible.
		// This mimics the NewClass instruction.
		bool bPlaceholder = false;
		bPlaceholder |= Inherited.ContainsByPredicate([](VValue Value) { return Value.Follow().IsPlaceholder(); });
		bPlaceholder |= Attributes.ContainsByPredicate([](CCodeResult Result) { return !Result.IsValue(); });
		if (!bPlaceholder)
		{
			VArray* AttributeIndicesArray = nullptr;
			VArray* AttributesArray = nullptr;
			if (Attributes.Num() > 0)
			{
				AttributeIndicesArray = &VArray::New(Config.Context, AttributeIndices.Num(), [&AttributeIndices](uint32 Index) {
					return VValue::FromInt32(AttributeIndices[Index]);
				});
				AttributesArray = &VArray::New(Config.Context, Attributes.Num(), [&Attributes](uint32 Index) {
					return Attributes[Index].AsValue();
				});
			}

			bool bNativeRepresentation = bNativeBound;
			bool bPredicts = false;

			TArray<VClass*> InheritedClasses;
			InheritedClasses.Reserve(Inherited.Num());
			for (VValue InheritedValue : Inherited)
			{
				VClass& InheritedValueClass = InheritedValue.StaticCast<VClass>();
				bNativeRepresentation |= InheritedValueClass.IsNativeRepresentation();
				bPredicts |= InheritedValueClass.IsPredicts();
				InheritedClasses.Add(&InheritedValueClass);
			}

			for (VArchetype::VEntry& Entry : MakeArrayView(Archetype->Entries, Archetype->NumEntries))
			{
				bNativeRepresentation |= EnumHasAnyFlags(Entry.Flags, EArchetypeEntryFlags::NativeRepresentation);
				bPredicts |= EnumHasAnyFlags(Entry.Flags, EArchetypeEntryFlags::Predicts);
			}

			if (bNativeRepresentation || bPredicts)
			{
				EnumAddFlags(Flags, VClass::EFlags::NativeRepresentation);
			}
			if (bPredicts)
			{
				EnumAddFlags(Flags, VClass::EFlags::Predicts);
			}

			VClass& NewClass = VClass::New(
				Config.Context,
				&Package,
				&ToUniqueString(Config.Context, RelativePath),
				&ClassName,
				AttributeIndicesArray,
				AttributesArray,
				ImportStruct.Get(Config.Context),
				bNativeBound,
				Kind,
				Flags,
				ExtraFlags,
				MoveTemp(InheritedClasses),
				*Archetype,
				*Constructor,
				Blocks);

			// These should never suspend because we're running before the module top-level, before anything
			// has a chance to enqueue any suspensions on these placeholders.

			VPlaceholder& ClassPlaceholder = Outer->Lookup(&Definition).AsValue().AsPlaceholder();
			VSuspension* Suspension = ClassPlaceholder.SetValue(Config.Context, NewClass);
			V_DIE_IF(Suspension);

			VPlaceholder& ScopePlaceholder = Outer->Lookup({&Definition, ESymbolEntryType::Scope}).AsValue().AsPlaceholder();
			Suspension = ScopePlaceholder.SetValue(Config.Context, *NewClass.GetConstructor().ParentScope);
			V_DIE_IF(Suspension);

			VPlaceholder& ArchetypePlaceholder = Outer->Lookup({&Definition, ESymbolEntryType::Archetype}).AsValue().AsPlaceholder();
			Suspension = ArchetypePlaceholder.SetValue(Config.Context, NewClass.GetArchetype());
			V_DIE_IF(Suspension);

			VPlaceholder& ConstructorPlaceholder = Outer->Lookup({&Definition, ESymbolEntryType::Constructor}).AsValue().AsPlaceholder();
			Suspension = ConstructorPlaceholder.SetValue(Config.Context, NewClass.GetConstructor());
			V_DIE_IF(Suspension);

			if (!CVarUObjectLeniency.GetValueOnAnyThread())
			{
				if (Kind == VClass::EKind::Class)
				{
					VPlaceholder& BlocksPlaceholder = Outer->Lookup({&Definition, ESymbolEntryType::Blocks}).AsValue().AsPlaceholder();
					Suspension = BlocksPlaceholder.SetValue(Config.Context, NewClass.GetBlocks());
					V_DIE_IF(Suspension);
				}
			}

			ClassResult = CCodeResult(NewClass);
		}
		else
		{
			TArray<TWriteBarrier<VValue>> AttributeIndexOperands;
			TArray<FValueOperand> AttributeOperands;
			if (Attributes.Num() > 0)
			{
				AttributeIndexOperands.Reserve(AttributeIndices.Num());
				for (int32 AttributeIndex : AttributeIndices)
				{
					AttributeIndexOperands.Add({Config.Context, VValue::FromInt32(AttributeIndex)});
				}
				AttributeOperands.Reserve(Attributes.Num());
				for (CCodeResult Attribute : Attributes)
				{
					AttributeOperands.Add(AsValueOperand(Attribute));
				}
			}

			TArray<FValueOperand> InheritedConstants;
			InheritedConstants.Reserve(Inherited.Num());
			for (VValue InheritedValue : Inherited)
			{
				InheritedConstants.Add(Emitter.AllocateConstant(InheritedValue));
			}

			FRegisterIndex NewClassRegister = Emitter.AllocateRegister(DefinitionLocation);
			FRegisterIndex NewScopeRegister = Emitter.AllocateRegister(DefinitionLocation);
			FRegisterIndex NewArchetypeRegister = Emitter.AllocateRegister(DefinitionLocation);
			FRegisterIndex ConstructorFunction = Emitter.AllocateRegister(DefinitionLocation);
			FRegisterIndex BlocksFunction = Emitter.AllocateRegister(DefinitionLocation);
			Emitter.NewClass(
				DefinitionLocation,
				Config.Context,
				NewClassRegister,
				NewScopeRegister,
				NewArchetypeRegister,
				ConstructorFunction,
				BlocksFunction,
				Package,
				ToUniqueString(Config.Context, RelativePath),
				ClassName,
				MoveTemp(AttributeIndexOperands),
				MoveTemp(AttributeOperands),
				ImportStruct.Get(Config.Context),
				MoveTemp(InheritedConstants),
				*Archetype,
				Constructor,
				Blocks,
				bNativeBound,
				Kind,
				Flags,
				ExtraFlags);

			// TODO: (yiliang.siew) See if there is a way to arrange the order of unifying these placeholders
			// so that we minimize the number of supensions being created.

			// Unify the `VClass` result with the placeholder in the symbol table at runtime.
			VUniqueString& Name = ToUniqueString(Config.Context, Definition.GetName());
			FRegisterIndex ClassRegister = Emitter.AllocateRegister(Config.Context, Name, DefinitionLocation);
			Emitter.Move(DefinitionLocation, ClassRegister, NewClassRegister);
			Emitter.Move(DefinitionLocation, ClassRegister, AsValueOperand(Outer->Lookup(&Definition)));

			FRegisterIndex ScopeRegister = Emitter.AllocateRegister(DefinitionLocation);
			Emitter.Move(DefinitionLocation, ScopeRegister, NewScopeRegister);
			Emitter.Move(DefinitionLocation, ScopeRegister, AsValueOperand(Outer->Lookup({&Definition, ESymbolEntryType::Scope})));

			FRegisterIndex ArchetypeRegister = Emitter.AllocateRegister(DefinitionLocation);
			Emitter.Move(DefinitionLocation, ArchetypeRegister, NewArchetypeRegister);
			Emitter.Move(DefinitionLocation, ArchetypeRegister, AsValueOperand(Outer->Lookup({&Definition, ESymbolEntryType::Archetype})));

			FRegisterIndex ConstructorRegister = Emitter.AllocateRegister(DefinitionLocation);
			Emitter.Move(DefinitionLocation, ConstructorRegister, ConstructorFunction);
			Emitter.Move(DefinitionLocation, ConstructorRegister, AsValueOperand(Outer->Lookup({&Definition, ESymbolEntryType::Constructor})));

			if (!CVarUObjectLeniency.GetValueOnAnyThread())
			{
				if (Kind == VClass::EKind::Class)
				{
					FRegisterIndex BlocksRegister = Emitter.AllocateRegister(DefinitionLocation);
					Emitter.Move(DefinitionLocation, BlocksRegister, BlocksFunction);
					Emitter.Move(DefinitionLocation, BlocksRegister, AsValueOperand(Outer->Lookup({&Definition, ESymbolEntryType::Blocks})));
				}
			}

			ClassResult = CCodeResult(NewClassRegister);
		}

		FValueOperand ClassOperand = AsValueOperand(ClassResult);
		Emitter.BindNativeClass(DefinitionLocation, ClassOperand, bImported);

		// Messages are constructed before the global initializer dependency graph, so their CDO must be constructed early.
		if (&Definition == Config.InProgram._message_class.Get())
		{
			Emitter.ConstructNativeDefaultObject(DefinitionLocation, ClassOperand);
		}

		GlobalInitializers.FindOrAdd(Scope).Value = Outer->Lookup(&Definition).AsValue();
	}

	// To support code written before VerseFN::UploadedAtFNVersion::DisallowInstanceInAttributeExpression,
	// <localizes> members are lifted out of their containing class for use by attributes.
	static void PrepareClassOrInterfaceLocalizesMembers(
		const FVmCodeGeneratorConfig& Config,
		const uLang::CClass& Class,
		CSymbolToResult& Environment,
		VPackage& Package)
	{
		uLang::TArray<uLang::CExpressionBase*> Members;
		if (uLang::CExprClassDefinition* ClassExpr = Class.GetIrNode())
		{
			Members = GetClassMembers(Class, ClassExpr->Members());
		}

		for (uLang::CExpressionBase* Member : Members)
		{
			const uLang::EAstNodeType MemberNodeType = Member->GetNodeType();
			if (MemberNodeType == uLang::EAstNodeType::Definition_Data)
			{
				const uLang::CExprDataDefinition& DataDefinition = static_cast<const uLang::CExprDataDefinition&>(*Member);
				if (DataDefinition._DataMember->HasAttributeClass(Config.InProgram._localizes, Config.InProgram) && DataDefinition.Value())
				{
					VRestValue Message(0);
					Environment.Prepare(DataDefinition._DataMember.Get(), Message.Get(Config.Context));
					Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, DecoratedName(*DataDefinition._DataMember)), Message.Get(Config.Context));
				}
			}
		}
	}

	static uLang::TArray<uLang::CExpressionBase*> GetClassMembers(const uLang::CClass& Class, const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& Members)
	{
		// HACK: Emulate bug SOL-8410:
		// SemanticAnalyzer incorrectly adds any definitions nested in initializers to the class body scope.
		// SolarisClassGenerator then uses the class body scope to populate class members.
		// For example, `Member:int = (var NotMember:int = 0)` adds `NotMember` as a class member.
		// `NotMember`'s initializer is then run twice, during `Member` and for itself.

		auto Range = Class.GetDefinitionsOfKind<uLang::CDataDefinition>();
		auto ScopeIt = Range.begin();
		auto ScopeEnd = Range.end();

		uLang::TArray<uLang::CExpressionBase*> Result;
		for (const uLang::TSRef<uLang::CExpressionBase>& Member : Members)
		{
			Result.Add(Member.Get());
			if (Member->GetNodeType() == uLang::EAstNodeType::Definition_Data)
			{
				V_DIE_UNLESS(ScopeIt != ScopeEnd && (*ScopeIt)->GetIrNode() == Member.Get());
				++ScopeIt;
			}
		}
		while (ScopeIt != ScopeEnd)
		{
			Result.Add((*ScopeIt)->GetIrNode());
			++ScopeIt;
		}

		return Result;
	}

	static constexpr uint32 CreateFieldTokenParam = 0;
	static constexpr uint32 NumConstructorParams = 1;

	static constexpr uint32 InitSuperObjectParam = 1;
	static constexpr uint32 NumInitSuperParams = 2;

	static constexpr uint32 SkipBlocksParam = 1;
	static constexpr uint32 InitSuperParam = 2;
	static constexpr uint32 NumClassParams = 3;

	VArchetype& CompileClassConstructor(
		const uLang::CDefinition& Definition,
		CSymbolToResult* Outer,
		VPackage& Package,
		const uLang::TArray<uLang::STypeVariableSubstitution>* TypeVariableSubstitutions,
		VClass::EKind Kind,
		uLang::CClass* SuperClass,
		const uLang::TArray<uLang::CClass*>* SuperInterfaces,
		uLang::TArray<uLang::CExpressionBase*>& Members,
		FVmCodeGeneratorImpl* BlocksCodeGenerator,
		FVmCodeGeneratorImpl& PackageCodeGenerator,
		TArray<int32>& AttributeIndices,
		TArray<CCodeResult>& Attributes)
	{
		FLocation DefinitionLocation = GetLocation(Definition);

		// Add type variables to the current scope before processing members, which might refer to them.
		for (const uLang::STypeVariableSubstitution& TypeVariable : *TypeVariableSubstitutions)
		{
			if (TypeVariable._TypeVariable->_ExplicitParam)
			{
				// Arguments of parametric types are not supported yet, so set to false (= unknown type) and hope it's not used
				SymbolToResult.Bind(TypeVariable._TypeVariable->_ExplicitParam, CCodeResult(GlobalFalse()));
				if (!CVarUObjectLeniency.GetValueOnAnyThread())
				{
					if (Kind == VClass::EKind::Class)
					{
						BlocksCodeGenerator->SymbolToResult.Bind(TypeVariable._TypeVariable->_ExplicitParam, CCodeResult(GlobalFalse()));
					}
				}
			}
		}

		FRegisterIndex CreateFieldToken = Emitter.Argument(CreateFieldTokenParam);

		// Don't construct CDO subobjects. They have already been initialized by the engine.
		FOpEmitter::FLabel AfterConstructorLabel = Emitter.AllocateLabel();
		Emitter.JumpIfDefaultSubObject(DefinitionLocation, Emitter.Self(), AfterConstructorLabel);

		TOptional<FOpEmitter::FLabel> AfterBlocksLabel;
		if (!CVarUObjectLeniency.GetValueOnAnyThread())
		{
			if (Kind == VClass::EKind::Class)
			{
				// Don't run blocks on CDO subobjects.
				AfterBlocksLabel = BlocksCodeGenerator->Emitter.AllocateLabel();
				BlocksCodeGenerator->Emitter.JumpIfDefaultSubObject(DefinitionLocation, BlocksCodeGenerator->Emitter.Self(), *AfterBlocksLabel);
			}
			if (SuperClass)
			{
				const uLang::CDefinition* SuperDefinition = SuperClass->Definition();
				if (SuperDefinition && !SuperDefinition->IsBuiltIn())
				{
					const CCodeResult& SuperBlocks = Outer->Lookup({SuperDefinition, ESymbolEntryType::Blocks});
					BlocksCodeGenerator->Emitter.CallWithSelf(
						DefinitionLocation,
						BlocksCodeGenerator->Emitter.AllocateRegister(DefinitionLocation),
						BlocksCodeGenerator->AsValueOperand(SuperBlocks),
						BlocksCodeGenerator->Emitter.Self(),
						TArray<FValueOperand>{},
						TArray<TWriteBarrier<VUniqueString>>{},
						TArray<FValueOperand>{},
						/*bCalleeYields*/ false);
				}
			}
		}

		TArray<VArchetype::VEntry> Entries;
		Entries.Reserve(Members.Num());
		for (uLang::CExpressionBase* Member : Members)
		{
			const uLang::EAstNodeType MemberNodeType = Member->GetNodeType();
			if (MemberNodeType == uLang::EAstNodeType::Definition_Data)
			{
				const uLang::CExprDataDefinition& DataDefinition = static_cast<const uLang::CExprDataDefinition&>(*Member);

				AttributeIndices.Add(Attributes.Num());

				// Don't compile attributes for proxy var accessors
				if (!DataDefinition._DataMember->_OptionalAccessors)
				{
					PackageCodeGenerator.CompileAttributes(*DataDefinition._DataMember, Attributes);
				}

				// To support code written before VerseFN::UploadedAtFNVersion::DisallowInstanceInAttributeExpression,
				// <localizes> members are lifted out of their containing class for use by attributes.
				if (DataDefinition._DataMember->HasAttributeClass(Config.InProgram._localizes, Config.InProgram) && DataDefinition.Value())
				{
					// This runs in PackageCodeGenerator rather than ModuleCodeGenerator despite being a data definition,
					// because NewClass depends on attributes which depend on this.
					// MakeMessageInternal does require the effect token, but should not be able to cause cycles.
					PackageCodeGenerator.CompileModuleData(*DataDefinition._DataMember, Outer, Package);
				}

				TGuardValue<const uLang::CScope*> GuardCurrentGlobalInitializer(CurrentGlobalInitializer, Definition.DefinitionAsLogicalScopeNullable());
				CompileClassFieldInitializer(Package, DataDefinition, CreateFieldToken, Entries);
			}
			else if (MemberNodeType == uLang::EAstNodeType::Definition_Function)
			{
				const uLang::CExprFunctionDefinition& FunctionDefinition = static_cast<uLang::CExprFunctionDefinition&>(*Member);

				// Functions that don't get archetype entries also shouldn't get custom attributes.
				uLang::CFunction& Function = *FunctionDefinition._Function;
				if (Function.IsCoercion())
				{
					// Don't generate coercion functions.
					// TODO: Don't add Coercions to the IR in the first place.
					continue;
				}
				if (!Function.HasImplementation())
				{
					// This is an undefined interface method, don't add an entry since we won't need it
					continue;
				}

				AttributeIndices.Add(Attributes.Num());
				PackageCodeGenerator.CompileAttributes(*FunctionDefinition._Function, Attributes);

				CompileClassFunction(Package, FunctionDefinition, Entries);
			}
			else if (MemberNodeType == uLang::EAstNodeType::Flow_CodeBlock)
			{
				uLang::CExprCodeBlock& CodeBlock = static_cast<uLang::CExprCodeBlock&>(*Member);

				if (CVarUObjectLeniency.GetValueOnAnyThread())
				{
					// Don't run blocks when constructing a CDO or rematerializing a persistent object.
					FLocation MemberLocation = GetLocation(*Member);
					FRegisterIndex SkipBlocksArgument = Emitter.Argument(SkipBlocksParam);
					FOpEmitter::FLabel AfterBlockLabel = Emitter.AllocateLabel();
					Emitter.JumpIfInitialized(MemberLocation, SkipBlocksArgument, AfterBlockLabel);

					CompileCodeBlock(CodeBlock);

					Emitter.BindLabel(AfterBlockLabel);
				}
				else
				{
					BlocksCodeGenerator->CompileCodeBlock(CodeBlock);
				}
			}
			else
			{
				V_DIE("Unexpected class member kind %s", Member->GetErrorDesc().AsCString());
			}
		}

		if (!CVarUObjectLeniency.GetValueOnAnyThread())
		{
			if (Kind == VClass::EKind::Class)
			{
				BlocksCodeGenerator->Emitter.BindLabel(*AfterBlocksLabel);
				BlocksCodeGenerator->Emitter.Return(DefinitionLocation, BlocksCodeGenerator->Emitter.AllocateConstant(VValue()));
			}
		}

		auto CallSuperCtor = [&](const uLang::CDefinition* SuperDefinition) {
			// We ignore "built-in" superclasses, because they don't have class body functions.
			if (SuperDefinition && !SuperDefinition->IsBuiltIn())
			{
				const CCodeResult& SuperConstructor = Outer->Lookup({SuperDefinition, ESymbolEntryType::Constructor});

				FRegisterIndex IncomingToken = Emitter.AllocateRegister(DefinitionLocation);
				Emitter.Move(DefinitionLocation, IncomingToken, CreateFieldToken);
				Emitter.Reset(DefinitionLocation, CreateFieldToken);

				FRegisterIndex SkipBlocksArgument = Emitter.Argument(SkipBlocksParam);
				FConstantIndex InitSuperArgument = Emitter.AllocateConstant(VValue());
				Emitter.CallWithSelf(
					DefinitionLocation,
					CreateFieldToken,
					AsValueOperand(SuperConstructor),
					Emitter.Self(),
					TArray<FValueOperand>{IncomingToken, SkipBlocksArgument, InitSuperArgument},
					TArray<TWriteBarrier<VUniqueString>>{},
					TArray<FValueOperand>{},
					/*bCalleeYields*/ false);
			}
		};

		// The class body function takes an InitSuper parameter that controls how to initialize the superclass.
		// This is passed by delegating constructors: before delegating from the subclass constructor to the superclass
		// constructor, we need to finish constructing the subclass.
		// The InitSuper parameter is a closure that invokes the superclass constructor, overriding the usual
		// behavior of invoking the superclass's body. Either one runs after field initializers and before interface
		// bodies.
		//
		// See also [Constructors, delegating constructors, and side effects] in VVMInterpreter.cpp.
		const FRegisterIndex InitSuper = Emitter.Argument(InitSuperParam);
		const FOpEmitter::FLabel CallInitSuperLabel = Emitter.AllocateLabel();
		const FOpEmitter::FLabel AfterInitSuperLabel = Emitter.AllocateLabel();
		Emitter.JumpIfInitialized(DefinitionLocation, InitSuper, CallInitSuperLabel);
		if (SuperClass)
		{
			CallSuperCtor(SuperClass->Definition());
		}
		Emitter.Jump(DefinitionLocation, AfterInitSuperLabel);
		Emitter.BindLabel(CallInitSuperLabel);
		{
			FRegisterIndex IncomingToken = Emitter.AllocateRegister(DefinitionLocation);
			Emitter.Move(DefinitionLocation, IncomingToken, CreateFieldToken);
			Emitter.Reset(DefinitionLocation, CreateFieldToken);
			Emitter.Call(
				DefinitionLocation,
				CreateFieldToken,
				AsValueOperand(InitSuper),
				TArray<FValueOperand>{IncomingToken, Emitter.Self()},
				TArray<TWriteBarrier<VUniqueString>>{},
				TArray<FValueOperand>{},
				/*bCalleeYields*/ false);
		}
		Emitter.BindLabel(AfterInitSuperLabel);

		for (const uLang::CClass* SuperInterface : *SuperInterfaces)
		{
			CallSuperCtor(SuperInterface->_Generalized);
		}

		Emitter.BindLabel(AfterConstructorLabel);
		Emitter.Return(DefinitionLocation, CreateFieldToken);

		return VArchetype::New(Config.Context, VValue(), Entries);
	}

	void CompileClassFieldInitializer(VPackage& Package, const uLang::CExprDataDefinition& DataExpr, FRegisterIndex CreateFieldToken, TArray<VArchetype::VEntry>& OutEntries)
	{
		IEngineEnvironment* Environment = VerseVM::GetEngineEnvironment();
		ensure(Environment);

		const uLang::CDataDefinition* DataMember = DataExpr._DataMember;
		const uLang::CDataDefinition* BaseDataDefinition = DataMember->GetBaseOverriddenDefinition().GetPrototypeDefinition();

		VUniqueString& Name = ToUniqueString(Config.Context, DecoratedName(*BaseDataDefinition));
		const bool bUseCRCName = BaseDataDefinition->GetKind() == uLang::CDefinition::EKind::Data
							  && BaseDataDefinition->_EnclosingScope.AsClass(uLang::EClassKind::Interface);

		bool bIsNativeRepresentation = DataMember->IsNativeRepresentation();
		bool bIsInstanced = uLangUtils::ShouldUseInstancedReferenceSemantics(Config.BuildParams);

		VValue Type = CompileType(&Package, DataMember->GetType()).AsValue();

		VArchetype::VEntry* NewEntry = nullptr;
		if (DataMember->_OptionalAccessors)
		{
			FLocation Location = GetLocation(*DataMember);

			FRegisterIndex IncomingToken = Emitter.AllocateRegister(Location);
			Emitter.Move(Location, IncomingToken, CreateFieldToken);
			Emitter.Reset(Location, CreateFieldToken);

			const FOpEmitter::FLabel ElseLabel = Emitter.AllocateLabel();
			const FOpEmitter::FLabel AfterDefinitionLabel = Emitter.AllocateLabel();
			auto OldContext = PushFastFailureContext(Location, ElseLabel);
			Emitter.CreateField(Location, Config.Context, FastFailureContext->LeniencyIndicator, IncomingToken, AsValueOperand(Emitter.Self()), Name, ElseLabel);
			PopFastFailureContext(Location, OldContext, AfterDefinitionLabel);
			Emitter.Move(Location, CreateFieldToken, IncomingToken);

			Emitter.EndBranch(Location, AfterDefinitionLabel);
			Emitter.BindLabel(ElseLabel);
			Emitter.Move(Location, CreateFieldToken, IncomingToken);
			Emitter.EndBranch(Location, AfterDefinitionLabel);

			Emitter.BindLabel(AfterDefinitionLabel);

			VAccessor& Accessor = VAccessor::NewUninitialized(Config.Context, DataMember->_OptionalAccessors.Getters.Num());
			for (const auto& [NumParams, Getter] : DataMember->_OptionalAccessors.Getters)
			{
				Accessor.AddGetter(Config.Context, NumParams, ToUniqueString(Config.Context, Getter->GetBaseOverriddenDefinition().GetPrototypeDefinition()->GetDecoratedName()));
			}
			for (const auto& [NumParams, Setter] : DataMember->_OptionalAccessors.Setters)
			{
				Accessor.AddSetter(Config.Context, NumParams, ToUniqueString(Config.Context, Setter->GetBaseOverriddenDefinition().GetPrototypeDefinition()->GetDecoratedName()));
			}
			NewEntry = &OutEntries.Emplace_GetRef(VArchetype::VEntry::Constant(Config.Context, Name, Type, Accessor));
		}
		else if (uLang::CExpressionBase* DefaultValue = DataExpr.Value())
		{
			FLocation Location = GetLocation(DataExpr);

			FRegisterIndex IncomingToken = Emitter.AllocateRegister(Location);
			Emitter.Move(Location, IncomingToken, CreateFieldToken);
			Emitter.Reset(Location, CreateFieldToken);

			const FOpEmitter::FLabel ElseLabel = Emitter.AllocateLabel();
			const FOpEmitter::FLabel AfterDefinitionLabel = Emitter.AllocateLabel();
			auto OldContext = PushFastFailureContext(Location, ElseLabel);
			Emitter.CreateField(Location, Config.Context, FastFailureContext->LeniencyIndicator, IncomingToken, AsValueOperand(Emitter.Self()), Name, ElseLabel);
			PopFastFailureContext(Location, OldContext, AfterDefinitionLabel);

			FValueOperand ValueDomainOperand = CompileValueDomain(*DataMember);

			CCodeResult Result;
			if (DataMember->IsVar() || DataMember->IsLiveValueDomain())
			{
				V_DIE_UNLESS(DefaultValue->GetNodeType() == uLang::EAstNodeType::Invoke_NewPointer);
				const uLang::CExprNewPointer& IrNode = static_cast<const uLang::CExprNewPointer&>(*DefaultValue);
				V_DIE_UNLESS(IrNode._Value);

				FLocation ValueLocation = GetLocation(*IrNode._Value);
				CCodeResult Value = CompileCallValueDomain(ValueLocation, ValueDomainOperand, CompileExpression(*IrNode._Value));

				FRegisterIndex MeltedValue = Emitter.AllocateRegister(ValueLocation);
				Emitter.Melt(ValueLocation, MeltedValue, AsValueOperand(Value));

				const bool bCheckIfVariableAllocationIsAllowed = ShouldCheckIfVariableAllocationIsAllowed(*BaseDataDefinition);
				if (CVarUObjectLeniency.GetValueOnAnyThread())
				{
					Emitter.InitializeVar(Location, Config.Context, Emitter.AllocateRegister(Location), IncomingToken, Emitter.Self(), Name, MeltedValue, ValueDomainOperand, bCheckIfVariableAllocationIsAllowed);
					Emitter.Move(Location, CreateFieldToken, IncomingToken);
				}
				else
				{
					Emitter.InitializeVar(Location, Config.Context, CreateFieldToken, IncomingToken, Emitter.Self(), Name, MeltedValue, ValueDomainOperand, bCheckIfVariableAllocationIsAllowed);
				}

				Result = MeltedValue;
			}
			else
			{
				// (JCotton) Note: If this is a <localizes> field we already created a 'top-level' instance of it to support
				// code written before VerseFN::UploadedAtFNVersion::DisallowInstanceInAttributeExpression.
				// But, we still need to create the expected instance here as well so our CDOs have the correct subobjects
				// (previously we just pointed to the module top level instance we created which was wrong).
				CCodeResult ValueResult = CompileCallValueDomain(Location, ValueDomainOperand, CompileExpression(*DefaultValue));

				Emitter.UnifyField(Location, Config.Context, Emitter.Self(), Name, AsValueOperand(ValueResult));
				Emitter.Move(Location, CreateFieldToken, IncomingToken);

				Result = ValueResult;
			}

			Emitter.EndBranch(Location, AfterDefinitionLabel);
			Emitter.BindLabel(ElseLabel);
			Emitter.Move(Location, CreateFieldToken, IncomingToken);
			Emitter.EndBranch(Location, AfterDefinitionLabel);

			Emitter.BindLabel(AfterDefinitionLabel);

			// TODO: (yiliang.siew) This doesn't account for A := {SideEffect(); 3} ; 3 would be treated as a value, but we
			// wouldn't have accounted for SideEffect(), which should mean that it should be a field, not a constant!
			// This can be handled by checking if there's any code at all instead.
			if (Result.IsValue())
			{
				NewEntry = &OutEntries.Emplace_GetRef(VArchetype::VEntry::Constant(Config.Context, Name, Type, Result.AsValue()));
			}
			else
			{
				NewEntry = &OutEntries.Emplace_GetRef(VArchetype::VEntry::InitializedField(Config.Context, Name, Type));
			}
		}
		else
		{
			NewEntry = &OutEntries.Emplace_GetRef(VArchetype::VEntry::Field(Config.Context, Name, Type));
		}

		if (DataMember->IsVar())
		{
			EnumAddFlags(NewEntry->Flags, EArchetypeEntryFlags::Var);
		}
		if (bIsNativeRepresentation && !DataMember->_OptionalAccessors)
		{
			EnumAddFlags(NewEntry->Flags, EArchetypeEntryFlags::NativeRepresentation);
		}
		if (bIsInstanced && !DataMember->_OptionalAccessors)
		{
			EnumAddFlags(NewEntry->Flags, EArchetypeEntryFlags::Instanced);
		}
		if (bUseCRCName)
		{
			EnumAddFlags(NewEntry->Flags, EArchetypeEntryFlags::UseCRCName);
		}
		if (DataMember->HasPredictsAttribute())
		{
			EnumAddFlags(NewEntry->Flags, EArchetypeEntryFlags::Predicts);
		}
		if (DataMember->HasPredictsExternAttribute())
		{
			EnumAddFlags(NewEntry->Flags, EArchetypeEntryFlags::PredictsExtern);
		}

		// @todo: Should really be DataMember->IsAccessibleFrom(EngineGameplayScope);
		const uLang::SAccessLevel& DerivedAccessLevel = DataMember->DerivedAccessLevel();
		if (DerivedAccessLevel._Kind == uLang::SAccessLevel::EKind::Public)
		{
			EnumAddFlags(NewEntry->Flags, EArchetypeEntryFlags::AccessibleFromEngineGameplay);
		}
		if (DerivedAccessLevel._Kind != uLang::SAccessLevel::EKind::Public)
		{
			VArray* ScopePaths = nullptr;
			if (DerivedAccessLevel._Kind == uLang::SAccessLevel::EKind::Scoped)
			{
				const uint32 NumScopes = static_cast<uint32>(DerivedAccessLevel._Scopes.Num());
				VArray& ScopeArray = VArray::New(Config.Context, NumScopes, [&](uint32 ScopeIdx) -> VValue {
					return VValue(ToUniqueString(Config.Context, DerivedAccessLevel._Scopes[ScopeIdx]->GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator)));
				});
				ScopePaths = &ScopeArray;
			}
			else if (DerivedAccessLevel._Kind == uLang::SAccessLevel::EKind::Internal)
			{
				if (const uLang::CModule* Module = BaseDataDefinition->_EnclosingScope.GetModule())
				{
					VArray& ScopeArray = VArray::New(Config.Context, 1, [&](uint32) -> VValue {
						return VValue(ToUniqueString(Config.Context, Module->GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator)));
					});
					ScopePaths = &ScopeArray;
				}
			}
			else if (DerivedAccessLevel._Kind == uLang::SAccessLevel::EKind::Private
					 || DerivedAccessLevel._Kind == uLang::SAccessLevel::EKind::Protected)
			{
				VArray& ScopeArray = VArray::New(Config.Context, 1, [&](uint32) -> VValue {
					return VValue(ToUniqueString(Config.Context, BaseDataDefinition->_EnclosingScope.GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator)));
				});
				ScopePaths = &ScopeArray;
			}
			VAccessSpecifier& AccessSpec = VAccessSpecifier::New(Config.Context, static_cast<EVerseAccessLevel>(DerivedAccessLevel._Kind), ScopePaths);
			NewEntry->Access.Set(Config.Context, &AccessSpec);
		}
	}

	static bool IsUFunctionParamsTypeSupported(const uLang::CTypeBase& ParamsType)
	{
		const auto IsUFunctionParamElementTypeSupported = [](const uLang::CTypeBase& Type) -> bool
		{
			const uLang::CNormalType* ElementNormalType = &uLang::SemanticTypeUtils::Canonicalize(Type).GetNormalType();
			while (ElementNormalType->GetKind() == uLang::ETypeKind::Array)
			{
				ElementNormalType = &uLang::SemanticTypeUtils::Canonicalize(*ElementNormalType->AsChecked<uLang::CArrayType>().GetElementType()).GetNormalType();
			}

			switch (ElementNormalType->GetKind())
			{
				case uLang::ETypeKind::Logic:
				case uLang::ETypeKind::Int:
				case uLang::ETypeKind::Float:
				case uLang::ETypeKind::Char8:
				case uLang::ETypeKind::Char32:
					return true;
				default:
					return false;
			}
		};

		const uLang::CNormalType& NormalType = uLang::SemanticTypeUtils::Canonicalize(ParamsType).GetNormalType();
		if (NormalType.GetKind() != uLang::ETypeKind::Tuple)
		{
			return IsUFunctionParamElementTypeSupported(ParamsType);
		}

		const uLang::CTupleType& TupleType = NormalType.AsChecked<uLang::CTupleType>();
		if (TupleType.NumNonNamedElements() != TupleType.Num())
		{
			return false;
		}

		for (const uLang::CTypeBase* const ElementType : TupleType.GetElements())
		{
			if (!IsUFunctionParamElementTypeSupported(*ElementType))
			{
				return false;
			}
		}
		return true;
	}

	// The params type is stored on the method's archetype entry so the VM can generate a UFunction with a matching `Argument` parameter.
	// Functions whose params can't be represented as a UFunction parameter get no type and are skipped.
	VValue CompileUFunctionParamsType(VPackage& Package, const uLang::CFunction& Function)
	{
		if (Function._Signature.NumParams() == 0 || FVmCodeGeneratorImpl::NumNamedParams(Function) != 0)
		{
			return VValue();
		}

		const uLang::SEffectSet Effects = Function._Signature.GetEffects();
		if (Effects[uLang::EEffect::suspends] || Effects[uLang::EEffect::decides])
		{
			return VValue();
		}

		if (!Function._Signature.GetFunctionType()->GetTypeVariables().IsEmpty())
		{
			return VValue();
		}

		const uLang::CTypeBase* const ParamsType = Function._Signature.GetParamsType();
		if (!IsUFunctionParamsTypeSupported(*ParamsType))
		{
			return VValue();
		}

		return CompileType(&Package, ParamsType).AsValue();
	}

	void CompileClassFunction(VPackage& Package, const uLang::CExprFunctionDefinition& FunctionExpr, TArray<VArchetype::VEntry>& OutEntries)
	{
		uLang::CFunction& Function = *FunctionExpr._Function;
		V_DIE_IF(Function.IsCoercion());
		V_DIE_UNLESS(Function.HasImplementation());

		VUniqueString& BaseDecoratedName = ToUniqueString(
			Config.Context,
			Function.GetBaseOverriddenDefinition().GetPrototypeDefinition()->GetDecoratedName());

		const VValue UFunctionParamsType = CompileUFunctionParamsType(Package, Function);

		VArchetype::VEntry* NewEntry = nullptr;
		if (Function.GetBodyIr())
		{
			VUniqueString& ProcedurePath = VUniqueString::New(Config.Context, ProcedureDecoratedName(Function));

			FVmCodeGeneratorImpl CodeGenerator(
				Config,
				GetPath(Config.Context, Function),
				ToUniqueString(Config.Context, Function.GetDecoratedName()),
				&Package,
				CanAccessEpicInternal(Function.DefinitionAsLogicalScopeNullable()),
				FVmCodeGeneratorImpl::NumPositionalParams(Function),
				FVmCodeGeneratorImpl::NumNamedParams(Function),
				&SymbolToResult,
				AllProcedures,
				GlobalInitializers,
				// Store reference to VersePathPayload so that we may tie the payload lifetime to this object, as well as lookup this object's registry data at runtime
				MakeVersePathData(Package, Function));

			CodeGenerator.CompileParameters(Function);
			CodeGenerator.CompileFunctionBody(Function);
			VProcedure& Code = CodeGenerator.MakeProcedure();
			Package.AddDefinition(Config.Context, ProcedurePath, Code);

			NewEntry = &OutEntries.Emplace_GetRef(VArchetype::VEntry::Constant(Config.Context, BaseDecoratedName, UFunctionParamsType, Code));
		}
		else if (Function.IsNative())
		{
			VUniqueString& FunctionName = ToUniqueString(Config.Context, Function.GetDecoratedName());
			VUniqueString& ProcedurePath = VUniqueString::New(Config.Context, ProcedureDecoratedName(Function));
			VUniqueString& FunctionPath = VUniqueString::New(Config.Context, NativeProcedureDecoratedName(Function));

			VNativeProcedure& NativeProcedure = VNativeProcedure::New(
				Config.Context,
				Function._Signature.GetParams().Num(),
				nullptr,
				FunctionName);
			Package.AddDefinition(Config.Context, FunctionPath, NativeProcedure);
			if (ShouldIncludeInFunctionReport(Function))
			{
				NativeProcedure.ReportedFunction = &FindOrAddReportedFunction(Function);
			}

			// Store reference to VersePathPayload so that we may tie the payload lifetime to this object, as well as lookup this object's registry data at runtime
			FName UPackageName(Verse::Names::GetUPackagePath(Package.GetName().AsStringView()));
			if (UE::VersePathRegistry::UVersePathRegistryPayload* PathRegistryPayload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(UPackageName))
			{
				NativeProcedure.VersePathData.SetVersePathRegistryPayloadAndPath(PathRegistryPayload, Function.GetVersePath());
			}

			uint32 NumPosParams = FVmCodeGeneratorImpl::NumPositionalParams(Function);
			uint32 NumNamedParams = FVmCodeGeneratorImpl::NumNamedParams(Function);
			FVmCodeGeneratorImpl CodeGenerator(
				Config,
				GetPath(Config.Context, Function),
				FunctionName,
				&Package,
				CanAccessEpicInternal(Function.DefinitionAsLogicalScopeNullable()),
				NumPosParams,
				NumNamedParams,
				&SymbolToResult,
				AllProcedures,
				GlobalInitializers,
				NoVersePath());

			CodeGenerator.CompileParameters(Function);
			if (NumPosParams != NativeProcedure.NumPositionalParameters || NumNamedParams != 0 || !CodeGenerator.Emitter.IsEmpty())
			{
				// code was emitted/there are named parameters which requires a VProcedure wrapper to handle
				CodeGenerator.CompileNativeProcedureWrapper(Function, NativeProcedure);
				VProcedure& Code = CodeGenerator.Emitter.MakeProcedure(Config.Context);
				Package.AddDefinition(Config.Context, ProcedurePath, Code);

				NewEntry = &OutEntries.Emplace_GetRef(VArchetype::VEntry::Constant(Config.Context, BaseDecoratedName, UFunctionParamsType, Code));
			}
			else
			{
				NewEntry = &OutEntries.Emplace_GetRef(VArchetype::VEntry::Constant(Config.Context, BaseDecoratedName, UFunctionParamsType, NativeProcedure));
			}
		}
		else
		{
			VERSE_UNREACHABLE();
		}

		if (FunctionExpr.HasUserAddedPredictsEffect(Config.InProgram))
		{
			EnumAddFlags(NewEntry->Flags, EArchetypeEntryFlags::Predicts);
		}
	}

	void CompileModuleData(const uLang::CDefinition& Definition, CSymbolToResult* Outer, VPackage& Package)
	{
		const uLang::CDataDefinition& DataDefinition = static_cast<const uLang::CDataDefinition&>(Definition);
		FLocation Location = GetLocation(DataDefinition);
		const uLang::CExpressionBase& Value = *DataDefinition.GetIrNode(true)->Value();
		VUniqueString& Name = ToUniqueString(Config.Context, DataDefinition.GetName());
		FRegisterIndex Result = Emitter.AllocateRegisterNoReset(Config.Context, Name);

		V_DIE_IF(DataDefinition.IsLive());
		if (DataDefinition.IsVar())
		{
			V_DIE_UNLESS(Value.GetNodeType() == uLang::EAstNodeType::Invoke_NewPointer);
			const uLang::CExprNewPointer& NewPointer = static_cast<const uLang::CExprNewPointer&>(Value);
			V_DIE_UNLESS(NewPointer._Value);

			// Handle `var ...: weak_map(<weakMapKey>, ...)`
			const uLang::CMapType& AsMap = DataDefinition.GetType()->GetNormalType().GetInnerType()->GetNormalType().AsChecked<uLang::CMapType>();
			const uLang::CClass& KeyClass = AsMap.GetKeyType()->GetNormalType().AsChecked<uLang::CClass>();

			V_DIE_UNLESS(AsMap.IsWeak() && KeyClass.IsModuleScopedVarWeakMapKey());
			Emitter.Reset(Location, Result);
			Emitter.NewPersistentOrSessionWeakMapRef(Location, Result);

			if (KeyClass.IsPersistent())
			{
				// This is a `var ...: weak_map(player, ...)`, so tell the VM about it.
				VValue ValueType = CompileType(nullptr, AsMap.GetValueType()).AsValue();
				uLang::CUTF8String Path = DataDefinition.GetScopePath('/', uLang::CScope::EPathMode::Default);
				VUniqueString& UniquePath = ToUniqueString(Config.Context, Path);
				uLang::CUTF8String RelativePath = DataDefinition.GetScopePath('/', uLang::CScope::EPathMode::PackageRelative);
				VUniqueString& UniqueRelativePath = ToUniqueString(Config.Context, RelativePath);
				VValue ExternalAccess = VValue::FromInt32(static_cast<std::int32_t>(DataDefinition.GetPersistenceExternalAccess()));
				TArray<FValueOperand, TInlineAllocator<5>> Arguments = {
					Result,
					AsValueOperand(VValue(UniquePath)),
					AsValueOperand(VValue(UniqueRelativePath)),
					AsValueOperand(ExternalAccess),
					AsValueOperand(ValueType)};
				EmitMakePersistentMap(Emitter, Location, Arguments, Config.OutProgram.GetIntrinsics());
			}
			else
			{
				// This must be a `var ...: weak_map(<weakMapKey>, ...)`
				CCodeResult WeakMap = CompileExpression(*NewPointer._Value);
				FRegisterIndex MeltedRight = Emitter.AllocateRegister(Location);
				Emitter.Melt(Location, MeltedRight, AsValueOperand(WeakMap));
				Emitter.RefSet(Location, Result, MeltedRight);

				TArray<FValueOperand, TInlineAllocator<2>> Arguments = {AsValueOperand(VValue(Package)), Result};
				EmitMakeSessionVar(Emitter, Location, Arguments, Config.OutProgram.GetIntrinsics());
			}
			Emitter.Move(Location, Result, AsValueOperand(Outer->Lookup(&DataDefinition)));
		}
		else
		{
			FValueOperand ValueDomainOperand = CompileValueDomain(DataDefinition);
			CCodeResult ExpressionValue = CompileCallValueDomain(Location, ValueDomainOperand, CompileExpression(Value));
			Emitter.Reset(Location, Result);
			Emitter.Move(Location, Result, AsValueOperand(ExpressionValue));
			Emitter.Move(Location, Result, AsValueOperand(Outer->Lookup(&DataDefinition)));
		}
	}

	void CompileFunction(const uLang::CFunction& Function, VPackage& Package)
	{
		CCodeResult FunctionResult;
		if (Function.GetBodyIr())
		{
			VUniqueString& ProcedurePath = VUniqueString::New(Config.Context, ProcedureDecoratedName(Function));

			FVmCodeGeneratorImpl CodeGenerator(
				Config,
				GetPath(Config.Context, Function),
				ToUniqueString(Config.Context, Function.GetDecoratedName()),
				&Package,
				CanAccessEpicInternal(Function.DefinitionAsLogicalScopeNullable()),
				FVmCodeGeneratorImpl::NumPositionalParams(Function),
				FVmCodeGeneratorImpl::NumNamedParams(Function),
				&SymbolToResult,
				AllProcedures,
				GlobalInitializers,
				// Store reference to VersePathPayload so that we may tie the payload lifetime to this object, as well as lookup this object's registry data at runtime
				MakeVersePathData(Package, Function));

			CodeGenerator.CompileParameters(Function);
			CodeGenerator.CompileFunctionBody(Function);
			VProcedure& Code = CodeGenerator.MakeProcedure();
			Package.AddDefinition(Config.Context, ProcedurePath, Code);

			FunctionResult = CCodeResult(VFunction::New(Config.Context, Code, GlobalFalse()));
		}
		else if (Function.IsNative())
		{
			VUniqueString& FunctionName = ToUniqueString(Config.Context, Function.GetDecoratedName());
			VUniqueString& ProcedurePath = VUniqueString::New(Config.Context, ProcedureDecoratedName(Function));
			VUniqueString& FunctionPath = VUniqueString::New(Config.Context, NativeProcedureDecoratedName(Function));

			VNativeProcedure& NativeProcedure = VNativeProcedure::New(
				Config.Context,
				Function._Signature.GetParams().Num(),
				nullptr,
				FunctionName);
			Package.AddDefinition(Config.Context, FunctionPath, NativeProcedure);
			if (ShouldIncludeInFunctionReport(Function))
			{
				NativeProcedure.ReportedFunction = &FindOrAddReportedFunction(Function);
			}

			// Store reference to VersePathPayload so that we may tie the payload lifetime to this object, as well as lookup this object's registry data at runtime
			FName UPackageName(Verse::Names::GetUPackagePath(Package.GetName().AsStringView()));
			if (UE::VersePathRegistry::UVersePathRegistryPayload* PathRegistryPayload = UE::VersePathRegistry::FVersePathRegistry::Get().FindCompilationPayload(UPackageName))
			{
				NativeProcedure.VersePathData.SetVersePathRegistryPayloadAndPath(PathRegistryPayload, Function.GetVersePath());
			}

			uint32 NumPosParams = FVmCodeGeneratorImpl::NumPositionalParams(Function);
			uint32 NumNamedParams = FVmCodeGeneratorImpl::NumNamedParams(Function);
			FVmCodeGeneratorImpl CodeGenerator(
				Config,
				GetPath(Config.Context, Function),
				FunctionName,
				&Package,
				CanAccessEpicInternal(Function.DefinitionAsLogicalScopeNullable()),
				NumPosParams,
				NumNamedParams,
				&SymbolToResult,
				AllProcedures,
				GlobalInitializers,
				NoVersePath());

			CodeGenerator.CompileParameters(Function);
			if (NumPosParams != NativeProcedure.NumPositionalParameters || NumNamedParams != 0 || !CodeGenerator.Emitter.IsEmpty())
			{
				// code was emitted/there are named parameters which requires a VProcedure wrapper to handle
				CodeGenerator.CompileNativeProcedureWrapper(Function, NativeProcedure);
				VProcedure& Code = CodeGenerator.MakeProcedure();
				Package.AddDefinition(Config.Context, ProcedurePath, Code);

				FunctionResult = CCodeResult(VFunction::New(Config.Context, Code, GlobalFalse()));
			}
			else
			{
				// No wrapper needed
				FunctionResult = CCodeResult(VFunction::New(Config.Context, NativeProcedure, GlobalFalse()));
			}
		}
		else
		{
			VERSE_UNREACHABLE();
		}

		V_DIE_IF(FunctionResult.IsVoid());

		VUniqueString& Name = ToUniqueString(Config.Context, Function.GetName());
		FLocation DefinitionLocation = GetLocation(Function);
		FRegisterIndex RegisterToUnify = Emitter.AllocateRegister(Config.Context, Name, DefinitionLocation);
		Emitter.Move(DefinitionLocation, RegisterToUnify, AsValueOperand(FunctionResult));
		Emitter.Move(DefinitionLocation, RegisterToUnify, AsValueOperand(SymbolToResult.Lookup(&Function)));
	}

	/// Compile a user-facing entry point for a constructor function. This procedure only allocates
	/// a new object and forwards its parameters on to the procedure produced by CompileArchetype.
	void CompileConstructorWrapper(const uLang::CFunction& ConstructorFunction, CCodeResult ArchetypeClass, VArchetype& ConstructorFunctionArchetype, VFunction* ConstructorBodyFunction)
	{
		FLocation Location = GetLocation(ConstructorFunction);
		FConstantIndex ArchetypeConstant = Emitter.AllocateConstant(ConstructorFunctionArchetype);
		FRegisterIndex ObjectRegister = Emitter.AllocateRegister(Location);
		Emitter.NewObject(Location, ObjectRegister, ArchetypeConstant, AsValueOperand(ArchetypeClass));
		FRegisterIndex CreateFieldToken = Emitter.AllocateRegister(Location);

		// TODO: (yiliang.siew) See if there's a way to share this and `CompileNativeProcedureWrapper`'s code

		// First, build up the unnamed arguments.
		TArray<FValueOperand> UnnamedArgumentsToForward;
		UnnamedArgumentsToForward.Reserve(NumConstructorParams + Emitter.GetNumPositionalParameters());
		UnnamedArgumentsToForward.Add(Emitter.AllocateConstant(VValue::CreateFieldMarker()));
		TArray<TWriteBarrier<VUniqueString>> NamedArgumentsToForward;
		NamedArgumentsToForward.Reserve(Emitter.GetNumNamedParameters());
		TArray<FValueOperand> NamedArgumentValuesToForward;
		NamedArgumentValuesToForward.Reserve(Emitter.GetNumNamedParameters());
		const uint32 NumPositionalParameters = Emitter.GetNumPositionalParameters();
		const char* ConstructorFunctionName = ConstructorFunction.GetName().AsCString();
		for (uint32 Index = 0; Index < NumPositionalParameters; ++Index)
		{
			const FRegisterIndex Parameter = Emitter.Argument(Index);
			const FUtf8String ParameterName = FUtf8String::Printf("%s_PositionalParameter_%d", ConstructorFunctionName, Index);
			VUniqueString& ParameterNameUnique = VUniqueString::New(Config.Context, ParameterName);
			Emitter.AddRegisterName(Config.Context, Parameter, ParameterNameUnique);
			UnnamedArgumentsToForward.Add(Parameter);
		}

		// Now build up the named arguments and their corresponding values. We're not just calling `CompileParameters` here
		// because we don't want to compile the bytecode for processing each parameter itself since we're just
		// forwarding these over to the wrapped constructor body worker.
		const uLang::TArray<uLang::CDataDefinition*>& ParamDefinitions = ConstructorFunction._Signature.GetParams();
		uint32 CurrentArgIndex = NumPositionalParameters;
		for (const uLang::CDataDefinition* Definition : ParamDefinitions)
		{
			if (Definition->_bNamed)
			{
				FRegisterIndex Parameter = Emitter.Argument(CurrentArgIndex++);
				VUniqueString& ParamName = ToUniqueString(Config.Context, Definition->GetName());
				Emitter.NamedParameters.Emplace(Config.Context, ParamName, Parameter);
				NamedArgumentValuesToForward.Add(Parameter);
				NamedArgumentsToForward.Add({Config.Context, ParamName});
			}
		}

		Emitter.CallWithSelf(
			Location,
			CreateFieldToken,
			Emitter.AllocateConstant(*ConstructorBodyFunction),
			ObjectRegister,
			MoveTemp(UnnamedArgumentsToForward),
			MoveTemp(NamedArgumentsToForward),
			MoveTemp(NamedArgumentValuesToForward),
			/*bCalleeYields*/ false);

		Emitter.UnifyNativeObject(Location, CreateFieldToken, ObjectRegister);
		FRegisterIndex UnwrappedObjectRegister = Emitter.AllocateRegister(Location);
		Emitter.UnwrapNativeConstructorWrapper(Location, UnwrappedObjectRegister, ObjectRegister);
		Emitter.Return(Location, AsValueOperand(UnwrappedObjectRegister));
	}

	void CompileConstructorFunction(const uLang::CFunction& Function, VPackage& Package)
	{
		/*
		  We make a wrapper function around the actual constructor body here, along with the constructor body procedure itself.
		  For details, see the comment at the top of `VVMInterpreter.cpp`, under [Constructor "wrappers"].
		 */
		TGuardValue<bool> GuardIsCurrentlyCompilingConstructorBody(bIsCurrentlyCompilingConstructorBody, true);

		V_DIE_UNLESS_MSG(Function.IsConstructor(), "Expected function %s to be a constructor!", Function.GetName().AsCString());

		uLang::CExpressionBase* BodyIrNode = Function.GetBodyIr();
		V_DIE_UNLESS_MSG(Function.GetBodyIr(), "Expected function %s to have a body!", Function.GetName().AsCString());

		V_DIE_UNLESS(BodyIrNode->GetNodeType() == uLang::EAstNodeType::Invoke_ArchetypeInstantiation);
		const uLang::CExprArchetypeInstantiation& ArchetypeInstantiation = static_cast<const uLang::CExprArchetypeInstantiation&>(*BodyIrNode);
		V_DIE_UNLESS(!ArchetypeInstantiation._bIsDynamicConcreteType);
		const uLang::CClass* Class = ArchetypeInstantiation.GetClassOrInterface(Config.InProgram);
		const uLang::CClass* GeneralizedClass = Class->_Generalized;
		CCodeResult ArchetypeClass = SymbolToResult.Lookup(GeneralizedClass);

		VArchetype* ConstructorFunctionArchetype;
		VFunction* ConstructorBodyFunction;
		{
			// This function has a Verse/bytecode implementation.
			// Since this name is visible in the debugger, we're "hiding" the constructor wrapper since that is not of relevance when debugging for Verse end-users.
			const FUtf8String ConstructorProcedureName = FUtf8String::Printf("%s", Function.GetName().AsCString());
			FVmCodeGeneratorImpl CodeGenerator(
				Config,
				GetPath(Config.Context, Function),
				VUniqueString::New(Config.Context, ConstructorProcedureName),
				&Package,
				CanAccessEpicInternal(Function.DefinitionAsLogicalScopeNullable()),
				NumConstructorParams + FVmCodeGeneratorImpl::NumPositionalParams(Function),
				FVmCodeGeneratorImpl::NumNamedParams(Function),
				&SymbolToResult,
				AllProcedures,
				GlobalInitializers,
				MakeVersePathData(Package, Function),
				bIsCurrentlyCompilingConstructorBody);
			CodeGenerator.Emitter.SetDefinitionLocation(GetLocation(Function));
			CodeGenerator.CompileParameters(Function, NumConstructorParams);
			// Constructor bodies don't go through CompileFunctionBody, so report them here.
			if (ShouldIncludeInFunctionReport(Function))
			{
				CodeGenerator.Emitter.SetReportedFunction(FindOrAddReportedFunction(Function));
			}

			ConstructorFunctionArchetype = &CodeGenerator.CompileArchetype(ArchetypeInstantiation, ArchetypeClass, CodeGenerator.Emitter.Self(), CodeGenerator.Emitter.Argument(CreateFieldTokenParam));
			ConstructorFunctionArchetype->Class.Set(Config.Context, ArchetypeClass.AsValue());
			if (ConstructorFunctionArchetype->NextArchetype.IsUninitialized())
			{
				CCodeResult NextArchetype = SymbolToResult.Lookup({GeneralizedClass, ESymbolEntryType::Archetype});
				ConstructorFunctionArchetype->NextArchetype.Set(Config.Context, NextArchetype.AsValue());
			}

			FLocation Location = GetLocation(ArchetypeInstantiation);
			CodeGenerator.Emitter.Return(Location, CodeGenerator.Emitter.Argument(CreateFieldTokenParam));

			VProcedure& ConstructorBodyProcedure = CodeGenerator.MakeProcedure();
			ConstructorBodyFunction = &VFunction::New(Config.Context, ConstructorBodyProcedure, VValue());
		}

		// Now unify the constructor function archetype with the placeholder that we first created in the first pass of `CompilePackage`.
		FLocation Location = GetLocation(Function);
		FRegisterIndex ConstructorFunctionArchetypeRegister = Emitter.AllocateRegister(Location);
		Emitter.Move(Location, ConstructorFunctionArchetypeRegister, AsValueOperand(CCodeResult(*ConstructorFunctionArchetype)));
		Emitter.Move(Location, ConstructorFunctionArchetypeRegister, AsValueOperand(SymbolToResult.Lookup({&Function, ESymbolEntryType::Archetype})));

		VUniqueString& ProcedurePath = VUniqueString::New(Config.Context, ProcedureDecoratedName(Function));

		// TODO: (yiliang.siew) Hide this from the Verse debugger, since it shouldn't be user-facing.
		const FUtf8String ConstructorBodyWrapperProcedureName = FUtf8String::Printf("%s_BodyWrapper", Function.GetName().AsCString());
		FVmCodeGeneratorImpl CodeGeneratorWrapper(
			Config,
			GetPath(Config.Context, Function),
			VUniqueString::New(Config.Context, ConstructorBodyWrapperProcedureName),
			&Package,
			CanAccessEpicInternal(Function.DefinitionAsLogicalScopeNullable()),
			FVmCodeGeneratorImpl::NumPositionalParams(Function),
			FVmCodeGeneratorImpl::NumNamedParams(Function),
			&SymbolToResult,
			AllProcedures,
			GlobalInitializers,
			NoVersePath(),
			bIsCurrentlyCompilingConstructorBody);
		CodeGeneratorWrapper.Emitter.MarkCompilerGenerated();
		CodeGeneratorWrapper.CompileConstructorWrapper(Function, ArchetypeClass, *ConstructorFunctionArchetype, ConstructorBodyFunction);
		VProcedure& WrapperConstructorProcedure = CodeGeneratorWrapper.MakeProcedure();
		Package.AddDefinition(Config.Context, ProcedurePath, WrapperConstructorProcedure);
		VFunction& WrapperConstructorFunction = VFunction::New(Config.Context, WrapperConstructorProcedure, VValue()); // Self is bound later on.

		// We unify the wrapper function itself with the actual function AST definition, since that's what most
		// callers would be expected to actually call when they lookup the function AST definition itself for
		// invoking.
		const FUtf8String ConstructorWrapperFunctionRegisterName = FUtf8String::Printf("%s", Function.GetName().AsCString());
		FRegisterIndex ConstructorWrapperFunctionRegister = Emitter.AllocateRegister(
			Config.Context,
			VUniqueString::New(Config.Context, ConstructorWrapperFunctionRegisterName),
			Location);
		Emitter.Move(Location, ConstructorWrapperFunctionRegister, Emitter.AllocateConstant(WrapperConstructorFunction));
		Emitter.Move(Location, ConstructorWrapperFunctionRegister, AsValueOperand(SymbolToResult.Lookup(&Function)));

		FRegisterIndex ConstructorBodyFunctionRegister = Emitter.AllocateRegister(Location);
		Emitter.Move(Location, ConstructorBodyFunctionRegister, Emitter.AllocateConstant(*ConstructorBodyFunction));
		Emitter.Move(Location, ConstructorBodyFunctionRegister, AsValueOperand(SymbolToResult.Lookup({&Function, ESymbolEntryType::Constructor})));
	}

	void CompileEnumeration(const uLang::CDefinition& Definition, CSymbolToResult* Outer, VPackage& Package)
	{
		const uLang::CEnumeration& Enumeration = static_cast<const uLang::CEnumeration&>(Definition);
		uLang::CUTF8String RelativePath = Enumeration.GetParametricTypeScope().GetParentScope()->GetScopePath('/', uLang::CScope::EPathMode::PackageRelative);
		VUniqueString& EnumName = ToUniqueString(Config.Context, Enumeration.GetName());

		const bool bNative = Definition.IsNative();

		Verse::uLangUtils::TImportAs<UEnum> ImportAs(Config.Diagnostics, &Config.InProgram, Enumeration.Definition(), &Enumeration, &Enumeration);

		TArray<CCodeResult> Attributes;
		CompileAttributes(Definition, Attributes);
		VArray* AttributeIndicesArray = nullptr;
		VArray* AttributesArray = nullptr;
		if (Attributes.Num() > 0)
		{
			AttributeIndicesArray = &VArray::New(Config.Context, {VValue::FromInt32(0), VValue::FromInt32(Attributes.Num())});
			AttributesArray = &VArray::New(Config.Context, Attributes.Num(), [&Attributes](uint32 Index) {
				return Attributes[Index].AsValue();
			});
		}

		constexpr const char* ErrorName = "MAX";
		VEnumerator* ErrorEnumerator = nullptr;

		TArray<VEnumerator*> Enumerators;
		Enumerators.Reserve(Enumeration.GetDefinitions().Num() + 1);
		for (const uLang::CEnumerator* Enumerator : Enumeration.GetDefinitionsOfKind<uLang::CEnumerator>())
		{
			VEnumerator& EnumeratorCell = Outer->Lookup(Enumerator).AsValue().StaticCast<VEnumerator>();
			Enumerators.Add(&EnumeratorCell);

			if (EnumeratorCell.GetName()->AsStringView().Equals(ErrorName, ESearchCase::CaseSensitive))
			{
				ErrorEnumerator = &EnumeratorCell;
			}
		}

		// Serialization converts unrecognized enumerators to this error enumerator.
		if (ErrorEnumerator == nullptr)
		{
			VUniqueString& ErrorEnumeratorName = VUniqueString::New(Config.Context, ErrorName);
			ErrorEnumerator = &VEnumerator::New(Config.Context, &ErrorEnumeratorName, Enumeration.GetDefinitions().Num());

			CUTF8String DecoratedName("(%s:)%s", Enumeration.GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator).AsCString(), ErrorName);
			Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, DecoratedName), *ErrorEnumerator);

			Enumerators.Add(ErrorEnumerator);
		}

		VEnumeration& EnumerationCell = VEnumeration::New(
			Config.Context, &Package, &ToUniqueString(Config.Context, RelativePath), &EnumName,
			AttributeIndicesArray, AttributesArray, ImportAs.Type, bNative, Enumerators);
		for (int32 Index = 0; Index < EnumerationCell.NumEnumerators; ++Index)
		{
			VEnumerator& Enumerator = EnumerationCell.GetEnumeratorChecked(Index);
			Enumerator.SetEnumeration(Config.Context, &EnumerationCell);
		}

		VPlaceholder& Placeholder = Outer->Lookup(&Definition).AsValue().AsPlaceholder();
		VSuspension* Suspension = Placeholder.SetValue(Config.Context, EnumerationCell);
		V_DIE_IF(Suspension);
	}

	void CompileUnion(const uLang::CDefinition& Definition, CSymbolToResult* Outer, VPackage& Package)
	{
		const uLang::CUnion& Union = static_cast<const uLang::CUnion&>(Definition);
		uLang::CUTF8String RelativePath = Union._EnclosingScope.GetScopePath('/', uLang::CScope::EPathMode::PackageRelative);
		VUniqueString& UnionName = ToUniqueString(Config.Context, Union.GetName());

		TArray<VUnionVariantTag*> VariantCells;
		VariantCells.Reserve(Union.GetVariants().Num());
		for (const uLang::TSRef<uLang::CUnionVariant>& Variant : Union.GetVariants())
		{
			VariantCells.Add(&Outer->Lookup(Variant.Get()).AsValue().StaticCast<VUnionVariantTag>());
		}

		TArray<VUnionVariant*> Variants;
		Variants.Reserve(VariantCells.Num());
		for (int32 Index = 0; Index < VariantCells.Num(); ++Index)
		{
			const uLang::CUnionVariant& Variant = *Union.GetVariants()[Index];
			const uLang::CDataDefinition* PayloadField = Variant.GetPayloadField().Get();
			const uLang::CTypeBase* PayloadType = PayloadField ? PayloadField->GetType() : nullptr;
			// A `void` variant is constructed from an empty tuple, so record that as its payload type.
			if (uLang::SemanticTypeUtils::IsSubtype(PayloadType, &Config.InProgram._trueType, Definition._EnclosingScope.GetPackage()->_UploadedAtFNVersion))
			{
				PayloadType = &Config.InProgram._EmptyTupleType;
			}
			Variants.Add(&VUnionVariant::New(Config.Context, VariantCells[Index], CompileType(&Package, PayloadType).AsValue()));
		}

		VUnion& UnionCell = VUnion::New(
			Config.Context, &Package, &ToUniqueString(Config.Context, RelativePath), &UnionName, Variants);
		for (VUnionVariantTag* Variant : VariantCells)
		{
			Variant->SetUnion(Config.Context, &UnionCell);
		}

		VPlaceholder& Placeholder = Outer->Lookup(&Definition).AsValue().AsPlaceholder();
		VSuspension* Suspension = Placeholder.SetValue(Config.Context, UnionCell);
		V_DIE_IF(Suspension);
	}

	static void CompileTypeAlias(const uLang::CTypeAlias& TypeAlias, VPackage& Package)
	{
		if (!TypeAlias._EnclosingScope.GetPackage()->_bEnableAssetRedirectorReflection)
		{
			return;
		}

		const uLang::CClass* Class = TypeAlias.GetType()->GetNormalType().AsNullable<uLang::CClass>();
		if (!Class)
		{
			return;
		}

		FUtf8StringView OldVersePackageName = Package.GetName().AsStringView();
		EVersePackageType OldPackageType;
		TUtf8StringBuilder<Verse::Names::DefaultNameLength> OldPackageName = Verse::Names::GetUPackagePath(OldVersePackageName, &OldPackageType);
		if (OldPackageType != EVersePackageType::VNI)
		{
			FUtf8StringView NewVersePackageName = FULangConversionUtils::ULangStrToFUtf8StringView(Class->GetPackage()->_Name);
			EVersePackageType NewPackageType;
			TUtf8StringBuilder<Verse::Names::DefaultNameLength> NewPackageName = Verse::Names::GetUPackagePath(NewVersePackageName, &NewPackageType);

			uLang::CUTF8String OldMangledNameString = TypeAlias.GetPath('-', uLang::EPathMode::PackageRelative);
			FUtf8StringView OldMangledName = FULangConversionUtils::ULangStrToFUtf8StringView(OldMangledNameString);

			uLang::CUTF8String NewMangledNameString = Class->GetParametricTypeScope().GetScopePath('-', uLang::EPathMode::PackageRelative);
			FUtf8StringView NewMangledName = FULangConversionUtils::ULangStrToFUtf8StringView(NewMangledNameString);

			// Redirect the type "OldPackage.Module-type" to "NewPackage.Module-type".
			TUtf8StringBuilder<Verse::Names::DefaultNameLength> OldTypeName(InPlace, OldPackageName, '.', OldMangledName);
			TUtf8StringBuilder<Verse::Names::DefaultNameLength> NewTypeName(InPlace, NewPackageName, '.', NewMangledName);
			Package.AddRedirect(FCoreRedirect(ECoreRedirectFlags::Type_Class, FString(OldTypeName), FString(NewTypeName)));

			// Redirect the object "OldPackage.Default__Module-type" to "NewPackage.Default__Module-type".
			TUtf8StringBuilder<Verse::Names::DefaultNameLength> OldCDOName(InPlace, OldPackageName, '.', DEFAULT_OBJECT_PREFIX, OldMangledName);
			TUtf8StringBuilder<Verse::Names::DefaultNameLength> NewCDOName(InPlace, NewPackageName, '.', DEFAULT_OBJECT_PREFIX, NewMangledName);
			Package.AddRedirect(FCoreRedirect(ECoreRedirectFlags::Type_Object, FString(OldCDOName), FString(NewCDOName)));

			// TODO: To support new VM in editor, reinstance the old class if it exists.
			// This will likely need to happen later in the compile, when the new UClass is guaranteed to exist.
		}
	}

	// Pass 1 - Bind definitions to placeholders in the environment so they can be referenced during body compilation in `CompilePackage`.
	// This is separate from `CompilePackage` because packages in the same compilation unit (a dependency cycle) may reference
	// each other's definitions in either direction, so every package in the unit must be prepared before any of them is compiled.
	static void PreparePackage(
		const FVmCodeGeneratorConfig& Config,
		const TArray<const uLang::CDefinition*>& Definitions,
		CSymbolToResult& Environment,
		VPackage& Package)
	{
		/*
		  [Extra placeholders]

		  We have 3 different types of things associated with either a class or a constructor function:
		  - The `VClass` or `VFunction` itself representing the class/constructor function definition
		  - The archetype that represents the entries in the class/constructor function body
		  - The constructor that contains the bytecode of the class/constructor function body

		  To accommodate these lookups in the global symbol table of the code generator, we have extra typed definitions in the
		  symbol table utilizing the definition as a tagged pointer, and setting the type of definition using the lower 3 bits of
		  the pointer.
		  Every time we encounter a class/constructor function definition, we just generate 3 placeholders for each, and unify them
		  later when we compile said class or constructor function later in the codegen. (The constructor function definition
		  gets unified with the "constructor wrapper" described above, since that's the common case for looking up the constructor
		  function from the symbol table)
		 */
		for (const uLang::CDefinition* Definition : Definitions)
		{
			switch (Definition->GetKind())
			{
				case uLang::CDefinition::EKind::Class:
				{
					const uLang::CClass& Class = static_cast<const uLang::CClass&>(*Definition);

					VRestValue ClassValue(0);
					Environment.Prepare(&Class, ClassValue.Get(Config.Context));
					Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, DecoratedName(Class)), ClassValue.Get(Config.Context));

					VRestValue ClassScope(0);
					Environment.Prepare({&Class, ESymbolEntryType::Scope}, ClassScope.Get(Config.Context));
					Package.AddDefinition(Config.Context, VUniqueString::New(Config.Context, ScopeDecoratedName(Class)), ClassScope.Get(Config.Context));

					VRestValue Archetype(0);
					Environment.Prepare({&Class, ESymbolEntryType::Archetype}, Archetype.Get(Config.Context));
					Package.AddDefinition(Config.Context, VUniqueString::New(Config.Context, ArchetypeDecoratedName(Class)), Archetype.Get(Config.Context));

					VRestValue Constructor(0);
					Environment.Prepare({&Class, ESymbolEntryType::Constructor}, Constructor.Get(Config.Context));
					Package.AddDefinition(Config.Context, VUniqueString::New(Config.Context, ConstructorDecoratedName(Class)), Constructor.Get(Config.Context));

					if (!CVarUObjectLeniency.GetValueOnAnyThread())
					{
						if (Class.GetClassKind() == uLang::EClassKind::Class)
						{
							VRestValue Blocks(0);
							Environment.Prepare({&Class, ESymbolEntryType::Blocks}, Blocks.Get(Config.Context));
							Package.AddDefinition(Config.Context, VUniqueString::New(Config.Context, BlocksDecoratedName(Class)), Blocks.Get(Config.Context));
						}
					}

					PrepareClassOrInterfaceLocalizesMembers(Config, Class, Environment, Package);
					break;
				}
				case uLang::CDefinition::EKind::Enumeration:
				{
					const uLang::CEnumeration& Enumeration = static_cast<const uLang::CEnumeration&>(*Definition);

					VRestValue EnumerationValue(0);
					Environment.Prepare(&Enumeration, EnumerationValue.Get(Config.Context));
					Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, DecoratedName(Enumeration)), EnumerationValue.Get(Config.Context));

					for (const uLang::CEnumerator* Enumerator : Enumeration.GetDefinitionsOfKind<uLang::CEnumerator>())
					{
						VUniqueString& UniqueEnumeratorName = ToUniqueString(Config.Context, Enumerator->GetName());
						VEnumerator& EnumeratorCell = VEnumerator::New(Config.Context, &UniqueEnumeratorName, Enumerator->_IntValue);
						Environment.Prepare(Enumerator, EnumeratorCell);
						Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, DecoratedName(*Enumerator)), EnumeratorCell);
					}
					break;
				}
				case uLang::CDefinition::EKind::Union:
				{
					const uLang::CUnion& Union = static_cast<const uLang::CUnion&>(*Definition);

					VRestValue UnionValue(0);
					Environment.Prepare(&Union, UnionValue.Get(Config.Context));
					Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, DecoratedName(Union)), UnionValue.Get(Config.Context));

					for (const uLang::TSRef<uLang::CUnionVariant>& Variant : Union.GetVariants())
					{
						VUniqueString& UniqueVariantName = ToUniqueString(Config.Context, Variant->GetName());
						VUnionVariantTag& VariantCell = VUnionVariantTag::New(Config.Context, &UniqueVariantName);
						Environment.Prepare(Variant.Get(), VariantCell);
						Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, DecoratedName(*Variant)), VariantCell);
					}
					break;
				}
				case uLang::CDefinition::EKind::Function:
				{
					const uLang::CFunction& Function = static_cast<const uLang::CFunction&>(*Definition);

					VRestValue FunctionValue(0);
					Environment.Prepare(&Function, FunctionValue.Get(Config.Context));
					Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, DecoratedName(Function)), FunctionValue.Get(Config.Context));

					if (Function.IsConstructor())
					{
						VRestValue Constructor(0);
						Environment.Prepare({&Function, ESymbolEntryType::Constructor}, Constructor.Get(Config.Context));
						Package.AddDefinition(Config.Context, VUniqueString::New(Config.Context, ConstructorDecoratedName(Function)), Constructor.Get(Config.Context));

						VRestValue Archetype(0);
						Environment.Prepare({&Function, ESymbolEntryType::Archetype}, Archetype.Get(Config.Context));
						Package.AddDefinition(Config.Context, VUniqueString::New(Config.Context, ArchetypeDecoratedName(Function)), Archetype.Get(Config.Context));
					}
					break;
				}
				case uLang::CDefinition::EKind::Data:
				{
					const uLang::CDataDefinition& Data = static_cast<const uLang::CDataDefinition&>(*Definition);

					VRestValue DataValue(0);
					Environment.Prepare(&Data, DataValue.Get(Config.Context));
					Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, DecoratedName(Data)), DataValue.Get(Config.Context));

					break;
				}
				case uLang::CDefinition::EKind::TypeAlias:
					// Type aliases do not need to be added to the environment or package.
					break;
				case uLang::CDefinition::EKind::Enumerator:
				case uLang::CDefinition::EKind::Module:
				case uLang::CDefinition::EKind::ModuleAlias:
				case uLang::CDefinition::EKind::TypeVariable:
				default:
					break;
			}
		}
	}

	static VFunction& CompilePackage(
		const FVmCodeGeneratorConfig& Config,
		const uLang::CAstPackage* AstPackage,
		const TArray<const uLang::CDefinition*>& Definitions,
		CSymbolToResult& Environment,
		TMap<const uLang::CScope*, FGlobalInitializer>& GlobalInitializers,
		VPackage& Package,
		VMutableArray& AllProcedures)
	{
		TGuardValue<bool> GuardAllProceduresNeedHeapFrames(
			Config.bAllProceduresNeedHeapFrames,
			!VerseFN::UploadedAtFNVersion::ConcurrencyAddScope(AstPackage->_UploadedAtFNVersion));

		TSet<const uLang::CModulePart*> ModuleParts;
		for (const uLang::CDefinition* Definition : Definitions)
		{
			const uLang::CDefinition::EKind Kind = Definition->GetKind();
			if (Kind == uLang::CDefinition::EKind::Function || Kind == uLang::CDefinition::EKind::Data)
			{
				ModuleParts.Add(Definition->_EnclosingScope.GetModulePart());
			}
		}

		// Merge module parts and select a representative part for each module in this package.
		//
		// CModules are shared between packages, but the dependencies in GlobalInitializers must
		// be able to distinguish between different packages' definitions of the same module, so
		// they use CModuleParts.
		//
		// At the same time, a package may contain multiple CModuleParts for the same package, but
		// they are all initialized together, so the first CModulePart is used as the key.
		TMap<const uLang::CModule*, const uLang::CModulePart*> Modules;
		for (const uLang::CModulePart* ModulePart : ModuleParts)
		{
			Modules.FindOrAdd(ModulePart->GetModule(), ModulePart);
		}

		EVersePackageType PackageType;
		FUtf8StringView VersePackageName = FULangConversionUtils::ULangStrToFUtf8StringView(AstPackage->_Name);
		Verse::Names::GetUPackagePath(VersePackageName, &PackageType);

		VUniqueString& FilePath = GetPath(Config.Context, *AstPackage);
		VUniqueString& ProcedureName = VUniqueString::New(Config.Context, VersePackageName);
		constexpr uint32 NumParams = 0;
		constexpr uint32 NumNamedParams = 0;
		FVmCodeGeneratorImpl PackageCodeGenerator(
			Config, FilePath, ProcedureName, &Package, CanAccessEpicInternal(AstPackage->_RootModule), NumParams, NumNamedParams, &Environment, AllProcedures, GlobalInitializers, NoVersePath());

		// Compile a separate procedure for each module, wrapped in BeginModule/EndModule.
		// They will be invoked in topological order with CDO constructors.
		// TODO(SOL-9130): Run modules in program order instead of scheduling them with CDOs.
		TMap<const uLang::CDefinition*, FVmCodeGeneratorImpl> ModuleCodeGenerators;
		TArray<FConstantIndex> ModuleConstants;
		for (TPair<const uLang::CModule*, const uLang::CModulePart*> Entry : Modules)
		{
			const uLang::CModulePart* ModulePart = Entry.Value;

			VValue ModulePlaceholder = VValue::Placeholder(VPlaceholder::New(Config.Context, 0));
			uLang::CUTF8String ModulePath = ModulePart->GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator);
			Package.AddDefinition(Config.Context, ToUniqueString(Config.Context, ModulePath), ModulePlaceholder);

			FVmCodeGeneratorImpl& ModuleCodeGenerator = ModuleCodeGenerators.Emplace(
				ModulePart->GetModule(),
				FVmCodeGeneratorImpl(Config, FilePath, ProcedureName, &Package, CanAccessEpicInternal(ModulePart), NumParams, NumNamedParams, &Environment, AllProcedures, GlobalInitializers, NoVersePath()));

			FConstantIndex ModuleConstant = ModuleCodeGenerator.Emitter.AllocateConstant(ModulePlaceholder);
			ModuleConstants.Add(ModuleConstant);

			uLang::UTF8Char ModuleSeparator = PackageType == EVersePackageType::VNI ? '_' : '-';
			uLang::CUTF8String ModuleNameString = ModulePart->GetScopePath(ModuleSeparator, uLang::CScope::EPathMode::PackageRelative);
			if (ModuleNameString.IsEmpty())
			{
				ModuleNameString = Verse::FPackageName::RootModuleClassName;
			}

			FLocation Location = EmptyLocation();
			FRegisterIndex ModuleRegister = ModuleCodeGenerator.Emitter.AllocateRegister(Location);
			ModuleCodeGenerator.Emitter.Move(Location, ModuleRegister, ModuleConstant);
			FConstantIndex PackageConstant = ModuleCodeGenerator.Emitter.AllocateConstant(Package);
			VUniqueString& ModuleName = ToUniqueString(Config.Context, ModuleNameString);
			ModuleCodeGenerator.Emitter.BeginModule(Location, Config.Context, ModuleRegister, PackageConstant, ModuleName);
		}

		// Pass 2 - Compile definitions and generate code to unify them with their placeholders.
		for (const uLang::CDefinition* Definition : Definitions)
		{
			switch (Definition->GetKind())
			{
				case uLang::CDefinition::EKind::Class:
				{
					// Internally `CompileClassOrInterface` unifies the class constructor procedure (inside a function-without-`Self`)
					// the class's `VArchetype`, and the new `VClass` created into the symbol table.
					PackageCodeGenerator.CompileClassOrInterface(*Definition, &Environment, Package);
					break;
				}

				case uLang::CDefinition::EKind::Data:
				{
					const uLang::CModule* Module = Definition->_EnclosingScope.GetModule();
					FVmCodeGeneratorImpl& ModuleCodeGenerator = ModuleCodeGenerators[Module];

					// Run global data initializers between their module's BeginModule/EndModule instructions.
					TGuardValue<const uLang::CScope*> GuardCurrentGlobalInitializer(ModuleCodeGenerator.CurrentGlobalInitializer, Modules[Module]);
					ModuleCodeGenerator.CompileModuleData(*Definition, &Environment, Package);

					FLocation Location = GetLocation(*Definition);
					VUniqueString& Name = ToUniqueString(Config.Context, Definition->GetName());
					CCodeResult Result = Environment.Lookup(Definition);
					ModuleCodeGenerator.Emitter.EndModuleData(Location, Config.Context, Name, ModuleCodeGenerator.AsValueOperand(Result));
					break;
				}

				case uLang::CDefinition::EKind::Enumeration:
				{
					const uLang::CUTF8String BindName = DecoratedName(*Definition);
					ULANG_LOGF(Log, "Compile %s", BindName.AsCString());
					PackageCodeGenerator.CompileEnumeration(*Definition, &Environment, Package);
					break;
				}

				case uLang::CDefinition::EKind::Union:
				{
					const uLang::CUTF8String BindName = DecoratedName(*Definition);
					ULANG_LOGF(Log, "Compile %s", BindName.AsCString());
					PackageCodeGenerator.CompileUnion(*Definition, &Environment, Package);
					break;
				}

				case uLang::CDefinition::EKind::Function:
				{
					uLang::CFunction& Function = const_cast<uLang::CFunction&>(static_cast<const uLang::CFunction&>(*Definition));
					const CUTF8String BindName = DecoratedName(Function);
					ULANG_LOGF(Log, "Compile %s", BindName.AsCString());

					if (Function.IsConstructor())
					{
						PackageCodeGenerator.CompileConstructorFunction(Function, Package);
					}
					else
					{
						PackageCodeGenerator.CompileFunction(Function, Package);
					}
					break;
				}

				case uLang::CDefinition::EKind::TypeAlias:
				{
					const uLang::CTypeAlias& TypeAlias = static_cast<const uLang::CTypeAlias&>(*Definition);
					CompileTypeAlias(TypeAlias, Package);
					break;
				}
			}
		}

		int32 ModuleIndex = 0;
		for (TPair<const uLang::CModule*, const uLang::CModulePart*> Entry : Modules)
		{
			const uLang::CModulePart* ModulePart = Entry.Value;
			FVmCodeGeneratorImpl& ModuleCodeGenerator = ModuleCodeGenerators[ModulePart->GetModule()];

			FLocation Location = EmptyLocation();
			ModuleCodeGenerator.Emitter.EndModule(Location, ModuleConstants[ModuleIndex++]);
			ModuleCodeGenerator.Emitter.Return(Location, ModuleCodeGenerator.Emitter.AllocateConstant(VValue()));

			VProcedure& Code = ModuleCodeGenerator.MakeProcedure();
			VFunction& Function = VFunction::New(Config.Context, Code, GlobalFalse());
			GlobalInitializers.FindOrAdd(ModulePart).Value = Function;
		}

		// This `42` is just a sentinel value that the assembler expects to get as a sanity check.
		PackageCodeGenerator.Emitter.Return(EmptyLocation(), PackageCodeGenerator.Emitter.AllocateConstant(VInt(42)));

		VProcedure& Code = PackageCodeGenerator.MakeProcedure();
		VFunction& Function = VFunction::New(Config.Context, Code, GlobalFalse());
		return Function;
	}

	static VFunction& CompileGlobalInitializers(
		const FVmCodeGeneratorConfig& Config,
		CSymbolToResult& Environment,
		TMap<const uLang::CScope*, FGlobalInitializer>& GlobalInitializers,
		VMutableArray& AllProcedures)
	{
		// Orders global initializers, including class default objects (CDOs), so each runs after the definitions it depends on.
		// This applies to plain Verse classes that construct instances of each other, as well as prefabs. Prefabs (Unreal
		// Blueprint assets imported via `@import_as`) add dependencies in both directions: a prefab can contain instances of
		// Verse classes, and a Verse class can reference a prefab. When compiling from source, prefab dependencies come from
		// the package header import/export tables. Cooked builds (such as a dedicated server) cannot re-derive them, so these
		// dependencies are serialized on each `VPackage` and read back here.

		// Map asset paths back to their definitions- prefabs refer to Verse classes via asset path.
		TMap<FTopLevelAssetPath, const uLang::CScope*> Exports;
		TArray<FTopLevelAssetPath> Imports;
		for (TPair<const uLang::CScope*, FGlobalInitializer>& Pair : GlobalInitializers)
		{
			if (Pair.Key->GetKind() == uLang::CScope::EKind::Class)
			{
				FGlobalInitializer& GlobalInitializer = Pair.Value;
				if (GlobalInitializer.ImportPath.IsValid())
				{
					Exports.Add(GlobalInitializer.ImportPath, Pair.Key);
					Imports.Add(GlobalInitializer.ImportPath);
				}
				else
				{
					VClass& Class = GlobalInitializer.Value.Follow().StaticCast<VClass>();
					UStruct* Struct = Class.GetOrCreateNativeType(Config.Context);
					Exports.Add(FTopLevelAssetPath(Struct), Pair.Key);
				}
			}
		}

		// Add prefab imports to the dependency graph.
		FString PackageName;
		FString PackageFilename;
		TArray<FObjectExport> ExportMap;
		TArray<FObjectImport> ImportMap;
		TSet<int32> ExportClassIndices;
		for (const FTopLevelAssetPath& ImportPath : Imports)
		{
			const uLang::CScope* Scope = Exports[ImportPath];
			VPackage* CompiledPackage = GlobalInitializers[Scope].Package;
			V_DIE_UNLESS(CompiledPackage);

			const FImportAsClassImports* ClassImports;
			if (FPlatformProperties::RequiresCookedData())
			{
				const FImportAsDependencies* CachedDependencies = CompiledPackage->ImportAsDependencies.GetPtrOrNull();
				ClassImports = CachedDependencies ? CachedDependencies->Prefabs.Find(ImportPath) : nullptr;
				if (!ClassImports)
				{
					V_DIE("No serialized @import_as dependencies for prefab %ls in package %ls", *ImportPath.ToString(), *CompiledPackage->GetName().AsString());
				}
			}
			else
			{
				ImportPath.GetPackageName().ToString(PackageName);
				if (!::FPackageName::TryConvertLongPackageNameToFilename(PackageName, PackageFilename, ::FPackageName::GetAssetPackageExtension()))
				{
					V_DIE("Failed to convert @import_as package %ls to filename", *PackageName);
				}

				FPackageReader::EOpenPackageResult OpenPackageResult;
				FPackageReader PackageReader;
				if (!PackageReader.OpenPackageFile(PackageFilename, &OpenPackageResult))
				{
					V_DIE("Failed to open @import_as file %ls: %ls", *PackageFilename, LexToString(OpenPackageResult));
				}
				if (!PackageReader.GetExports(ExportMap))
				{
					V_DIE("Failed to read exports for @import_as package %ls", *PackageName);
				}
				if (!PackageReader.GetImports(ImportMap))
				{
					V_DIE("Failed to read imports for @import_as package %ls", *PackageName);
				}

				ExportClassIndices.Empty();
				for (FObjectExport& Export : ExportMap)
				{
					if (Export.ClassIndex.IsImport())
					{
						ExportClassIndices.Add(Export.ClassIndex.ToImport());
					}
					// TODO: This may become redundant when SOL-9782 is fixed.
					if (Export.SuperIndex.IsImport())
					{
						ExportClassIndices.Add(Export.SuperIndex.ToImport());
					}
				}

				// Preserve the prefab's complete class-import information. The cooked producer and a later VHR
				// consumer can compile different package sets so filtering against the producer's Exports map
				// would permanently discard dependencies that may participate in the later compilation.
				FImportAsClassImports RecordedClassImports;
				for (int32 ImportIndex = 0; ImportIndex < ImportMap.Num(); ++ImportIndex)
				{
					FObjectImport& ClassImport = ImportMap[ImportIndex];
					if (!ClassImport.OuterIndex.IsImport())
					{
						continue;
					}
					FObjectImport& PackageImport = ImportMap[ClassImport.OuterIndex.ToImport()];
					if (!PackageImport.OuterIndex.IsNull())
					{
						continue;
					}
					// Packages saved before an asset rename reference classes by their old names. Resolve through
					// the same class redirects the linker applies on load (registered by VPackage::ApplyRedirects),
					// or the dependency is missed.
					const FCoreRedirectObjectName RedirectedClassName = FCoreRedirects::GetRedirectedName(
						ECoreRedirectFlags::Type_Class,
						FCoreRedirectObjectName(ClassImport.ObjectName, NAME_None, PackageImport.ObjectName));
					const FTopLevelAssetPath ClassPath(RedirectedClassName.PackageName, RedirectedClassName.ObjectName);
					if (ExportClassIndices.Contains(ImportIndex))
					{
						RecordedClassImports.InstancedClasses.Add(ClassPath);
					}
					else
					{
						RecordedClassImports.ReferencedClasses.Add(ClassPath);
					}
				}
				if (!CompiledPackage->ImportAsDependencies.IsSet())
				{
					CompiledPackage->ImportAsDependencies.Emplace();
				}
				ClassImports = &CompiledPackage->ImportAsDependencies->Prefabs.Add(ImportPath, MoveTemp(RecordedClassImports));
			}

			// Exporting an instance or subclass of an imported class creates a dependency on its CDO.
			for (const FTopLevelAssetPath& ClassPath : ClassImports->InstancedClasses)
			{
				if (const uLang::CScope* const* ImportScope = Exports.Find(ClassPath))
				{
					GlobalInitializers.FindOrAdd(Scope).Dependencies.Add(*ImportScope);
				}
			}

			for (const FTopLevelAssetPath& ClassPath : ClassImports->ReferencedClasses)
			{
				const uLang::CScope* const* ImportScope = Exports.Find(ClassPath);
				if (!ImportScope)
				{
					continue;
				}

				// Importing a prefab also imports its CDO, even without exporting an instance.
				if (GlobalInitializers[*ImportScope].ImportPath.IsValid())
				{
					GlobalInitializers.FindOrAdd(Scope).Dependencies.Add(*ImportScope);
					continue;
				}

				// Tags use a custom serializer, such that importing a tag requires its CDO.
				// (See FVerseTagTypeInfoContainer and FVerseTagInstanceContainer.)
				if (const uLang::CClass* TagClass = Config.InProgram._tag_class.Get())
				{
					if ((*ImportScope)->GetKind() == uLang::CScope::EKind::Class)
					{
						const uLang::CClass* ImportClass = static_cast<const uLang::CClass*>(*ImportScope);
						if (ImportClass->IsSubtypeOf(*TagClass))
						{
							GlobalInitializers.FindOrAdd(Scope).Dependencies.Add(*ImportScope);
							continue;
						}
					}
				}
			}
		}

		// Map per-package modules back to their representative module parts.
		TMap<const uLang::CAstPackage*, TMap<const uLang::CModule*, const uLang::CModulePart*>> Modules;
		for (TPair<const uLang::CScope*, FGlobalInitializer>& Pair : GlobalInitializers)
		{
			if (Pair.Key->GetKind() == uLang::CScope::EKind::ModulePart)
			{
				const uLang::CModulePart* ModulePart = static_cast<const uLang::CModulePart*>(Pair.Key);
				Modules.FindOrAdd(ModulePart->GetPackage()).Add(ModulePart->GetModule(), ModulePart);
			}
		}

		// Initialize modules and class CDOs in topological order, so default values are available for instancing.
		// This is important when classes instantiate each other, and when imported prefabs instantiate classes.
		VUniqueString& FilePath = VUniqueString::New(Config.Context, "");
		VUniqueString& ProcedureName = VUniqueString::New(Config.Context, "");
		constexpr uint32 NumParams = 0;
		constexpr uint32 NumNamedParams = 0;
		FVmCodeGeneratorImpl CodeGenerator(
			Config, FilePath, ProcedureName, nullptr /*Package*/, false, NumParams, NumNamedParams, &Environment, AllProcedures, GlobalInitializers, NoVersePath());
		for (TPair<const uLang::CScope*, FGlobalInitializer>& Pair : GlobalInitializers)
		{
			CodeGenerator.ScheduleGlobalInitializer(Pair.Key, Pair.Value, nullptr, Modules);
		}
		CodeGenerator.Emitter.Return(EmptyLocation(), CodeGenerator.Emitter.AllocateConstant(VInt(42)));

		VProcedure& Code = CodeGenerator.MakeProcedure();
		VFunction& Function = VFunction::New(Config.Context, Code, GlobalFalse());
		return Function;
	}

	struct FInitializerList
	{
		const uLang::CScope* Scope;
		const FInitializerList* PrevInitializer;
	};

	void ScheduleGlobalInitializer(
		const uLang::CScope* Scope,
		FGlobalInitializer& GlobalInitializer,
		const FInitializerList* PrevInitializer,
		const TMap<const uLang::CAstPackage*, TMap<const uLang::CModule*, const uLang::CModulePart*>>& Modules)
	{
		if (GlobalInitializer.State == FGlobalInitializer::Done)
		{
			return;
		}
		else if (GlobalInitializer.State == FGlobalInitializer::Active)
		{
			uLang::CUTF8StringBuilder ErrorMessage;
			ErrorMessage.Append("Linker task graph contains a cycle:\n");
			while (PrevInitializer != nullptr)
			{
				ErrorMessage.Append("    ");
				ErrorMessage.Append(PrevInitializer->Scope->GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator));
				ErrorMessage.Append("\n");

				if (PrevInitializer->Scope == Scope)
				{
					break;
				}
				PrevInitializer = PrevInitializer->PrevInitializer;
			}

			Config.Diagnostics->AppendGlitch(
				{uLang::EDiagnostic::ErrAssembler_Internal, ErrorMessage.MoveToString()});
			return;
		}

		GlobalInitializer.State = FGlobalInitializer::Active;
		const FInitializerList Initializer{Scope, PrevInitializer};
		TArray<const uLang::CScope*> Dependencies = GlobalInitializer.Dependencies;
		if (GlobalInitializer.bInstantiatesDynamically)
		{
			Dependencies.Append(GlobalInitializer.ClassLiteralDependencies);
		}
		for (const uLang::CScope* Dependency : Dependencies)
		{
			// Dependencies refer to individual module parts; map them to their representative part.
			if (Dependency->GetKind() == uLang::CScope::EKind::ModulePart)
			{
				const uLang::CModulePart* ModulePart = static_cast<const uLang::CModulePart*>(Dependency);
				if (const TMap<const uLang::CModule*, const uLang::CModulePart*>* PackageModules = Modules.Find(ModulePart->GetPackage()))
				{
					Dependency = (*PackageModules)[ModulePart->GetModule()];
					if (Dependency == Scope)
					{
						continue;
					}
				}
			}

			if (FGlobalInitializer* DependencyGlobalInitializer = GlobalInitializers.Find(Dependency))
			{
				ScheduleGlobalInitializer(Dependency, *DependencyGlobalInitializer, &Initializer, Modules);
			}
		}
		GlobalInitializer.State = FGlobalInitializer::Done;

		if (Scope->GetKind() == uLang::CScope::EKind::ModulePart)
		{
			// The module initializer of a package from before ConcurrencyAddScope has a heap frame, so its caller needs one.
			if (!VerseFN::UploadedAtFNVersion::ConcurrencyAddScope(Scope->GetPackage()->_UploadedAtFNVersion))
			{
				Emitter.RequireHeapFrame();
			}
			FLocation Location = EmptyLocation();
			Emitter.Call(
				Location,
				Emitter.AllocateRegister(Location),
				AsValueOperand(GlobalInitializer.Value),
				TArray<FValueOperand>{},
				TArray<TWriteBarrier<VUniqueString>>{},
				TArray<FValueOperand>{},
				/*bCalleeYields*/ false);
		}
		else
		{
			FLocation Location = GetLocation(*Scope->ScopeAsDefinition());
			FValueOperand ClassOperand = AsValueOperand(GlobalInitializer.Value);
			if (GlobalInitializer.ImportPath.IsValid())
			{
				TUtf8StringBuilder<FName::StringBufferSize> ImportPath;
				GlobalInitializer.ImportPath.AppendString(ImportPath);
				Emitter.LoadImport(Location, ClassOperand, Emitter.AllocateConstant(VUniqueString::New(Config.Context, ImportPath.ToView())));
			}
			else if (Scope != Config.InProgram._message_class.Get())
			{
				// TODO(SOL-7928): Don't run default field initializers on CDOs. This is a hack for BPVM compatibility.
				// Serialized instances of Verse classes use the CDO and its subobjects as their archetypes.
				Emitter.ConstructNativeDefaultObject(Location, ClassOperand);
			}
		}
	}
};

//=======================================================================================
// CSymbolToResult
//=======================================================================================

CSymbolEntry::CSymbolEntry(const uLang::CDefinition* InDefinition, const ESymbolEntryType EntryType)
	: Definition(InDefinition)
{
	SetType(EntryType);
}

bool CSymbolEntry::operator==(const CSymbolEntry& Other) const
{
	return Definition == Other.Definition;
}

void CSymbolEntry::SetType(const ESymbolEntryType Type)
{
	// Just set the enum in the lower 3 bits.
	Definition = reinterpret_cast<uLang::CDefinition*>((reinterpret_cast<uintptr_t>(Definition) & ~TagMask) | (static_cast<uint8>(Type) & TagMask));
}

uLang::CDefinition* CSymbolEntry::GetDefinition() const
{
	// Just clear the lower 3 bits.
	return reinterpret_cast<uLang::CDefinition*>(reinterpret_cast<uintptr_t>(Definition) & ~TagMask);
}

ESymbolEntryType CSymbolEntry::GetType() const
{
	// The tag data is stored in the lower 3 bits.
	return static_cast<ESymbolEntryType>(reinterpret_cast<uintptr_t>(Definition) & TagMask);
}

void CSymbolToResult::Prepare(const CSymbolEntry& Entry, VValue Value)
{
	_SymbolResults.Add(Entry, CCodeResult(Value));
}

void CSymbolToResult::Bind(const CSymbolEntry& Entry, CCodeResult Result)
{
	if (CCodeResult* CodeResult = LookupInternal(Entry, false))
	{
		*CodeResult = Result;
	}
	else
	{
		_SymbolResults.Add(Entry, Result);
	}
}

CCodeResult CSymbolToResult::Lookup(const CSymbolEntry& Entry)
{
	if (CCodeResult* CodeResult = LookupInternal(Entry, true))
	{
		return *CodeResult;
	}
	VERSE_UNREACHABLE();
}

CCodeResult* CSymbolToResult::LookupInternal(const CSymbolEntry& Entry, const bool bLookInExternalPackages)
{
	const uLang::CDefinition* Definition = Entry.GetDefinition();
	V_DIE_UNLESS(Definition);

	// First, try to find it in the symbol table
	CSymbolToResult* Outermost = nullptr;
	for (CSymbolToResult* Scope = this; Scope; Scope = Scope->_Outer)
	{
		Outermost = Scope;
		if (CCodeResult* Result = Scope->_SymbolResults.Find(Entry); Result)
		{
			return Result;
		}
	}
	// If not found, try to look it up in an external package
	if (bLookInExternalPackages && ensure(Outermost))
	{
		// If definition is not found, and its package is external, the package must contain the symbol
		// The toolchain must ensure this (definitions in the digest and in the associated VPackage must match)
		const uLang::CAstPackage* Package = Definition->_EnclosingScope.GetPackage();
		if (ensure(Package && Package->_Role == uLang::EPackageRole::External))
		{
			const FUtf8StringView PackageName = FULangConversionUtils::ULangStringViewToFUtf8StringView(Package->_Name.ToStringView());
			VPackage* ExistingPackage = Outermost->_Config.OutProgram.LookupPackage(PackageName);
			if (ensure(ExistingPackage))
			{
				FUtf8String DecoratedDefinitionName;
				switch (Entry.GetType())
				{
					case ESymbolEntryType::Symbol:
						DecoratedDefinitionName = FULangConversionUtils::ULangStrToFUtf8String(DecoratedName(*Definition));
						break;
					case ESymbolEntryType::Scope:
						DecoratedDefinitionName = ScopeDecoratedName(*Definition);
						break;
					case ESymbolEntryType::Archetype:
						DecoratedDefinitionName = ArchetypeDecoratedName(*Definition);
						break;
					case ESymbolEntryType::Constructor:
						DecoratedDefinitionName = ConstructorDecoratedName(*Definition);
						break;
					case ESymbolEntryType::Blocks:
						DecoratedDefinitionName = BlocksDecoratedName(*Definition);
						break;
					default:
						VERSE_UNREACHABLE();
				}
				VValue Result = ExistingPackage->LookupDefinition(DecoratedDefinitionName);
				if (ensure(Result))
				{
					// Found! Cache it for later, and return it
					return &Outermost->_SymbolResults.Add(Entry, CCodeResult(Result));
				}
			}
		}
	}
	return nullptr;
}

//=======================================================================================
// FVmCodeGenerator
//=======================================================================================

FVmCodeGenerator::FVmCodeGenerator(const FVmCodeGeneratorConfig& InConfig)
	: Config(InConfig)
	, Outer(InConfig, nullptr)
{
}

FVmCodeGenerator::~FVmCodeGenerator() = default;

bool FVmCodeGenerator::ShouldCompileDefinition(const uLang::CSemanticProgram& Program, const uLang::CDefinition& Definition)
{
	using namespace uLang;

	switch (Definition.GetKind())
	{
		case CDefinition::EKind::Class:
		{
			const CClass& Class = Definition.AsChecked<CClass>();
			return Definition.GetIrNode(true) != nullptr && !Class.IsSubtypeOf(*Program._scopedClass);
		}
		case CDefinition::EKind::Data:
		case CDefinition::EKind::Enumeration:
		case CDefinition::EKind::Union:
			return Definition.GetIrNode(true) != nullptr;
		case CDefinition::EKind::Function:
			return Definition.GetIrNode(true) != nullptr
				&& static_cast<const CFunction&>(Definition).HasImplementation();
		case CDefinition::EKind::TypeAlias:
			return true;
		case CDefinition::EKind::Enumerator:
		case CDefinition::EKind::Module:
		case CDefinition::EKind::ModuleAlias:
		case CDefinition::EKind::TypeVariable:
		case CDefinition::EKind::UnionVariant:
		default:
			return false;
	}
}

void FVmCodeGenerator::PreparePackage(const TArray<const uLang::CDefinition*>& Definitions, VPackage& Package)
{
	FVmCodeGeneratorImpl::PreparePackage(Config, Definitions, Outer, Package);
}

VFunction& FVmCodeGenerator::CompilePackage(
	const uLang::CAstPackage* AstPackage,
	const TArray<const uLang::CDefinition*>& Definitions,
	TMap<const uLang::CScope*, FGlobalInitializer>& GlobalInitializers,
	VPackage& Package,
	VMutableArray& AllProcedures)
{
	return FVmCodeGeneratorImpl::CompilePackage(Config, AstPackage, Definitions, Outer, GlobalInitializers, Package, AllProcedures);
}

VFunction& FVmCodeGenerator::CompileGlobalInitializers(
	TMap<const uLang::CScope*, FGlobalInitializer>& GlobalInitializers,
	VMutableArray& AllProcedures)
{
	return FVmCodeGeneratorImpl::CompileGlobalInitializers(Config, Outer, GlobalInitializers, AllProcedures);
}
} // namespace Verse

#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)
