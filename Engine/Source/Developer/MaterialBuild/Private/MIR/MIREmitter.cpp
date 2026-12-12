// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MIR/MIREmitter.h"

#include "Algo/AllOf.h"
#include "Algo/AnyOf.h"
#include "Algo/Count.h"
#include "Algo/Find.h"
#include "Algo/Unique.h"
#include "Engine/Texture.h"
#include "Math/NumericLimits.h"
#include "MIR/MIRExtern.h"
#include "MIR/MIRModule.h"
#include "Materials/MaterialBuildUtils.h"
#include "Templates/Function.h"

#if WITH_EDITOR

static TAutoConsoleVariable<bool> CVarMaterialIRDebugBreakOnInvalid(
	TEXT("r.Material.Translator.DebugBreakOnInvalid"),
	0,
	TEXT("Whether the material translator breaks in the debugger when emitting FInvalid.\n"),
	ECVF_Default);

static TAutoConsoleVariable<bool> CVarAllowPreshaderOperators(
	TEXT("r.Material.Translator.AllowPreshaderOperators"),
	true,
	TEXT("Chicken switch to disable preshader operator support, in case of stability issues."),
	ECVF_Default);

static TAutoConsoleVariable<bool> CVarClampNearZeroDivisors(
	TEXT("r.Material.Translator.ClampNearZeroDivisors"),
	true,
	TEXT("Whether the Standard profile clamps near-zero float divisors to UE_DELTA when divisions, fmods and reciprocals are evaluated on the CPU\n")
	TEXT("(constant folding and preshaders). The Compatibility profile always clamps. It is part of the shader map key."),
	ECVF_Default);

namespace MIR
{

// Converts a vector component enum to its string representation ("x", "y", "z", or "w").
const TCHAR* VectorComponentToString(EVectorComponent Component)
{
	static const TCHAR* Strings[] = { TEXT("x"), TEXT("y"), TEXT("z"), TEXT("w") };
	return Strings[(int32)Component];
}

FSwizzleMask::FSwizzleMask(EVectorComponent X)
: NumComponents{ 1 }
{
	Components[0] = X;
}

FSwizzleMask::FSwizzleMask(EVectorComponent X, EVectorComponent Y)
: NumComponents{ 2 }
{
	Components[0] = X;
	Components[1] = Y;
}

FSwizzleMask::FSwizzleMask(EVectorComponent X, EVectorComponent Y, EVectorComponent Z)
: NumComponents{ 3 }
{
	Components[0] = X;
	Components[1] = Y;
	Components[2] = Z;
}

FSwizzleMask::FSwizzleMask(EVectorComponent X, EVectorComponent Y, EVectorComponent Z, EVectorComponent W)
: NumComponents{ 4 }
{
	Components[0] = X;
	Components[1] = Y;
	Components[2] = Z;
	Components[3] = W;
}

FSwizzleMask::FSwizzleMask(bool bMaskX, bool bMaskY, bool bMaskZ, bool bMaskW)
	: Components{}
{
	if (bMaskX)
	{
		Append(MIR::EVectorComponent::X);
	}
	if (bMaskY)
	{
		Append(MIR::EVectorComponent::Y);
	}
	if (bMaskZ)
	{
		Append(MIR::EVectorComponent::Z);
	}
	if (bMaskW)
	{
		Append(MIR::EVectorComponent::W);
	}
}

void FSwizzleMask::Append(EVectorComponent Component)
{
	check(NumComponents < 4);
	Components[NumComponents++] = Component;
}

bool FSwizzleMask::IsXYZW() const
{
	return
		NumComponents == 4 &&
		Components[0] == EVectorComponent::X &&
		Components[1] == EVectorComponent::Y &&
		Components[2] == EVectorComponent::Z &&
		Components[3] == EVectorComponent::W
		;
}

struct FEmitter::FPrivate
{
	// Hashes the bytes that identify a value, which leave out the analysis data at its front. An extern hashes the token of
	// its definition type in place of its implementation table pointer, which differs between modules (see FValue::Equals).
	static uint32 HashValue(const FValue* Value)
	{
		const uint8* Bytes = (const uint8*)Value + sizeof(FValueAnalysisData);
		const uint32 Size = Value->GetSizeInBytes() - sizeof(FValueAnalysisData);
		if (const FExtern* Extern = Value->As<FExtern>())
		{
			const uint32 ImplOffset = uint32((const uint8*)&Extern->Impl - Bytes);
			const uint32 AfterImpl = ImplOffset + uint32(sizeof(decltype(FExtern::Impl)));
			uint32 Hash = MIR::HashBytes(Bytes, ImplOffset);
			Hash = HashCombineFast(Hash, GetTypeHash(Extern->Impl->DefinitionTypeTag));
			return HashCombineFast(Hash, MIR::HashBytes(Bytes + AfterImpl, Size - AfterImpl));
		}
		return MIR::HashBytes(Bytes, Size);
	}

	// Searches the emitter’s value set for an existing FValue matching Prototype, whose HashValue is Hash, or returns nullptr.
	static FValue* FindValue(FEmitter& Emitter, FValue* Prototype, uint32 Hash)
	{
		const FHashedValue* Found = Emitter.ValueSet.FindByHash(Hash, FHashedValue{ Prototype, Hash });
		return Found ? Found->Value : nullptr;
	}

	// Allocates zero-initialized memory of given size and alignment in the module’s arena.
	static void* Allocate(FEmitter& Emitter, int32 Size, int32 Alignment)
	{
		return Emitter.Module->GetAllocator().PushBytes(Size, Alignment);
	}

	// Registers Value in the module and, if bDeduplicated, in the set later identical values reuse, under Hash, its HashValue.
	static void PushValueToModule(FEmitter& Emitter, FValue* Value, bool bDeduplicated, uint32 Hash)
	{
		Emitter.Module->AddValue(Value);
		if (bDeduplicated)
		{
			Emitter.ValueSet.AddByHash(Hash, FHashedValue{ Value, Hash });
		}
		RecordValueEmission(Emitter, Value);
	}

	static FValueRef ReportError(FEmitter& Emitter, FStringView Message, TConstArrayView<FValueRef> Values)
	{
		TArray<const void*, TInlineAllocator<4>> Sources;
		for (FValueRef Value : Values)
		{
			if (Value.Source)
			{
				Sources.Add(Value.Source);
			}
		}
		const FString Formatted = Emitter.Frontend->FormatError(Message, Sources);

		// The compatibility mode mirrors the legacy translator, which only reported errors on
		// expressions it actually compiled: defer the error into the value graph as an analysis
		// error, reported only if it survives dead code elimination and reaches a live output.
		if (Emitter.IsCompatibilityMode())
		{
			return Emitter.AnalysisError(FType::MakePoison(), Formatted);
		}

		Emitter.Frontend->ReportError(Formatted, nullptr, Emitter.AllocateReportIndex());
		Emitter.State = EState::Error;
		return Emitter.Invalid();
	}

	static void RecordValueEmission(FEmitter& Emitter, const FValue* Value)
	{
		Emitter.Frontend->OnValueEmitted(Value);
	}

	// Looks up a reusable analytical partial derivative result.
	static bool FindAnalyticalDerivative(FEmitter& Emitter, FValue* Key, EDerivativeAxis Axis, bool bReportErrors, FValueRef& OutResult)
	{
		if (const FAnalyticalDerivativeCacheEntry* Cached = Emitter.AnalyticalDerivativeCache.Find(MakeTuple(Key, Axis)))
		{
			// Reporting results can contain deferred errors that a silent caller must not inherit.
			if (Cached->bReportErrors && !bReportErrors)
			{
				return false;
			}

			OutResult = Cached->Result;
			// A silent failure must run again in reporting mode to emit its missing error.
			return OutResult.IsValid() || !bReportErrors || Cached->bReportErrors;
		}
		return false;
	}

	// Stores an analytical partial derivative result in the cache.
	static void CacheAnalyticalDerivative(FEmitter& Emitter, FValue* Key, EDerivativeAxis Axis, bool bReportErrors, FValueRef Result)
	{
		Emitter.AnalyticalDerivativeCache.Add(MakeTuple(Key, Axis), { Result, bReportErrors });
	}

	static void NotifyOperatorScalarized(FEmitter& Emitter, FValue* VectorResult, FValue* ScalarResult)
	{
		if (VectorResult && ScalarResult && VectorResult != ScalarResult)
		{
			Emitter.Frontend->OnOperatorScalarized(VectorResult, ScalarResult);
		}
	}
};

// Creates a copy of specified array using the Module allocator and returns it.
template <typename T>
static TConstArrayView<T> MakeArrayCopy(FEmitter& Emitter, TConstArrayView<T> Array)
{
	T* Data = (T*)FEmitter::FPrivate::Allocate(Emitter, sizeof(T) * Array.Num(), alignof(T));
	FMemory::Memcpy(Data, Array.GetData(), sizeof(T) * Array.Num());
	return { Data, Array.Num() };
}

// Creates a “prototype” value of type T with the specified MIR type.
// Emit this value later with a matching EmitPrototype() call, which returns the actual value instance
// after potential deduplication.
template <typename T>
static T MakePrototype(FType InType)
{
	 static_assert(std::is_trivially_destructible_v<T> && std::is_trivially_copy_constructible_v<T> && std::is_trivially_copy_assignable_v<T>,
		"FValues are expected to be trivial types.");

	T Value;
	FMemory::Memzero(Value);
	Value.Kind = T::TypeKind;
	Value.Type = InType;

	return Value;
}

// Allocates and initializes a temporary composite value with the given number of components.
static FComposite* MakeCompositePrototype(FEmitter& Emitter, FType Type, int NumComponents)
{
	// Compute the total size of this composite value.
	int32 SizeInBytes = sizeof(FComposite) + sizeof(FValue*) * NumComponents;

	// Allocate a temporary buffer for it.
	FComposite* Value = (FComposite*)FMemStack::Get().Alloc(SizeInBytes, alignof(FComposite));

	// Zero its memory and set it up
	FMemory::Memzero(Value, SizeInBytes);
	Value->Kind = VK_Composite;
	Value->Type = Type;

	return Value;
}

// Emits a new value into the module, performing no de-duplication with existing values in the module.
// NOTE: This function should **only** be used when emitting a "terminal" instruction that is known
// to not have duplicates, condition checked externally by the caller.
template <typename T>
static T* EmitNew(FEmitter& Emitter, FType Type)
{
	// Otherwise, create a new value allocating the necessary memory in the module's arena.
	T* Value = (T*)FEmitter::FPrivate::Allocate(Emitter, sizeof(T), alignof(T));
	FMemory::Memzero(Value, sizeof(T));

	// Set up the basics
	Value->Kind = T::TypeKind;
	Value->Type = Type;

	FEmitter::FPrivate::PushValueToModule(Emitter, Value, true, FEmitter::FPrivate::HashValue(Value));

	return Value;
}

// Flags the composite as uniform if all its components are uniform and its type is preshader-representable.
static void TryMarkCompositeAsUniform(FComposite& Composite)
{
	if (!Composite.Type.IsPrimitive() || Composite.Type.IsDouble())
	{
		return;
	}
	EValueFlags NonLegacyUniform = EValueFlags::None;
	for (const FValue* Component : Composite.GetComponents())
	{
		if (!Component || !Component->HasFlags(EValueFlags::Uniform))
		{
			return;
		}
		NonLegacyUniform |= Component->Flags & EValueFlags::NonLegacyUniform;
	}
	Composite.SetFlags(EValueFlags::Uniform | NonLegacyUniform);
}

// Emits a prototype value into the module, deduplicating if an identical value was already emitted.
static FValueRef EmitPrototype(FEmitter& Emitter, FValue& Prototype)
{
	if (FComposite* Composite = Prototype.As<FComposite>())
	{
		TryMarkCompositeAsUniform(*Composite);
	}

	// Optimization: See if we emitted this value before, and if so, since MIR is SSA, simply return
	// the existing value which holds the already computed result. Still record the current scope as
	// an additional origin so the debug dump attributes the reuse. Impure instructions, e.g. a discard in a
	// branch arm, are never reused: each emission runs where it is emitted. Neither are uniform refs: each one is a
	// uniform of its own.
	const bool bDeduplicated = Prototype.IsPure() && !Prototype.IsUniformRef();

	// Hashed once, for the lookup and the insertion.
	const uint32 Hash = bDeduplicated ? FEmitter::FPrivate::HashValue(&Prototype) : 0;
	if (FValue* Existing = bDeduplicated ? FEmitter::FPrivate::FindValue(Emitter, &Prototype, Hash) : nullptr)
	{
		FEmitter::FPrivate::RecordValueEmission(Emitter, Existing);
		return Existing;
	}

	// Otherwise, create a new value allocating the necessary memory in the module's arena.
	FValue* Value = (FValue*)FEmitter::FPrivate::Allocate(Emitter, Prototype.GetSizeInBytes(), alignof(FValue));

	// Bitcopy the prototype into the value memory.
	FMemory::Memcpy(Value, &Prototype, Prototype.GetSizeInBytes());

	// Push the value to the module.
	FEmitter::FPrivate::PushValueToModule(Emitter, Value, bDeduplicated, Hash);

	// Verify that value hashing is deterministic.
	checkSlow(!bDeduplicated || Value == FEmitter::FPrivate::FindValue(Emitter, &Prototype, FEmitter::FPrivate::HashValue(&Prototype)));

	return Value;
}

/*------------------------------------- FValueRef --------------------------------------*/

// A missing required argument returns null. Poison-typed values are propagated before type handling,
// with analysis errors taking priority over FInvalid.

// Returns whether any of the values is null.
template <typename... TArgs>
static bool IsAnyNull(TArgs... Args)
{
	return ((!FValueRef{ Args }) || ...);
}

// Returns whether any of the values is null.
static inline bool IsAnyNull(TConstArrayView<FValueRef> Values)
{
	for (FValueRef Value : Values)
	{
		if (!Value)
		{
			return true;
		}
	}
	return false;
}

// Returns whether any of the values holds FInvalid.
static inline bool IsAnyInvalid(TConstArrayView<FValueRef> Values)
{
	for (FValueRef Value : Values)
	{
		if (Value.IsInvalid())
		{
			return true;
		}
	}
	return false;
}

bool FValueRef::IsValid() const
{
	return Value && !Value->IsInvalid();
}

bool FValueRef::IsInvalid() const
{
	return Value && Value->IsInvalid();
}

bool FValueRef::IsPoison() const
{
	return Value && Value->Type.IsPoison();
}

bool FValueRef::IsNotPoison() const
{
	return Value && !Value->Type.IsPoison();
}

bool FValueRef::IsNullOrPoison() const
{
	return !Value || Value->Type.IsPoison();
}

FValueRef FValueRef::To(FValue* InValue) const
{
	return { InValue, Source };
}

/*----------------------------------- FFunctionDesc -----------------------------------*/

bool FFunctionDesc::PushInputOnlyParameter(FName InName, FType InType)
{
	// You must input-only parameters first, before the others.
	check(!NumInputOutputParams && !NumOutputOnlyParams);

	if (GetNumParameters() == MIR::MaxNumFunctionParameters)
	{
		return false;
	}

	Parameters[NumInputOnlyParams++] = { InName, InType };
	return true;
}
	
bool FFunctionDesc::PushInputOutputParameter(FName InName, FType InType)
{
	checkf(!NumOutputOnlyParams, TEXT("You must input-output parameters before you push any output-only parameters."));

	if (GetNumParameters() == MIR::MaxNumFunctionParameters)
	{
		return false;
	}

	Parameters[NumInputOnlyParams + NumInputOutputParams] = { InName, InType };
	++NumInputOutputParams;
	return true;
}
	
bool FFunctionDesc::PushOutputOnlyParameter(FName InName, FType InType)
{
	if (GetNumParameters() == MIR::MaxNumFunctionParameters)
	{
		return false;
	}

	Parameters[NumInputOnlyParams + NumInputOutputParams + NumOutputOnlyParams] = { InName, InType };
	++NumOutputOnlyParams;
	return true;
}

/*----------------------------------- Error handling -----------------------------------*/

FValueRef FEmitter::Error(FValueRef Value, FStringView Message)
{
	FValueRef Result = FPrivate::ReportError(*this, Message, { Value });
	return Value.To(Check(Value, Result));
}

FValueRef FEmitter::Error(FStringView Message)
{
	return FPrivate::ReportError(*this, Message, {});
}

FValueRef FEmitter::Check(TConstArrayView<FValueRef> Values)
{
	FValueRef InvalidValue;
	bool bHasPoisonError = false;
	for (FValueRef Value : Values)
	{
		if (Value.IsPoison())
		{
			if (IsPending())
			{
				return InvalidSentinel;
			}
			if (Value.IsInvalid())
			{
				InvalidValue = InvalidValue ? InvalidValue : Value;
			}
			else
			{
				bHasPoisonError = true;
			}
		}
	}

	// Preserve the sentinel used by callers with a silent-failure fallback.
	if (!bHasPoisonError)
	{
		return InvalidValue;
	}

	TArray<FValueRef, TInlineAllocator<8>> Operands;
	for (FValueRef Value : Values)
	{
		if (!Value.IsInvalid())
		{
			Operands.Add(Value);
		}
	}
	return Nop(FType::MakePoison(), Operands);
}

/*--------------------------------- Type handling ----------------------------------*/

FType FEmitter::TryGetCommonType(FType A, FType B)
{
	// Trivial case: types are equal
	if (A == B)
	{
		return A;
	}

	// Tuples of the same arity have the tuple of the common types of their elements.
	const FTupleType* TupleA = A.AsTuple();
	const FTupleType* TupleB = B.AsTuple();
	if (TupleA || TupleB)
	{
		if (!TupleA || !TupleB || TupleA->Elements.Num() != TupleB->Elements.Num())
		{
			return FType::MakePoison();
		}

		TTemporaryArray<FType> ElementTypes{ TupleA->Elements.Num() };
		for (int32 Index = 0; Index < ElementTypes.Num(); ++Index)
		{
			ElementTypes[Index] = TryGetCommonType(TupleA->Elements[Index], TupleB->Elements[Index]);
			if (ElementTypes[Index].IsPoison())
			{
				return FType::MakePoison();
			}
		}
		return TupleType(ElementTypes);
	}

	// Primitive types can only be constructed from other primitive types.
	TOptional<FPrimitive> PrimitiveA = A.AsPrimitive();
	TOptional<FPrimitive> PrimitiveB = B.AsPrimitive();
	if (!PrimitiveA || !PrimitiveB)
	{
		return FType::MakePoison();
	}
	
	// No common type between row and column vectors
	if ((PrimitiveA->IsRowVector() && PrimitiveB->IsColumnVector()) || (PrimitiveA->IsColumnVector() && PrimitiveB->IsRowVector()))
	{
		return FType::MakePoison();
	}

	// Can't cast a vector to a matrix.
	if ((PrimitiveA->IsRowVector() && PrimitiveB->IsMatrix()) || (PrimitiveA->IsMatrix() && PrimitiveB->IsRowVector()))
	{
		return FType::MakePoison();
	}
	
	// Return the primitive type with the maximum number of rows and columns between the two types.
	EScalarKind ScalarKind = FMath::Max(PrimitiveA->ScalarKind, PrimitiveB->ScalarKind);
	int32 NumRows = FMath::Max(PrimitiveA->NumRows, PrimitiveB->NumRows);
	int32 NumColumns = FMath::Max(PrimitiveA->NumColumns, PrimitiveB->NumColumns);
	return FType::MakePrimitive(ScalarKind, NumRows, NumColumns);
}

FValueRef FEmitter::GetCommonType(FType A, FType B, FType& OutCommonType)
{
	OutCommonType = FType::MakePoison();
	if (A.IsPoison() || B.IsPoison())
	{
		return {};
	}

	if (FType CommonType = TryGetCommonType(A, B); !CommonType.IsPoison())
	{
		OutCommonType = CommonType;
		return {};
	}

	return Errorf(TEXT("No common type between '%s' and '%s'."), *A.GetSpelling(), *B.GetSpelling());
}

FValueRef FEmitter::GetCommonType(TConstArrayView<FValueRef> Values, FType& OutCommonType)
{
	check(!Values.IsEmpty());
	OutCommonType = FType::MakePoison();

	// Find the common type among values whose type is known.
	FType CommonType = FType::MakePoison();
	bool bHasCommonType = false;
	for (FValueRef Value : Values)
	{
		if (Value.IsNullOrPoison())
		{
			continue;
		}

		if (!bHasCommonType)
		{
			CommonType = Value->Type;
			bHasCommonType = true;
		}
		else
		{
			CommonType = TryGetCommonType(CommonType, Value->Type);
		}
	}

	// Poison-typed values carry their own errors, so there is no type mismatch to report when none of the types are known.
	if (!bHasCommonType)
	{
		return {};
	}

	// If common type is valid, return it.
	if (!CommonType.IsPoison())
	{
		OutCommonType = CommonType;
		return {};
	}

	// ...otherwise generate an error naming the source of each typed value.

	// Search for the last valid index in the values array, so that we know when to print " and "
	int32 LastIndex = Values.Num() - 1;
	for (; LastIndex >= 0; --LastIndex)
	{
		if (Values[LastIndex].IsNotPoison())
		{
			break;
		}
	}

	// Whether some value has already been reported (used to print the comma ", ")
	bool bSomeValueAlreadyPrinted = false;

	FString ErrorMsg{ TEXTVIEW("No common type between ") };
	for (int32 i = 0; i < Values.Num(); ++i)
	{
		if (Values[i].IsNullOrPoison())
		{
			continue;
		}

		FValueRef Value = Values[i];

		if (i == LastIndex)
		{
			ErrorMsg.Append(TEXTVIEW(" and "));
		}
		else if (bSomeValueAlreadyPrinted)
		{
			ErrorMsg.Append(TEXTVIEW(", "));
		}

		ErrorMsg.Appendf(TEXT("'%s'"), *Value->Type.GetSpelling());

		const FString SourceName = Value.Source ? Frontend->GetSourceName(Value.Source) : FString();
		if (!SourceName.IsEmpty())
		{
			ErrorMsg.Appendf(TEXT(" (from %s)"), *SourceName);
		}

		bSomeValueAlreadyPrinted = true;
	}

	ErrorMsg.AppendChar('.');
	return Error(ErrorMsg);
}

FValueRef FEmitter::CheckTypeIsKind(FValueRef Value, ETypeKind Kind)
{
	if (Value.IsNotPoison() && !Value->Type.Is(Kind))
	{
		return Errorf(Value, TEXT("Expected a '%s' value, got a '%s' instead."), TypeKindToString(Kind), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsPrimitive(FValueRef Value)
{
	if (Value.IsNotPoison() && !Value->Type.AsPrimitive())
	{
		return Errorf(Value, TEXT("Expected a primitive value, got a '%s' instead."), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsArithmetic(FValueRef Value)
{
	if (Value.IsNotPoison() && !Value->Type.IsArithmetic())
	{
		return Errorf(Value, TEXT("Expected an arithmetic value, got a '%s' instead."), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsBoolean(FValueRef Value)
{
	if (Value.IsNotPoison() && !Value->Type.IsBoolean())
	{
		return Errorf(Value, TEXT("Expected a boolean value, got a '%s' instead."), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsInteger(FValueRef Value)
{
	if (Value.IsNotPoison() && !Value->Type.IsInteger())
	{
		return Errorf(Value, TEXT("Expected an integer value, got a '%s' instead."), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsScalar(FValueRef Value)
{
	if (Value.IsNotPoison() && !Value->Type.IsScalar())
	{
		return Errorf(Value, TEXT("Expected a scalar value, got a '%s' instead."), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsVector(FValueRef Value)
{
	if (Value.IsNotPoison() && !Value->Type.IsVector())
	{
		return Errorf(Value, TEXT("Expected a vector value, got a '%s' instead."), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsVector(FValueRef Value, int32 MinNumComponents, int32 MaxNumComponents)
{
	Value = CheckIsVector(Value);
	if (Value.IsNotPoison())
	{
		int32 NumComponents = Value->Type.AsPrimitive()->NumComponents();
		if (NumComponents < MinNumComponents)
		{
			return (MinNumComponents == MaxNumComponents)
				? Errorf(Value, TEXT("Expected a vector value of exactly %d components, got a '%s' instead."), MinNumComponents, *Value->Type.GetSpelling())
				: Errorf(Value, TEXT("Expected a vector value of at least %d components, got a '%s' instead."), MinNumComponents, *Value->Type.GetSpelling());
		}
		if (NumComponents > MaxNumComponents)
		{
			return Errorf(Value, TEXT("Expected a vector value of at most %d components, got a '%s' instead."), MaxNumComponents, *Value->Type.GetSpelling());
		}
	}
	return Value;
}

FValueRef FEmitter::CheckIsScalarOrVector(FValueRef Value)
{
	if (Value.IsNotPoison() && (!Value->Type.AsPrimitive() || Value->Type.GetPrimitive().IsMatrix()))
	{
		return Errorf(Value, TEXT("Expected a scalar or vector value, got a '%s' instead."), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsMatrix(FValueRef Value)
{
	if (Value.IsNotPoison() && (!Value->Type.AsPrimitive() || !Value->Type.GetPrimitive().IsMatrix()))
	{
		return Errorf(Value, TEXT("Expected a matrix value, got a '%s' instead."), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsTexture(FValueRef Value)
{
	if (Value.IsNotPoison() && !Value->Type.IsTexture())
	{
		return Errorf(Value, TEXT("Expected a texture value, got a '%s' instead."), *Value->Type.GetSpelling());
	}
	return Value;
}

FValueRef FEmitter::CheckIsAggregate(FValueRef Value, const FAggregate* Aggregate)
{
	if (Value.IsNotPoison())
	{
		const FAggregate* ValueAggregate = Value->Type.AsAggregate();
		if (!ValueAggregate)
		{
			return Errorf(Value, TEXT("Expected an aggregate value, got a '%s' instead."), *Value->Type.GetSpelling());
		}
		if (Aggregate && ValueAggregate != Aggregate)
		{
			return Errorf(Value, TEXT("Expected a value of aggregate type '%s', got a value of aggregate type '%s' instead."), *Aggregate->Name.ToString(), *ValueAggregate->Name.ToString());
		}
	}
	return Value;
}

bool FEmitter::IsConstant(FValueRef Value) const
{
	return !Value.IsNullOrPoison() && Value->IsConstant();
}

template <typename T>
static bool TryGetConstantScalar(FValueRef Value, T& OutValue, FType ExpectedType, T FConstant::* Member)
{
	if (Value.IsNullOrPoison())
	{
		return false;
	}
	const FConstant* Constant = Value->As<FConstant>();
	if (!Constant || Constant->Type != ExpectedType)
	{
		return false;
	}
	OutValue = Constant->*Member;
	return true;
}

template <typename T>
static FValueRef ToConstantScalar(FEmitter& Emitter, FValueRef Value, T& OutValue, FType ExpectedType, T FConstant::* Member, const TCHAR* TypeName)
{
	OutValue = T{};
	if (Value.IsNullOrPoison())
	{
		return Value;
	}
	const FConstant* Constant = Value->As<FConstant>();
	if (!Constant)
	{
		return Emitter.Errorf(Value, TEXT("Expected a constant %s value, got a non-constant value instead."), TypeName);
	}
	if (Constant->Type != ExpectedType)
	{
		return Emitter.Errorf(Value, TEXT("Expected a constant %s value, got a '%s' instead."), TypeName, *Constant->Type.GetSpelling());
	}
	OutValue = Constant->*Member;
	return {};
}

bool FEmitter::TryGetConstantBool(FValueRef Value, bool& bOutValue) const
{
	return TryGetConstantScalar(Value, bOutValue, FType::MakeBoolScalar(), &FConstant::Boolean);
}

bool FEmitter::TryGetConstantInt(FValueRef Value, TInteger& OutValue) const
{
	return TryGetConstantScalar(Value, OutValue, FType::MakeIntScalar(), &FConstant::Integer);
}

bool FEmitter::TryGetConstantFloat(FValueRef Value, TFloat& OutValue) const
{
	return TryGetConstantScalar(Value, OutValue, FType::MakeFloatScalar(), &FConstant::Float);
}

bool FEmitter::TryGetConstantDouble(FValueRef Value, TDouble& OutValue) const
{
	return TryGetConstantScalar(Value, OutValue, FType::MakeDoubleScalar(), &FConstant::Double);
}

FValueRef FEmitter::ToConstantBool(FValueRef Value, bool& bOutValue)
{
	return ToConstantScalar(*this, Value, bOutValue, FType::MakeBoolScalar(), &FConstant::Boolean, TEXT("bool"));
}

FValueRef FEmitter::ToConstantInt(FValueRef Value, TInteger& OutValue)
{
	return ToConstantScalar(*this, Value, OutValue, FType::MakeIntScalar(), &FConstant::Integer, TEXT("integer"));
}

FValueRef FEmitter::ToConstantFloat(FValueRef Value, TFloat& OutValue)
{
	return ToConstantScalar(*this, Value, OutValue, FType::MakeFloatScalar(), &FConstant::Float, TEXT("float"));
}

FValueRef FEmitter::ToConstantDouble(FValueRef Value, TDouble& OutValue)
{
	return ToConstantScalar(*this, Value, OutValue, FType::MakeDoubleScalar(), &FConstant::Double, TEXT("double"));
}

/*------------------------------- Constants emission -------------------------------*/

FValueRef FEmitter::ConstantFromShaderValue(const UE::Shader::FValue& InValue)
{
	using namespace UE::Shader;

	switch (InValue.Type.ValueType)
	{
		case UE::Shader::EValueType::Int1: return ConstantInt(InValue.AsFloatScalar());
		case UE::Shader::EValueType::Int2: return ConstantInt2({ InValue.Component[0].Int, InValue.Component[1].Int });
		case UE::Shader::EValueType::Int3: return ConstantInt3({ InValue.Component[0].Int, InValue.Component[1].Int, InValue.Component[2].Int });
		case UE::Shader::EValueType::Int4: return ConstantInt4({ InValue.Component[0].Int, InValue.Component[1].Int, InValue.Component[2].Int, InValue.Component[3].Int });
	
		case UE::Shader::EValueType::Float1: return ConstantFloat(InValue.AsFloatScalar());
		case UE::Shader::EValueType::Float2: return ConstantFloat2(UE::Math::TVector2<TFloat>{ InValue.Component[0].Float, InValue.Component[1].Float });
		case UE::Shader::EValueType::Float3: return ConstantFloat3(UE::Math::TVector<TFloat>{ InValue.Component[0].Float, InValue.Component[1].Float, InValue.Component[2].Float });
		case UE::Shader::EValueType::Float4: return ConstantFloat4(UE::Math::TVector4<TFloat>{ InValue.Component[0].Float, InValue.Component[1].Float, InValue.Component[2].Float, InValue.Component[3].Float });

		case UE::Shader::EValueType::Double1: return ConstantDouble(InValue.Component[0].Double);
		case UE::Shader::EValueType::Double2: return Vector2(ConstantDouble(InValue.Component[0].Double), ConstantDouble(InValue.Component[1].Double));
		case UE::Shader::EValueType::Double3: return Vector3(ConstantDouble(InValue.Component[0].Double), ConstantDouble(InValue.Component[1].Double), ConstantDouble(InValue.Component[2].Double));
		case UE::Shader::EValueType::Double4: return Vector4(ConstantDouble(InValue.Component[0].Double), ConstantDouble(InValue.Component[1].Double), ConstantDouble(InValue.Component[2].Double), ConstantDouble(InValue.Component[3].Double));
	}

	UE_MIR_UNREACHABLE();
}

FValueRef FEmitter::ConstantDefault(FType Type)
{
	if (TOptional<FPrimitive> PrimitiveType = Type.AsPrimitive())
	{
		FValueRef Zero = ConstantZero(PrimitiveType->ScalarKind);
		if (PrimitiveType->IsScalar())
		{
			return Zero;
		}
		else
		{
			FComposite* Composite = MakeCompositePrototype(*this, Type, PrimitiveType->NumComponents());
			for (FValue*& Component : Composite->GetMutableComponents())
			{
				Component = Zero;
			}
			return EmitPrototype(*this, *Composite);
		}
	}
	else if (const FAggregate* TypeAggregate = Type.AsAggregate())
	{
		return Aggregate(TypeAggregate);
	}
	else if (Type.IsString())
	{
		return ConstantString({});
	}
	else
	{
		return Errorf(TEXT("Type '%s' has no default. Expected primitive, aggregate or string type."), *Type.GetSpelling());
	}
}

FValueRef FEmitter::ConstantZero(EScalarKind Kind)
{
	switch (Kind)
	{
		case EScalarKind::Boolean: return ConstantFalse();
		case EScalarKind::Integer: return ConstantInt(0);
		case EScalarKind::Float: return ConstantFloat(0.0f);
		case EScalarKind::Double: return ConstantDouble(0.0);
		default: UE_MIR_UNREACHABLE();
	}
}

FValueRef FEmitter::ConstantOne(EScalarKind Kind)
{
	switch (Kind)
	{
		case EScalarKind::Boolean: return ConstantTrue();
		case EScalarKind::Integer: return ConstantInt(1);
		case EScalarKind::Float: return ConstantFloat(1.0f);
		case EScalarKind::Double: return ConstantDouble(1.0);
		default: UE_MIR_UNREACHABLE();
	}
}

FValueRef FEmitter::ConstantZero(FType Type)
{
	const FPrimitive PrimitiveType = Type.GetPrimitive();
	FValueRef Zero = ConstantZero(PrimitiveType.ScalarKind);
	if (PrimitiveType.IsScalar())
	{
		return Zero;
	}
	FComposite* Composite = MakeCompositePrototype(*this, Type, PrimitiveType.NumComponents());
	for (FValue*& Component : Composite->GetMutableComponents())
	{
		Component = Zero;
	}
	return EmitPrototype(*this, *Composite);
}

FValueRef FEmitter::ConstantZeroLike(FValueRef Value)
{
	Value = CheckIsPrimitive(Value);
	if (Value.IsNullOrPoison())
	{
		return Value;
	}
	return ConstantZero(Value->Type);
}

FValueRef FEmitter::ConstantOne(FType Type)
{
	const FPrimitive PrimitiveType = Type.GetPrimitive();
	FValueRef One = ConstantOne(PrimitiveType.ScalarKind);
	if (PrimitiveType.IsScalar())
	{
		return One;
	}
	FComposite* Composite = MakeCompositePrototype(*this, Type, PrimitiveType.NumComponents());
	for (FValue*& Component : Composite->GetMutableComponents())
	{
		Component = One;
	}
	return EmitPrototype(*this, *Composite);
}

FValueRef FEmitter::ConstantOneLike(FValueRef Value)
{
	Value = CheckIsPrimitive(Value);
	if (Value.IsNullOrPoison())
	{
		return Value;
	}
	return ConstantOne(Value->Type);
}

FValueRef FEmitter::ConstantScalar(EScalarKind Kind, TDouble Value)
{
	switch (Kind)
	{
		case EScalarKind::Boolean: return ConstantBool(Value != 0.0f);
		case EScalarKind::Integer: return ConstantInt(TInteger(Value));
		case EScalarKind::Float: return ConstantFloat(TFloat(Value));
		case EScalarKind::Double: return ConstantDouble(Value);
		default: UE_MIR_UNREACHABLE();
	}
}

FValueRef FEmitter::ConstantTrue()
{
	return TrueConstant;
}

FValueRef FEmitter::ConstantFalse()
{
	return FalseConstant;
}

FValueRef FEmitter::ConstantBool(bool InX)
{
	return InX ? ConstantTrue() : ConstantFalse();
}

FValueRef FEmitter::ConstantBool2(bool InX, bool InY)
{
	FValueRef X = ConstantBool(InX);
	FValueRef Y = ConstantBool(InY);
	return Vector2(X, Y);
}

FValueRef FEmitter::ConstantBool3(bool InX, bool InY, bool InZ)
{
	FValueRef X = ConstantBool(InX);
	FValueRef Y = ConstantBool(InY);
	FValueRef Z = ConstantBool(InZ);
	return Vector3(X, Y, Z);
}

FValueRef FEmitter::ConstantBool4(bool InX, bool InY, bool InZ, bool InW)
{
	FValueRef X = ConstantBool(InX);
	FValueRef Y = ConstantBool(InY);
	FValueRef Z = ConstantBool(InZ);
	FValueRef W = ConstantBool(InW);
	return Vector4(X, Y, Z, W);
}

FValueRef FEmitter::ConstantString(FStringView Text)
{
	FConstant String = MakePrototype<FConstant>(FType::MakeString());
	String.String = GetModule().InternString(Text);
	String.SetFlags(EValueFlags::Uniform);
	return EmitPrototype(*this, String);
}

FValueRef FEmitter::ConstantInt(TInteger InX)
{
	FConstant Scalar = MakePrototype<FConstant>(FType::MakeScalar(EScalarKind::Integer));
	Scalar.Integer = InX;
	Scalar.SetFlags(EValueFlags::Uniform);
	return EmitPrototype(*this, Scalar);
}

FValueRef FEmitter::ConstantInt2(UE::Math::TIntVector2<TInteger> InValue)
{
	FValueRef X = ConstantInt(InValue.X);
	FValueRef Y = ConstantInt(InValue.Y);
	return Vector2(X, Y);
}

FValueRef FEmitter::ConstantInt3(UE::Math::TIntVector3<TInteger> InValue)
{
	FValueRef X = ConstantInt(InValue.X);
	FValueRef Y = ConstantInt(InValue.Y);
	FValueRef Z = ConstantInt(InValue.Z);
	return Vector3(X, Y, Z);
}

FValueRef FEmitter::ConstantInt4(UE::Math::TIntVector4<TInteger> InValue)
{
	FValueRef X = ConstantInt(InValue.X);
	FValueRef Y = ConstantInt(InValue.Y);
	FValueRef Z = ConstantInt(InValue.Z);
	FValueRef W = ConstantInt(InValue.W);
	return Vector4(X, Y, Z, W);
}

FValueRef FEmitter::ConstantFloat(TFloat InX)
{
	FConstant Scalar = MakePrototype<FConstant>(FType::MakeScalar(EScalarKind::Float));
	Scalar.Float = InX;
	Scalar.SetFlags(EValueFlags::Uniform);
	return EmitPrototype(*this, Scalar);
}

FValueRef FEmitter::ConstantFloat2(UE::Math::TVector2<TFloat> InValue)
{
	FValueRef X = ConstantFloat(InValue.X);
	FValueRef Y = ConstantFloat(InValue.Y);
	return Vector2(X, Y);
}

FValueRef FEmitter::ConstantFloat3(UE::Math::TVector<TFloat> InValue)
{
	FValueRef X = ConstantFloat(InValue.X);
	FValueRef Y = ConstantFloat(InValue.Y);
	FValueRef Z = ConstantFloat(InValue.Z);
	return Vector3(X, Y, Z);
}

FValueRef FEmitter::ConstantFloat4(UE::Math::TVector4<TFloat> InValue)
{
	FValueRef X = ConstantFloat(InValue.X);
	FValueRef Y = ConstantFloat(InValue.Y);
	FValueRef Z = ConstantFloat(InValue.Z);
	FValueRef W = ConstantFloat(InValue.W);
	return Vector4(X, Y, Z, W);
}

FValueRef FEmitter::ConstantDouble(TDouble InX)
{
	FConstant Scalar = MakePrototype<FConstant>(FType::MakeDoubleScalar());
	Scalar.Double = InX;
	Scalar.SetFlags(EValueFlags::Uniform);
	return EmitPrototype(*this, Scalar);
}

FValueRef FEmitter::ConstantDouble2(UE::Math::TVector2<TDouble> InValue)
{
	FValueRef X = ConstantDouble(InValue.X);
	FValueRef Y = ConstantDouble(InValue.Y);
	return Vector2(X, Y);
}

FValueRef FEmitter::ConstantDouble3(UE::Math::TVector<TDouble> InValue)
{
	FValueRef X = ConstantDouble(InValue.X);
	FValueRef Y = ConstantDouble(InValue.Y);
	FValueRef Z = ConstantDouble(InValue.Z);
	return Vector3(X, Y, Z);
}

FValueRef FEmitter::ConstantDouble4(UE::Math::TVector4<TDouble> InValue)
{
	FValueRef X = ConstantDouble(InValue.X);
	FValueRef Y = ConstantDouble(InValue.Y);
	FValueRef Z = ConstantDouble(InValue.Z);
	FValueRef W = ConstantDouble(InValue.W);
	return Vector4(X, Y, Z, W);
}

/*--------------------- Other non-instruction values emission ---------------------*/

FValueRef FEmitter::Invalid()
{
	if (CVarMaterialIRDebugBreakOnInvalid.GetValueOnAnyThread())
	{
		UE_DEBUG_BREAK();
	}
	return InvalidSentinel;
}

FValueRef FEmitter::AnalysisError(FType Type, FStringView Message)
{
	check(NextReportIndex != MAX_uint32);
	FAnalysisError* Error = EmitNew<FAnalysisError>(*this, Type);
	Error->Message = Module->InternString(Message);
	Error->ReportIndex = NextReportIndex++;
	return Error;
}

FValueRef FEmitter::PrimitiveUniform(FType Type)
{
	// The preshader buffer has no layout for matrices and column vectors.
	const TOptional<FPrimitive> Primitive = Type.AsPrimitive();
	if (!Primitive || !(Primitive->IsScalar() || Primitive->IsRowVector()))
	{
		return Errorf(TEXT("Primitive uniforms can only be scalars and vectors. Specified type is '%s'."), *Type.GetSpelling());
	}

	FPrimitiveUniformRef Proto = MakePrototype<FPrimitiveUniformRef>(Type);
	Proto.Analysis_Uniform = {};
	Proto.SetFlags(EValueFlags::Uniform);

	return EmitPrototype(*this, Proto);
}

FValueRef FEmitter::TextureUniform(FType Type, UObject* Texture)
{
	FTextureUniformRef Proto = MakePrototype<FTextureUniformRef>(Type);
	Proto.Analysis_Uniform = {};
	Proto.Texture = Texture;
	Proto.SetFlags(EValueFlags::Uniform);

	return EmitPrototype(*this, Proto);
}

// Returns whether the given FType is a member-texture kind that FTextureFromCollection can produce.
// Matches the set of HLSL specializations of the TextureFromCollection_<T> macro family.
static bool IsValidTextureCollectionMemberType(const FType& Type)
{
	switch (Type.GetKind())
	{
		case ETypeKind::Texture2D:
		case ETypeKind::TextureCube:
		case ETypeKind::Texture2DArray:
		case ETypeKind::TextureCubeArray:
		case ETypeKind::Texture3D:
			return true;
		default:
			return false;
	}
}

FValueRef FEmitter::TextureCollectionUniform(FType Type, UTextureCollection* TextureCollection)
{
	if (!TextureCollection)
	{
		return Error(TEXT("Missing texture collection."));
	}

	FTextureCollectionUniformRef Proto = MakePrototype<FTextureCollectionUniformRef>(Type);
	Proto.Analysis_Uniform = {};
	Proto.TextureCollection = TextureCollection;
	Proto.SetFlags(EValueFlags::Uniform);

	return EmitPrototype(*this, Proto);
}

FValueRef FEmitter::TextureFromCollection(FValueRef Collection, FValueRef Index, FType MemberType)
{
	if (IsAnyNull(Collection, Index))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(Collection, Index))
	{
		return ErrorValue;
	}

	if (!Collection->Type.IsTextureCollection())
	{
		return Error(TEXT("TextureFromCollection requires a texture collection value as its first argument."));
	}

	if (!IsValidTextureCollectionMemberType(MemberType))
	{
		return Errorf(TEXT("TextureFromCollection MemberType must be one of Texture2D/Cube/2DArray/CubeArray/3D; got '%s'."), *MemberType.GetSpelling());
	}

	FValueRef IndexScalar = CastToInt(Index, 1);
	if (IndexScalar.IsNullOrPoison())
	{
		return IndexScalar;
	}

	FTextureFromCollection Prototype = MakePrototype<FTextureFromCollection>(MemberType);
	Prototype.Collection = Collection;
	Prototype.Index = IndexScalar;
	return EmitPrototype(*this, Prototype);
}

FValueRef FEmitter::TextureCollectionCount(FValueRef Collection)
{
	if (Collection.IsNullOrPoison())
	{
		return Collection;
	}

	if (!Collection->Type.IsTextureCollection())
	{
		return Error(TEXT("TextureCollectionCount requires a texture collection value."));
	}

	FTextureCollectionCount Prototype = MakePrototype<FTextureCollectionCount>(FType::MakeIntScalar());
	Prototype.Collection = Collection;
	return EmitPrototype(*this, Prototype);
}

FValueRef FEmitter::CustomPrimitiveData(uint32 PrimitiveDataIndex)
{
	// UE_MIR_TODO();
	return {};
}

/*------------------------------ Instruction emission ------------------------------*/

// Hoists EmitPerStage above any StageSwitch argument by invoking it once per stage. 
// Returns an unset optional when no argument is a StageSwitch, meaning hoisting does not apply and the caller should emit the operation directly. 
template <typename EmitFn, typename... FValueRefArgs>
static TOptional<FValueRef> TryHoistStageSwitch(FEmitter& Em, EmitFn&& EmitPerStage, FValueRefArgs... Values)
{
	static_assert((std::is_convertible_v<FValueRefArgs, FValueRef> && ...), "TryHoistStageSwitch arguments must be FValueRef");

	// If no argument is a StageSwitch, do nothing.
	const bool bAnyStageSwitch = (... || (Values.IsValid() && As<FStageSwitch>(Values) != nullptr));
	if (!bAnyStageSwitch)
	{
		return NullOpt;
	}

	// Invoke the emit operation on the values for each stage separately and wrap the results into a new StageSwitch.
	TStaticArray<FValueRef, NumStages> ValuesPerStage;
	FType ResultType = FType::MakePoison();
	bool bAllStagesSame = true;
	for (int32 Stage = 0; Stage < NumStages; ++Stage)
	{
		ValuesPerStage[Stage] = EmitPerStage((Values.IsValid() ? Values.To(Values->GetStageValue((MIR::EStage)Stage)) : Values)...);
		bAllStagesSame &= ValuesPerStage[Stage].Value == ValuesPerStage[0].Value;
		if (ResultType.IsPoison() && ValuesPerStage[Stage].IsNotPoison())
		{
			ResultType = ValuesPerStage[Stage]->Type;
		}
	}

	// If every stage produced the same result, the operation is stage-invariant: return it directly.
	if (bAllStagesSame)
	{
		return ValuesPerStage[0];
	}

	return Em.StageSwitch(ResultType, ValuesPerStage);
}

FRootOutput* FEmitter::RootOutput(int32 EntryPointIndex, FStringView Name, FValueRef Arg, int32 Priority, ERootOutputLiveness Liveness)
{
	FModule::FEntryPoint& EntryPoint = Module->GetEntryPoint(EntryPointIndex);
	if (Arg.IsValid())
	{
		Arg = Arg.To(Arg->GetStageValue(EntryPoint.Stage));

		// Precision propagation runs backward from root outputs regardless of their local precision setting.
		// Precision flags are excluded from the FValue key, so this doesn't affect Arg's de-duplication.
		Arg->PrecisionFlags |= EPrecisionFlags::RootOutput;
	}

	FRootOutput* Instr = EmitNew<FRootOutput>(*this, FType::MakeVoid());
	Instr->Name            = Module->InternString(Name);
	Instr->Arg             = Arg;
	Instr->Priority        = Priority;
	Instr->EntryPointIndex = EntryPointIndex;
	if (Liveness == ERootOutputLiveness::StartsLive)
	{
		EntryPoint.Outputs.Push(Instr);
	}
	return Instr;
}

static FValueRef InvalidVectorConstructionError(FEmitter& Em, int32 DesiredVectorDimensions, FValueRef A, FValueRef B, FValueRef C = {}, FValueRef D = {})
{
	if (C.IsValid() && D.IsValid())
	{
		return Em.Errorf(TEXT("Cannot construct a %dD vector from concatenating primitive values of %d, %d, %d and %d dimensions"), DesiredVectorDimensions,
				  A->Type.GetPrimitive().NumComponents(), 
				  B->Type.GetPrimitive().NumComponents(), 
				  C->Type.GetPrimitive().NumComponents(), 
				  D->Type.GetPrimitive().NumComponents());
	}
	else if (C.IsValid())
	{
		return Em.Errorf(TEXT("Cannot construct a %dD vector from concatenating primitive values of %d, %d and %d dimensions"), DesiredVectorDimensions,
				  A->Type.GetPrimitive().NumComponents(), 
				  B->Type.GetPrimitive().NumComponents(), 
				  C->Type.GetPrimitive().NumComponents());
	}
	else
	{
		return Em.Errorf(TEXT("Cannot construct a %dD vector from concatenating primitive values of %d and %d dimensions"), DesiredVectorDimensions,
				  A->Type.GetPrimitive().NumComponents(), 
				  B->Type.GetPrimitive().NumComponents());
	}
}

FValueRef FEmitter::Vector2(FValueRef X, FValueRef Y)
{
	if (IsAnyNull(X, Y))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(X, Y))
	{
		return ErrorValue;
	}

	// Vector2 has only one constructor from two scalars, for better error reporting, check arguments are scalars first.
	X = CheckIsScalar(X);
	Y = CheckIsScalar(Y);

	FValueRef Result = Vector(X, Y);
	if (Result.IsNotPoison() && Result->Type.AsPrimitive()->NumComponents() != 2)
	{
		return InvalidVectorConstructionError(*this, 2, X, Y);
	}
	return Result;
}

FValueRef FEmitter::Vector3(FValueRef A, FValueRef B, FValueRef C)
{
	// A and B are always required; C is optional (a null C means the caller assembled the vector from A and B alone).
	if (IsAnyNull(A, B))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(A, B, C))
	{
		return ErrorValue;
	}

	FValueRef Result = Vector(A, B, C);
	if (Result.IsNotPoison() && Result->Type.AsPrimitive()->NumComponents() != 3)
	{
		return InvalidVectorConstructionError(*this, 3, A, B, C);
	}
	return Result;
}

FValueRef FEmitter::Vector4(FValueRef A, FValueRef B, FValueRef C, FValueRef D)
{
	// A and B are always required; C and D are optional (a null arg means "absent").
	if (IsAnyNull(A, B))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(A, B, C, D))
	{
		return ErrorValue;
	}

	FValueRef Result = Vector(A, B, C, D);
	if (Result.IsNotPoison() && Result->Type.AsPrimitive()->NumComponents() != 4)
	{
		return InvalidVectorConstructionError(*this, 4, A, B, C, D);
	}
	return Result;
}

FValueRef FEmitter::Vector(FValueRef A, FValueRef B, FValueRef C, FValueRef D)
{
	check(!D || C); // If D is provided, then C must be provided too.

	// A and B are required; C and D are optional and a null arg means "absent".
	if (IsAnyNull(A, B))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(A, B, C, D))
	{
		return ErrorValue;
	}

	// Push a StageSwitch up through the vector construction so each recursive Vector call
	// operates on primitive arms. Non-switch args are shared across the per-stage calls.
	if (TOptional<FValueRef> PushedUp = TryHoistStageSwitch(*this, [this](FValueRef AStage, FValueRef BStage, FValueRef CStage, FValueRef DStage)
		{
			return Vector(AStage, BStage, CStage, DStage);
		}, A, B, C, D))
	{
		// Preserve the source tag if all args agree on it.
		if (A.Source == B.Source && (!C || A.Source == C.Source) && (!D || A.Source == D.Source))
		{
			PushedUp->Source = A.Source;
		}
		return *PushedUp;
	}

	// First verify that all given arguments are scalars or vectors, flowing the error out otherwise
	// (in the compatibility mode the failed check returns a deferred error, not FInvalid).
	if (FValueRef ErrorValue = Check(CheckIsScalarOrVector(A), CheckIsScalarOrVector(B), CheckIsScalarOrVector(C), CheckIsScalarOrVector(D)))
	{
		return ErrorValue;
	}

	FPrimitive APrimType = *A->Type.AsPrimitive();
	FPrimitive BPrimType = *B->Type.AsPrimitive();
	TOptional<FPrimitive> CPrimType = C.IsValid() ? C->Type.AsPrimitive() : TOptional<FPrimitive>{};
	TOptional<FPrimitive> DPrimType = D.IsValid() ? D->Type.AsPrimitive() : TOptional<FPrimitive>{};

	// Then compute the common scalar kind
	EScalarKind CommonScalarKind = GetCommonScalarKind(APrimType.ScalarKind, BPrimType.ScalarKind);
	if (CPrimType)
	{
		CommonScalarKind = GetCommonScalarKind(CommonScalarKind, CPrimType->ScalarKind);
		if (DPrimType)
		{
			CommonScalarKind = GetCommonScalarKind(CommonScalarKind, DPrimType->ScalarKind);
		}
	}

	// Cast all given arguments to the common scalar kind
	A = CastToScalarKind(A, CommonScalarKind);
	B = CastToScalarKind(B, CommonScalarKind);
	C = CastToScalarKind(C, CommonScalarKind);
	D = CastToScalarKind(D, CommonScalarKind);

	if (FValueRef ErrorValue = Check(A, B, C, D))
	{
		return ErrorValue;
	}

	int32 NumComponents = APrimType.NumComponents() + BPrimType.NumComponents();
	if (CPrimType)
	{
		NumComponents += CPrimType->NumComponents();
		if (DPrimType)
		{
			NumComponents += DPrimType->NumComponents();
		}
	}
	
	if (NumComponents > 4)
	{
		return Errorf(TEXT("Cannot create a vector of more than 4 components (%d provided)"), NumComponents);
	}

	// Make the result vector
	FType ResultType = FType::MakeVector(CommonScalarKind, NumComponents);

	// Allocate the result composite prototype
	FComposite* Result = MakeCompositePrototype(*this, ResultType, NumComponents);

	// Copy arguments components over to the result composite
	int32 ComponentIndex = 0;
	for (int32 i = 0; i < APrimType.NumComponents(); ++i)
	{
		Result->GetMutableComponents()[ComponentIndex++] = Subscript(A, i);
	}

	for (int32 i = 0; i < BPrimType.NumComponents(); ++i)
	{
		Result->GetMutableComponents()[ComponentIndex++] = Subscript(B, i);
	}

	if (C.IsValid())
	{
		for (int32 i = 0; i < CPrimType->NumComponents(); ++i)
		{
			Result->GetMutableComponents()[ComponentIndex++] = Subscript(C, i);
		}
		if (D.IsValid())
		{
			for (int32 i = 0; i < DPrimType->NumComponents(); ++i)
			{
				Result->GetMutableComponents()[ComponentIndex++] = Subscript(D, i);
			}
		}
	}

	FValueRef ResultRef = EmitPrototype(*this, *Result);

	// Preserve the source tag if all args agree on it.
	if (A.Source == B.Source && (!C || A.Source == C.Source) && (!D || A.Source == D.Source))
	{
		ResultRef.Source = A.Source;
	}

	return ResultRef;
}

FValueRef FEmitter::Aggregate(const FAggregate* InAggregate)
{
	return Aggregate(InAggregate, {}, TConstArrayView<FValueRef>{});
}

// Emits the zero value of an aggregate attribute its constructor leaves unset.
static FValueRef EmitAttributeDefault(FEmitter& Em, const FAggregate& InAggregate, int32 AttributeIndex)
{
	const FAggregateAttribute& Attribute = InAggregate.Attributes[AttributeIndex];
	if (Attribute.Type.IsPrimitive())
	{
		return Em.ConstantDefault(Attribute.Type);
	}
	else if (const FAggregate* NestedAggregate = Attribute.Type.AsAggregate())
	{
		return Em.Aggregate(NestedAggregate);
	}
	checkf(false, TEXT("Attribute '%s' of aggregate '%s' has no default. The constructor of the aggregate must give it a value."), *Attribute.Name.ToString(), *InAggregate.Name.ToString());
	return {};
}



FValueRef FEmitter::Aggregate(const FAggregate* InAggregate, FValueRef InPrototype, TConstArrayView<FValueRef> AttributeValues)
{
	// Check that the specified prototype (if any) aggregate matches the one provided.
	InPrototype = CheckIsAggregate(InPrototype, InAggregate);

	// If a prototype is provided and there are no attribute assignments, this is a no-op, return the prototype.
	if (InPrototype.IsValid() && AttributeValues.IsEmpty())
	{
		return InPrototype;
	}

	// ComponentMask dictates the maximum number of leaf components an aggregate can have.
	if (InAggregate->NumLeafComponents > MaxLeafComponentsPerValue)
	{
		return Errorf({}, TEXT("Aggregate '%s' number of attributes (%d), counting those of the aggregates it holds, exceeds maximum allowed (%d)."), *InAggregate->Name.ToString(), InAggregate->NumLeafComponents, MaxLeafComponentsPerValue);
	}

	FComposite* AggregateValue = MakeCompositePrototype(*this, FType::MakeAggregate(InAggregate), InAggregate->Attributes.Num());

	TArrayView<FValue*> Components = AggregateValue->GetMutableComponents();
	for (int32 i = 0; i < Components.Num(); ++i)
	{
		FValueRef Value = AttributeValues.IsValidIndex(i) ? AttributeValues[i] : FValueRef{};
		if (Value)
		{
			Components[i] = Cast(Value, InAggregate->Attributes[i].Type);
		}
		else if (InPrototype)
		{
			Components[i] = Subscript(InPrototype, i);
		}
		else if (!InAggregate->HasAttributeFlags(i, EAggregateAttributeFlags::Optional))
		{
			const FValueRef Constructed = InAggregate->Constructor ? InAggregate->Constructor(*this, *InAggregate, i) : FValueRef{};
			checkf(!Constructed || Constructed.IsPoison() || Constructed->Type == InAggregate->Attributes[i].Type,
				TEXT("The constructor of aggregate '%s' returned a '%s' for its attribute '%s' of type '%s'."), *InAggregate->Name.ToString(),
				*Constructed->Type.GetSpelling(), *InAggregate->Attributes[i].Name.ToString(), *InAggregate->Attributes[i].Type.GetSpelling());
			Components[i] = Constructed ? Constructed : EmitAttributeDefault(*this, *InAggregate, i);
		}
	}

	uint64 NonNullAttributesMask = 0;
	for (int32 i = 0; i < Components.Num(); ++i)
	{
		if (Components[i])
		{
			NonNullAttributesMask |= 1ull << i;
		}
	}
	NonNullAttributesMasks.FindOrAdd(InAggregate) |= NonNullAttributesMask;

	return EmitPrototype(*this, *AggregateValue);
}

FValueRef FEmitter::Aggregate(const FAggregate* InAggregate, FValueRef InPrototype, TConstArrayView<FAttributeAssignment> AttributeAssignments)
{
	// Check that the specified prototype (if any) aggregate matches the one provided.
	InPrototype = CheckIsAggregate(InPrototype, InAggregate);

	// A poison prototype (FInvalid or a deferred error) cannot provide aggregate components.
	if (InPrototype.IsPoison())
	{
		return InPrototype;
	}

	// Allocate temporary storage to hold the attribute values
	TTemporaryArray<FValueRef> AttributeValues { InAggregate->Attributes.Num() };
	AttributeValues.Zero();

	// Linearize the assignments into the array of attribute values.
	for (const FAttributeAssignment& Assignment : AttributeAssignments)
	{
		// Find the attribute index by name
		int32 AttrIndex = InAggregate->FindAttributeIndex(Assignment.Name);
		if (AttrIndex != INDEX_NONE)
		{
			// If found, set the slot to the assignment value.
			AttributeValues[AttrIndex] = Assignment.Value;
		}
	}

	return Aggregate(InAggregate, InPrototype, AttributeValues);
}

FType FEmitter::TupleType(TConstArrayView<FType> Elements)
{
	return FType::MakeTuple(Module->FindOrAddTupleType(Elements));
}

FValueRef FEmitter::Tuple(TConstArrayView<FValueRef> Elements)
{
	check(!Elements.IsEmpty());

	if (IsAnyNull(Elements))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(Elements))
	{
		return ErrorValue;
	}

	TTemporaryArray<FType> ElementTypes{ Elements.Num() };
	int64 NumLeafComponents = 0;
	for (int32 Index = 0; Index < Elements.Num(); ++Index)
	{
		const FType ElementType = Elements[Index]->Type;
		NumLeafComponents += ElementType.IsCompound() ? ElementType.GetNumLeafComponents() : 1;
		if (!ElementType.IsStorable())
		{
			return Errorf(Elements[Index], TEXT("Tuple element %d of type '%s' is not a primitive, an aggregate or a tuple."), Index, *ElementType.GetSpelling());
		}

		// Column vectors only exist transiently (e.g. transposed for a matrix multiply) and most of the backend doesn't
		// handle them as values of their own.
		if (ElementType.IsPrimitive() && ElementType.GetPrimitive().IsColumnVector())
		{
			return Errorf(Elements[Index], TEXT("Tuple element %d of type '%s' is a column vector, which tuples don't support."), Index, *Elements[Index]->Type.GetSpelling());
		}
		ElementTypes[Index] = Elements[Index]->Type;
	}

	// ComponentMask dictates the maximum number of leaf components a tuple can have.
	if (NumLeafComponents > MaxLeafComponentsPerValue)
	{
		return Errorf({}, TEXT("Tuple number of elements (%d), counting those of the aggregates and tuples it holds, exceeds maximum allowed (%d)."), int32(FMath::Min<int64>(NumLeafComponents, MAX_int32)), MaxLeafComponentsPerValue);
	}

	FComposite* TupleValue = MakeCompositePrototype(*this, TupleType(ElementTypes), Elements.Num());
	TArrayView<FValue*> Components = TupleValue->GetMutableComponents();
	for (int32 Index = 0; Index < Elements.Num(); ++Index)
	{
		Components[Index] = Elements[Index];
	}
	return EmitPrototype(*this, *TupleValue);
}

/*--------------------------------- Operator emission ---------------------------------*/
	
template <typename T>
static bool FoldFloatToBoolOperatorScalar(EOperator Operator, T A)
{
	static_assert(std::is_floating_point_v<T>);
	switch (Operator)
	{
		case UO_IsFinite: return FGenericPlatformMath::IsFinite(A);
		case UO_IsInf:    return !FGenericPlatformMath::IsFinite(A);
		case UO_IsNan:    return FGenericPlatformMath::IsNaN(A);
		default: UE_MIR_UNREACHABLE();
	}
}

template <typename T>
static bool FoldComparisonOperatorScalar(EOperator Operator, T A, T B)
{
	switch (Operator)
	{
		case BO_GreaterThan: return A > B;
		case BO_GreaterThanOrEquals: return A >= B;
		case BO_LessThan: return A < B;
		case BO_LessThanOrEquals: return A <= B;
		case BO_Equals: return A == B;
		case BO_NotEquals: return A != B;
		default: UE_MIR_UNREACHABLE();
	}
}

template <typename T>
static T ACosh(T x)
{
	static_assert(std::is_floating_point_v<T>);
	check(x >= 1);
	return FGenericPlatformMath::Loge(x + FGenericPlatformMath::Sqrt(x * x - 1));
}

template <typename T>
static T ASinh(T x)
{
	static_assert(std::is_floating_point_v<T>);
	return FGenericPlatformMath::Loge(x + FGenericPlatformMath::Sqrt(x * x + 1));
}

template <typename T>
static T ATanh(T x)
{
	static_assert(std::is_floating_point_v<T>);
    check(x > -1 && x < 1);
    return T(0.5) * FGenericPlatformMath::Loge((1 + x) / (1 - x));
}

template <typename T>
static T FoldScalarOperator(FEmitter& Emitter, EOperator Operator, T A, T B, T C)
{
	if constexpr (std::is_floating_point_v<T>)
	{
		switch (Operator)
		{
			case UO_ACos: return FGenericPlatformMath::Acos(A);
			case UO_ACosFast: return FGenericPlatformMath::Acos(A);
			case UO_ACosh: return ACosh(A);
			case UO_ASin: return FGenericPlatformMath::Asin(A);
			case UO_ASinFast: return FGenericPlatformMath::Asin(A);
			case UO_ASinh: return ASinh(A);
			case UO_ATan: return FGenericPlatformMath::Atan(A);
			case UO_ATanFast: return FGenericPlatformMath::Atan(A);
			case UO_ATanh: return ATanh(A);
			case UO_Ceil:
				if constexpr (std::is_same<T, float>::value)
				{
					return FGenericPlatformMath::CeilToFloat(A);
				}
				else
				{
					return FGenericPlatformMath::CeilToDouble(A);
				}
			case UO_Cos: return FGenericPlatformMath::Cos(A);
			case UO_Cosh: return FGenericPlatformMath::Cosh(A);
			case UO_Exponential: return FGenericPlatformMath::Pow(UE_EULERS_NUMBER, A);
			case UO_Exponential2: return FGenericPlatformMath::Pow(2.0f, A);
			case UO_Floor:
				if constexpr (std::is_same<T, float>::value)
				{
					return FGenericPlatformMath::FloorToFloat(A);
				}
				else
				{
					return FGenericPlatformMath::FloorToDouble(A);
				}
			case UO_Frac:
			{
				return FGenericPlatformMath::Frac(A);
			}
			case UO_Logarithm:
			case UO_Logarithm2:
			case UO_Logarithm10:
			{
				const T Base = (Operator == UO_Logarithm) ? T(UE_EULERS_NUMBER)
					: Operator == UO_Logarithm2 ? T(2)
					: T(10);
				return FGenericPlatformMath::LogX(Base, A);
			}
			case UO_Reciprocal: return 1 / A;
			case UO_Round:
				if constexpr (std::is_same<T, float>::value)
				{
					return FGenericPlatformMath::RoundToFloat(A);
				}
				else
				{
					return FGenericPlatformMath::RoundToDouble(A);
				}
			case UO_Rsqrt: return FGenericPlatformMath::InvSqrt(A);
			case UO_Sin: return FGenericPlatformMath::Sin(A);
			case UO_Sinh: return FGenericPlatformMath::Sinh(A);
			case UO_Sqrt: return FGenericPlatformMath::Sqrt(A);
			case UO_Tan: return FGenericPlatformMath::Tan(A);
			case UO_Tanh: return FGenericPlatformMath::Tanh(A);
			case UO_Truncate:
				if constexpr (std::is_same<T, float>::value)
				{
					return FGenericPlatformMath::TruncToFloat(A);
				}
				else
				{
					return FGenericPlatformMath::TruncToDouble(A);
				}
			case BO_ATan2: return FGenericPlatformMath::Atan2(A, B);
			case BO_ATan2Fast: return FGenericPlatformMath::Atan2(A, B);
			case BO_Fmod:
			case BO_Modulo:
				if constexpr (std::is_same<T, float>::value)
				{
					return fmodf(A, B);
				}
				else
				{
					return fmod(A, B);
				}
			case BO_Pow: return FGenericPlatformMath::Pow(A, B);
			case TO_Lerp: return FMath::Lerp<T>(A, B, C);
			case TO_Smoothstep: return FMath::SmoothStep<T>(A, B, C);
			default: break;
		}
	}

	if constexpr (std::is_integral_v<T>)
	{
		switch (Operator)
		{
			case UO_Not: return !A;
			case UO_BitwiseNot: return ~A;
			case BO_And: return A & B;
			case BO_Or: return A | B;
			case BO_BitwiseAnd: return A & B;
			case BO_BitwiseOr: return A | B;
			case BO_BitwiseXor: return A ^ B;
			case BO_BitShiftLeft: return A << B;
			case BO_BitShiftRight: return A >> B;
			case BO_Modulo: return A % B;
			default: break;
		}
	}

	switch (Operator)
	{
		case UO_Abs: return FGenericPlatformMath::Abs<T>(A);
		case UO_Negate: return -A;
		case UO_Saturate: return FMath::Clamp(A, T(0), T(1));
		case UO_Sign: return T(A < T(0) ? -1 : (A > T(0) ? 1 : 0));
		case BO_Add: return A + B;
		case BO_Subtract: return A - B;
		case BO_Multiply: return A * B;
		case BO_MatrixMultiply: return A * B; // mul() is also supported for scalars
		case BO_Divide: return A / B;
		case BO_Min: return FMath::Min<T>(A, B);
		case BO_Max: return FMath::Max<T>(A, B);
		case BO_Step: return B >= A ? 1.0f : 0.0f;
		case TO_Clamp: return FMath::Clamp(A, B, C);
		default: UE_MIR_UNREACHABLE();
	}
}

// Whether the legacy translator would also have made Value a uniform expression, for rules that mirror legacy uniform expression
// behavior.
static bool IsLegacyUniform(const FValue* Value)
{
	return Value->HasFlags(EValueFlags::Uniform) && !Value->HasFlags(EValueFlags::NonLegacyUniform);
}

// Tries to apply a known identity of the specified operator, e.g. "x + 0 = x".
// If it returns a value, the operation has been simplified and the returned value is
// the result (in the example above, it would return "x").
// If it returns null, no simplification was possible and the caller should emit the
// original operator.
static FValueRef TrySimplifyOperator(FEmitter& Emitter, EOperator Op, FValueRef A, FValueRef B, FValueRef C, FType ResultType)
{
	// Folded operators that return one of their inputs verbatim need to set bPassthrough.  Setting this here makes this happen
	// automatically on any return of A, B, or C, but otherwise has no effect.  This flag tells the Output function that expression
	// level precision markup needs to be applied to an FPrecisionCast wrapper value, rather than the value itself.  Without the
	// tag, explicit precision markup would leak onto the underlying value, affecting every other use of the value.  A common
	// example of this is the TextureCoordinate expression, where a built in multiply by <UTiling,VTiling> is applied.  Tiling
	// defaults to 1, and thus usually folds, and this logic prevents the raw TexCoord from being affected.
	A.bPassthrough = true;
	B.bPassthrough = true;
	C.bPassthrough = true;

	switch (Op)
	{
		/* Unary Operators */
		case UO_Length:
			if (A->Type.GetPrimitive().IsScalar())
			{
				return Emitter.Abs(A);
			}
			break;

		// Idempotent, e.g. floor(floor(x)) is floor(x). Not frac: the frac of a tiny negative number rounds to 1, whose
		// frac is 0.
		case UO_Abs:
		case UO_Ceil:
		case UO_Floor:
		case UO_Round:
		case UO_Saturate:
		case UO_Sign:
		case UO_Truncate:
			if (const FOperator* Inner = As<FOperator>(A.Value); Inner && Inner->Op == Op && A->Type == ResultType)
			{
				return A;
			}
			break;

		/* Binary Comparisons */
		// x op x folds to a constant of the result type, e.g. a bool2 for two float2.
		case BO_GreaterThan:
		case BO_LessThan:
		case BO_NotEquals:
			if (A == B)
			{
				return Emitter.ConstantZero(ResultType);
			}
			break;

		case BO_GreaterThanOrEquals:
		case BO_LessThanOrEquals:
		case BO_Equals:
			if (A == B)
			{
				return Emitter.ConstantOne(ResultType);
			}
			break;

		/* Logical Operators */
		case UO_Not:
			if (const FOperator* Inner = As<FOperator>(A.Value); Inner && Inner->Op == UO_Not)
			{
				return A.To(Inner->AArg).AsPassthrough();
			}
			break;

		case BO_And:
			if (A->AreAllFalse() || B->AreAllTrue() || A == B)
			{
				return A;
			}
			else if (A->AreAllTrue() || B->AreAllFalse())
			{
				return B;
			}
			break;

		case BO_Or:
			if (A->AreAllTrue() || B->AreAllFalse() || A == B)
			{
				return A;
			}
			else if (A->AreAllFalse() || B->AreAllTrue())
			{
				return B;
			}
			break;

		/* Binary Arithmetic */
		case BO_Add:
			if (A->AreAllExactlyZero())
			{
				return B;
			}
			else if (B->AreAllExactlyZero())
			{
				return A;
			}
			break;

		case BO_Subtract:
			if (B->AreAllExactlyZero())
			{
				return A;
			}
			else if (A->AreAllExactlyZero())
			{
				return Emitter.Negate(B);
			}
			else if (A == B)
			{
				return Emitter.ConstantZero(ResultType);
			}
			break;

		case BO_Multiply:
			if (A->AreAllExactlyZero() || B->AreAllExactlyOne())
			{
				return A;
			}
			else if (A->AreAllExactlyOne() || B->AreAllExactlyZero())
			{
				return B;
			}
			break;
		
		case BO_MatrixMultiply:
			if (ResultType.IsScalar())
			{
				return Emitter.Dot(A, B);
			}
			break;

		case BO_Divide:
			if (A->AreAllExactlyZero() || B->AreAllExactlyOne())
			{
				return A;
			}
			else if (A == B)
			{
				return Emitter.ConstantOne(ResultType);
			}
			else if (A->AreAllExactlyOne())
			{
				return Emitter.Reciprocal(B);
			}
			break;

		case BO_DivideFast:
			// Mirrors legacy, which folds the reciprocal of a uniform divisor into the preshader.
			// Legacy never makes comparisons, logical ops or selects uniform, so values derived from them must not count here.
			if (A->Type.IsAnyFloat() && B->Type.IsFloat() &&
				!IsLegacyUniform(A) &&
				IsLegacyUniform(B) && (!B->IsConstant() || !B->IsIntegralConstant()))
			{
				return Emitter.Multiply(A, Emitter.Reciprocal(B));
			}
			else
			{
				return Emitter.Operator(BO_Divide, A, B);
			}

		case BO_Modulo:
			if (A->AreAllExactlyZero() || B->AreAllExactlyOne())
			{
				return Emitter.ConstantZero(ResultType);
			}
			break;
			
		case BO_BitwiseAnd:
			if (A->AreAllExactlyZero())
			{
				return A;
			}
			else if (B->AreAllExactlyZero())
			{
				return B;
			}
			else if (A == B)
			{
				return A;
			}
			break;

		case BO_BitwiseOr:
			if (A->AreAllExactlyZero())
			{
				return B;
			}
			else if (B->AreAllExactlyZero())
			{
				return A;
			}
			else if (A == B)
			{
				return A;
			}
			break;

		case BO_BitwiseXor:
			if (A->AreAllExactlyZero())
			{
				return B;
			}
			else if (B->AreAllExactlyZero())
			{
				return A;
			}
			else if (A == B)
			{
				return Emitter.ConstantZero(ResultType);
			}
			break;

		case BO_BitShiftLeft:
		case BO_BitShiftRight:
			if (A->AreAllExactlyZero() || B->AreAllExactlyZero())
			{
				return A;
			}
			break;
		
		case BO_Dot:
			if (A->Type.IsScalar())
			{
				check(B->Type.IsScalar());
				return Emitter.Multiply(A, B);
			}
			if (A->AreAllExactlyZero() || B->AreAllExactlyZero())
			{
				return Emitter.ConstantZero(ResultType.GetPrimitive().ScalarKind);
			}
			break;

		case BO_Cross:
			if (A->AreAllExactlyZero() || B->AreAllExactlyZero())
			{
				return Emitter.ConstantZero(ResultType);
			}
			break;

		case BO_Pow:
			if (A->AreAllExactlyZero())
			{
				// If the base is 0.
				return A;
			}
			else if (B->AreAllExactlyZero())
			{
				// If the exponent is 0.
				return Emitter.ConstantOne(ResultType);
			}
			else if (B->AreAllExactlyOne())
			{
				// If the exponent is 1.
				return A;
			}
			break;

		case TO_Clamp:
			if (B->AreAllExactlyZero() && C->AreAllExactlyOne())
			{
				return Emitter.Saturate(A);
			}
			else if (B == C)
			{
				return B;
			}
			break;

		case TO_Lerp:
			if (C->AreAllExactlyZero())
			{
				return A;
			}
			else if (C->AreAllExactlyOne())
			{
				return B;
			}
			else if (A == B)
			{
				return A;
			}
			break;

		case TO_Select:
			if (A->AreAllTrue())
			{
				return B;
			}
			else if (A->AreAllFalse())
			{
				return C;
			}
			else if (B == C)
			{
				return B;
			}
			break;

		default:
			break;
	}

	return {};
}

// Whether the given operator is unary and returns a boolean.
static bool IsUnaryOperatorToBool(EOperator Op)
{
	switch (Op)
	{
		case UO_IsFinite:
		case UO_IsInf:
		case UO_IsNan:
			return true;
		default:
			return false;
	}
}

// Whether the given operator identifies a comparison operation (e.g., ">=", "==").
static bool IsComparisonOperator(EOperator Op)
{
	switch (Op)
	{
		case BO_Equals:
		case BO_GreaterThan:
		case BO_GreaterThanOrEquals:
		case BO_LessThan:
		case BO_LessThanOrEquals:
		case BO_NotEquals:
			return true;
		default:
			return false;
	}
}

// Whether the operator divides by its last argument.
static bool IsDivisionOperator(EOperator Op)
{
	return Op == BO_Divide || Op == BO_Modulo || Op == BO_Fmod || Op == UO_Reciprocal;
}

// Whether the CPU-side evaluation of the operator clamps near-zero float divisors (see EValueFlags::ClampDivisor).
static bool ClampsDivisor(const FEmitter& Emitter, EOperator Op)
{
	return IsDivisionOperator(Op) && (Emitter.IsCompatibilityMode() || CVarClampNearZeroDivisors.GetValueOnAnyThread());
}

// Keeps divisors at least UE_DELTA away from zero, like the clamping preshader opcodes. NaN is left as is, as they do, and an
// integer zero becomes 1.
template <typename T>
static T SafeDivisor(T Number)
{
	if constexpr (std::is_integral_v<T>)
	{
		return Number != 0 ? Number : 1;
	}
	else
	{
		return FMath::Abs(Number) < T(UE_DELTA) ? (Number < 0 ? -T(UE_DELTA) : T(UE_DELTA)) : Number;
	}
}

// Tries to fold (statically evaluate) the operator, assuming that the arguments are all scalar.
// It returns either the result of the operator or null if it could not be folded.
static FValueRef TryFoldOperatorScalar(FEmitter& Emitter, EOperator Op, FValueRef A, FValueRef B, FValueRef C, FType ResultType)
{
	TOptional<FPrimitive> PrimitiveType = A->Type.AsPrimitive();

	// Try to simplify the operator.
	if (FValueRef Simplified = TrySimplifyOperator(Emitter, Op, A, B, C, ResultType))
	{
		return Simplified;
	}

	// If TrySimplifyOperator did not already fold the `select` operator, there is nothing else to do.
	if (Op == TO_Select)
	{
		return {};
	}

	// Verify that both lhs and rhs are constants, otherwise we cannot fold the operation.
	const FConstant* AConstant = As<FConstant>(A.Value);
	const FConstant* BConstant = As<FConstant>(B.Value);
	const FConstant* CConstant = As<FConstant>(C.Value);
	if (!AConstant || (IsBinaryOperator(Op) && !BConstant) || (IsTernaryOperator(Op) && (!BConstant || !CConstant)))
	{
		return {};
	}

	// Fold divisions like the preshader evaluates them. Standard profile validation rejects zero divisors.
	const bool bClampDivisor = ClampsDivisor(Emitter, Op);
	const bool bClampA = bClampDivisor && Op == UO_Reciprocal;
	const bool bClampB = bClampDivisor && Op != UO_Reciprocal;

	// Call the appropriate helper function depending on what type of operator this is
	if (Op == UO_Not)
	{
		return Emitter.ConstantBool(!AConstant->Boolean);
	}
	else if (IsUnaryOperatorToBool(Op))
	{
		bool Result;
		switch (PrimitiveType->ScalarKind)
		{
			case EScalarKind::Float:
				Result = FoldFloatToBoolOperatorScalar<TFloat>(Op, AConstant->Float);
				break;

			case EScalarKind::Double:
				Result = FoldFloatToBoolOperatorScalar<TDouble>(Op, AConstant->Double);
				break;
			
			default:
				UE_MIR_UNREACHABLE();
		}
		return Emitter.ConstantBool(Result);
	}
	else if (IsComparisonOperator(Op))
	{
		bool Result;
		switch (PrimitiveType->ScalarKind)
		{
			case EScalarKind::Integer:
				Result = FoldComparisonOperatorScalar<TInteger>(Op, AConstant->Integer, BConstant->Integer);
				break;

			case EScalarKind::Float:
				Result = FoldComparisonOperatorScalar<TFloat>(Op, AConstant->Float, BConstant->Float);
				break;

			case EScalarKind::Double:
				Result = FoldComparisonOperatorScalar<TDouble>(Op, AConstant->Double, BConstant->Double);
				break;

			default:
				UE_MIR_UNREACHABLE();
		}
		return Emitter.ConstantBool(Result);
	}
	else
	{
		switch (PrimitiveType->ScalarKind)
		{
			case EScalarKind::Boolean:
			{
				bool Result = FoldScalarOperator<TInteger>(Emitter, Op, AConstant->Boolean, BConstant ? BConstant->Boolean : 0, 0) & 0x1;
				return Emitter.ConstantBool(Result);
			}

			case EScalarKind::Integer:
			{
				const TInteger BInteger = BConstant ? BConstant->Integer : 0;
				TInteger Result = FoldScalarOperator<TInteger>(Emitter, Op, AConstant->Integer, bClampB ? SafeDivisor(BInteger) : BInteger, CConstant ? CConstant->Integer : 0);
				return Emitter.ConstantInt(Result);
			}

			case EScalarKind::Float:
			{
				const TFloat AFloat = AConstant->Float;
				const TFloat BFloat = BConstant ? BConstant->Float : 0;
				TFloat Result = FoldScalarOperator<TFloat>(Emitter, Op, bClampA ? SafeDivisor(AFloat) : AFloat, bClampB ? SafeDivisor(BFloat) : BFloat, CConstant ? CConstant->Float : 0);
				return Emitter.ConstantFloat(Result);
			}

			case EScalarKind::Double:
			{
				const TDouble ADouble = AConstant->Double;
				const TDouble BDouble = BConstant ? BConstant->Double : 0;
				TDouble Result = FoldScalarOperator<TDouble>(Emitter, Op, bClampA ? SafeDivisor(ADouble) : ADouble, bClampB ? SafeDivisor(BDouble) : BDouble, CConstant ? CConstant->Double : 0);
				return Emitter.ConstantDouble(Result);
			}

			default:
				UE_MIR_UNREACHABLE();
		}
	}
}

// Used to filter what parameter *primitive* types operators can take.
enum EOperatorParameterFlags
{
	OPF_Unknown = 0xff,                                         // Unspecified
	OPF_Any = 0,                                                // Any primitive type
	OPF_CheckIsBoolean = 1 << 1,                                // Check the type is boolean primitive of any dimension
	OPF_CheckIsInteger = 1 << 2,                                // Check the type is integer primitive of any dimension
	OPF_CheckIsArithmetic = 1 << 3,                             // Check the type is arithmetic primitive of any dimension (i.e. that supports arithmetic operations)
	OPF_CheckIsMatrix = 1 << 4,                                 // Check the type is any matrix type
	OPF_CheckIsNotMatrix = 1 << 5,                              // Check the type is any primitive type except matrices
	OPF_CheckIsVector3 = 1 << 6,                                // Check the type is a 3D vector of any scalar type
	OPF_CheckIsNonNegativeFloatConst = 1 << 7,                  // Check that if the argument is a constant float, it is not negative (x >= 0)
	OPF_CheckIsNonZeroFloatConst = 1 << 8,                      // Check that if the argument is a constant float, it is not zero    (x != 0)
	OPF_CheckIsOneOrGreaterFloatConst = 1 << 9,                 // Check that if the argument is a constant float, it is 1 or greater (xFloat >= 1)
	OPF_CheckIsBetweenMinusOneAndPlusOneFloatConst = 1 << 10,   // Check that if the argument is a constant float, it is between -1 and 1 (-1 < x < 1)
	OPF_CastToFirstArgumentType = 1 << 11,                      // Cast the argument to the first argument's type
	OPF_CastToAnyFloat = 1 << 12,                               // Cast the argument to the floating point primitive type of any dimension
	OPF_AllowDouble = 1 << 13,                                  // This argument is allowed to be a double
	OPF_CastToCommonScalarKind = 1 << 14,                       // Casts the argument to have the scalar kind in common with other arguments
	OPF_CastToCommonType = 1 << 15,                             // Cast the argument to the common arguments type
	OPF_CheckNoZeroPadding = 1 << 16,                          // Reject zero-padding of non-scalar arguments when casting to the common type.
	OPF_CheckIsNonZeroDivisor = 1 << 17,                        // Check that no component of the argument is a constant zero, after casting
	OPF_CastToCommonArithmeticType = OPF_CheckIsArithmetic | OPF_CastToCommonType,
	OPF_CastToCommonArithmeticTypeAllowDouble = OPF_CheckIsArithmetic | OPF_CastToCommonType | OPF_AllowDouble,
	OPF_CastToCommonFloatType = OPF_CastToAnyFloat | OPF_CastToCommonType,
};

inline EOperatorParameterFlags operator|(EOperatorParameterFlags A, EOperatorParameterFlags B)
{
	return EOperatorParameterFlags(uint32(A) | uint32(B));
}

// Used to determine the operator result type based on argument types
enum EOperatorResult
{
	OR_Unknown,							    // Unspecified
	OR_FirstArgumentType,					// The same type as the first argument, LWC input produces float result
	OR_BooleanWithFirstArgumentDimensions,	// A boolean primitive type with the same dimensions (rows and columns) as the first argument type
	OR_FirstArgumentTypeToScalarLWC,		// A scalar primitive type with the same kind as the scalar type of the first argument, LWC results allowed
	OR_SecondArgumentType,					// The same type as the second argument
	OR_FirstArgumentTypeAllowDouble,		// The same type as the first argument, LWC results allowed
	OR_MatrixMultiplyResult,				// The result type of the matrix multiplication of first two arguments
};

enum EOperatorUniform
{
	OU_False = 0,							// Operator does not support uniform evaluation
	OU_True = 1,							// Operator does support uniform evaluation
};

// The signature of an operator consisting of its parameter and return type information.
struct FOperatorSignature
{
	EOperatorParameterFlags ParameterFlags[3] = { OPF_Unknown, OPF_Unknown, OPF_Unknown };
	EOperatorResult 		Result = OR_Unknown;
	EOperatorUniform		Uniform = OU_False;
};

// Returns the signature of an operator.
static const FOperatorSignature* GetOperatorSignature(EOperator Op)
{
	// For reference, this Preshader2 op is not supported in MIR:
	//		Fractional
	//		NOTE:  Fractional is slightly different than Frac, in that it returns signed fractions for negative numbers.
	// 
	// And these MIR ops are not supported in Preshader2:
	//		UO_Rsqrt, TO_Clamp == good candidates to add support for, used in existing preshaders.  Clamp would be min plus max ops.
	//		BO_Distance, BO_Pow, BO_Step
	//		Bitwise ops, hyperbolics, number categorizers, ternary ops other than select
	//
	// Cast is supported by Preshader2, but not implemented yet.
	//

	static const FOperatorSignature* Signatures = [] ()
	{
		const FOperatorSignature UnaryFloat = { { OPF_CheckIsArithmetic | OPF_CastToAnyFloat }, OR_FirstArgumentType };
		const FOperatorSignature UnaryFloatUniform = { { OPF_CheckIsArithmetic | OPF_CastToAnyFloat }, OR_FirstArgumentType, OU_True };
		const FOperatorSignature UnaryFloatOrDouble = { { OPF_CheckIsArithmetic | OPF_CastToAnyFloat | OPF_AllowDouble }, OR_FirstArgumentTypeAllowDouble, OU_True };
		const FOperatorSignature UnaryFloatLWCDemote = { { OPF_CheckIsArithmetic | OPF_CastToAnyFloat | OPF_AllowDouble }, OR_FirstArgumentType, OU_True };
		const FOperatorSignature UnaryFloatToBoolean = { { OPF_CheckIsArithmetic | OPF_CastToAnyFloat }, OR_BooleanWithFirstArgumentDimensions };
		const FOperatorSignature BinaryArithmetic = { { OPF_CastToCommonArithmeticType, OPF_CastToCommonArithmeticType }, OR_FirstArgumentType };
		const FOperatorSignature BinaryArithmeticAllowDouble = { { OPF_CastToCommonArithmeticTypeAllowDouble, OPF_CastToCommonArithmeticTypeAllowDouble }, OR_FirstArgumentTypeAllowDouble, OU_True };
		const FOperatorSignature BinaryArithmeticLWCDemote = { { OPF_CastToCommonArithmeticTypeAllowDouble, OPF_CastToCommonArithmeticTypeAllowDouble }, OR_FirstArgumentType };
		const FOperatorSignature BinaryInteger = { { OPF_CheckIsInteger | OPF_CastToCommonArithmeticType, OPF_CheckIsInteger | OPF_CastToCommonArithmeticType }, OR_FirstArgumentType };
		const FOperatorSignature BinaryFloat = { { OPF_CastToCommonFloatType, OPF_CastToCommonFloatType }, OR_FirstArgumentType };
		const FOperatorSignature BinaryFloatUniform = { { OPF_CastToCommonFloatType, OPF_CastToCommonFloatType }, OR_FirstArgumentType, OU_True };
		const FOperatorSignature BinaryArithmeticComparisonAllowDouble = { { OPF_CastToCommonArithmeticType | OPF_AllowDouble, OPF_CastToCommonArithmeticType | OPF_AllowDouble }, OR_BooleanWithFirstArgumentDimensions, OU_True };
		const FOperatorSignature BinaryLogical = { { OPF_CheckIsBoolean | OPF_CastToCommonType, OPF_CheckIsBoolean | OPF_CastToCommonType }, OR_FirstArgumentType, OU_True };
		const FOperatorSignature TernaryFloatDoubleDemote = { { OPF_CastToCommonArithmeticTypeAllowDouble | OPF_CastToAnyFloat, OPF_CastToCommonArithmeticTypeAllowDouble, OPF_CastToCommonArithmeticTypeAllowDouble }, OR_FirstArgumentType };

		static FOperatorSignature S[OperatorCount];

		/* unary operators */
		S[UO_BitwiseNot] 				= { { OPF_CheckIsInteger }, OR_FirstArgumentType };
		S[UO_Negate] 					= { { OPF_CheckIsArithmetic | OPF_AllowDouble }, OR_FirstArgumentTypeAllowDouble, OU_True };
		S[UO_Not] 						= { { OPF_CheckIsBoolean }, OR_FirstArgumentType, OU_True };

		S[UO_Abs] 						= UnaryFloatOrDouble;
		S[UO_ACos] 						= UnaryFloatLWCDemote;
		S[UO_ACosFast]					= UnaryFloatUniform;
		S[UO_ACosh] 					= { { OPF_CheckIsArithmetic | OPF_CastToAnyFloat | OPF_CheckIsOneOrGreaterFloatConst }, OR_FirstArgumentType };
		S[UO_ASin] 						= UnaryFloatLWCDemote;
		S[UO_ASinFast]					= UnaryFloatUniform;
		S[UO_ASinh] 					= UnaryFloat;
		S[UO_ATan] 						= UnaryFloatLWCDemote;
		S[UO_ATanFast]					= UnaryFloatUniform;
		S[UO_ATanh] 					= { { OPF_CheckIsArithmetic | OPF_CastToAnyFloat | OPF_CheckIsBetweenMinusOneAndPlusOneFloatConst }, OR_FirstArgumentType };
		S[UO_Ceil] 						= UnaryFloatOrDouble;
		S[UO_Cos] 						= UnaryFloatLWCDemote;
		S[UO_Cosh] 						= UnaryFloat;
		S[UO_Exponential]				= UnaryFloatUniform;
		S[UO_Exponential2]				= UnaryFloatUniform;
		S[UO_Floor] 					= UnaryFloatOrDouble;
		S[UO_Frac]						= UnaryFloatLWCDemote;
		S[UO_IsFinite]					= UnaryFloatToBoolean;
		S[UO_IsInf]						= UnaryFloatToBoolean;
		S[UO_IsNan]						= UnaryFloatToBoolean;
		S[UO_Length]					= { { OPF_CheckIsArithmetic | OPF_CheckIsNotMatrix | OPF_CastToAnyFloat | OPF_AllowDouble }, OR_FirstArgumentTypeToScalarLWC, OU_True };
		S[UO_Logarithm] 				= { { OPF_CheckIsArithmetic | OPF_CheckIsNonZeroFloatConst | OPF_CheckIsNonNegativeFloatConst | OPF_CastToAnyFloat }, OR_FirstArgumentType, OU_True };
		S[UO_Logarithm10]				= { { OPF_CheckIsArithmetic | OPF_CheckIsNonZeroFloatConst | OPF_CheckIsNonNegativeFloatConst | OPF_CastToAnyFloat }, OR_FirstArgumentType, OU_True };
		S[UO_Logarithm2] 				= { { OPF_CheckIsArithmetic | OPF_CheckIsNonZeroFloatConst | OPF_CheckIsNonNegativeFloatConst | OPF_CastToAnyFloat }, OR_FirstArgumentType, OU_True };
		S[UO_LWCTile]					= { };		// UNUSED
		S[UO_Normalize]					= UnaryFloatLWCDemote;
		S[UO_Reciprocal]				= { { OPF_CheckIsArithmetic | OPF_CheckIsNonZeroDivisor | OPF_CastToAnyFloat }, OR_FirstArgumentType, OU_True };
		S[UO_Round] 					= UnaryFloatOrDouble;
		S[UO_Rsqrt]						= { { OPF_CheckIsArithmetic | OPF_CheckIsNonZeroFloatConst | OPF_CastToAnyFloat }, OR_FirstArgumentType };
		S[UO_Saturate]					= UnaryFloatLWCDemote;
		S[UO_Sign]						= UnaryFloatLWCDemote;
		S[UO_Sin] 						= UnaryFloatLWCDemote;
		S[UO_Sinh] 						= UnaryFloat;
		S[UO_Sqrt]						= { { OPF_CheckIsArithmetic | OPF_CheckIsNonNegativeFloatConst | OPF_CastToAnyFloat | OPF_AllowDouble }, OR_FirstArgumentType, OU_True };
		S[UO_Tan] 						= UnaryFloatLWCDemote;
		S[UO_Tanh] 						= UnaryFloat;
		S[UO_Truncate]					= UnaryFloatOrDouble;

		/* binary operators */
		S[BO_Equals]					= { { OPF_CastToCommonType | OPF_AllowDouble, OPF_CastToCommonType | OPF_AllowDouble }, OR_BooleanWithFirstArgumentDimensions, OU_True };
		S[BO_GreaterThan]				= BinaryArithmeticComparisonAllowDouble;
		S[BO_GreaterThanOrEquals]		= BinaryArithmeticComparisonAllowDouble;
		S[BO_LessThan]					= BinaryArithmeticComparisonAllowDouble;
		S[BO_LessThanOrEquals]			= BinaryArithmeticComparisonAllowDouble;
		S[BO_NotEquals]					= { { OPF_CastToCommonType | OPF_AllowDouble, OPF_CastToCommonType | OPF_AllowDouble }, OR_BooleanWithFirstArgumentDimensions, OU_True };
		
		S[BO_And] 						= BinaryLogical;
		S[BO_Or] 						= BinaryLogical;
		S[BO_Add] 						= BinaryArithmeticAllowDouble;
		S[BO_Subtract] 					= BinaryArithmeticAllowDouble;
		S[BO_Multiply] 					= BinaryArithmeticAllowDouble;
		S[BO_MatrixMultiply]			= { { OPF_CheckIsArithmetic | OPF_CastToCommonScalarKind, OPF_CheckIsArithmetic | OPF_CastToCommonScalarKind }, OR_MatrixMultiplyResult };
		S[BO_DivideFast]				= { { OPF_CastToCommonArithmeticTypeAllowDouble, OPF_CheckIsArithmetic | OPF_AllowDouble | OPF_CheckIsNonZeroDivisor }, OR_FirstArgumentTypeAllowDouble, OU_True };
		S[BO_Divide] 					= { { OPF_CastToCommonArithmeticTypeAllowDouble, OPF_CastToCommonArithmeticTypeAllowDouble | OPF_CheckIsNonZeroDivisor }, OR_FirstArgumentTypeAllowDouble, OU_True };
		S[BO_Modulo] 					= { { OPF_CastToCommonArithmeticType, OPF_CastToCommonArithmeticType | OPF_CheckIsNonZeroDivisor }, OR_FirstArgumentType };
		S[BO_BitwiseAnd]				= BinaryInteger;
		S[BO_BitwiseOr]					= BinaryInteger;
		S[BO_BitwiseXor]				= BinaryInteger;
		S[BO_BitShiftLeft]				= BinaryInteger;
		S[BO_BitShiftRight]				= BinaryInteger;


		S[BO_ATan2]						= BinaryFloatUniform;
		S[BO_ATan2Fast]					= BinaryFloatUniform;
		S[BO_Cross] 					= { { OPF_CheckIsArithmetic | OPF_CheckIsVector3, OPF_CastToFirstArgumentType }, OR_FirstArgumentType, OU_True };
		S[BO_Distance]					= { { OPF_CastToCommonFloatType | OPF_AllowDouble, OPF_CastToCommonFloatType | OPF_AllowDouble }, OR_FirstArgumentTypeToScalarLWC };
		S[BO_Dot] 						= { { OPF_CheckIsArithmetic | OPF_CheckIsNotMatrix | OPF_AllowDouble, OPF_CastToFirstArgumentType | OPF_AllowDouble }, OR_FirstArgumentTypeToScalarLWC, OU_True };
		S[BO_Fmod] 						= { { OPF_CastToCommonFloatType | OPF_AllowDouble, OPF_CastToCommonFloatType | OPF_CheckIsNonZeroDivisor }, OR_FirstArgumentType, OU_True };		// First input can be LWC, but second and output are always demoted

		S[BO_Max] 						= BinaryArithmeticAllowDouble;
		S[BO_Min] 						= BinaryArithmeticAllowDouble;
		S[BO_Pow] 						= BinaryFloat;
		S[BO_Step] 						= BinaryArithmeticLWCDemote;

		/* ternary operators */
		// Clamp bounds cannot be zero-padded.
		S[TO_Clamp]						= { { OPF_CastToCommonArithmeticTypeAllowDouble, OPF_CastToCommonArithmeticTypeAllowDouble | OPF_CheckNoZeroPadding, OPF_CastToCommonArithmeticTypeAllowDouble | OPF_CheckNoZeroPadding }, OR_FirstArgumentTypeAllowDouble };
		
		// Alpha cannot be zero-padded or promoted to LWC.
		S[TO_Lerp] 						= { { OPF_CastToCommonArithmeticTypeAllowDouble | OPF_CastToAnyFloat, OPF_CastToCommonArithmeticTypeAllowDouble, OPF_CastToCommonArithmeticType | OPF_CheckNoZeroPadding | OPF_CastToAnyFloat }, OR_FirstArgumentTypeAllowDouble };
		S[TO_Select]					= { { OPF_CheckIsBoolean | OPF_CheckIsNotMatrix, OPF_CheckIsNotMatrix | OPF_AllowDouble, OPF_CheckIsNotMatrix | OPF_AllowDouble}, OR_SecondArgumentType, OU_True }; // Note: this is a special operator, which is handled manually in the Validate function
		S[TO_Smoothstep]				= TernaryFloatDoubleDemote;
		return S;
	} ();
	return &Signatures[Op];
}
 
enum EOperatorValidationFlags
{
	OVF_None = 0,
	OVF_ValidateConstantValues = 1 << 0,
};

ENUM_CLASS_FLAGS(EOperatorValidationFlags);

// Whether Value is a constant zero, or a composite with a constant zero component.
static bool HasExactlyZeroConstantComponent(const FValue* Value)
{
	if (const FComposite* Composite = As<FComposite>(Value))
	{
		return Algo::AnyOf(Composite->GetComponents(), [](const FValue* Component) { return Component->AreAllExactlyZero(); });
	}
	return Value->AreAllExactlyZero();
}

// Validates that the types of the arguments are valid for specified operator.
// If valid, it returns the type of the result. Otherwise if it is not valid, it returns nullptr.
static FValueRef ValidateOperatorAndGetResultType(FEmitter& Emitter, EOperator Op, FValueRef& A, FValueRef& B, FValueRef& C, FType& OutResultType, EOperatorValidationFlags ValidationFlags)
{
	// Argument A must have always been provided.
	check(A);

	// Assert that if C is specified, B must too.
	check(!C || B);

	// Verify that B argument has been provided if operator is binary.
	check(!IsBinaryOperator(Op) || B);

	// Verify that C argument has been provided if operator is ternary.
	check(!IsTernaryOperator(Op) || C);

	// Make sure the first argument has primitive type first, since the following operations assume this.
	A = Emitter.CheckIsPrimitive(A);
	if (A.IsPoison())
	{
		return A;
	}

	// SPECIAL CASE: Given input float3, generates double3 type with the given tile value and zero offset. Caller must pass in float3.
	if (Op == UO_LWCTile)
	{
		if (!A->Type.GetPrimitive().IsFloat() || !A->Type.GetPrimitive().IsRowVector() || A->Type.GetPrimitive().NumComponents() != 3)
		{
			return Emitter.Errorf(A, TEXT("Argument of LWCTile operator expected to be a 3D float vector."));
		}
		OutResultType = FType::MakeDoubleVector(3);
		return {};
	}

	// SPECIAL CASE: For Clamp, we do a special case and demote the first LWC argument if the second and third arguments (min / max) are non-LWC.
	// We want to do this before fetching FirstArgumentPrimitiveType.
	if (Op == TO_Clamp && A->Type.GetPrimitive().IsDouble() && !B->Type.IsDouble() && !C->Type.IsDouble())
	{
		A = Emitter.CastToFloatKind(A);
	}

	// Get the operator signature information.
	const FOperatorSignature* Signature = GetOperatorSignature(Op);

	// Handle automatic cast to float for operators that don't support LWC inputs
	FType FirstArgumentType = A->Type;
	if (FirstArgumentType.GetPrimitive().IsDouble() && !(Signature->ParameterFlags[0] & OPF_AllowDouble))
	{
		FirstArgumentType = A->Type.GetPrimitive().ToScalarKind(EScalarKind::Float);
	}

	// Verify that the first argument type is primitive.
	FValueRef Arguments[] = { A, B, C, nullptr };
	static const TCHAR* ArgumentsStr[] = { TEXT("first"), TEXT("second"), TEXT("third") };

	// Flow checked/error argument values back to the caller so a failure propagates as a value.
	auto WriteBackArguments = [&A, &B, &C, &Arguments]()
	{
		A = Arguments[0];
		B = Arguments[1];
		C = Arguments[2];
	};

	for (int32 i = 0; Arguments[i]; ++i)
	{
		// Check this argument type i primitive.
		Arguments[i] = Emitter.CheckIsPrimitive(Arguments[i]);
		if (Arguments[i].IsPoison())
		{
			WriteBackArguments();
			return Arguments[i];
		}

		EOperatorParameterFlags Filter = Signature->ParameterFlags[i];
		check(Filter != OPF_Unknown); // No signature specified for this operator.

		if (Filter & OPF_CastToFirstArgumentType)
		{
			check(i > 0); // This check can't apply to the first argument.
			Arguments[i] = Emitter.Cast(Arguments[i], FirstArgumentType);
		}
		else if ( 
			// Cast argument to float when...
			// ...the argument should be cast to any float (and it's not a float already)
			((Filter & OPF_CastToAnyFloat) && !Arguments[i]->Type.GetPrimitive().IsAnyFloat())
			// ...or the argument is not allowed to be a double and it is.
			|| (!(Filter & OPF_AllowDouble) && Arguments[i]->Type.GetPrimitive().IsDouble()))
		{
			Arguments[i] = Emitter.CastToFloatKind(Arguments[i]);
			check(!Arguments[i].IsInvalid());
		}
		
		if (Filter & OPF_CheckIsBoolean)
		{
			Arguments[i] = Emitter.CheckIsBoolean(Arguments[i]); 
		}
			
		if (Filter & OPF_CheckIsArithmetic)
		{
			Arguments[i] = Emitter.CheckIsArithmetic(Arguments[i]); 
		}

		if (Filter & OPF_CheckIsInteger)
		{
			Arguments[i] = Emitter.CheckIsInteger(Arguments[i]); 
		}
		
		if (Filter & OPF_CheckIsMatrix)
		{
			Arguments[i] = Emitter.CheckIsMatrix(Arguments[i]); 
		}

		if (Filter & OPF_CheckIsNotMatrix)
		{
			Arguments[i] = Emitter.CheckIsScalarOrVector(Arguments[i]); 
		}

		if ((Filter & OPF_CheckIsVector3) && Arguments[i].IsNotPoison())
		{
			if (!Arguments[i]->Type.GetPrimitive().IsRowVector() || Arguments[i]->Type.GetPrimitive().NumComponents() != 3)
			{
				Arguments[i] = Emitter.Errorf(Arguments[i], TEXT("Expected a 3D vector."));
			}
		}

		// The following checks are only applicable if the argument is constant.
		if (FConstant* Constant = Arguments[i]->As<FConstant>())
		{
			if (ValidationFlags & OVF_ValidateConstantValues)
			{
				if (Filter & OPF_CheckIsNonZeroFloatConst)
				{
					check((Filter & OPF_CastToAnyFloat) || (Filter & OPF_CastToCommonFloatType));
					if (Constant->Float == 0)
					{
						Arguments[i] = Emitter.Errorf(Arguments[i], TEXT("Expected non-zero value."));
					}
				}

				if (Filter & OPF_CheckIsNonNegativeFloatConst)
				{
					check((Filter & OPF_CastToAnyFloat) || (Filter & OPF_CastToCommonFloatType));
					if (Constant->Float < 0)
					{
						Arguments[i] = Emitter.Errorf(Arguments[i], TEXT("Expected non-negative value."));
					}
				}

				if (Filter & OPF_CheckIsOneOrGreaterFloatConst)
				{
					check((Filter & OPF_CastToAnyFloat) || (Filter & OPF_CastToCommonFloatType));
					if (Constant->Float < 1)
					{
						Arguments[i] = Emitter.Errorf(Arguments[i], TEXT("Expected a value equal or greater than 1."));
					}
				}

				if (Filter & OPF_CheckIsBetweenMinusOneAndPlusOneFloatConst)
				{
					check((Filter & OPF_CastToAnyFloat) || (Filter & OPF_CastToCommonFloatType));
					if (Constant->Float < -1 || Constant->Float > 1)
					{
						Arguments[i] = Emitter.Errorf(Arguments[i], TEXT("Expected a value greater than -1 and lower than 1."));
					}
				}
			}
		}
	}

	if (Arguments[0].IsPoison() || Arguments[1].IsPoison() || Arguments[2].IsPoison())
	{
		WriteBackArguments();
		return Emitter.Check(Arguments[0], Arguments[1], Arguments[2]);
	}

	// Whether any argument will require to be cast to common type/scalar kind.
	bool bRequiresArgumentsCommonType = (Signature->ParameterFlags[0] & OPF_CastToCommonType) || (Signature->ParameterFlags[1] & OPF_CastToCommonType) || (Signature->ParameterFlags[2] & OPF_CastToCommonType);
	bool bRequiresArgumentsCommonScalarKind = (Signature->ParameterFlags[0] & OPF_CastToCommonScalarKind) || (Signature->ParameterFlags[1] & OPF_CastToCommonScalarKind) || (Signature->ParameterFlags[2] & OPF_CastToCommonScalarKind);

	// SPECIAL CASE:  The select operator is special insofar as its first argument is a boolean, while the second and third can be any primitive type.
	if (Op == TO_Select)
	{
		// Cast the second and third argument types to primitive. This is safe as it was already checked earlier.
		const FPrimitive& BPrimitiveType = Arguments[1]->Type.GetPrimitive();
		const FPrimitive& CPrimitiveType = Arguments[2]->Type.GetPrimitive();

		// Compute the maximum number of vector components between all arguments. We know they're scalar or vectors, as it was checked before.
		int32 MaxNumComponents = FMath::Max3(FirstArgumentType.GetPrimitive().NumComponents(), BPrimitiveType.NumComponents(), CPrimitiveType.NumComponents());

		// Cast the first argument (the boolean condition) to a bool vector of the maximum number of components.
		Arguments[0] = Emitter.Cast(Arguments[0], FType::MakeVector(EScalarKind::Boolean, MaxNumComponents));

		// Compute the common type between the second and third argument types with a number of components equal to the max of all three.
		FType CommonTypeBetweenSecondAndThirdArguments = Emitter.TryGetCommonType(
			FType::MakeVector(BPrimitiveType.ScalarKind, MaxNumComponents),
			FType::MakeVector(CPrimitiveType.ScalarKind, MaxNumComponents));
		
		// Getting the common type should always be possible.
		check(!CommonTypeBetweenSecondAndThirdArguments.IsPoison());

		// Cast second and third arguments to their common type.
		Arguments[1] = Emitter.Cast(Arguments[1], CommonTypeBetweenSecondAndThirdArguments);
		Arguments[2] = Emitter.Cast(Arguments[2], CommonTypeBetweenSecondAndThirdArguments);
	}
	else if (bRequiresArgumentsCommonType || bRequiresArgumentsCommonScalarKind)
	{
		// Determine the common type and scalar kind (if needeed)
		// Note: these two cannot be unified, because we can always determine the common (biggest) scalar kind between two
		// primitive types, but not always can be determined a common type (e.g. a float3 with a float4x4)
		FType ArgumentsCommonType{};
		if (bRequiresArgumentsCommonType)
		{
			FValueRef CommonTypeArgs[3];
			int32 NumCommonTypeArgs = 0;
			for (int32 i = 0; i < 3; ++i)
			{
				if (Arguments[i] && (Signature->ParameterFlags[i] & OPF_CastToCommonType))
				{
					CommonTypeArgs[NumCommonTypeArgs++] = Arguments[i];
				}
			}
			if (FValueRef ErrorValue = Emitter.GetCommonType(TConstArrayView<FValueRef>(CommonTypeArgs, NumCommonTypeArgs), ArgumentsCommonType))
			{
				return ErrorValue;
			}
		}

		EScalarKind ArgumentsCommonScalarKind = EScalarKind::Boolean;
		if (bRequiresArgumentsCommonScalarKind)
		{
			for (int32 i = 0; Arguments[i]; ++i)
			{
				ArgumentsCommonScalarKind = (EScalarKind)FMath::Max((int)ArgumentsCommonScalarKind, (int)Arguments[i]->Type.GetPrimitive().ScalarKind);
			}
		}

		// Cast every argument with the `CastToCommon` to the common type, if necessary.
		for (int32 i = 0; Arguments[i]; ++i)
		{
			EOperatorParameterFlags Filter = Signature->ParameterFlags[i];
			if (Filter & OPF_CastToCommonScalarKind)
			{
				Arguments[i] = Emitter.CastToScalarKind(Arguments[i], ArgumentsCommonScalarKind);
			}
			else if (Filter & OPF_CastToCommonType)
			{
				check(bRequiresArgumentsCommonType);

				if (Filter & OPF_CheckNoZeroPadding)
				{
					int32 const ArgCols = Arguments[i]->Type.GetPrimitive().NumColumns;
					int32 const TargetCols = ArgumentsCommonType.GetPrimitive().NumColumns;
					if (ArgCols != 1 && ArgCols < TargetCols)
					{
						Arguments[i] = Emitter.Errorf(Arguments[i], TEXT("Argument must be a scalar or have at least %d components (got %d)."), TargetCols, ArgCols);
						WriteBackArguments();
						return Arguments[i];
					}
				}

				// Lerp doesn't accept double for its third input, so we need to check if double is allowed per input when casting to the common type.
				FType ToType = (!(Filter & OPF_AllowDouble) && ArgumentsCommonType.IsDouble())
					? ArgumentsCommonType.GetPrimitive().ToScalarKind(EScalarKind::Float)
					: ArgumentsCommonType;

				Arguments[i] = Emitter.Cast(Arguments[i], ToType);
			}
		}
	}
	
	if (Arguments[0].IsPoison() || Arguments[1].IsPoison() || Arguments[2].IsPoison())
	{
		WriteBackArguments();
		return Emitter.Check(Arguments[0], Arguments[1], Arguments[2]);
	}

	// Checked after the casts, which can zero-pad the divisor. The Compatibility profile clamps zero divisors instead, like near-zero ones.
	if (ValidationFlags & OVF_ValidateConstantValues)
	{
		for (int32 i = 0; Arguments[i]; ++i)
		{
			if ((Signature->ParameterFlags[i] & OPF_CheckIsNonZeroDivisor) && HasExactlyZeroConstantComponent(Arguments[i]))
			{
				Arguments[i] = Emitter.Errorf(Arguments[i], TEXT("Division by zero."));
				WriteBackArguments();
				return Arguments[i];
			}
		}
	}

	// Arguments might have changed, update the references.
	A = Arguments[0];
	B = Arguments[1];
	C = Arguments[2];

	// Finally, determine operator result type.
	const FPrimitive& FirstArgumentPrimitiveType = Arguments[0]->Type.GetPrimitive();
	switch (Signature->Result)
	{
		case OR_Unknown:
			UE_MIR_UNREACHABLE(); // missing operator signature declaration

		case OR_FirstArgumentType:
			// Some operators accept LWC as input, but always output non-LWC (examples: modulo, sign, sine, cosine, saturate, frac). Anything that may output LWC should use OR_FirstArgumentTypeLWC.
			OutResultType = FirstArgumentPrimitiveType.IsDouble() ? FirstArgumentPrimitiveType.ToScalarKind(EScalarKind::Float) : Arguments[0]->Type;
			return {};

		case OR_FirstArgumentTypeAllowDouble:
			OutResultType = Arguments[0]->Type;
			return {};

		case OR_BooleanWithFirstArgumentDimensions:
			OutResultType = FType::MakePrimitive(EScalarKind::Boolean, FirstArgumentPrimitiveType.NumRows, FirstArgumentPrimitiveType.NumColumns);
			return {};

 		case OR_FirstArgumentTypeToScalarLWC:
			OutResultType = FirstArgumentPrimitiveType.ToScalar();
			return {};

		case OR_SecondArgumentType:
			OutResultType = B->Type;
			return {};

		case OR_MatrixMultiplyResult:
		{
			FType SecondArgumentType = Arguments[1]->Type;

			FPrimitive LhsPrimitiveType = FirstArgumentType.GetPrimitive();
			FPrimitive RhsPrimitiveType = SecondArgumentType.GetPrimitive();

			int32 RhsRows = RhsPrimitiveType.NumRows;
			int32 RhsColumns = RhsPrimitiveType.NumColumns;
			int32 OutputRows = LhsPrimitiveType.NumRows;
			int32 OutputColumns = RhsPrimitiveType.NumColumns;

			// When multiplying matrix * vector, we reinterpret the input as a column vector (NumColumns == 1), even though by default our vectors are row vectors.
			// And the output is reinterpreted back as a row vector.
			if (SecondArgumentType.IsVector())
			{
				RhsRows = RhsPrimitiveType.NumColumns;
				RhsColumns = 1;
				OutputRows = 1;
				OutputColumns = LhsPrimitiveType.NumRows;
			}

			if (FirstArgumentType.GetPrimitive().NumColumns != RhsRows)
			{
				return Emitter.Errorf({}, TEXT("Cannot matrix multiply a '%s' with a '%s'."), *FirstArgumentType.GetSpelling(), *SecondArgumentType.GetSpelling());
			}

			OutResultType = FType::MakePrimitive(LhsPrimitiveType.ScalarKind, OutputRows, OutputColumns);
			return {};
		}
	}

	UE_MIR_UNREACHABLE();
}

// Whether the operand types allow the operator to be evaluated uniformly.  Only float math is allowed for now -- other types need casting
// logic, but it's low priority, given that 99.9% of uniform math is purely float.  There is currently no user facing integer parameter
// type, and math on doubles is rarely uniform, because interesting double typed values (such as camera, world, or object position) are
// all non-uniform.  Bools are also allowed where predicates are consumed:  logical ops, select conditions and values, and equality tests.
static bool HasUniformOperandTypes(const FOperator& Proto)
{
	auto IsFloatScalarOrVector = [](const FValue* Arg) { return Arg->Type.IsFloat() && (Arg->Type.IsScalar() || Arg->Type.IsVector()); };
	auto IsBoolScalarOrVector = [](const FValue* Arg) { return Arg->Type.IsBoolean() && (Arg->Type.IsScalar() || Arg->Type.IsVector()); };

	switch (Proto.Op)
	{
		case UO_Not:
			return IsBoolScalarOrVector(Proto.AArg);

		case BO_And:
		case BO_Or:
			return IsBoolScalarOrVector(Proto.AArg) && IsBoolScalarOrVector(Proto.BArg);

		case BO_Equals:
		case BO_NotEquals:
			return (IsFloatScalarOrVector(Proto.AArg) && IsFloatScalarOrVector(Proto.BArg)) || (IsBoolScalarOrVector(Proto.AArg) && IsBoolScalarOrVector(Proto.BArg));

		case BO_GreaterThan:
		case BO_GreaterThanOrEquals:
		case BO_LessThan:
		case BO_LessThanOrEquals:
			return IsFloatScalarOrVector(Proto.AArg) && IsFloatScalarOrVector(Proto.BArg);

		case TO_Select:
			return IsBoolScalarOrVector(Proto.AArg) &&
				((IsFloatScalarOrVector(Proto.BArg) && IsFloatScalarOrVector(Proto.CArg)) || (IsBoolScalarOrVector(Proto.BArg) && IsBoolScalarOrVector(Proto.CArg)));

		default:
			return Proto.AArg->Type.IsFloat() && (!Proto.BArg || Proto.BArg->Type.IsFloat());
	}
}

// Whether the operator is never a uniform expression in the legacy translator (see EValueFlags::NonLegacyUniform).
static bool IsNonLegacyUniformOperator(EOperator Op)
{
	return IsComparisonOperator(Op) || Op == UO_Not || Op == BO_And || Op == BO_Or || Op == TO_Select;
}

// Conditionally mark the given operator as uniform if it's supported in preshaders and all operands are uniform.
static void MarkUniformIfSupportedPreshaderOperator(FOperator& Proto)
{
	if (!CVarAllowPreshaderOperators.GetValueOnAnyThread() || !GetOperatorSignature(Proto.Op)->Uniform)
	{
		return;
	}
	if (!HasUniformOperandTypes(Proto))
	{
		return;
	}

	// All operands must be uniform for the operator result to be uniform.
	if (!Proto.AArg->HasFlags(EValueFlags::Uniform))
	{
		return;
	}
	if (Proto.BArg && !Proto.BArg->HasFlags(EValueFlags::Uniform))
	{
		return;
	}
	if (Proto.CArg && !Proto.CArg->HasFlags(EValueFlags::Uniform))
	{
		return;
	}

	Proto.SetFlags(EValueFlags::Uniform);

	if (IsNonLegacyUniformOperator(Proto.Op) ||
		Proto.AArg->HasFlags(EValueFlags::NonLegacyUniform) ||
		(Proto.BArg && Proto.BArg->HasFlags(EValueFlags::NonLegacyUniform)) ||
		(Proto.CArg && Proto.CArg->HasFlags(EValueFlags::NonLegacyUniform)))
	{
		Proto.SetFlags(EValueFlags::NonLegacyUniform);
	}
}

static void MarkClampDivisorIfNeeded(const FEmitter& Emitter, FOperator& Proto)
{
	if (ClampsDivisor(Emitter, Proto.Op))
	{
		Proto.SetFlags(EValueFlags::ClampDivisor);
	}
}

// Returns whether the operator supports componentwise application. In other words, if the following is true:
// 	op(v, w) == [op(v_0, w_0), ..., op(v_n, w_n)]
static bool IsComponentwiseOperator(EOperator Op)
{
	switch (Op)
	{
		case UO_Length:
		case UO_Normalize:
		case UO_Transpose:
		case BO_Cross:
		case BO_Distance:
		case BO_Dot:
		case BO_MatrixMultiply:
			return false;
		default:
			return true;
	}
}

// Tries to fold the operator by applying the operator componentwise on arguments components.
// If a value is returned, it will be a composite with some component folded to a constant. If some argument
// isn't a composite, or all arguments components are non-constant, the folding will not be carried out.
// If no folding is carried out, this function simply returns nullptr.
static FValue* TryFoldComponentwiseOperator(FEmitter& Emitter, EOperator Op, FValue* A, FValue* B, FValue* C, FType ResultType)
{
	// If all inputs are composites with identical components, generate an operator for a single underlying component,
	// then cast the result to the desired output type.  This is a significant advantage for math that ends up as a
	// preshader, as it takes extra memory and work to repeat identical math for several components, which a shader
	// compiler would optimize out.  If the scalarization proceeds far enough (all the way to a PreshaderOut), then
	// trivial tail swizzle optimization will eliminate the composite entirely, and also allow the shader compiler to
	// further optimize the HLSL.
	// 
	// In sample materials, this optimization is required to achieve results on par with the legacy translator, which
	// tends to be less strict in terms of promoting types, inadvertently keeping math as scalar for a longer period
	// of time.  One major example is material function boundaries, where MIR upgrades scalar inputs to vectors, while
	// the legacy translator lets them flow through as scalars.
	//
	if (!ResultType.IsScalar() &&
		A->IsSplat() &&
		(IsUnaryOperator(Op) || (IsBinaryOperator(Op) && B->IsSplat())))
	{
		FValueRef SingleComponentResult = Emitter.Operator(Op, A->As<FComposite>()->GetComponents()[0], B ? B->As<FComposite>()->GetComponents()[0] : nullptr, nullptr);

		FValueRef VectorResult = Emitter.Cast(SingleComponentResult, ResultType);

		// Record the scalarized version of the operator as the source of precision insights, so the editor attributes the operand
		// wires to the precision the scalar operator ends up actually running at.  Editor-only bookkeeping, with no effect on the
		// emitted value.  Without this notification, the fallback behavior of defaulting insights to consumer precision will apply,
		// causing artifacts like material output precision incorrectly leaking onto the operator feeding it as well.
		FEmitter::FPrivate::NotifyOperatorScalarized(Emitter, VectorResult, SingleComponentResult);

		return VectorResult;
	}

	// The components of an argument that is neither a composite nor a constant are subscripts. No per-component rule folds
	// on those alone: each needs a constant, or arguments that are equal, which TrySimplifyOperator already caught on the
	// whole arguments, or an inner operator. So when no argument has components to look at, nothing folds: return before
	// emitting subscripts that would stay unused.
	auto HasFoldableComponents = [](const FValue* Value)
	{
		return Value && (Value->As<FComposite>() || Value->As<FConstant>());
	};
	if (!HasFoldableComponents(A) && !HasFoldableComponents(B) && !HasFoldableComponents(C))
	{
		return {};
	}

	// Check that at least one component of the resulting composite value would folded.
	// If all components of resulting composite value are not folded, then instead of emitting
	// an individual operator instruction for each component, simply emit a single binary operator
	// instruction applied between lhs and rhs as a whole. (v1 + v2 rather than float2(v1.x + v2.x, v1.y + v2.y)
	bool bSomeResultComponentWasFolded = false;
	bool bResultIsIdenticalToA = true;
	bool bResultIsIdenticalToB = true;
	bool bResultIsIdenticalToC = true;

	// Allocate the temporary array to store the folded component results
	TTemporaryArray<FValue*> TempResultComponents{ ResultType.GetPrimitive().NumComponents() };

	// Per-component folding produces scalar results.
	const FType ScalarResultType = ResultType.GetPrimitive().ToScalar();

	for (int32 i = 0; i < TempResultComponents.Num(); ++i)
	{
		// Extract the arguments individual components
		FValue* AComponent = Emitter.Subscript(A, i);
		FValue* BComponent = B ? Emitter.Subscript(B, i).Value : nullptr;
		FValue* CComponent = C ? Emitter.Subscript(C, i).Value : nullptr;

		// Try folding the operation, it may return null
		FValue* ResultComponent = TryFoldOperatorScalar(Emitter, Op, AComponent, BComponent, CComponent, ScalarResultType);

		// Fold output should always match the declared per-component type.
		ResultComponent = Emitter.Cast(ResultComponent, ScalarResultType);

		// Update the flags
		bSomeResultComponentWasFolded |= (bool)ResultComponent;
		bResultIsIdenticalToA &= ResultComponent && ResultComponent->Equals(AComponent);
		bResultIsIdenticalToB &= BComponent && ResultComponent && ResultComponent->Equals(BComponent);
		bResultIsIdenticalToC &= CComponent && ResultComponent && ResultComponent->Equals(CComponent);

		// Cache the results
		TempResultComponents[i] = ResultComponent;
	}

	// If result is identical to either lhs or rhs, simply return it
	if (bResultIsIdenticalToA)
	{
		return A;
	}
	else if (bResultIsIdenticalToB)
	{
		return B;
	}
	else if (bResultIsIdenticalToC)
	{
		return C;
	}

	// If some component was folded (it is either constant or the operation was a NOP), it is worth
	// build the operation as a separate operation for each component, that is like
	//    float2(a.x + b.x, a.y + b.y)
	// rather than
	//    a + b
	// so that we retain as much compile-time information as possible.
	if (bSomeResultComponentWasFolded)
	{
		// If result type is scalar, simply return the single folded result (instead of creating a composite value)
		if (ResultType.GetPrimitive().IsScalar())
		{
			check(TempResultComponents[0]);
			return TempResultComponents[0];
		}

		// Make the new composite value
		FComposite* Result = MakeCompositePrototype(Emitter, ResultType, TempResultComponents.Num());

		// Fetch the components array from the result composite
		TArrayView<FValue*> ResultComponents = Result->GetMutableComponents();

		// Also cache the type of a single component
		FType ComponentType = ResultType.GetPrimitive().ToScalar();

		// Create the operator instruction for each component pair
		for (int32 i = 0; i < TempResultComponents.Num(); ++i)
		{
			// Reuse cached result if possible
			ResultComponents[i] = TempResultComponents[i];

			// Otherwise emit the binary operation between the two components (this will create a new instruction)
			if (!ResultComponents[i])
			{
				FOperator Proto = MakePrototype<FOperator>(ComponentType);
				Proto.Op = Op;
				Proto.AArg = Emitter.Subscript(A, i);
				Proto.BArg = B ? Emitter.Subscript(B, i).Value : nullptr;
				Proto.CArg = C ? Emitter.Subscript(C, i).Value : nullptr;

				MarkUniformIfSupportedPreshaderOperator(Proto);
				MarkClampDivisorIfNeeded(Emitter, Proto);

				ResultComponents[i] = EmitPrototype(Emitter, Proto);
			}
		}

		return EmitPrototype(Emitter, *Result);
	}

	return {};
}

// If V is a composite and all its components are constants, it unpacks the components into OutComponents and returns true.
// If this is not possible for any reason, it returns false.
static bool TryUnpackConstantScalarOrVector(FValue* V, TArrayView<FConstant*> OutComponents, int32& OutNumComponents)
{
	// V not specified? Or not a scalar/vector?
	FComposite* Composite = As<FComposite>(V);
	if (!Composite || V->Type.AsPrimitive()->IsMatrix())
	{
		return false;
	}

	TConstArrayView<FValue*> Components = Composite->GetComponents();
	for (int32 i = 0; i < Components.Num(); ++i)
	{
		OutComponents[i] = As<FConstant>(Components[i]);
		if (!OutComponents[i])
		{
			return false;
		}
	}

	OutNumComponents = Components.Num();
	return true;
}

// Computes the dot product on two arrays of constant float components.
static TFloat ConstantDotFloat(TArrayView<FConstant*> AComponents, TArrayView<FConstant*> BComponents, int32 NumComponents)
{
	float Result = 0.0f;
	for (int32 i = 0; i < NumComponents; ++i)
	{
		Result += AComponents[i]->Float * BComponents[i]->Float;
	}
	return Result;
}

static MIR::TDouble ConstantDotDouble(TArrayView<FConstant*> AComponents, TArrayView<FConstant*> BComponents, int32 NumComponents)
{
	double Result = 0.0;
	for (int32 i = 0; i < NumComponents; ++i)
	{
		Result += AComponents[i]->Double * BComponents[i]->Double;
	}
	return Result;
}

// Tries to fold the operator, that is to evaluate its result now at translation time if its arguments are constant.
// If the operator could not be folded in any way, it returns nullptr.
static FValueRef TryFoldOperator(FEmitter& Emitter, EOperator Op, FValueRef A, FValueRef B, FValueRef C, FType ResultType)
{
	// First, try to simplify the operator.
	if (FValueRef Simplified = TrySimplifyOperator(Emitter, Op, A, B, C, ResultType))
	{
		return Simplified;
	}

	FConstant* AComponents[4];
	int32      ANumComponents;
	
	// CASE 1: Some operations like Length, Dot and Cross are not defined on individual scalar components.
	// For instance length(V) is not the same as [length(V.x), ..., length(V.z)]. These operations
	// folding is handled here as special cases.
	// First, try to unpack the first argument to an array of constants.
	if (TryUnpackConstantScalarOrVector(A, AComponents, ANumComponents))
	{
		FConstant* BComponents[4];
		int32      BNumComponents;
	
		if (Op == UO_Length)
		{
			if (ResultType.GetPrimitive().IsFloat())
			{
				float Result = FMath::Sqrt(ConstantDotFloat(AComponents, AComponents, ANumComponents));
				return Emitter.ConstantFloat(Result);
			}
			else if (ResultType.GetPrimitive().IsDouble())
			{
				double Result = FMath::Sqrt(ConstantDotDouble(AComponents, AComponents, ANumComponents));
				return Emitter.ConstantDouble(Result);
			}
			else
			{
				UE_MIR_UNREACHABLE();
			}
		}
		else if (Op == UO_Normalize)
		{
			// Uniform (CPU side) normalize evaluation is safe, clamping the magnitude squared at epsilon squared.
			// The clamp is left out on the GPU side, for performance.
			if (A->Type.GetPrimitive().IsDouble())
			{
				const double InverseMagnitude = FMath::InvSqrt(FMath::Max(ConstantDotDouble(AComponents, AComponents, ANumComponents), UE_DOUBLE_DELTA * UE_DOUBLE_DELTA));
				switch (ANumComponents)
				{
					case 1: return Emitter.ConstantFloat((float)(AComponents[0]->Double * InverseMagnitude));
					case 2: return Emitter.ConstantFloat2(FVector2f((float)(AComponents[0]->Double * InverseMagnitude), (float)(AComponents[1]->Double * InverseMagnitude)));
					case 3: return Emitter.ConstantFloat3(FVector3f((float)(AComponents[0]->Double * InverseMagnitude), (float)(AComponents[1]->Double * InverseMagnitude), (float)(AComponents[2]->Double * InverseMagnitude)));
					case 4: return Emitter.ConstantFloat4(FVector4f((float)(AComponents[0]->Double * InverseMagnitude), (float)(AComponents[1]->Double * InverseMagnitude), (float)(AComponents[2]->Double * InverseMagnitude), (float)(AComponents[3]->Double * InverseMagnitude)));
					default: UE_MIR_UNREACHABLE();
				}
			}
			else
			{
				const float InverseMagnitude = FMath::InvSqrt(FMath::Max(ConstantDotFloat(AComponents, AComponents, ANumComponents), UE_DELTA * UE_DELTA));
				switch (ANumComponents)
				{
					case 1: return Emitter.ConstantFloat(AComponents[0]->Float * InverseMagnitude);
					case 2: return Emitter.ConstantFloat2(FVector2f(AComponents[0]->Float, AComponents[1]->Float) * InverseMagnitude);
					case 3: return Emitter.ConstantFloat3(FVector3f(AComponents[0]->Float, AComponents[1]->Float, AComponents[2]->Float) * InverseMagnitude);
					case 4: return Emitter.ConstantFloat4(FVector4f(AComponents[0]->Float, AComponents[1]->Float, AComponents[2]->Float, AComponents[3]->Float) * InverseMagnitude);
					default: UE_MIR_UNREACHABLE();
				}
			}
		}
		else if ((Op == BO_Dot || Op == BO_Cross) && TryUnpackConstantScalarOrVector(B, BComponents, BNumComponents))
		{
			// Verified before the operation is folded, here as a safety check.
			check(ANumComponents == BNumComponents);

			if (Op == BO_Dot)
			{
				if (ResultType.GetPrimitive().IsFloat())
				{
					float Result = ConstantDotFloat(AComponents, BComponents, ANumComponents);
					return Emitter.ConstantFloat(Result);
				}
				else if (ResultType.GetPrimitive().IsDouble())
				{
					double Result = ConstantDotDouble(AComponents, BComponents, ANumComponents);
					return Emitter.ConstantDouble(Result);
				}
				else
				{
					UE_MIR_UNREACHABLE();
				}
			}
			else
			{
				check(Op == BO_Cross);
				if (ResultType.GetPrimitive().IsFloat())
				{
					FVector3f AVector{ AComponents[0]->Float, AComponents[1]->Float, AComponents[2]->Float };
					FVector3f BVector{ BComponents[0]->Float, BComponents[1]->Float, BComponents[2]->Float };
					FVector3f Result = AVector.Cross(BVector);
					return Emitter.ConstantFloat3(Result);
				}
				else if (ResultType.GetPrimitive().IsDouble())
				{
					UE_MIR_TODO();
				}
				else
				{
					UE_MIR_UNREACHABLE();
				}
			}
		}
	}

	// CASE 2: If the operation supports componentwise application, try folding the operator componentwise.
	if (IsComponentwiseOperator(Op))
	{
		return TryFoldComponentwiseOperator(Emitter, Op, A, B, C, ResultType);
	}

	// No folding was possible, simply return null to indicate this.
	return {};
}

// UI prevents connecting an aggregate value (e.g. FMaterialAttributes) to an operator input, but legacy content has that pattern.
// The legacy translator compiles such a value as the slot of whichever material attribute is being compiled, so the operator
// result differs per attribute. Mirror that by applying the operator to each attribute of the first aggregate argument and
// returning a value of that aggregate. The consumer then selects the attribute it needs. Other arguments are broadcast to every
// attribute. Attributes whose type the operator rejects hold a deferred error, reported only if a consumer reads them.
// Null attributes stay null.
static TOptional<FValueRef> TryLiftOperatorOverAggregate(FEmitter& Emitter, EOperator Op, FValueRef A, FValueRef B, FValueRef C)
{
	const FAggregate* LiftedAggregate = nullptr;
	for (FValueRef Argument : { A, B, C })
	{
		LiftedAggregate = Argument ? Argument->Type.AsAggregate() : nullptr;
		if (LiftedAggregate)
		{
			break;
		}
	}
	if (!LiftedAggregate)
	{
		return {};
	}

	auto GetAttribute = [&Emitter, LiftedAggregate](FValueRef Value, int32 Index)
	{
		return (Value && Value->Type.AsAggregate() == LiftedAggregate) ? Emitter.Subscript(Value, Index) : Value;
	};

	TTemporaryArray<FValueRef> AttributeValues{ LiftedAggregate->Attributes.Num() };
	for (int32 Index = 0; Index < AttributeValues.Num(); ++Index)
	{
		AttributeValues[Index] = Emitter.Operator(Op, GetAttribute(A, Index), GetAttribute(B, Index), GetAttribute(C, Index));
	}
	return Emitter.Aggregate(LiftedAggregate, {}, AttributeValues);
}

// Returns null after patching the arguments in place, a poison value on error, or the operator result when legacy short-circuits it.
static FValueRef PatchOperatorArgumentsForCompatibilityProfile(FEmitter& Emitter, EOperator Op, FValueRef& A, FValueRef& B, FValueRef& C)
{
	// Leave non-primitive arguments to the normal validator.
	if (!A->Type.IsPrimitive() || (B && !B->Type.IsPrimitive()) || (C && !C->Type.IsPrimitive()))
	{
		return {};
	}

	switch (Op)
	{
		case BO_Min:
		case BO_Max:
		case TO_Clamp:
		{
			// Check before casting so coercion does not hide invalid arithmetic inputs.
			A = Emitter.CheckIsArithmetic(A);
			B = Emitter.CheckIsArithmetic(B);
			if (C)
			{
				C = Emitter.CheckIsArithmetic(C);
			}
			if (FValueRef ErrorValue = Emitter.Check(A, B, C))
			{
				return ErrorValue;
			}

			// Keep both clamp bounds non-LWC when the validator must demote the input.
			FType ArgumentType = (Op == TO_Clamp && A->Type.IsDouble() && !B->Type.IsDouble() && !C->Type.IsDouble()) ? A->Type.GetPrimitive().ToScalarKind(EScalarKind::Float) : A->Type;

			// Legacy uniform Min/Max retain A's type; the default non-uniform path promotes to LWC.
			// Legacy never makes comparisons, logical ops or selects uniform, so values derived from them must not count here.
			const bool bBothArgumentsUniform = IsLegacyUniform(A) && IsLegacyUniform(B);
			if ((Op == BO_Min || Op == BO_Max) && !bBothArgumentsUniform && B->Type.IsDouble())
			{
				ArgumentType = ArgumentType.GetPrimitive().ToScalarKind(EScalarKind::Double);
			}

			B = Emitter.Cast(B, ArgumentType);
			if (C)
			{
				C = Emitter.Cast(C, ArgumentType);
			}
			break;
		}

		case TO_Lerp:
		{
			// Legacy returns the selected endpoint before casting it to the common type, so e.g. lerp(float3, float, 1) stays a scalar.
			if (C->Type.IsFloat() && C->IsConstant())
			{
				const FType CommonType = Emitter.TryGetCommonType(A->Type, B->Type);
				if (!CommonType.IsPoison())
				{
					const FType AlphaType = CommonType.IsDouble() ? CommonType.GetPrimitive().ToScalarKind(EScalarKind::Float) : CommonType;
					const FValueRef Alpha = (C->Type == AlphaType) ? C : Emitter.CastToScalar(C);
					if (Alpha->AreAllExactlyZero())
					{
						return A.AsPassthrough();
					}
					if (Alpha->AreAllExactlyOne())
					{
						return B.AsPassthrough();
					}
				}
			}

			if (!A->Type.IsAnyFloat())
			{
				A = Emitter.CastToFloatKind(A);
			}
			B = Emitter.CheckIsArithmetic(B);
			if (!C->Type.IsAnyFloat() || C->Type.IsDouble())
			{
				C = Emitter.CastToFloatKind(C);
			}
			if (FValueRef ErrorValue = Emitter.Check(A, B, C))
			{
				return ErrorValue;
			}

			FType ResultType;
			if (FValueRef ErrorValue = Emitter.GetCommonType(A->Type, B->Type, ResultType))
			{
				return ErrorValue;
			}

			// Alpha cannot widen the endpoints and uses its first component on a type mismatch.
			FType AlphaType = ResultType.IsDouble() ? ResultType.GetPrimitive().ToScalarKind(EScalarKind::Float) : ResultType;
			if (C->Type != AlphaType)
			{
				C = Emitter.CastToScalar(C);
			}
			C = Emitter.Cast(C, AlphaType);
			break;
		}

		case BO_Dot:
			// Legacy broadcasts a scalar first operand rather than truncating the second.
			if (A->Type.IsScalar() && B->Type.IsVector())
			{
				A = Emitter.Cast(A, B->Type.GetPrimitive().ToScalarKind(A->Type.GetPrimitive().ScalarKind));
			}
			break;

		case BO_Cross:
			// Legacy permits float4 truncation and scalar promotion to float3.
			if ((A->Type.IsVector() && A->Type.GetPrimitive().NumComponents() == 4) || (A->Type.IsScalar() && B->Type.IsVector() && B->Type.GetPrimitive().NumComponents() >= 3))
			{
				A = Emitter.CastToVector(A, 3);
			}
			break;

		case BO_ATan2:
		case BO_ATan2Fast:
			// Legacy uniform atan2 evaluates only the first component of each input.
			// Legacy never makes comparisons, logical ops or selects uniform, so values derived from them must not count here.
			if (IsLegacyUniform(A) && IsLegacyUniform(B) && (A->Type.IsScalar() || A->Type.IsVector()) && (B->Type.IsScalar() || B->Type.IsVector()))
			{
				A = Emitter.CastToScalar(A);
				B = Emitter.CastToScalar(B);
			}
			break;

		default:
			break;
	}

	return Emitter.Check(A, B, C);
}

FValueRef FEmitter::Operator(EOperator Op, FValueRef A, FValueRef B, FValueRef C)
{
	// Transpose is a translation-time operation only that never creates a runtime Operator instruction.
	if (Op == UO_Transpose)
	{
		return Transpose(A);
	}

	// A is always required. B is required for binary/ternary operators. C is required for ternary operators.
	if (IsAnyNull(A) || (IsBinaryOperator(Op) && IsAnyNull(B)) || (IsTernaryOperator(Op) && IsAnyNull(B, C)))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(A, B, C))
	{
		return ErrorValue;
	}

	// Push a StageSwitch up through the operator so each recursive Operator call operates on
	// primitive arms. Non-switch args are shared across the per-stage calls.
	if (TOptional<FValueRef> PushedUp = TryHoistStageSwitch(*this, [this, Op](FValueRef AStage, FValueRef BStage, FValueRef CStage)
		{
			return Operator(Op, AStage, BStage, CStage);
		}, A, B, C))
	{
		return *PushedUp;
	}

	// We need to check that all arguments are double precision before the call to ValidateOperatorAndGetResultType, as that may cast the inputs, changing them.
	const bool bSubtractOperandsWereBothDouble = (Op == BO_Subtract) && B && A->Type.IsDouble() && B->Type.IsDouble();

	if (IsCompatibilityMode())
	{
		if (TOptional<FValueRef> Lifted = TryLiftOperatorOverAggregate(*this, Op, A, B, C))
		{
			return *Lifted;
		}

		if (FValueRef PatchedValue = PatchOperatorArgumentsForCompatibilityProfile(*this, Op, A, B, C))
		{
			return PatchedValue.IsPoison() ? Check(PatchedValue, A, B, C) : PatchedValue;
		}
	}

	// Legacy does not validate constant values.
	const EOperatorValidationFlags ValidationFlags = IsCompatibilityMode() ? OVF_None : OVF_ValidateConstantValues;

	// Validate the operation and retrieve the result type; flow the validation error out on failure.
	FType ResultType;
	if (FValueRef ErrorValue = ValidateOperatorAndGetResultType(*this, Op, A, B, C, ResultType, ValidationFlags))
	{
		return Check(ErrorValue, A, B, C);
	}

	FValueRef Result;

	// Try folding the operator first.
	if (FValueRef FoldedValue = TryFoldOperator(*this, Op, A, B, C, ResultType))
	{
		Result = FoldedValue;
	}
	else
	{
		// Otherwise, we must emit a new instruction that executes the operator.
		FOperator Proto = MakePrototype<FOperator>(ResultType);
		Proto.Op = Op;
		Proto.AArg = A;
		Proto.BArg = B;
		Proto.CArg = C;

		MarkUniformIfSupportedPreshaderOperator(Proto);
		MarkClampDivisorIfNeeded(*this, Proto);

		Result = EmitPrototype(*this, Proto);
	}

	// Subtract has a special case option to automatically truncate when subtracting two double-precision inputs from each other, assuming this is a
	// transition from double-precision space to relative space, and no longer needs to be double-precision.
	// The cheap test first: reading the mode reads a console variable.
	if (bSubtractOperandsWereBothDouble && UE::MaterialBuild::GetLWCTruncateMode() == 2)
	{
		Result = CastToFloatKind(Result);
	}

	return Result;
} 

// Build and emit the FBranch instruction with no further transformations.
static FValueRef EmitBranchRaw(FEmitter& Em, FValueRef Condition, FValueRef True, FValueRef False)
{
	if (!True->Type.IsStorable())
	{
		return Em.Errorf(TEXT("Dynamic branches cannot select values of type '%s'."), *True->Type.GetSpelling());
	}

	FBranch Proto = MakePrototype<FBranch>(True->Type);
	Proto.ConditionArg = Condition;
	Proto.TrueArg = True;
	Proto.FalseArg = False;
	return EmitPrototype(Em, Proto);
}

// Decomposes an aggregate or tuple into a temporary composite holding one subscript per component.
static FComposite const* DecomposeCompoundValue(FEmitter& Em, FValueRef Value, int32 NumComponents)
{
	FComposite* Composite = MakeCompositePrototype(Em, Value->Type, NumComponents);
	TArrayView<FValue*> Components = Composite->GetMutableComponents();
	for (int32 i = 0; i < NumComponents; ++i)
	{
		Components[i] = Em.Subscript(Value, i);
	}
	return Composite;
}

// Branches over aggregates and tuples are emitted per component rather than over the whole value.
// Components that are identical across arms (pointer-equal due to deduplication) are extracted directly and skip the branch entirely.
// Components of attributes flagged EAggregateAttributeFlags::BranchSeparately get a branch of their own.
// Everything else is fused into a single branch so the arms keep sharing their blocks.
// Since branch instruction emission is deferred, it is skipped when nothing differs.
static FValueRef TryCollapseCompoundBranchComponents(FEmitter& Em, FValueRef Condition, FValueRef True, FValueRef False)
{
	const FType Type = True->Type;

	// Only aggregates and tuples have per-component values worth collapsing across arms.
	if (!Type.IsCompound())
	{
		return {};
	}

	const FAggregate* Aggregate = Type.AsAggregate();
	const int32 NumComponents = Type.GetNumComponents();
	auto IsBranchedSeparately = [Aggregate](int32 Index)
	{
		return Aggregate && Aggregate->HasAttributeFlags(Index, EAggregateAttributeFlags::BranchSeparately);
	};
	const bool bHasSeparatelyBranchedAttributes = Aggregate && Algo::AnyOf(Aggregate->Attributes, [](const FAggregateAttribute& Attribute)
	{
		return EnumHasAnyFlags(Attribute.Flags, EAggregateAttributeFlags::BranchSeparately);
	});

	// The per-component comparison needs both arms as composites. Arms that are not (e.g. an aggregate-typed extern)
	// are decomposed anyway when some attribute branches separately, since that peel must apply to every such branch.
	const MIR::FComposite* TrueAsComposite = True->As<MIR::FComposite>();
	const MIR::FComposite* FalseAsComposite = False->As<MIR::FComposite>();
	if (!TrueAsComposite || !FalseAsComposite)
	{
		if (!bHasSeparatelyBranchedAttributes)
		{
			return {};
		}
		TrueAsComposite = TrueAsComposite ? TrueAsComposite : DecomposeCompoundValue(Em, True, NumComponents);
		FalseAsComposite = FalseAsComposite ? FalseAsComposite : DecomposeCompoundValue(Em, False, NumComponents);
	}

	TConstArrayView<FValue*> TrueComponents = TrueAsComposite->GetComponents();
	TConstArrayView<FValue*> FalseComponents = FalseAsComposite->GetComponents();
	check(TrueComponents.Num() == NumComponents && FalseComponents.Num() == NumComponents);

	// Unassigned Optional attributes stay null. One set in only one arm stays in the fused branch, where the analyzer
	// reports it, as the other arm leaves it uninitialized.
	auto IsPeeled = [&IsBranchedSeparately, TrueComponents, FalseComponents](int32 Index)
	{
		return IsBranchedSeparately(Index) && TrueComponents[Index] && FalseComponents[Index];
	};

	// First pass: classify each component. Nothing to do unless some component collapses or gets peeled.
	bool bHasCollapsed = false;
	bool bHasPeeled = false;
	bool bHasFused = false;
	for (int32 i = 0; i < NumComponents; ++i)
	{
		if (TrueComponents[i] == FalseComponents[i])
		{
			bHasCollapsed = true;
		}
		else if (IsPeeled(i))
		{
			bHasPeeled = true;
		}
		else
		{
			bHasFused = true;
		}
	}
	if (!bHasCollapsed && !bHasPeeled)
	{
		return {};
	}

	// Stripped composites for TrueArg/FalseArg: null out collapsed and peeled components so the
	// translator skips them, emitting only what is fused.
	FComposite* StrippedTrue = MakeCompositePrototype(Em, Type, NumComponents);
	FComposite* StrippedFalse = MakeCompositePrototype(Em, Type, NumComponents);
	TArrayView<FValue*> StrippedTrueComponents = StrippedTrue->GetMutableComponents();
	TArrayView<FValue*> StrippedFalseComponents = StrippedFalse->GetMutableComponents();

	// Result composite, populated with shared and peeled components now and fused components
	// (subscripted from the branch result) after the branch is emitted.
	FComposite* Result = MakeCompositePrototype(Em, Type, NumComponents);
	TArrayView<FValue*> ResultComponents = Result->GetMutableComponents();

	for (int32 i = 0; i < NumComponents; ++i)
	{
		if (TrueComponents[i] == FalseComponents[i])
		{
			ResultComponents[i] = TrueComponents[i];
		}
		else if (IsPeeled(i))
		{
			ResultComponents[i] = Em.Branch(Condition, TrueComponents[i], FalseComponents[i]);
		}
		else
		{
			StrippedTrueComponents[i] = TrueComponents[i];
			StrippedFalseComponents[i] = FalseComponents[i];
		}
	}

	if (bHasFused)
	{
		FValueRef StrippedTrueRef  = EmitPrototype(Em, *StrippedTrue);
		FValueRef StrippedFalseRef = EmitPrototype(Em, *StrippedFalse);
		FValue*   BranchResult     = EmitBranchRaw(Em, Condition, StrippedTrueRef, StrippedFalseRef);
		for (int32 i = 0; i < NumComponents; ++i)
		{
			if (StrippedTrueComponents[i] != nullptr || StrippedFalseComponents[i] != nullptr)
			{
				ResultComponents[i] = Em.Subscript(BranchResult, i);
			}
		}
	}

	return EmitPrototype(Em, *Result);
}

// Returns whether Value is a tuple composite whose elements are all constant and can be selected (select doesn't take matrices).
static bool IsTupleOfConstants(const FValue* Value)
{
	const FComposite* Composite = Value->As<FComposite>();
	return Composite && Composite->Type.AsTuple() && Algo::AllOf(Composite->GetComponents(), [](const FValue* Element)
	{
		return Element && Element->IsConstant() && !Element->Type.IsMatrix();
	});
}

// Try to fold or rewrite a branch into something cheaper. Returns an invalid FValueRef if no
// transformation applied, in which case the caller should emit the branch as-is.
static FValueRef TryTransformBranch(FEmitter& Em, FValueRef Condition, FValueRef True, FValueRef False)
{
	// Trivial case, both arms are the same, nothing to branch on.
	if (True == False)
	{
		return True;
	}

	// Constants don't require deferred evaluation inside scoped blocks. If so instead emit a lighter "select" instead.
	if (True->Type.IsPrimitive() && True->IsConstant() && False->IsConstant())
	{
		return Em.Select(Condition, True, False);
	}

	// Push a StageSwitch up through the branch so each stage only pulls in its relevant arg
	// subgraph. The non-switch arm (if any) is shared across all per-stage Branches, and the
	// condition is shared unchanged.
	if (TOptional<FValueRef> PushedUp = TryHoistStageSwitch(Em, [&Em, Condition](FValueRef StageTrue, FValueRef StageFalse)
		{
			return Em.Branch(Condition, StageTrue, StageFalse);
		}, True, False))
	{
		return *PushedUp;
	}

	// Tuples of constants select each element rather than branching, as constant primitives do.
	if (IsTupleOfConstants(True) && IsTupleOfConstants(False))
	{
		const int32 NumElements = True->Type.GetNumComponents();
		TTemporaryArray<FValueRef> Elements{ NumElements };
		for (int32 Index = 0; Index < NumElements; ++Index)
		{
			Elements[Index] = Em.Branch(Condition, Em.Subscript(True, Index), Em.Subscript(False, Index));
		}
		return Em.Tuple(Elements);
	}

	// Aggregate and tuple branches whose arms share components can drop the branch on the shared ones.
	if (FValueRef Result = TryCollapseCompoundBranchComponents(Em, Condition, True, False))
	{
		return Result;
	}

	return {};
}

static FValueRef EmitBranchImpl(FEmitter& Em, FValueRef Condition, FValueRef True, FValueRef False)
{
	if (FValueRef Result = TryTransformBranch(Em, Condition, True, False))
	{
		return Result;
	}
	return EmitBranchRaw(Em, Condition, True, False);
}

FValueRef FEmitter::Branch(FValueRef Condition, FValueRef True, FValueRef False)
{
	if (IsAnyNull(Condition, True, False))
	{
		return {};
	}

	// Condition must be of type bool
	Condition = Cast(Condition, FType::MakeBoolScalar());
	if (Condition.IsNullOrPoison())
	{
		return Condition;
	}

	// If the condition is a scalar constant, then simply evaluate the result now.
	if (const FConstant* ConstCondition = As<FConstant>(Condition))
	{
		return ConstCondition->Boolean ? True : False;
	}

	// If the condition is not static, make both true and false arguments have the same type,
	// by casting false argument into the true's type.
	FType CommonType;
	if (FValueRef ErrorValue = GetCommonType({ True, False }, CommonType))
	{
		return ErrorValue;
	}
	if (CommonType.IsPoison())
	{
		if (FValueRef ErrorValue = Check(True, False))
		{
			return ErrorValue;
		}
		return InvalidSentinel;
	}

	True = Cast(True, CommonType);
	False = Cast(False, CommonType);
	if (IsAnyNull(True, False))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(True, False))
	{
		return ErrorValue;
	}

	return EmitBranchImpl(*this, Condition, True, False);
}

FValueRef FEmitter::Switch(FValueRef InSelector, TConstArrayView<FValueRef> InCases, FValueRef InDefault, ESelectionControlHint InControlHint)
{
	if (IsAnyNull(InSelector, InDefault) || IsAnyNull(InCases))
	{
		return {};
	}

	// A stage switch among the operands is hoisted above the switch, as other operations do, so that each stage selects
	// among its own values, whose types may differ from the nominal type of the stage switch.
	bool bAnyStageSwitch = As<FStageSwitch>(InSelector) || As<FStageSwitch>(InDefault);
	for (int32 CaseIndex = 0; CaseIndex < InCases.Num() && !bAnyStageSwitch; ++CaseIndex)
	{
		bAnyStageSwitch = As<FStageSwitch>(InCases[CaseIndex]) != nullptr;
	}
	if (bAnyStageSwitch)
	{
		TStaticArray<FValueRef, NumStages> ValuesPerStage;
		TArray<FValueRef, TInlineAllocator<16>> StageCases;
		StageCases.SetNum(InCases.Num());
		FType ResultType = FType::MakePoison();
		bool bAllStagesSame = true;
		for (int32 Stage = 0; Stage < NumStages; ++Stage)
		{
			for (int32 CaseIndex = 0; CaseIndex < InCases.Num(); ++CaseIndex)
			{
				StageCases[CaseIndex] = InCases[CaseIndex].To(InCases[CaseIndex]->GetStageValue((EStage)Stage));
			}
			ValuesPerStage[Stage] = Switch(InSelector.To(InSelector->GetStageValue((EStage)Stage)), StageCases, InDefault.To(InDefault->GetStageValue((EStage)Stage)), InControlHint);
			bAllStagesSame &= ValuesPerStage[Stage].Value == ValuesPerStage[0].Value;
			if (ResultType.IsPoison() && ValuesPerStage[Stage].IsNotPoison())
			{
				ResultType = ValuesPerStage[Stage]->Type;
			}
		}
		return bAllStagesSame ? ValuesPerStage[0] : StageSwitch(ResultType, ValuesPerStage);
	}

	if (FValueRef ErrorValue = Check(InSelector))
	{
		return ErrorValue;
	}

	if (!InSelector->Type.IsScalar() || !InSelector->Type.IsInteger())
	{
		return Errorf(InSelector, TEXT("The selector of a switch must be an integer scalar, got '%s'."), *InSelector->Type.GetSpelling());
	}

	if (InCases.Num() > FSwitch::MaxNumCases)
	{
		return Errorf(TEXT("A switch cannot have more than %d cases, got %d."), FSwitch::MaxNumCases, InCases.Num());
	}

	// A selector known at translation time selects its value now, before the values are checked, as a constant branch
	// condition does: a value that is not selected can neither fail the switch nor change the type of its result. Any
	// value out of the cases selects the default.
	if (FConstant const* ConstantSelector = As<FConstant>(InSelector))
	{
		const TInteger CaseIndex = ConstantSelector->Integer;
		return CaseIndex >= 0 && CaseIndex < InCases.Num() ? InCases[int32(CaseIndex)] : InDefault;
	}

	// The default value, then one value per case, as the switch stores them after its selector.
	TArray<FValueRef, TInlineAllocator<16>> Arms;
	Arms.Reserve(1 + InCases.Num());
	Arms.Add(InDefault);
	Arms.Append(InCases);

	if (FValueRef ErrorValue = Check(TConstArrayView<FValueRef>(Arms)))
	{
		return ErrorValue;
	}

	FType CommonType;
	if (FValueRef ErrorValue = GetCommonType(Arms, CommonType))
	{
		return ErrorValue;
	}
	if (CommonType.IsPoison())
	{
		return InvalidSentinel;
	}

	for (FValueRef& Arm : Arms)
	{
		Arm = Cast(Arm, CommonType);
	}
	if (IsAnyNull(TConstArrayView<FValueRef>(Arms)))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(TConstArrayView<FValueRef>(Arms)))
	{
		return ErrorValue;
	}

	if (!CommonType.IsStorable())
	{
		return Errorf(TEXT("A switch cannot select values of type '%s'."), *CommonType.GetSpelling());
	}

	// Trailing cases selecting the default value need no case of their own, they are out of the cases.
	int32 NumCases = InCases.Num();
	while (NumCases > 0 && Arms[NumCases].Value == Arms[0].Value)
	{
		--NumCases;
	}
	if (NumCases == 0)
	{
		return Arms[0];
	}

	// The distinct values, the arms, the default first and the others in the order of the first case holding them, and
	// the arm of each case.
	TArray<FValue*, TInlineAllocator<16>> DistinctArms;
	DistinctArms.Add(Arms[0]);
	TArray<uint8, TInlineAllocator<16>> CaseArms;
	CaseArms.SetNumUninitialized(NumCases);
	for (int32 CaseIndex = 0; CaseIndex < NumCases; ++CaseIndex)
	{
		FValue* const Case = Arms[1 + CaseIndex];
		int32 ArmIndex = DistinctArms.Find(Case);
		if (ArmIndex == INDEX_NONE)
		{
			ArmIndex = DistinctArms.Add(Case);
		}
		CaseArms[CaseIndex] = IntCastChecked<uint8>(ArmIndex);
	}

	// The switch is emitted whole: splitting it per component, as Branch does, would let a value used by several of the
	// resulting instructions leave the arm blocks.
	const int32 NumArms = DistinctArms.Num();
	const int32 SizeInBytes = sizeof(FSwitch) + sizeof(FValue*) * (FSwitch::DefaultUseIndex + NumArms) + sizeof(uint8) * NumCases;
	FSwitch* Prototype = static_cast<FSwitch*>(FMemStack::Get().Alloc(SizeInBytes, alignof(FSwitch)));
	FMemory::Memzero(Prototype, SizeInBytes);
	Prototype->Kind = VK_Switch;
	Prototype->Type = CommonType;
	Prototype->NumCases = NumCases;
	Prototype->NumArms = NumArms;
	Prototype->ControlHint = InControlHint;
	FValue** StoredUses = reinterpret_cast<FValue**>(Prototype + 1);
	StoredUses[FSwitch::SelectorUseIndex] = InSelector;
	for (int32 ArmIndex = 0; ArmIndex < NumArms; ++ArmIndex)
	{
		StoredUses[FSwitch::DefaultUseIndex + ArmIndex] = DistinctArms[ArmIndex];
	}
	FMemory::Memcpy(StoredUses + FSwitch::DefaultUseIndex + NumArms, CaseArms.GetData(), NumCases);
	return EmitPrototype(*this, *Prototype);
}

FValueRef FEmitter::LoopIterationValue(FType Type)
{
	if (!Type.IsStorable())
	{
		return Errorf(TEXT("Loops cannot iterate over values of type '%s'. Expected a primitive, an aggregate or a tuple."), *Type.GetSpelling());
	}

	// Each iteration value identifies a distinct loop, so never deduplicate.
	FLoopIterationValue* IterationValue = EmitNew<FLoopIterationValue>(*this, Type);

	// Precision analysis doesn't follow the back edge from the loop to its iteration value, so keep both at full
	// precision rather than risk them resolving differently.
	IterationValue->PrecisionFlags |= EPrecisionFlags::FullRequested;

	return IterationValue;
}

FValueRef FEmitter::LoopIterationIndex(FValueRef IterationValue)
{
	if (IterationValue.IsNullOrPoison())
	{
		return IterationValue;
	}

	if (!IterationValue->As<FLoopIterationValue>())
	{
		return Errorf(IterationValue, TEXT("Expected a loop iteration value, got a '%s' instead."), LexToString(IterationValue->Kind));
	}

	FLoopIterationIndex Proto = MakePrototype<FLoopIterationIndex>(FType::MakeIntScalar());
	Proto.IterationValueArg = IterationValue;
	return EmitPrototype(*this, Proto);
}

FValueRef FEmitter::Loop(FValueRef IterationValue, FValueRef Init, FValueRef Count, FValueRef Next, FValueRef Condition, ELoopControlHint InControlHint)
{
	if (IsAnyNull(IterationValue, Init, Count, Next))
	{
		return {};
	}

	if (FValueRef ErrorValue = Check(IterationValue))
	{
		return ErrorValue;
	}

	if (!IterationValue->As<FLoopIterationValue>())
	{
		return Errorf(IterationValue, TEXT("Expected a loop iteration value, got a '%s' instead."), LexToString(IterationValue->Kind));
	}

	// Init and Count are checked apart from the body, so an error in them doesn't keep the body alive outside of the loop.
	Init = Cast(Init, IterationValue->Type);
	Count = CheckIsScalar(Count);
	if (FValueRef ErrorValue = Check(Init, Count))
	{
		return ErrorValue;
	}

	// Only the erroneous ones of Next and Condition are kept on error, as the other may read the iteration value too.
	Next = Cast(Next, IterationValue->Type);
	if (Condition)
	{
		Condition = Cast(Condition, FType::MakeBoolScalar());
	}
	if (FValueRef ErrorValue = Check(Next.IsPoison() ? Next : FValueRef{}, Condition.IsPoison() ? Condition : FValueRef{}))
	{
		return ErrorValue;
	}

	// A bounded, translation time known number of iterations keeps the generated shader cost predictable.
	const FConstant* CountConstant = Count->As<FConstant>();
	if (!CountConstant)
	{
		return Errorf(Count, TEXT("The loop count must be a constant."));
	}

	// Validated before converting to an integer, as converting an out of range float is undefined.
	double NumIterations = 0.0;
	switch (Count->Type.GetPrimitive().ScalarKind)
	{
		case EScalarKind::Boolean: NumIterations = CountConstant->Boolean ? 1.0 : 0.0; break;
		case EScalarKind::Integer: NumIterations = (double)CountConstant->Integer; break;
		case EScalarKind::Float: NumIterations = CountConstant->Float; break;
		case EScalarKind::Double: NumIterations = CountConstant->Double; break;
		default: UE_MIR_UNREACHABLE();
	}

	if (!(NumIterations >= 0.0 && NumIterations <= MAX_int32))
	{
		return Errorf(Count, TEXT("The loop count %g is out of range. It must be between 0 and %d."), NumIterations, MAX_int32);
	}

	// A condition that is always true never stops the loop early, and one that is always false stops it after the first iteration.
	if (Condition && Condition->IsTrue())
	{
		Condition = {};
	}
	else if (Condition && Condition->IsFalse())
	{
		Condition = {};
		NumIterations = FMath::Min(NumIterations, 1.0);
	}

	FLoop Proto = MakePrototype<FLoop>(IterationValue->Type);
	Proto.InitArg = Init;
	Proto.CountArg = ConstantInt((TInteger)NumIterations);
	Proto.IterationValueArg = IterationValue;
	Proto.NextArg = Next;
	Proto.ConditionArg = Condition;
	Proto.ControlHint = InControlHint;
	Proto.PrecisionFlags |= EPrecisionFlags::FullRequested;
	return EmitPrototype(*this, Proto);
}

FValueRef FEmitter::Subscript(FValueRef Value, int32 Index)
{
	check(Index >= 0);

	if (Value.IsNullOrPoison())
	{
		return Value;
	}

	// Subscripting a composite by a valid index simply yields the i-th component. Out of range indices are reported below.
	FComposite* Composite = As<FComposite>(Value);
	if (Composite && Composite->GetComponents().IsValidIndex(Index))
	{
		return Value.To(Composite->GetComponents()[Index]);
	}

	// Push a StageSwitch up through the subscript so each stage only pulls in the subgraph of
	// the arg that's actually used for that stage.
	if (TOptional<FValueRef> PushedUp = TryHoistStageSwitch(*this, [this, Index](FValueRef V)
		{
			return Subscript(V, Index);
		}, Value))
	{
		return Value.To(*PushedUp);
	}

	// The final value of the subscript instruction should it be emitted 
	FType SubscriptType;

	if (const FAggregate* Aggregate = Value->Type.AsAggregate())
	{
		// Make sure the attribute index is valid
		if (!Aggregate->Attributes.IsValidIndex(Index))
		{
			return Errorf(Value, TEXT("Attribute index %d is out of range for aggregate '%s'."), Index, *Aggregate->Name.ToString());
		}

		SubscriptType = Aggregate->Attributes[Index].Type;
	}
	else if (const FTupleType* ValueTuple = Value->Type.AsTuple())
	{
		if (!ValueTuple->Elements.IsValidIndex(Index))
		{
			return Errorf(Value, TEXT("Element index %d is out of range for tuple '%s'."), Index, *Value->Type.GetSpelling());
		}

		SubscriptType = ValueTuple->Elements[Index];
	}
	else if (TOptional<FPrimitive> PrimitiveType = Value->Type.AsPrimitive())
	{
		SubscriptType = PrimitiveType->ToScalar();

		// Getting first component and Value is already a scalar, just return itself.
		if (Index == 0 && PrimitiveType->IsScalar())
		{
			return Value;
		}

		if (Index >= PrimitiveType->NumComponents())
		{
			return Errorf(Value, TEXT("Value of type '%s' has fewer dimensions than subscript index `%d`."), *Value->Type.GetSpelling(), Index);
		}

		if (PrimitiveType->IsMatrix() && PrimitiveType->IsDouble())
		{
			return Errorf(Value, TEXT("Cannot subscript a double-precision matrix."));
		}

		// Avoid double subscripting a primitive value (e.g. no value.xy.x)
		if (FSubscript* Subscript = As<FSubscript>(Value); Subscript && Subscript->Arg->Type.AsPrimitive())
		{
			Value = Value.To(Subscript->Arg);
		}
	}
	else
	{
		return Errorf(Value, TEXT("Value of type '%s' cannot be subscripted."), *Value->Type.GetSpelling());
	}

	// We can't resolve it at compile time: emit subscript value.
	FSubscript Prototype = MakePrototype<FSubscript>(SubscriptType);
	Prototype.Arg = Value;
	Prototype.Index = Index;

	// Subscripts of double values cannot participate in preshader computation. Doubles are stored structure-of-arrays
	// (high and low halves kept in separate vectors) so addressing a single component requires context we don't have
	// at preshader encoding time.
	if (Value->HasFlags(EValueFlags::Uniform) && !Value->Type.IsDouble())
	{
		Prototype.SetFlags(Value->Flags & (EValueFlags::Uniform | EValueFlags::NonLegacyUniform));
	}

	return Value.To(EmitPrototype(*this, Prototype));
}

FValueRef FEmitter::ApplyPrecisionMarkup(FValueRef Value, MIR::EPrecisionFlags Markup)
{
	if (!Value.IsValid() || Markup == EPrecisionFlags::None)
	{
		return Value;
	}

	// Precision flags are ignored for de-duplication, so markup can be applied after a value is emitted. The same FValue
	// may be produced with different markup by design, so its subtree is computed once at the precision that wins.
	// A value that came back via operator folding (e.g. Multiply(A, 1) -> A) is potentially shared with other uses of A, and
	// ORing the markup into it would affect those unrelated uses: divert the markup through an FPrecisionCast wrap, whose
	// MarkupFlags participate in dedup, so it applies only to this reference. Preshaders (uniforms) don't support the
	// precision cast, and a wrap would keep downstream math from evaluating as a preshader. A tuple has no precision of
	// its own, so its elements, which reads out of it return, are marked up instead.
	if (Value->Type.AsTuple() || (Value.bPassthrough && !Value->IsConstant() && !Value->HasFlags(EValueFlags::Uniform)))
	{
		return PrecisionCast(Value, Markup);
	}
	if (Value->Type.IsPrimitive())
	{
		Value->PrecisionFlags |= Markup;
	}
	else
	{
		// A texture wrapped in an FSideEffect: texture reads take their precision from the texture inside the wrapper.
		Value->GetUnderlyingValue()->PrecisionFlags |= Markup;
	}
	return Value;
}

FValueRef FEmitter::PrecisionCast(FValueRef Value, MIR::EPrecisionFlags MarkupFlags)
{
	if (Value.IsNullOrPoison())
	{
		return Value;
	}

	// Tuples have no precision of their own, so mark up each element instead. Like the callers of this function, leave
	// constants and uniforms alone, as preshaders don't support the precision cast, and aggregates, whose attributes
	// declare their own precision.
	if (const FTupleType* ValueTuple = Value->Type.AsTuple())
	{
		TTemporaryArray<FValueRef> Elements{ ValueTuple->Elements.Num() };
		for (int32 Index = 0; Index < Elements.Num(); ++Index)
		{
			const FValueRef Element = Subscript(Value, Index);
			const bool bCanWrap = !Element->Type.AsAggregate() && !Element->IsConstant() && !Element->HasFlags(EValueFlags::Uniform);
			Elements[Index] = bCanWrap ? PrecisionCast(Element, MarkupFlags) : Element;
		}
		return Value.To(Tuple(Elements));
	}

	// Only primitives can be wrapped. A texture-like value (a texture through an FSideEffect, or a VT source extern) must stay
	// recognizable to its consumers. So put the markup on the underlying value instead, as already happens for a plain texture uniform.
	if (!Value->Type.IsPrimitive())
	{
		Value->GetUnderlyingValue()->PrecisionFlags |= MarkupFlags;
		return Value;
	}

	// The precision cast wrapper is a no-op pass-through.  MarkupFlags is stored in the hashed region of the prototype, so two
	// instances of the same operand with different markup are distinct.  The FValue's precision flags otherwise specifically
	// don't affect de-duplication, to allow for multiple instances of a value at different precision to de-duplicate.
	FPrecisionCast Prototype = MakePrototype<FPrecisionCast>(Value->Type);
	Prototype.Arg = Value;
	Prototype.MarkupFlags = MarkupFlags;
	Prototype.PrecisionFlags = MarkupFlags;

	// Inherit Uniform.  Currently this shouldn't be reached, because PrecisionCast is suppressed for Uniforms due to lack of
	// support in preshaders, but if we support such casts in the preshader in the future, this code prepares for that case.
	if (Value->HasFlags(EValueFlags::Uniform))
	{
		Prototype.SetFlags(Value->Flags & (EValueFlags::Uniform | EValueFlags::NonLegacyUniform));
	}

	return Value.To(EmitPrototype(*this, Prototype));
}

FValueRef FEmitter::Swizzle(FValueRef Value, FSwizzleMask Mask)
{
	if (Value.IsNullOrPoison())
	{
		return Value;
	}

	// At least one component must have been specified.
	if (Mask.NumComponents <= 0)
	{
		return Errorf(Value, TEXT("Swizzle mask has no components."));
	}

	// Push a StageSwitch up through the swizzle so each recursive call sees primitive args.
	if (TOptional<FValueRef> PushedUp = TryHoistStageSwitch(*this, [this, Mask](FValueRef V)
		{
			return Swizzle(V, Mask);
		}, Value))
	{
		return Value.To(*PushedUp);
	}

	// We can only swizzle on non-matrix primitive types.
	if (!Value->Type.AsPrimitive() || Value->Type.GetPrimitive().IsMatrix())
	{
		return Errorf(Value, TEXT("Cannot swizzle a '%s' value."), *Value->Type.GetSpelling());
	}
	
	// For brevity
	FPrimitive PrimitiveType = Value->Type.GetPrimitive();
	int NumComponents = PrimitiveType.NumComponents();

	// Make sure each component in the mask fits the number of components in Value.
	for (EVectorComponent Component : Mask)
	{
		if ((int32)Component >= NumComponents)
		{
			return Errorf(Value, TEXT("Value of type '%s' has no component '%s'."), *Value->Type.GetSpelling(), VectorComponentToString(Component));
		}
	}

	// If the requested number of components is the same as Value and the order in which the components
	// are specified in the mask is sequential (e.g. x, y, z) then this is a no op, simply return Value as is.
	if (Mask.NumComponents == NumComponents)
	{
		bool InOrder = true;
		for (int32 i = 0; i < Mask.NumComponents; ++i)
		{
			if (Mask.Components[i] != (EVectorComponent)i)
			{
				InOrder = false;
				break;
			}
		}
		if (InOrder)
		{
			return Value;
		}
	}
	
	// If only one component is requested, we can use Subscript() to return the single component.
	if (Mask.NumComponents == 1)
	{
		return Value.To(Subscript(Value, (int32)Mask.Components[0]));
	}

	// Make the result vector type.
	FType ResultType = FType::MakeVector(PrimitiveType.ScalarKind, Mask.NumComponents);
	FComposite* Result = MakeCompositePrototype(*this, ResultType, Mask.NumComponents);
	for (int32 i = 0; i < Mask.NumComponents; ++i)
	{
		Result->GetMutableComponents()[i] = Subscript(Value, (int32)Mask.Components[i]);
	}
	return Value.To(EmitPrototype(*this, *Result));
}

FValueRef FEmitter::Transpose(FValueRef Value)
{
	if (Value.IsNullOrPoison())
	{
		return Value;
	}

	// Push a StageSwitch up through the transpose so each recursive call sees primitive args.
	if (TOptional<FValueRef> PushedUp = TryHoistStageSwitch(*this, [this](FValueRef V)
		{
			return Transpose(V);
		}, Value))
	{
		return Value.To(*PushedUp);
	}

	TOptional<FPrimitive> PrimitiveType = Value->Type.AsPrimitive();
	if (!PrimitiveType)
	{
		return Errorf(Value, TEXT("Cannot transpose a non primitive value of type '%s'."), *Value->Type.GetSpelling());
	}

	// A transposed scalar is itself.
	if (PrimitiveType->IsScalar())
	{
		return Value;
	}

	// Build the result type (swap rows and columns)
	const int32 OrigRows = PrimitiveType->NumRows;
    const int32 OrigColumns = PrimitiveType->NumColumns;
    FType ResultType = FType::MakePrimitive(PrimitiveType->ScalarKind, OrigColumns, OrigRows);

    // Make a composite prototype with space for all components
    FComposite* Prototype = MakeCompositePrototype(*this, ResultType, OrigRows * OrigColumns);

	// Transpose the components
	TArrayView<FValue*> Components = Prototype->GetMutableComponents();
	for (int32 i = 0, NumComponents = OrigRows * OrigColumns; i < NumComponents; ++i) {
		int32 OrigRow = i % OrigRows;
		int32 OrigColumn = i / OrigRows;
		Components[i] = Subscript(Value, OrigRow * OrigColumns + OrigColumn);
	}
	return EmitPrototype(*this, *Prototype);
}

static FValue* CastConstant(FEmitter& Emitter, FConstant* Constant, EScalarKind ConstantScalarKind, EScalarKind TargetKind)
{
	if (ConstantScalarKind == TargetKind)
	{
		return Constant;
	}

	switch (ConstantScalarKind)
	{
		case EScalarKind::Boolean:
		{
			switch (TargetKind)
			{
				case EScalarKind::Integer: return Emitter.ConstantInt(Constant->Boolean ? 1 : 0);
				case EScalarKind::Float: return Emitter.ConstantFloat(Constant->Boolean ? 1.0f : 0.0f);
				case EScalarKind::Double: return Emitter.ConstantDouble(Constant->Boolean ? 1.0 : 0.0);
				default: UE_MIR_UNREACHABLE();
			}
		}

		case EScalarKind::Integer:
		{
			switch (TargetKind)
			{
				case EScalarKind::Boolean: return Emitter.ConstantBool(Constant->Integer != 0);
				case EScalarKind::Float: return Emitter.ConstantFloat((TFloat)Constant->Integer);
				case EScalarKind::Double: return Emitter.ConstantDouble(Constant->Integer);
				default: UE_MIR_UNREACHABLE();
			}
		}

		case EScalarKind::Float:
		{
			switch (TargetKind)
			{
				case EScalarKind::Boolean: return Emitter.ConstantBool(Constant->Float != 0.0f);
				case EScalarKind::Integer: return Emitter.ConstantInt((int32)Constant->Float);
				case EScalarKind::Double: return Emitter.ConstantDouble(Constant->Float);
				default: UE_MIR_UNREACHABLE();
			}
		}

		case EScalarKind::Double:
		{
			switch (TargetKind)
			{
				case EScalarKind::Boolean: return Emitter.ConstantBool(Constant->Double != 0.0);
				case EScalarKind::Integer: return Emitter.ConstantInt((int32)Constant->Double);
				case EScalarKind::Float: return Emitter.ConstantFloat((float)Constant->Double);
				default: UE_MIR_UNREACHABLE();
			}
		}

		default: break;
	}

	UE_MIR_UNREACHABLE();
}

static FValueRef CastToPrimitive(FEmitter& Emitter, FValueRef Value, FType TargetType)
{
	if (!Value->Type.AsPrimitive())
	{
		return Emitter.Errorf(Value, TEXT("Cannot construct a '%s' from non primitive type '%s'."), *TargetType.GetSpelling(), *Value->Type.GetSpelling());
	}

	FPrimitive ValuePrimitiveType = Value->Type.GetPrimitive();
	FPrimitive TargetPrimitiveType = TargetType.GetPrimitive();

	// Construct a scalar from another scalar.
	if (TargetPrimitiveType.IsScalar())
	{
		// Get the first component of value. We already know value's type is primitive, so this will return a scalar.
		Value = Emitter.Subscript(Value, 0);

		ValuePrimitiveType = Value->Type.GetPrimitive();
		check(ValuePrimitiveType.IsScalar());
		
		if (ValuePrimitiveType == TargetPrimitiveType)
		{
			// If types are identical, return the component value as is.
			return Value;
		}
		else if (FConstant* ConstantInitializer = As<FConstant>(Value))
		{
			// If value is a constant, we can cast the constant now.
			return CastConstant(Emitter, ConstantInitializer, ValuePrimitiveType.ScalarKind, TargetPrimitiveType.ScalarKind);
		}
		else
		{
			// Otherwise emit a cast instruction of the subscript value to the target type.
			// MIR_TODO Scalar casts are not currently treated as Uniform; FPreshaderEmitter support for generating cast ops has not been implemented.
			FScalar Prototype = MakePrototype<FScalar>(TargetType);
			Prototype.Arg = Value;
			return EmitPrototype(Emitter, Prototype);
		}
	}

	// Construct a vector or matrix from a scalar. E.g. 3.14f -> float3(3.14f, 3.14f, 3.14f)
	// Note: we know target isn't scalar as it's been handled above.
	if (ValuePrimitiveType.IsScalar())
	{
		// Create the result composite value.
		FComposite* Result = MakeCompositePrototype(Emitter, TargetType, TargetPrimitiveType.NumComponents());

		// Create a composite and initialize each of its components to the conversion
		// of initializer value to the single component type.
		FValue* Component = Emitter.Cast(Value, TargetPrimitiveType.ToScalar());

		// Get the mutable array of components.
		TArrayView<FValue*> ResultComponents = Result->GetMutableComponents();

		// Initialize all result components to the same scalar.
		for (int32 i = 0; i < TargetPrimitiveType.NumComponents(); ++i)
		{
			ResultComponents[i] = Component;
		}

		return EmitPrototype(Emitter, *Result);
	}

	// Construct a vector from another vector. If constructed vector is larger, initialize
	// remaining components to zero. If it's smaller, truncate initializer vector and only use
	// the necessary components.
	if (TargetPrimitiveType.IsRowVector() && ValuePrimitiveType.IsRowVector())
	{
		// #todo-massimo.tristano Use swizzle when scalartypes are the same, and target num components is less than initializer's.

		int32 TargetNumComponents = TargetPrimitiveType.NumComponents();
		int32 InitializerNumComponents = ValuePrimitiveType.NumComponents();

		// Create the result composite value.
		FComposite* Result = MakeCompositePrototype(Emitter, TargetType, TargetPrimitiveType.NumComponents());
		TArrayView<FValue*> ResultComponents = Result->GetMutableComponents();

		// Determine the result component type (scalar).
		FType ResultComponentType = TargetPrimitiveType.ToScalar();

		// For iterating over the components of the result composite value.
		int32 Index = 0;

		// Convert components from the initializer vector.
		const int32 MinNumComponents = FMath::Min(TargetNumComponents, InitializerNumComponents);
		for (; Index < MinNumComponents; ++Index)
		{
			ResultComponents[Index] = Emitter.Cast(Emitter.Subscript(Value, Index), ResultComponentType);
		}

		// Initialize remaining result composite components to zero.
		for (; Index < TargetNumComponents; ++Index)
		{
			ResultComponents[Index] = Emitter.ConstantZero(ResultComponentType.GetPrimitive().ScalarKind);
		}

		return EmitPrototype(Emitter, *Result);
	}

	// The two primitive types are identical matrices that differ only by their scalar type.
	if (TargetPrimitiveType.NumRows == ValuePrimitiveType.NumRows &&
		TargetPrimitiveType.NumColumns == ValuePrimitiveType.NumColumns)
	{
		check(TargetPrimitiveType.IsMatrix());

		// Create the result composite value.
		FComposite* Result = MakeCompositePrototype(Emitter, TargetType, TargetPrimitiveType.NumComponents());
		TArrayView<FValue*> ResultComponents = Result->GetMutableComponents();

		// Determine the result component type (scalar).
		FType ResultComponentType = TargetPrimitiveType.ToScalar();

		// Convert components from the initializer vector.
		for (int32 Index = 0, Num = ResultComponents.Num(); Index < Num; ++Index)
		{
			ResultComponents[Index] = Emitter.Cast(Emitter.Subscript(Value, Index), ResultComponentType);
		}

		return EmitPrototype(Emitter, *Result);
	}

	// Initializer value cannot be used to construct this primitive type.
	return Value.To(Emitter.GetInvalid());
}

// Casts a tuple to a tuple of the same arity by casting each element. Returns FInvalid if the value is not such a tuple.
static FValueRef CastToTuple(FEmitter& Emitter, FValueRef Value, const FTupleType* TargetTuple)
{
	const FTupleType* ValueTuple = Value->Type.AsTuple();
	if (!ValueTuple || ValueTuple->Elements.Num() != TargetTuple->Elements.Num())
	{
		return Value.To(Emitter.GetInvalid());
	}

	TTemporaryArray<FValueRef> Elements{ TargetTuple->Elements.Num() };
	for (int32 Index = 0; Index < Elements.Num(); ++Index)
	{
		Elements[Index] = Emitter.Cast(Emitter.Subscript(Value, Index), TargetTuple->Elements[Index]);
	}
	return Value.To(Emitter.Tuple(Elements));
}

FValueRef FEmitter::Cast(FValueRef Value, FType TargetType)
{
	if (Value.IsNullOrPoison())
	{
		return Value;
	}

	// If target type matches initializer's, simply return the same value.
	FType InitializerType = Value->Type;
	if (InitializerType == TargetType)
	{
		return Value;
	}

	// Push a StageSwitch up through the cast so downstream cast logic only sees primitive args.
	if (TOptional<FValueRef> PushedUp = TryHoistStageSwitch(*this, [this, TargetType](FValueRef V)
		{
			return Cast(V, TargetType);
		}, Value))
	{
		return Value.To(*PushedUp);
	}

	FValueRef Result = InvalidSentinel;
	if (TargetType.AsPrimitive())
	{
		Result = CastToPrimitive(*this, Value, TargetType);
	}
	else if (const FTupleType* TargetTuple = TargetType.AsTuple())
	{
		Result = CastToTuple(*this, Value, TargetTuple);
	}

	if (Result->IsInvalid())
	{
		// No other legal conversions applicable. Report error if we haven't converted the value.
		return Errorf(Value, TEXT("Cannot construct a '%s' from a '%s'."), *TargetType.GetSpelling(), *Value->Type.GetSpelling());
	}
	
	return Result;
}

FValueRef FEmitter::CastToScalar(FValueRef Value)
{
	Value = CheckIsPrimitive(Value);
	if (Value.IsNullOrPoison())
	{
		return Value;
	}
	return Cast(Value, FType::MakeScalar(Value->Type.GetPrimitive().ScalarKind));
}

FValueRef FEmitter::CastToVector(FValueRef Value, int32 NumColumns)
{
	Value = CheckIsPrimitive(Value);
	if (Value.IsNullOrPoison())
	{
		return Value;
	}
	return Cast(Value, FType::MakeVector(Value->Type.GetPrimitive().ScalarKind, NumColumns));
}

FValueRef FEmitter::CastToScalarKind(FValueRef Value, EScalarKind ToScalarKind)
{
	Value = CheckIsPrimitive(Value);
	if (Value.IsNullOrPoison())
	{
		return Value;
	}
	return Cast(Value, Value->Type.GetPrimitive().ToScalarKind(ToScalarKind));
}

FValueRef FEmitter::CastToBoolKind(FValueRef Value)
{
	return CastToScalarKind(Value, EScalarKind::Boolean);
}

FValueRef FEmitter::CastToIntKind(FValueRef Value)
{
	return CastToScalarKind(Value, EScalarKind::Integer);
}

FValueRef FEmitter::CastToFloatKind(FValueRef Value)
{
	return CastToScalarKind(Value, EScalarKind::Float);
}

FValueRef FEmitter::CastToBool(FValueRef Value, int NumColumns)
{
	return Cast(Value, FType::MakeVector(EScalarKind::Boolean, NumColumns));
}

FValueRef FEmitter::CastToInt(FValueRef Value, int NumColumns)
{
	return Cast(Value, FType::MakeVector(EScalarKind::Integer, NumColumns));
}

FValueRef FEmitter::CastToFloat(FValueRef Value, int NumColumns)
{
	return Cast(Value, FType::MakeVector(EScalarKind::Float, NumColumns));
}

FValueRef FEmitter::StageSwitch(FType Type, FValueRef VertexValue, FValueRef PixelValue, FValueRef ComputeValue)
{
	TStaticArray<FValueRef, MIR::NumStages> StageValues = {};
	StageValues[MIR::Stage_Vertex]  = VertexValue;
	StageValues[MIR::Stage_Pixel]   = PixelValue;
	StageValues[MIR::Stage_Compute] = ComputeValue;
	return StageSwitch(Type, StageValues);
}

FValueRef FEmitter::StageSwitch(FType Type, TConstArrayView<FValueRef> ValuePerStage)
{
	check(ValuePerStage.Num() <= NumStages);
	FStageSwitch Prototype = MakePrototype<FStageSwitch>(Type);
	for (int i = 0; i < NumStages; ++i)
	{
		Prototype.Args[i] = ValuePerStage.IsValidIndex(i) ? ValuePerStage[i] : FValueRef();

		// If no value was specified for this stage, create an analysis error so that if used, it will report an error accordingly.
		if (!Prototype.Args[i])
		{
			Prototype.Args[i] = AnalysisError(Type, FString::Printf(TEXT("This operation is not supported in shader stage '%s'."), Module->GetEntryPoint(i).Name.GetData()));
		}
		// Resolve nested stage switches: if this stage's value is itself a stage switch, take its value for this stage directly.
		else if (FStageSwitch* InnerSwitch = As<FStageSwitch>(Prototype.Args[i]))
		{
			Prototype.Args[i] = InnerSwitch->Args[i];
		}

		// The switch holds values of its own type. A poison value stays as it is, and so does a primitive: a stage can
		// fold an operation to a narrower or wider value than another (e.g. a Lerp to one of its endpoints in the
		// compatibility profile), and it keeps that value as it is.
		if (!Type.IsPrimitive() || !Prototype.Args[i]->Type.IsPrimitive())
		{
			Prototype.Args[i] = Cast(ValuePerStage.IsValidIndex(i) ? ValuePerStage[i].To(Prototype.Args[i]) : FValueRef(Prototype.Args[i]), Type);
		}
	}
	return EmitPrototype(*this, Prototype);
}

FValueRef FEmitter::Nop(FValueRef Arg)
{
	// Nop can only have primitive arguments
	Arg = CheckIsPrimitive(Arg);

	if (Arg.IsNullOrPoison())
	{
		return Arg;
	}

	return Nop(Arg->Type, { &Arg, 1 });
}

FValueRef FEmitter::Nop(FType Type, TConstArrayView<FValueRef> Arguments)
{
	check(Type.IsPrimitive() || Type.IsPoison());

	TArray<FValue*, TInlineAllocator<8>> NormalizedArguments;
	NormalizedArguments.Reserve(Arguments.Num());
	for (FValueRef Argument : Arguments)
	{
		if (!Argument)
		{
			continue;
		}
		if (FNop* NestedNop = Argument->As<FNop>())
		{
			// Previously emitted Nops already have flat argument lists.
			NormalizedArguments.Append(NestedNop->GetArguments());
		}
		else
		{
			NormalizedArguments.Add(Argument.Value);
		}
	}
	NormalizedArguments.Sort([](const FValue& A, const FValue& B)
	{
		return reinterpret_cast<UPTRINT>(&A) < reinterpret_cast<UPTRINT>(&B);
	});
	NormalizedArguments.SetNum(Algo::Unique(NormalizedArguments), EAllowShrinking::No);

	const int32 SizeInBytes = sizeof(FNop) + sizeof(FValue*) * NormalizedArguments.Num();
	FNop* Prototype = static_cast<FNop*>(FMemStack::Get().Alloc(SizeInBytes, alignof(FNop)));
	FMemory::Memzero(Prototype, SizeInBytes);
	Prototype->Kind = VK_Nop;
	Prototype->Type = Type;
	Prototype->NumArguments = NormalizedArguments.Num();
	FValue** StoredArguments = reinterpret_cast<FValue**>(Prototype + 1);
	for (int32 Index = 0; Index < NormalizedArguments.Num(); ++Index)
	{
		StoredArguments[Index] = NormalizedArguments[Index];
	}
	return EmitPrototype(*this, *Prototype);
}

FValueRef FEmitter::SideEffect(FValueRef InPassthroughValue, FValueRef InSideEffectValue)
{
	if (IsAnyNull(InPassthroughValue, InSideEffectValue))
	{
		return {};
	}
	
	InSideEffectValue = CheckTypeIsKind(InSideEffectValue, ETypeKind::Void); // Only accept void side effects.
	if (FValueRef ErrorValue = Check(InPassthroughValue, InSideEffectValue))
	{
		return ErrorValue;
	}

	MIR::FSideEffect Prototype = MakePrototype<MIR::FSideEffect>(InPassthroughValue->Type);
	Prototype.PassthroughValue = InPassthroughValue;
	Prototype.SideEffectValue = InSideEffectValue;
	return EmitPrototype(*this, Prototype);
}

// Validates that the texture/sampler-source combination is supported.
// Returns null on success, otherwise the error value for the caller to flow.
static FValueRef ValidateTextureSampleSource(FEmitter& Em, FValueRef TextureValue, ESamplerSourceMode SamplerSource)
{
	TextureValue = TextureValue->GetUnderlyingValue();

	if (SamplerSource == SSM_FromTextureAsset && (TextureValue->IsA(MIR::VK_Extern) || TextureValue->IsA(MIR::VK_TextureFromCollection)))
	{
		return Em.Error(TEXT("Texture samples sourced from an extern or collection-derived value have no per-asset sampler companion. Use a shared sampler source (Wrap_WorldGroupSettings / Clamp_WorldGroupSettings / TerrainWeightmapGroupSettings) instead."));
	}
	return {};
}

static EMaterialSamplerType ResolveSamplerType(EMaterialSamplerType InSamplerType)
{
	// Default to Color when the caller didn't request a sampler type explicitly.
	return InSamplerType == SAMPLERTYPE_MAX ? SAMPLERTYPE_Color : InSamplerType;
}

// Emits an instruction that applies the texture address mode to an LWC texture coordinate while demoting it to
// float, so that the tile relative position survives the conversion and the texture unit performs the final coordinate wrapping.
FValueRef FEmitter::ApplyTextureAddressMode(FValueRef TexCoord, TextureAddress AddressX, TextureAddress AddressY, TextureAddress AddressZ)
{
	if (TexCoord.IsNullOrPoison())
	{
		return TexCoord;
	}

	// Callers expected to have gated on IsDouble() here.
	check(TexCoord->Type.GetPrimitive().IsDouble());

	const int32 NumComponents = TexCoord->Type.GetPrimitive().NumColumns;

	FApplyAddressMode Prototype = MakePrototype<FApplyAddressMode>(FType::MakeFloatVector(NumComponents));
	Prototype.Arg = TexCoord;
	Prototype.AddressX = AddressX;
	Prototype.AddressY = NumComponents >= 2 ? AddressY : TA_Wrap;
	Prototype.AddressZ = NumComponents >= 3 ? AddressZ : TA_Wrap;

	return TexCoord.To(EmitPrototype(*this, Prototype));
}

// Number of coordinate components the sampler for the given texture consumes.
static int32 GetTexCoordNumComponents(FValueRef Texture)
{
	MIR::ETypeKind Kind = Texture->Type.GetKind();
	if (Kind == MIR::ETypeKind::TextureCubeArray)
	{
		// TextureCubeArray sampling takes float4(direction.xyz, arraySlice).
		return 4;
	}
	if (Kind == MIR::ETypeKind::TextureCube || Kind == MIR::ETypeKind::Texture2DArray || Kind == MIR::ETypeKind::Texture3D)
	{
		return 3;
	}
	return 2;
}

// Converts the given texture coordinate to the type necessary for sampling given texture.
static void ConvertTexCoordForSampling(FEmitter& Em, FValueRef Texture, FValueRef& TexCoord, ESamplerSourceMode SamplerSourceMode)
{
	const int32 NumComponents = GetTexCoordNumComponents(Texture);

	// WSApplyAddressMode has no four component overload, so a cube array coordinate takes the plain conversion. A non primitive
	// coordinate (e.g. material attributes) takes it too, which reports the error.
	const TOptional<FPrimitive> TexCoordPrimitive = TexCoord->Type.AsPrimitive();
	if (!TexCoordPrimitive || !TexCoordPrimitive->IsDouble() || NumComponents > 3)
	{
		TexCoord = Em.CastToFloat(TexCoord, NumComponents);
		return;
	}

	// Handle LWC coordinates.
	TextureAddress AddressX = TA_Wrap;
	TextureAddress AddressY = TA_Wrap;
	TextureAddress AddressZ = TA_Wrap;
	UE::MaterialBuild::GetTextureAddressForSamplerSource(Cast<UTexture>(Texture->GetTextureObject()), SamplerSourceMode, AddressX, AddressY, AddressZ);

	TexCoord = Em.Cast(TexCoord, MIR::FType::MakeVector(MIR::EScalarKind::Double, NumComponents));
	if (TexCoord.IsNotPoison())
	{
		TexCoord = Em.ApplyTextureAddressMode(TexCoord, AddressX, AddressY, AddressZ);
	}
}

FValueRef FEmitter::TextureGather(FValueRef Texture, FValueRef TexCoord, ETextureReadMode GatherMode, const FTextureSampleAttributes& BaseAttributes)
{
	check(GatherMode >= ETextureReadMode::GatherRed && GatherMode <= ETextureReadMode::GatherAlpha);

	if (IsAnyNull(Texture, TexCoord))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(CheckIsTexture(Texture), TexCoord))
	{
		return ErrorValue;
	}

	if (FValueRef ErrorValue = ValidateTextureSampleSource(*this, Texture, BaseAttributes.SamplerSourceMode))
	{
		return ErrorValue;
	}

	// Texture is unchanged; only TexCoord can become FInvalid if the conversion fails.
	ConvertTexCoordForSampling(*this, Texture, TexCoord, BaseAttributes.SamplerSourceMode);

	if (TexCoord.IsNullOrPoison())
	{
		return TexCoord;
	}

	const EMaterialSamplerType SamplerType = ResolveSamplerType(BaseAttributes.SamplerType);

	FTextureRead Prototype = MakePrototype<FTextureRead>(FType::MakeFloatVector(4));
	Prototype.TextureUniform = Texture;
	Prototype.TexCoord = TexCoord;
	Prototype.Mode = GatherMode;
	Prototype.SamplerSourceMode = BaseAttributes.SamplerSourceMode;
	Prototype.SamplerType = SamplerType;
	Prototype.PrecisionFlags = BaseAttributes.Precision;

	return EmitPrototype(*this, Prototype);
}

// The view's shared samplers (SSM_Wrap/Clamp_WorldGroupSettings, terrain weightmap) already carry the
// material texture mip bias baked into their sampler state, so reads that go through them must not also
// bias mip values or scale derivatives in code, or the bias gets applied twice.
static bool RequiresManualViewMipBias(const FTextureViewMipBias& ViewMipBias, ESamplerSourceMode SamplerSourceMode)
{
	return ViewMipBias.IsSet() && SamplerSourceMode == SSM_FromTextureAsset;
}

FValueRef FEmitter::TextureSample(FValueRef Texture, FValueRef TexCoord, const FTextureViewMipBias& ViewMipBias, const FTextureSampleAttributes& BaseAttributes)
{
	if (IsAnyNull(Texture, TexCoord))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(CheckIsTexture(Texture), TexCoord))
	{
		return ErrorValue;
	}

	if (FValueRef ErrorValue = ValidateTextureSampleSource(*this, Texture, BaseAttributes.SamplerSourceMode))
	{
		return ErrorValue;
	}

	// Texture is unchanged; only TexCoord can become FInvalid if the conversion fails.
	ConvertTexCoordForSampling(*this, Texture, TexCoord, BaseAttributes.SamplerSourceMode);

	if (TexCoord.IsNullOrPoison())
	{
		return TexCoord;
	}

	const EMaterialSamplerType SamplerType = ResolveSamplerType(BaseAttributes.SamplerType);

	FTextureRead PrototypePixel = MakePrototype<FTextureRead>(FType::MakeFloatVector(4));
	PrototypePixel.TextureUniform = Texture;
	PrototypePixel.TexCoord = TexCoord;
	PrototypePixel.Mode = ETextureReadMode::MipAuto;
	PrototypePixel.SamplerSourceMode = BaseAttributes.SamplerSourceMode;
	PrototypePixel.SamplerType = SamplerType;
	PrototypePixel.PrecisionFlags = BaseAttributes.Precision;
	PrototypePixel.bAutomaticViewMipBias = ViewMipBias.IsSet();

	FTextureRead PrototypeCompute = PrototypePixel;

	// Demote any LWC that the analytical derivative chain introduces. Texture sampler grad inputs only consume float.
	FValueRef AnalyticalDdx = CastToFloatKind(TryAnalyticalPartialDerivative(TexCoord, EDerivativeAxis::X));
	FValueRef AnalyticalDdy = AnalyticalDdx.IsValid() ? CastToFloatKind(TryAnalyticalPartialDerivative(TexCoord, EDerivativeAxis::Y)) : FValueRef{};
	const bool bHasAnalyticDerivatives = AnalyticalDdy.IsValid(); // we checked DDX already

	if (bHasAnalyticDerivatives)
	{
		PrototypeCompute.Mode = ETextureReadMode::Derivatives;
		PrototypeCompute.TexCoordDdx = AnalyticalDdx;
		PrototypeCompute.TexCoordDdy = AnalyticalDdy;
	}

	FTextureRead PrototypeVertex = PrototypePixel;
	PrototypeVertex.Mode = ETextureReadMode::MipLevel;
	PrototypeVertex.MipValue = ConstantZero(EScalarKind::Float);
	PrototypeVertex.bAutomaticViewMipBias = false;

	if (RequiresManualViewMipBias(ViewMipBias, BaseAttributes.SamplerSourceMode))
	{
		PrototypePixel.Mode = ETextureReadMode::MipBias;
		PrototypePixel.MipValue = ViewMipBias.Bias;

		if (bHasAnalyticDerivatives)
		{
			FValueRef DerivativeScale = Exponential2(ViewMipBias.Bias);
			PrototypeCompute.TexCoordDdx = Multiply(PrototypeCompute.TexCoordDdx, DerivativeScale);
			PrototypeCompute.TexCoordDdy = Multiply(PrototypeCompute.TexCoordDdy, DerivativeScale);
		}
		else
		{
			PrototypeCompute.Mode = ETextureReadMode::MipBias;
			PrototypeCompute.MipValue = ViewMipBias.Bias;
		}
	}

	FStageSwitch StageSwitch = MakePrototype<FStageSwitch>(PrototypePixel.Type);
	StageSwitch.Args[Stage_Vertex] = EmitPrototype(*this, PrototypeVertex);
	StageSwitch.Args[Stage_Pixel] = EmitPrototype(*this, PrototypePixel);
	StageSwitch.Args[Stage_Compute] = EmitPrototype(*this, PrototypeCompute);

	return EmitPrototype(*this, StageSwitch);
}

FValueRef FEmitter::TextureSampleLevel(FValueRef Texture, FValueRef TexCoord, FValueRef MipLevel, const FTextureViewMipBias& ViewMipBias, const FTextureSampleAttributes& BaseAttributes)
{
	if (IsAnyNull(Texture, TexCoord, MipLevel))
	{
		return {};
	}

	MipLevel = CastToFloatKind(MipLevel);

	if (FValueRef ErrorValue = Check(CheckIsTexture(Texture), TexCoord, MipLevel))
	{
		return ErrorValue;
	}

	ConvertTexCoordForSampling(*this, Texture, TexCoord, BaseAttributes.SamplerSourceMode);

	if (TexCoord.IsNullOrPoison())
	{
		return TexCoord;
	}

	const EMaterialSamplerType SamplerType = ResolveSamplerType(BaseAttributes.SamplerType);

	FTextureRead PrototypePixel = MakePrototype<FTextureRead>(FType::MakeFloatVector(4));
	PrototypePixel.TextureUniform = Texture;
	PrototypePixel.TexCoord = TexCoord;
	PrototypePixel.MipValue = MipLevel;
	PrototypePixel.Mode = ETextureReadMode::MipLevel;
	PrototypePixel.SamplerSourceMode = BaseAttributes.SamplerSourceMode;
	PrototypePixel.SamplerType = SamplerType;
	PrototypePixel.PrecisionFlags = BaseAttributes.Precision;
	PrototypePixel.bAutomaticViewMipBias = ViewMipBias.IsSet();

	// With no view mip bias to apply there is nothing stage dependent about this read, so emit it directly rather than a
	// StageSwitch whose arms would all be identical.
	if (!ViewMipBias.IsSet())
	{
		return EmitPrototype(*this, PrototypePixel);
	}

	// Vertex shaders do not get automatic view mip bias, matching the non-pixel-frequency gate in
	// FHLSLMaterialTranslator::TextureSample.  Clearing the flag rather than just skipping the bias below matters,
	// because it also selects between the view's mip-biased shared samplers and the material's unbiased group
	// samplers when sampling through a shared sampler (see LowerSharedSamplerState).
	FTextureRead PrototypeVertex = PrototypePixel;
	PrototypeVertex.bAutomaticViewMipBias = false;

	if (RequiresManualViewMipBias(ViewMipBias, BaseAttributes.SamplerSourceMode))
	{
		PrototypePixel.MipValue = Add(MipLevel, ViewMipBias.Bias);
	}

	const FValueRef VertexRead = EmitPrototype(*this, PrototypeVertex);
	const FValueRef PixelRead = EmitPrototype(*this, PrototypePixel);

	FStageSwitch StageSwitch = MakePrototype<FStageSwitch>(PrototypePixel.Type);
	StageSwitch.Args[Stage_Vertex] = VertexRead;
	StageSwitch.Args[Stage_Pixel] = PixelRead;
	StageSwitch.Args[Stage_Compute] = PixelRead;

	return EmitPrototype(*this, StageSwitch);
}

FValueRef FEmitter::TextureSampleBias(FValueRef Texture, FValueRef TexCoord, FValueRef MipBias, const FTextureViewMipBias& ViewMipBias, const FTextureSampleAttributes& BaseAttributes)
{
	if (IsAnyNull(Texture, TexCoord, MipBias))
	{
		return {};
	}

	MipBias = CastToFloatKind(MipBias);

	if (FValueRef ErrorValue = Check(CheckIsTexture(Texture), TexCoord, MipBias))
	{
		return ErrorValue;
	}

	ConvertTexCoordForSampling(*this, Texture, TexCoord, BaseAttributes.SamplerSourceMode);

	if (TexCoord.IsNullOrPoison())
	{
		return TexCoord;
	}

	const EMaterialSamplerType SamplerType = ResolveSamplerType(BaseAttributes.SamplerType);

	if (RequiresManualViewMipBias(ViewMipBias, BaseAttributes.SamplerSourceMode))
	{
		MipBias = Add(MipBias, ViewMipBias.Bias);
	}

	FTextureRead PrototypePixel = MakePrototype<FTextureRead>(FType::MakeFloatVector(4));
	PrototypePixel.TextureUniform = Texture;
	PrototypePixel.TexCoord = TexCoord;
	PrototypePixel.MipValue = MipBias;
	PrototypePixel.Mode = ETextureReadMode::MipBias;
	PrototypePixel.SamplerSourceMode = BaseAttributes.SamplerSourceMode;
	PrototypePixel.SamplerType = SamplerType;
	PrototypePixel.PrecisionFlags = BaseAttributes.Precision;
	PrototypePixel.bAutomaticViewMipBias = ViewMipBias.IsSet();

	FTextureRead PrototypeCompute = PrototypePixel;

	// Demote any LWC that the analytical derivative chain introduces. Texture sampler grad inputs only consume float.
	FValueRef AnalyticalDdx = CastToFloatKind(TryAnalyticalPartialDerivative(TexCoord, EDerivativeAxis::X));
	FValueRef AnalyticalDdy = AnalyticalDdx.IsValid() ? CastToFloatKind(TryAnalyticalPartialDerivative(TexCoord, EDerivativeAxis::Y)) : FValueRef{};
	const bool bHasAnalyticDerivatives = AnalyticalDdy.IsValid(); // we checked DDX already

	if (bHasAnalyticDerivatives)
	{
		const FValueRef Exp2MipBias = Exponential2(MipBias);
		PrototypeCompute.Mode = ETextureReadMode::Derivatives;
		PrototypeCompute.MipValue = {}; // bias is baked into the scaled derivatives below
		PrototypeCompute.TexCoordDdx = Multiply(AnalyticalDdx, Exp2MipBias);
		PrototypeCompute.TexCoordDdy = Multiply(AnalyticalDdy, Exp2MipBias);
	}
	// else: PrototypeCompute keeps Mode=MipBias and MipValue from the PrototypePixel copy.

	FStageSwitch StageSwitch = MakePrototype<FStageSwitch>(PrototypePixel.Type);
	StageSwitch.Args[Stage_Vertex] = AnalysisError(PrototypePixel.Type, TEXTVIEW("TextureSampleMipBias is only supported in the pixel shader"));
	StageSwitch.Args[Stage_Pixel] = EmitPrototype(*this, PrototypePixel);
	StageSwitch.Args[Stage_Compute] = EmitPrototype(*this, PrototypeCompute);

	return EmitPrototype(*this, StageSwitch);
}

FValueRef FEmitter::TextureSampleGrad(FValueRef Texture, FValueRef TexCoord, FValueRef TexCoordDdx, FValueRef TexCoordDdy, const FTextureViewMipBias& ViewMipBias, const FTextureSampleAttributes& BaseAttributes)
{
	if (IsAnyNull(Texture, TexCoord, TexCoordDdx, TexCoordDdy))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(CheckIsTexture(Texture), TexCoord, CheckIsPrimitive(TexCoordDdx), CheckIsPrimitive(TexCoordDdy)))
	{
		return ErrorValue;
	}

	ConvertTexCoordForSampling(*this, Texture, TexCoord, BaseAttributes.SamplerSourceMode);

	if (TexCoord.IsNullOrPoison())
	{
		return TexCoord;
	}

	const EMaterialSamplerType SamplerType = ResolveSamplerType(BaseAttributes.SamplerType);

	FTextureRead Prototype = MakePrototype<FTextureRead>(FType::MakeFloatVector(4));
	Prototype.TextureUniform = Texture;
	Prototype.TexCoord = TexCoord;
	Prototype.TexCoordDdx = TexCoordDdx;
	Prototype.TexCoordDdy = TexCoordDdy;
	Prototype.Mode = ETextureReadMode::Derivatives;
	Prototype.SamplerSourceMode = BaseAttributes.SamplerSourceMode;
	Prototype.SamplerType = SamplerType;
	Prototype.PrecisionFlags = BaseAttributes.Precision;
	Prototype.bAutomaticViewMipBias = ViewMipBias.IsSet();

	if (RequiresManualViewMipBias(ViewMipBias, BaseAttributes.SamplerSourceMode))
	{
		const FValueRef DerivativeScale = ViewMipBias.DerivativeScale ? ViewMipBias.DerivativeScale : Exponential2(ViewMipBias.Bias);
		Prototype.TexCoordDdx = Multiply(Prototype.TexCoordDdx, DerivativeScale);
		Prototype.TexCoordDdy = Multiply(Prototype.TexCoordDdy, DerivativeScale);
	}

	FValueRef SampledValue = EmitPrototype(*this, Prototype);

	// Vertex shaders sample at MIP 0 regardless of the user's gradients, mirroring legacy behavior.
	FTextureRead PrototypeVertex = Prototype;
	PrototypeVertex.Mode = ETextureReadMode::MipLevel;
	PrototypeVertex.MipValue = ConstantZero(EScalarKind::Float);
	PrototypeVertex.TexCoordDdx = {};
	PrototypeVertex.TexCoordDdy = {};
	PrototypeVertex.bAutomaticViewMipBias = false;

	FStageSwitch StageSwitch = MakePrototype<FStageSwitch>(Prototype.Type);
	StageSwitch.Args[Stage_Vertex] = EmitPrototype(*this, PrototypeVertex);
	StageSwitch.Args[Stage_Pixel] = SampledValue;
	StageSwitch.Args[Stage_Compute] = SampledValue;
	return EmitPrototype(*this, StageSwitch);
}

FValueRef FEmitter::PartialDerivative(FValueRef Value, EDerivativeAxis Axis)
{
	if (Value.IsNullOrPoison())
	{
		return Value;
	}

	// Differentiation is only valid on primitive types.
	if (!Value->Type.IsAnyFloat())
	{
		return Errorf(Value, TEXT("Trying to differentiate a value of type `%s` is invalid. Expected a float type."), *Value->Type.GetSpelling());
	}

	// Make the hardware derivative instruction.
	FPartialDerivative HwDerivativeProto = MakePrototype<FPartialDerivative>(Value->Type);
	HwDerivativeProto.Arg = Value;
	HwDerivativeProto.Axis = Axis;
	HwDerivativeProto.bHardwareDerivative = true;
	FValueRef HwDerivative = EmitPrototype(*this, HwDerivativeProto);

	// Compute the analytical derivative for stages that don't support hardware derivatives.
	// Falls back to hardware derivative if we have no analytic derivatives for the expression.
	FValueRef AnalyticalDerivative = TryAnalyticalPartialDerivative(Value, Axis);
	if (!AnalyticalDerivative.IsValid())
	{
		AnalyticalDerivative = HwDerivative;
	}

	// Emit the stage switch instruction so that analytical derivatives are used on stages that support it and hardware
	// derivatives in the other stages.  Note that hardware derivatives throw errors on the vertex stage downstream, but
	// we don't know if the expression is reached in that stage until the ValueAnalyzer runs.
	FValueRef StageValues[NumStages] = {};
	for (int i = 0; i < NumStages; ++i)
	{
		StageValues[i] = (i == Stage_Compute) ? AnalyticalDerivative : HwDerivative;
	}
	return StageSwitch(Value->Type, StageValues);
}

static FValueRef AnalyticalPartialDerivativeImpl(FEmitter& E, FValueRef Value, EDerivativeAxis Axis, bool bReportErrors);

static FValue* DifferentiateOperator(FEmitter& E, FOperator* Op, EDerivativeAxis Axis, bool bReportErrors)
{
	EScalarKind OpScalarKind = Op->Type.GetPrimitive().ScalarKind;

	// Considering an operator acting on f(x), g(x) and h(x) arguments (e.g. "f(x) + g(x)"),
	// calculate base terms and their partial derivatives.
	EOperator OpOp = Op->Op;
	FValue* F = Op->AArg;
	FValue* G = Op->BArg;
	FValue* H = Op->CArg;

	if (OpOp == BO_Multiply && Op->BArg->IsA(VK_Operator) && Op->BArg->As<FOperator>()->Op == UO_Reciprocal)
	{
		// Special case for a multiply by a reciprocal:  differentiate it as a divide, which is more efficient
		// than chaining the differentiations.  This case is expected frequently, as Divide by a uniform automatically
		// emits this pattern of ops to allow the reciprocal to be computed in a preshader.
		FOperator* BOp = Op->BArg->As<FOperator>();

		OpOp = EOperator::BO_Divide;
		F = Op->AArg;
		G = BOp->AArg;
		H = nullptr;
	}

	// Pre-differentiate all operands.
	// Note: Avoid making derivative for first argument F when it is a boolean (eg TO_Select).
	const FValueRef dF = F && !F->Type.IsBoolean() ? AnalyticalPartialDerivativeImpl(E, F, Axis, bReportErrors) : FValueRef{};
	const FValueRef dG = AnalyticalPartialDerivativeImpl(E, G, Axis, bReportErrors);
	const FValueRef dH = AnalyticalPartialDerivativeImpl(E, H, Axis, bReportErrors);

	// Convenience local functions as multiplications and division operations are common in derivatives.
	auto Zero = [&E, OpScalarKind] () { return E.ConstantZero(OpScalarKind); };
	auto One = [&E, OpScalarKind] () { return E.ConstantOne(OpScalarKind); };
	auto Constant = [&E, OpScalarKind] (TDouble Scalar) { return E.ConstantScalar(OpScalarKind, Scalar); };

	// Some constants
	constexpr TDouble Ln2 = 0.69314718055994530941723212145818;
	constexpr TDouble Ln10 = 2.3025850929940456840179914546844;
	
	switch (OpOp)
	{
		// d/dx -f(x) = -f'(x)
		case UO_Negate:
			return E.Negate(dF);

		// d/dx |f(x)| = f(x) f'(x) / |f(x)|
		case UO_Abs:
			return E.Divide(E.Multiply(F, dF), Op);

		// d/dx arccos(f(x)) = -1 / sqrt(1 - f(x)^2) * f'(x)
		case UO_ACos:
		case UO_ACosFast:
			return E.Negate(E.Divide(dF, E.Sqrt(E.Subtract(One(), E.Multiply(F, F)))));
			
		// d/dx acosh(f(x)) = 1 / sqrt(f(x)^2 - 1) * f'(x)
		case UO_ACosh:
			return E.Divide(dF, E.Sqrt(E.Subtract(E.Multiply(F, F), One())));
			
		// d/dx arcsin(f(x)) = 1 / sqrt(1 - f(x)^2) * f'(x)
		case UO_ASin:
		case UO_ASinFast:
			return E.Divide(dF, E.Sqrt(E.Subtract(One(), E.Multiply(F, F))));
		
		// d/dx asinh(f(x)) = 1 / sqrt(f(x)^2 + 1) * f'(x)
		case UO_ASinh:
			return E.Divide(dF, E.Sqrt(E.Add(E.Multiply(F, F), One())));

		// d/dx arctan(f(x)) = 1 / (1 + f(x)^2) * f'(x)
		case UO_ATan:
		case UO_ATanFast:
			return E.Divide(dF, E.Add(One(), E.Multiply(F, F)));

    	// d/dx atanh(f(x)) = f'(x) / (1 - f(x)^2)
		case UO_ATanh:
    		return E.Divide(dF, E.Subtract(One(), E.Multiply(F, F)));

		// d/dx cos(f(x)) = -sin(f(x)) * f'(x)
		case UO_Cos:
			return E.Negate(E.Multiply(E.Sin(F), dF));

		// d/dx cosh(f(x)) = sinh(f(x)) * f'(x)
		case UO_Cosh:
			return E.Multiply(E.Sinh(F), dF);

		// d/dx e^f(x) = e^f(x) * f'(x)
		case UO_Exponential:
			return E.Multiply(Op, dF);

		// d/dx 2^f(x) = ln(2) * 2^f(x) * f'(x)
		case UO_Exponential2:
			return E.Multiply(E.Multiply(Constant(Ln2), Op), dF);

		// d/dx frac(f(x)) = f'(x), since frac(x) = x - floor(x)
		case UO_Frac:
			return E.Cast(dF, Op->Type);

		// d/dx |f(x)| = dot(f(x), f'(x)) / |f(x)|
		case UO_Length:
			return E.Divide(E.Dot(F, dF), Op);

		// d/dx normalize(f(x)) = (f'(x) - n * (n . f'(x))) / |f(x)|, where n = normalize(f(x)).
		// Explicitly cast inputs to float to avoid LWC math -- normalize downcasts to float, and there's no reason to pay extra overhead.
		case UO_Normalize:
			return E.Divide(E.Subtract(E.CastToFloatKind(dF), E.Multiply(Op, E.Dot(Op, E.CastToFloatKind(dF)))), E.Length(E.CastToFloatKind(F)));

		// d/dx log(f(x)) = 1 / f(x) * f'(x)
		case UO_Logarithm:
			return E.Divide(dF, F);

		// d/dx log2(f(x)) = 1 / (f(x) * ln(2)) * f'(x)
		case UO_Logarithm2:
			return E.Divide(dF, E.Multiply(F, Constant(Ln2)));

		// d/dx log10(f(x)) = 1 / (f(x) * ln(10)) * f'(x)
		case UO_Logarithm10:
			return E.Divide(dF, E.Multiply(F, Constant(Ln10)));

		// d/dx saturate(f(x)) = f'(x) if f(x) is inside (0-1) range, 0 otherwise
		case UO_Saturate:
			return E.Select(E.And(
							E.LessThan(Zero(), F), // 0 < f(x)
							E.LessThan(F, One())), // f(x) < 1
						dF, Zero());

		// d/dx sin(f(x)) = cos(f(x)) * f'(x)
		case UO_Sin:
			return E.Multiply(E.Cos(F), dF);
		
		// d/dx sinh(f(x)) = cosh(f(x)) * f'(x)
		case UO_Sinh:
			return E.Multiply(E.Cosh(F), dF);

		// d/dx sqrt(f(x)) = 1 / (2 * sqrt(f(x))) * f'(x)
		case UO_Sqrt:
			return E.Divide(dF, E.Multiply(Constant(2), E.Sqrt(F)));

		// d/dx rcp(f(x)) = -1 / (f(x)^2) * f'(x) 
		case UO_Reciprocal:
		{
			FValueRef rcp = E.Reciprocal(F);
			return E.Multiply(E.Multiply(E.Negate(rcp), rcp), dF);
		}

		// d/dx rsqrt(f(x)) = -1 / (2 * sqrt(f(x)) * f(x)) * f'(x)
		case UO_Rsqrt:
			return E.Multiply(E.Multiply(E.ConstantFloat(-0.5f), E.Multiply(E.Rsqrt(F), E.Reciprocal(F))), dF);

		// d/dx tan(f(x)) = 1 / cos^2(f(x)) * f'(x)
		case UO_Tan:
		{
			FValue* CosVal = E.Cos(F);
			return E.Divide(dF, E.Multiply(CosVal, CosVal));
		}
		
		// d/dx tanh(f(x)) = (1 - tanh(f(x))^2) * f'(x)
		case UO_Tanh:
			return E.Multiply(E.Subtract(One(), E.Multiply(Op, Op)), dF);

		// These functions are piecewise constant, that is mostly constant with some
		// discontinuities. We assume they're always constant, as they're not differentiable
		// at the discontinuities.
		case UO_Ceil:
		case UO_Floor:
		case UO_Round:
		case UO_Truncate:
			return E.Cast(Zero(), Op->Type);

		// d/dx (f(x) + g(x)) = f'(x) + g'(x)
		case BO_Add:
			return E.Add(dF, dG);

		// d/dx (f(x) - g(x)) = f'(x) - g'(x)
		case BO_Subtract:
			return E.Subtract(dF, dG);

		// d/dx (f(x) * g(x)) = f'(x) * g(x) + f(x) * g'(x)
		case BO_Multiply:
			return E.Add(E.Multiply(dF, G), E.Multiply(F, dG));

		// d/dx matmul(f(x), g(x)) = matmul(f'(x), g(x)) + matmul(f(x), g'(x))
		case BO_MatrixMultiply:
			return E.Add(E.MatrixMultiply(dF, G), E.MatrixMultiply(F, dG));

		// d/dx (f(x) / g(x)) = (f'(x) * g(x) - f(x) * g'(x)) / g(x)^2
		case BO_Divide:
			if (dG.IsValid() && dG->AreAllNearlyZero())
			{
				// If the denominator is constant or uniform (fairly common), g'(x) will be zero, simplifying the above to
				// f'(x) / g(x), saving a couple math ops.  Implement this as a multiply by reciprocal, as the reciprocal
				// can be computed outside the shader.
				return E.Multiply(dF, E.Reciprocal(G));
			}
			else
			{
				return E.Divide(E.Subtract(E.Multiply(dF, G), E.Multiply(F, dG)), E.Multiply(G, G));
			}

		// fmod(f(x), g(x)) = f(x) - g(x) * floor(f(x) / g(x)).
		// Thus:
		//     d/dx fmod(f(x), g(x)) = f'(x) - g(x) * floor(f(x) / g(x))
		// since `floor` is piecewise constant.
		case BO_Fmod:
			return E.Subtract(dF, E.Multiply(dG, E.Operator(UO_Floor, E.Divide(F, G))));

		// d/dx max(f(x), g(x)) = f'(x) if f(x) > g(x), else g'(x)
		case BO_Max:
			return E.Select(E.Operator(BO_GreaterThan, F, G), dF, dG);

		// d/dx min(f(x), g(x)) = f'(x) if f(x) < g(x), else g'(x)
		case BO_Min:
			return E.Select(E.LessThan(F, G), dF, dG);

		// d/dx pow(f(x), g(x)) = f(x)^g(x) * (g'(x) * ln(f(x)) + g(x) * f'(x) / f(x))
		case BO_Pow:
		{
			FValue* Term1 = E.Multiply(dG, E.Logarithm(F)); // g'(x) * ln(f(x))
			FValue* Term2 = E.Divide(E.Multiply(G, dF), F); // g(x) * f'(x) / f(x)
			return E.Multiply(Op, E.Add(Term1, Term2));
		}

		// d/dx atan2(f(x), g(x)) = g(x) / (f(x)^2 + g(x)^2) * f'(x)  -  f(x) / (f(x)^2 + g(x)^2) * g'(x)
		case BO_ATan2:
		case BO_ATan2Fast:
		{
			FValue* Magnitude = E.Divide(One(), E.Add(E.Multiply(F, F), E.Multiply(G, G)));		// 1 / (f(x)^2 + g(x)^2)
			return E.Subtract(E.Multiply(E.Multiply(G, Magnitude), dF), E.Multiply(E.Multiply(F, Magnitude), dG));
		}

		// The multiplication rule applies for the dot product too.
		// d/dx (f(x) • g(x)) = f'(x) • g(x) + f(x) • g'(x)
		case BO_Dot:
			return E.Add(E.Operator(BO_Dot, dF, G), E.Operator(BO_Dot, F, dG));

		// The multiplication rule applies for the cross product too.
		// d/dx (f(x) × g(x)) = f'(x) × g(x) + f(x) × g'(x)
		case BO_Cross:
			return E.Add(E.Operator(BO_Cross, dF, G), E.Operator(BO_Cross, F, dG));

		// clamp(x, min, max) (F=x, min=G, max=H)
		// The derivative is defined when x is between min and max (f'(x)). At and outside
		// bounds, the clamp result is constant and thus the derivative is zero.
		case TO_Clamp:
			return E.Select(E.And(
					E.LessThan(G, F), 
					E.LessThan(F, H)),
				dF, Zero());

		// lerp(a, b, t) = a + t * (b - a)
		// d/dx lerp(f(x), g(x), h(x)) = f'(x) + d/dx (h(x) * ((g(x) - f(x)))
		// d/dx (h(x) * ((g(x) - f(x))) = h'(x) * ((g(x) - f(x))) + h(x) * (g'(x) - f'(x))
		case TO_Lerp:
			return E.Add(dF, 
					   E.Add(E.Multiply(dH, E.Subtract(G, F)), 
						   E.Multiply(H, E.Subtract(dG, dF))));

		// d/dx select(F, g(x), h(x)) = select(F, g'(x), h'(x))
		case TO_Select:
			return E.Select(F, dG, dH);

		// smoothstep(f(x), g(x), h(x)) = 3 z^2 - 2 z^3  with z = saturate((h - f) / (g - f))
		case TO_Smoothstep:
		{
			const FValueRef Z = E.Saturate(E.Divide(E.Subtract(H, F), E.Subtract(G, F)));
			const FValueRef dZ = AnalyticalPartialDerivativeImpl(E, Z, Axis, bReportErrors);
			// d/dx 3 z(x)^2 - 2 z(x)^3 = 6 * z(x) * z'(x) - 6 * z(x)^2 * z'(x) = 6 * (z(x) - z(x)^2) * z'(x)
			return E.Multiply(dZ, E.Multiply(Constant(6), E.Subtract(Z, E.Multiply(Z, Z))));
		}

		// these are either invalid or constant
		case UO_BitwiseNot:
		case UO_IsFinite:
		case UO_IsInf:
		case UO_IsNan:
		case UO_LWCTile:
		case UO_Sign:
		case BO_Modulo:
		case BO_BitwiseAnd:
		case BO_BitwiseOr:
		case BO_BitwiseXor:
		case BO_BitShiftLeft:
		case BO_BitShiftRight:
		case BO_Step:
			return E.Cast(Zero(), Op->Type);

		default:
			UE_MIR_UNREACHABLE();
	}
}

// Returns the switch of the derivatives of the arms of InSwitch on the same selector, InDifferentiateArm returning the
// derivative of an arm, or the first derivative that is null or invalid.
static FValueRef DifferentiateSwitch(FEmitter& InOutEmitter, FSwitch const& InSwitch, TFunctionRef<FValueRef(FValueRef)> InDifferentiateArm)
{
	const FValueRef DefaultDerivative = InDifferentiateArm(InSwitch.GetDefault());
	if (!DefaultDerivative.IsValid())
	{
		return DefaultDerivative;
	}

	TArray<FValueRef, TInlineAllocator<16>> CaseDerivatives;
	CaseDerivatives.Reserve(InSwitch.NumCases);
	for (int32 CaseIndex = 0; CaseIndex < InSwitch.NumCases; ++CaseIndex)
	{
		const FValueRef CaseDerivative = InDifferentiateArm(InSwitch.GetCase(CaseIndex));
		if (!CaseDerivative.IsValid())
		{
			return CaseDerivative;
		}
		CaseDerivatives.Add(CaseDerivative);
	}
	return InOutEmitter.Switch(InSwitch.GetSelector(), CaseDerivatives, DefaultDerivative, InSwitch.ControlHint);
}

static FValueRef AnalyticalPartialDerivativeImplInner(FEmitter& E, FValueRef Value, EDerivativeAxis Axis, bool bReportErrors)
{
	// Non-float values have no analytical derivative.
	if (!Value->Type.IsAnyFloat())
	{
		if (bReportErrors)
		{
			return E.Errorf(Value, TEXT("Trying to differentiate a value of type `%s` is invalid. Expected a float type."), *Value->Type.GetSpelling());
		}
		return E.Invalid();
	}

	switch (Value->Kind)
	{
		case VK_AnalysisError:
			return Value;

		case VK_Composite:
		{
			// Make a prototype composite to hold the derivatives of all its components
			FComposite* Derivative = MakeCompositePrototype(E, Value->Type, Value->Type.GetPrimitive().NumComponents());
			TArrayView<FValue*> DerivativeComponents = Derivative->GetMutableComponents();

			// Compute the derivative of each component. Bail out if any component is not analytically differentiable.
			TConstArrayView<FValue*> ValueComponents = Value->As<FComposite>()->GetComponents();
			for (int32 i = 0; i < ValueComponents.Num(); ++i)
			{
				FValueRef ComponentDerivative = AnalyticalPartialDerivativeImpl(E, ValueComponents[i], Axis, bReportErrors);
				// Cast derivative to the original component type to deal with any promotion to LWC in the derivative chain.
				ComponentDerivative = E.Cast(ComponentDerivative, ValueComponents[i]->Type);
				if (!ComponentDerivative.IsValid())
				{
					return ComponentDerivative;
				}
				DerivativeComponents[i] = ComponentDerivative.Value;
			}
			return EmitPrototype(E, *Derivative);
		}

		case VK_Operator:
			return DifferentiateOperator(E, Value->As<FOperator>(), Axis, bReportErrors);

		case VK_Branch:
		{
			FBranch* AsBranch = Value->As<FBranch>();
			const FValueRef TrueDerivative = AnalyticalPartialDerivativeImpl(E, AsBranch->TrueArg, Axis, bReportErrors);
			const FValueRef FalseDerivative = AnalyticalPartialDerivativeImpl(E, AsBranch->FalseArg, Axis, bReportErrors);
			return E.Branch(AsBranch->ConditionArg, TrueDerivative, FalseDerivative);
		}

		case VK_Switch:
			return DifferentiateSwitch(E, *Value->As<FSwitch>(), [&E, Axis, bReportErrors](FValueRef Arm) { return AnalyticalPartialDerivativeImpl(E, Arm, Axis, bReportErrors); });

		case VK_StageSwitch:
		{
			// For StageSwitch, we want to pass through and generate derivatives for its input.  We only need to do this for
			// the compute stage, because the analytic derivative code path is unreachable for the pixel and vertex stages.
			// To reach the analytic derivative code path in the first place, there will have been a higher level stage switch,
			// which will already have chosen a different hardware derivative path for the pixel shader, or thrown an error for
			// the vertex shader, where explicit derivatives are disallowed completely.
			//
			// For the other stages, we use a raw FInvalid so that, in the event the assumption above is violated and the value
			// is reached, the debug-break-on-invalid cvar isn't tripped (since this is a non-error unreachable value).
			FStageSwitch* AsStageSwitch = Value->As<FStageSwitch>();
			const FValueRef ComputeDerivative = AnalyticalPartialDerivativeImpl(E, AsStageSwitch->Args[Stage_Compute], Axis, bReportErrors);
			if (!ComputeDerivative.IsValid())
			{
				return ComputeDerivative;
			}

			TStaticArray<FValueRef, NumStages> StageDerivatives;
			for (int32 StageIndex = 0; StageIndex < NumStages; StageIndex++)
			{
				StageDerivatives[StageIndex] = StageIndex == Stage_Compute ? ComputeDerivative : E.GetInvalid();
			}
			return E.StageSwitch(Value->Type, StageDerivatives);
		}

		case VK_Subscript:
		{
			FSubscript* AsSubscript = Value->As<FSubscript>();

			// A tuple isn't differentiable as a whole (its other elements may not even be float), so read the element out of
			// each arm of the branch, or out of the side effect, producing the tuple and differentiate that instead. A tuple
			// held by another tuple is followed down to the producer of the outermost one, gathering the path of the element.
			// Subscripts of tuple composites fold to the element and stage switches are hoisted, leaving branches and side effects.
			//
			// E.g. with T = Branch(C, Tuple(Tuple(A, I), B), Tuple(Tuple(D, J), E)), where A and D are floats and I and J ints,
			// the derivative of T[0][0] follows T[0] down to T with the path [0, 0], reads it out of each arm of the branch,
			// giving A and D, and returns Branch(C, Derivative(A), Derivative(D)).
			if (AsSubscript->Arg->Type.AsTuple())
			{
				TArray<int32, TInlineAllocator<4>> Path{ AsSubscript->Index };
				FValue* Tuple = AsSubscript->Arg;

				// Walk down the tuples holding the element to the outermost one, collecting the path of the element in it.
				for (const FSubscript* Outer = Tuple->As<FSubscript>(); Outer && Outer->Arg->Type.AsTuple(); Outer = Tuple->As<FSubscript>())
				{
					Path.Insert(Outer->Index, 0);
					Tuple = Outer->Arg;
				}

				// Reads the element at Path out of a value of the outermost tuple's type (e.g. an arm of its branch).
				auto ReadElement = [&E, &Path](FValueRef From)
				{
					for (int32 Index : Path)
					{
						From = E.Subscript(From, Index);
					}
					return From;
				};

				// A missing stage's error is deferred to analysis, reported only if this element is live.
				if (Tuple->IsA(VK_AnalysisError))
				{
					return Value;
				}
				if (const FBranch* TupleBranch = Tuple->As<FBranch>())
				{
					const FValueRef TrueDerivative = AnalyticalPartialDerivativeImpl(E, ReadElement(TupleBranch->TrueArg), Axis, bReportErrors);
					const FValueRef FalseDerivative = AnalyticalPartialDerivativeImpl(E, ReadElement(TupleBranch->FalseArg), Axis, bReportErrors);
					return E.Branch(TupleBranch->ConditionArg, TrueDerivative, FalseDerivative);
				}
				if (FSwitch const* TupleSwitch = Tuple->As<FSwitch>())
				{
					return DifferentiateSwitch(E, *TupleSwitch, [&E, &ReadElement, Axis, bReportErrors](FValueRef Arm) { return AnalyticalPartialDerivativeImpl(E, ReadElement(Arm), Axis, bReportErrors); });
				}
				if (const FSideEffect* TupleSideEffect = Tuple->As<FSideEffect>())
				{
					const FValueRef ElementDerivative = AnalyticalPartialDerivativeImpl(E, ReadElement(TupleSideEffect->PassthroughValue), Axis, bReportErrors);
					return ElementDerivative.IsValid() ? E.SideEffect(ElementDerivative, TupleSideEffect->SideEffectValue) : ElementDerivative;
				}

				// Like the value of a primitive loop, what a loop carries has no analytical derivative.
				if (Tuple->IsA(VK_Loop) || Tuple->IsA(VK_LoopIterationValue))
				{
					return {};
				}
				return bReportErrors ? E.Errorf(Value, TEXT("Cannot differentiate an element of this tuple.")) : FValueRef{};
			}

			return E.Subscript(AnalyticalPartialDerivativeImpl(E, AsSubscript->Arg, Axis, bReportErrors), AsSubscript->Index);
		}

		case VK_Scalar:
		{
			FScalar* AsScalar = Value->As<FScalar>();
			return E.Cast(AnalyticalPartialDerivativeImpl(E, AsScalar->Arg, Axis, bReportErrors), AsScalar->Type);
		}

		case VK_SideEffect:
		{
			// The derivative of the passthrough value, keeping the side effect alive.
			FSideEffect* AsSideEffect = Value->As<FSideEffect>();
			const FValueRef PassthroughDerivative = AnalyticalPartialDerivativeImpl(E, AsSideEffect->PassthroughValue, Axis, bReportErrors);
			return PassthroughDerivative.IsValid() ? E.SideEffect(PassthroughDerivative, AsSideEffect->SideEffectValue) : PassthroughDerivative;
		}

		case VK_PrecisionCast:
		{
			// The precision wrapper is a typeless passthrough -- the derivative is just the operand's derivative.
			FPrecisionCast* AsCast = Value->As<FPrecisionCast>();
			return AnalyticalPartialDerivativeImpl(E, AsCast->Arg, Axis, bReportErrors);
		}

		case VK_ApplyAddressMode:
		{
			// The address mode wrap is a piecewise identity, so its derivative is the operand's derivative demoted to float. 
			// The wrap seam discontinuity is deliberately ignored, matching the legacy translator.
			FApplyAddressMode* AsApplyAddressMode = Value->As<FApplyAddressMode>();
			return E.Cast(AnalyticalPartialDerivativeImpl(E, AsApplyAddressMode->Arg, Axis, bReportErrors), Value->Type);
		}

		case VK_Extern:
		{
			FExtern* AsExtern = Value->As<FExtern>();
			const FExternInfo& Info = AsExtern->GetInfo();

			// Externs implemented as a passthrough (for analyze purposes) should return the analytic derivative of the underlying argument.
			if ((Info.Flags & MIR::EExternFlags::PassthroughDifferentials) != MIR::EExternFlags::None)
			{
				TConstArrayView<FValue*> Args = AsExtern->GetArguments();
				check(!Args.IsEmpty());
				return AnalyticalPartialDerivativeImpl(E, Args[0], Axis, bReportErrors);
			}

			const FType DerivativeType = !Info.DifferentialType.IsPoison() ? Info.DifferentialType : Info.Type;

			if ((Info.Flags & MIR::EExternFlags::ZeroDifferentials) != MIR::EExternFlags::None)
			{
				return E.ConstantDefault(DerivativeType);
			}
			else if ((Info.Flags & MIR::EExternFlags::NoDifferentials) != MIR::EExternFlags::None)
			{
				if (bReportErrors)
				{
					return E.Errorf(Value, TEXT("Extern '%s' does not support analytical partial derivatives."), Info.Name.GetData());
				}
				return {};
			}

			FPartialDerivative DerivativeProto = MakePrototype<FPartialDerivative>(DerivativeType);
			DerivativeProto.Arg = Value;
			DerivativeProto.Axis = Axis;

			return EmitPrototype(E, DerivativeProto);
		}

		case VK_GetVertexInterpolator:
		{
			FPartialDerivative DerivativeProto = MakePrototype<FPartialDerivative>(Value->Type);
			DerivativeProto.Arg = Value;
			DerivativeProto.Axis = Axis;
			return EmitPrototype(E, DerivativeProto);
		}

		// None of these have a closed form derivative: the contents of a texture or of an HLSL function body are opaque to us.
		// Any analytical derivative chain should terminate here (as it does in the legacy translator).
		case VK_TextureRead:
		case VK_Call:
		case VK_CallParameterOutput:
		case VK_FunctionParameter:
		case VK_PartialDerivative:
			return {};

		// A loop iteration value depends on the previous iterations, which an analytical derivative chain cannot follow.
		case VK_LoopIterationValue:
		case VK_Loop:
			return {};

		// Finally, these values are uniform (constant) so their derivative is always zero.
		case VK_Constant:
		case VK_PrimitiveUniformRef:
			return E.Cast(E.ConstantZero(Value->Type.GetPrimitive().ScalarKind), Value->Type);

		default:
			UE_MIR_UNREACHABLE();
	}
}

static FValueRef AnalyticalPartialDerivativeImpl(FEmitter& E, FValueRef Value, EDerivativeAxis Axis, bool bReportErrors)
{
	// Transparently propagate null or poison-typed inputs without touching the cache.
	if (Value.IsNullOrPoison())
	{
		return Value;
	}

	// Cache failures because shared non-differentiable subtrees otherwise cause exponential re-traversal.
	FValueRef CachedResult;
	if (FEmitter::FPrivate::FindAnalyticalDerivative(E, Value.Value, Axis, bReportErrors, CachedResult))
	{
		return CachedResult;
	}

	const FValueRef Result = AnalyticalPartialDerivativeImplInner(E, Value, Axis, bReportErrors);
	FEmitter::FPrivate::CacheAnalyticalDerivative(E, Value.Value, Axis, bReportErrors, Result);
	return Result;
}

FValueRef FEmitter::AnalyticalPartialDerivative(FValueRef Value, EDerivativeAxis Axis)
{
	return AnalyticalPartialDerivativeImpl(*this, Value, Axis, /*bReportErrors=*/ true);
}

FValueRef FEmitter::TryAnalyticalPartialDerivative(FValueRef Value, EDerivativeAxis Axis)
{
	return AnalyticalPartialDerivativeImpl(*this, Value, Axis, /*bReportErrors=*/ false);
}

FValueRef FEmitter::VertexInterpolator(FValueRef VertexValue)
{
	// Cast the incoming vertex value to a float scalar or vector
	VertexValue = CastToFloatKind(CheckIsScalarOrVector(VertexValue));
	if (VertexValue.IsNullOrPoison())
	{
		return VertexValue;
	}

	// This is a stage-specific terminal (always writes from the vertex stage), so peel any
	// StageSwitch wrapping the incoming value to its vertex arm.
	VertexValue = VertexValue.To(VertexValue->GetStageValue(MIR::Stage_Vertex));

	// Create the paired vertex write and interpolated read.
	FSetVertexInterpolator SetInstrProto = MakePrototype<FSetVertexInterpolator>(FType::MakeVoid());
	SetInstrProto.Arg = VertexValue;
	checkf(VertexInterpolatorsEntryPointIndex != INDEX_NONE && Module->GetEntryPoint(VertexInterpolatorsEntryPointIndex).Stage == MIR::Stage_Vertex, TEXT("Vertex interpolators require a vertex stage entry point to be evaluated in."));
	SetInstrProto.EntryPointIndex = VertexInterpolatorsEntryPointIndex;

	FGetVertexInterpolator GetInstrProto = MakePrototype<FGetVertexInterpolator>(VertexValue->Type);
	GetInstrProto.SetInstr = EmitPrototype(*this, SetInstrProto)->As<FSetVertexInterpolator>();
	FValueRef InterpolatedValue = EmitPrototype(*this, GetInstrProto);

	return StageSwitch(VertexValue->Type, VertexValue, InterpolatedValue, InterpolatedValue);
}

static void SetFunctionFromDesc(FFunction& Function, FFunctionKind Kind, const FFunctionDesc& Desc)
{
	// Function signatures are spelled in the generated code, where tuples have no type.
	checkf(!Desc.ReturnType.AsTuple(), TEXT("Function '%.*s' cannot return a tuple."), Desc.Name.Len(), Desc.Name.GetData());
	for (uint32 i = 0; i < Desc.GetNumParameters(); ++i)
	{
		checkf(!Desc.Parameters[i].Type.AsTuple(), TEXT("Parameter %u of function '%.*s' cannot be a tuple."), i, Desc.Name.Len(), Desc.Name.GetData());
	}

	Function.Kind = Kind;
	Function.Name = Desc.Name;
	Function.NumInputOnlyParams = Desc.NumInputOnlyParams;
	Function.NumInputAndOutputParams = Desc.NumInputOnlyParams + Desc.NumInputOutputParams;
	Function.NumParameters = Function.NumInputAndOutputParams + Desc.NumOutputOnlyParams;
	Function.ReturnType = Desc.ReturnType;
	Function.bPure = Desc.bPure;

	// Copy over the parameter declarations from the description to the function prototype
	for (uint32 i = 0; i < Function.NumParameters; ++i)
	{
		Function.Parameters[i] = Desc.Parameters[i];
	} 
}

FFunction* FEmitter::FunctionHLSL(const FFunctionHLSLDesc& Desc)
{
	check(Desc.GetNumParameters() <= MIR::MaxNumFunctionParameters);

	FStringView TrimmedPreamble = Desc.Preamble.TrimStartAndEnd();

	FFunctionHLSL Prototype = {};
	SetFunctionFromDesc(Prototype, FFunctionKind::HLSL, Desc);
	Prototype.Code = Desc.Code;
	Prototype.Preamble = TrimmedPreamble;
	Prototype.Defines = Desc.Defines;
	Prototype.Includes = Desc.Includes;

	// Return existing function if an equivalent one was already emitted.
	if (FFunctionHLSL* const* Found = FunctionHLSLSet.Find(&Prototype))
	{
		return *Found;
	}

	// Create the new MIR HLSL function instance and set it up
	FFunctionHLSL* Function = new (FPrivate::Allocate(*this, sizeof(FFunctionHLSL), alignof(FFunctionHLSL))) FFunctionHLSL { Prototype };
	Function->Name = Module->InternString(Function->Name);
	Function->Code = Module->InternString(Desc.Code);
	Function->Preamble = Module->InternString(TrimmedPreamble);
	Function->Defines = MakeArrayCopy(*this, Desc.Defines);
	Function->Includes = MakeArrayCopy(*this, Desc.Includes);

	FunctionHLSLSet.Add(Function);
	return Function;
}

uint32 FEmitter::FFunctionHLSLKeyFuncs::GetKeyHash(const FFunctionHLSL* Key)
{
	return GetTypeHash(*Key);
}

// Returns the error value if any argument is a tuple, null otherwise. Tuples can only be subscripted, branched, looped
// over or passed through, so calls and externs don't take them.
static FValueRef CheckNoTupleArguments(FEmitter& Emitter, TConstArrayView<FValue*> Arguments)
{
	for (FValue* Argument : Arguments)
	{
		if (Argument && Argument->Type.AsTuple())
		{
			return Emitter.Errorf(Argument, TEXT("A value of type '%s' cannot be passed as an argument. Tuples can only be subscripted, branched, looped over or passed through."), *Argument->Type.GetSpelling());
		}
	}
	return {};
}

FValueRef FEmitter::Call(FFunction* Function, TConstArrayView<FValueRef> InputArguments)
{
	if (!Function)
	{
		return Invalid();
	}

	if (InputArguments.Num() != Function->NumInputAndOutputParams)
	{
		return Errorf(TEXT("Function called with incorrect number of arguments. Expected %d but got %d."), Function->NumInputAndOutputParams, InputArguments.Num());
	}

	if (IsAnyNull(InputArguments))
	{
		return {};
	}
	if (FValueRef ErrorValue = Check(InputArguments))
	{
		return ErrorValue;
	}

	FCall Call = MakePrototype<FCall>(Function->ReturnType);
	Call.Function = Function;
	Call.NumArguments = InputArguments.Num();

	for (int i = 0; i < InputArguments.Num(); ++i)
	{
		Call.Arguments[i] = InputArguments[i];
	}
	if (FValueRef ErrorValue = CheckNoTupleArguments(*this, { Call.Arguments, Call.NumArguments }))
	{
		return ErrorValue;
	}

	return EmitPrototype(*this, Call);
}

FValueRef FEmitter::CallParameterOutput(FValueRef InCall, uint32 ParameterIndex)
{
	if (InCall.IsNullOrPoison())
	{
		return InCall;
	}

	FCall* Call = InCall->As<FCall>();
	if (!Call)
	{
		return InCall.To(Errorf(TEXT("Expected function call, found a '%s' value instead."), MIR::LexToString(InCall->Kind)));
	}
	
	if (ParameterIndex >= Call->Function->GetNumOutputParameters())
	{
		return Errorf(InCall, TEXT("Invalid output index %d. Function has %d outputs."), ParameterIndex, Call->Function->GetNumOutputParameters());
	}

	FCallParameterOutput Proto = MakePrototype<FCallParameterOutput>(Call->Function->GetOutputParameter(ParameterIndex).Type);
	Proto.Call = Call;
	Proto.Index = ParameterIndex;

	return EmitPrototype(*this, Proto);
}

FFunction* FEmitter::BeginFunctionGraph(FFunctionGraphDesc const& InDesc)
{
	check(InDesc.GetNumParameters() <= MIR::MaxNumFunctionParameters);

	if (InDesc.NumInputOutputParams != 0 || InDesc.NumOutputOnlyParams != 0)
	{
		(void)Errorf(TEXT("Graph function '%.*s': only input-only parameters are supported."), InDesc.Name.Len(), InDesc.Name.GetData());
		return nullptr;
	}

	// A texture parameter would need its sampler passed alongside it at every call and read in the body, which graph
	// functions do not do. Reject it rather than print a declaration the call sites do not match.
	for (uint32 ParameterIndex = 0; ParameterIndex < InDesc.GetNumParameters(); ++ParameterIndex)
	{
		if (InDesc.Parameters[ParameterIndex].Type.IsTexture())
		{
			(void)Errorf(TEXT("Graph function '%.*s': texture parameter '%s' is not supported."), InDesc.Name.Len(), InDesc.Name.GetData(), *InDesc.Parameters[ParameterIndex].Name.ToString());
			return nullptr;
		}
	}

	if (InDesc.BodyStage != MIR::Stage_Pixel && InDesc.BodyStage != MIR::Stage_Compute)
	{
		(void)Errorf(TEXT("Graph function '%.*s': the body must be built for the pixel or compute stage."), InDesc.Name.Len(), InDesc.Name.GetData());
		return nullptr;
	}

	FFunctionGraph* Function = new (FPrivate::Allocate(*this, sizeof(FFunctionGraph), alignof(FFunctionGraph))) FFunctionGraph{};
	SetFunctionFromDesc(*Function, FFunctionKind::Graph, InDesc);
	Function->Name = Module->InternString(InDesc.Name);
	Function->UniqueId = Module->AllocateFunctionUniqueId();
	Function->EntryPointIndex = Module->AddEntryPoint(Function->Name, InDesc.BodyStage, 1);
	Module->GetEntryPoint(Function->EntryPointIndex).Function = Function;

	Module->AddFunctionGraph(Function);
	return Function;
}

FValueRef FEmitter::FunctionParameter(FFunction const* InFunction, int32 InIndex)
{
	if (!InFunction)
	{
		return Invalid();
	}

	if (InFunction->Kind != FFunctionKind::Graph)
	{
		return Errorf(TEXT("Function '%.*s' is not a graph function, its parameters cannot be read."), InFunction->Name.Len(), InFunction->Name.GetData());
	}

	if (InIndex < 0 || InIndex >= static_cast<int32>(InFunction->NumInputAndOutputParams))
	{
		return Errorf(TEXT("Function '%.*s' has no input parameter %d."), InFunction->Name.Len(), InFunction->Name.GetData(), InIndex);
	}

	FFunctionParameterValue Proto = MakePrototype<FFunctionParameterValue>(InFunction->Parameters[InIndex].Type);
	Proto.Function = InFunction;
	Proto.ParameterIndex = InIndex;
	return EmitPrototype(*this, Proto);
}

bool FEmitter::EndFunctionGraph(FFunction* InFunction, FValueRef InReturnValue)
{
	if (!InFunction || InFunction->Kind != FFunctionKind::Graph)
	{
		(void)Error(TEXT("EndFunctionGraph requires a function declared with BeginFunctionGraph."));
		return false;
	}
	FFunctionGraph* Function = static_cast<FFunctionGraph*>(InFunction);

	if (!InReturnValue)
	{
		(void)Errorf(TEXT("Graph function '%.*s' has no return value."), Function->Name.Len(), Function->Name.GetData());
		return false;
	}

	// A poison return value already carries its own error.
	const FValueRef ReturnValue = Cast(InReturnValue, Function->ReturnType);
	if (ReturnValue.IsNullOrPoison())
	{
		return false;
	}

	MIR::FModule::FEntryPoint& EntryPoint = Module->GetEntryPoint(Function->EntryPointIndex);
	if (!EntryPoint.Outputs.IsEmpty())
	{
		(void)Errorf(TEXT("Graph function '%.*s' already has a return value."), Function->Name.Len(), Function->Name.GetData());
		return false;
	}

	FReturn* Instr = EmitNew<FReturn>(*this, FType::MakeVoid());
	Instr->Value = ReturnValue;
	EntryPoint.Outputs.Push(Instr);
	return true;
}

FUserData& FEmitter::ModuleUserData()
{
	return Module->UserData();
}

FEmitter::FEmitter(const FEmitterParams& Params)
	: Module{ Params.Module }
	, Frontend{ Params.Frontend }
{
	check(Module && Frontend);

	// Not deduplicated nor reported to the frontend: only Invalid() and GetInvalid() return it.
	FInvalid InvalidPrototype = MakePrototype<FInvalid>(FType::MakePoison());
	InvalidSentinel = (FInvalid*)FPrivate::Allocate(*this, InvalidPrototype.GetSizeInBytes(), alignof(FValue));
	FMemory::Memcpy(InvalidSentinel, &InvalidPrototype, InvalidPrototype.GetSizeInBytes());
	Module->AddValue(InvalidSentinel);

	// Create and reference the true/false constants.
	FConstant Temp = MakePrototype<FConstant>(FType::MakeBoolScalar());
	Temp.SetFlags(EValueFlags::Uniform);

	Temp.Boolean = true;
	TrueConstant = EmitPrototype(*this, Temp);

	Temp.Boolean = false;
	FalseConstant = EmitPrototype(*this, Temp);
}

FValueRef FEmitter::EmitPrototype_Internal(FValue& Value)
{
	if (const FExtern* Extern = Value.As<FExtern>())
	{
		if (FValueRef ErrorValue = CheckNoTupleArguments(*this, Extern->GetArguments()))
		{
			return ErrorValue;
		}
	}
	return EmitPrototype(*this, Value);
}

uint32 FEmitter::AllocateReportIndex()
{
	check(NextReportIndex != MAX_uint32);
	return NextReportIndex++;
}

} // namespace MIR

#endif // #if WITH_EDITOR
