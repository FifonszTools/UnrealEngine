// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UObject/PropertyHelper.h"

#include "Logging/StructuredLog.h"
#include "Containers/StringView.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AsciiSet.h"
#include "String/Find.h"
#include "String/ParseTokens.h"
#include "UObject/Class.h"
#include "UObject/CoreNet.h"
#include "UObject/CoreRedirects.h"
#include "UObject/DelegateSignatureValidation.h"
#include "UObject/EnumProperty.h"
#include "UObject/LinkerPlaceholderClass.h"
#include "UObject/LinkerPlaceholderFunction.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Package.h"
#include "UObject/PropertyOptional.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/PropertyTypeName.h"
#include "UObject/UnrealType.h"

#include <atomic>

#include UE_INLINE_GENERATED_CPP_BY_NAME(PropertyHelper)

static TAutoConsoleVariable<bool> CVarValidateDelegateBindingSignaturesOnLoad(
	TEXT("delegate.ValidateBindingSignaturesOnLoad"),
	true,
	TEXT("When true, reflected delegate bindings whose target function signature is incompatible with the delegate signature are nulled during persistent loads (load-time type-confusion / out-of-bounds-write hardening). Set to false to disable the load-time check."),
	ECVF_Default);

bool UE::CoreUObject::Private::IsDelegateSignatureValidationEnabled()
{
	return CVarValidateDelegateBindingSignaturesOnLoad.GetValueOnAnyThread();
}

bool UE::CoreUObject::Private::IsResolvedDelegateSignature(const UFunction* SignatureFunction)
{
	if (!SignatureFunction)
	{
		return false;
	}

#if USE_CIRCULAR_DEPENDENCY_LOAD_DEFERRING
	// A placeholder is a non-null stand-in for a function still being loaded (circular dependency) and carries
	// no real parameter list, so validating bindings against it would flag them all as mismatched and null
	// them. Treat it as not-yet-resolved and keep those bindings (fail-open), leaving them for a later
	// authoritative sweep (Tier 2, not yet landed), by which point the real signature is in place.
	if (SignatureFunction->IsA<ULinkerPlaceholderFunction>())
	{
		return false;
	}
#endif

	return true;
}

// Formats a function's parameter list for diagnostics, e.g.
// "MyFunc(AActor* OverlappedActor (flags=0x..., size=8, offset=0, type=/Script/Engine.Actor@...))". Each parameter
// carries the exact values CompareDelegateParameterLists compares -- raw property flags, size, GC offset, and (for struct,
// object, enum and delegate parameters) the underlying type object -- so a signature mismatch self-describes which
// criterion differs between the two sides rather than leaving it to inference. This deliberately avoids GetCPPType(),
// which asserts on a null inner type object (e.g. FEnumProperty with a deleted user-defined enum, or FDelegateProperty
// with an unresolved signature) -- exactly the malformed content this mismatch path can legitimately encounter. It
// reads only null-safe accessors: the FField class name for the type label and GetPathNameSafe for type objects.
static FString DescribeFunctionParameters(TNotNull<const UFunction*> Function)
{
	FString Result = Function->GetName();
	Result += "(";

	bool bFirstParameter = true;
	for (TFieldIterator<FProperty> ParamIt(Function); ParamIt && (ParamIt->PropertyFlags & CPF_Parm); ++ParamIt)
	{
		if (!bFirstParameter)
		{
			Result += ", ";
		}
		bFirstParameter = false;

		Result += ParamIt->GetClass()->GetName();
		Result += " ";
		if (ParamIt->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			Result += "[return] ";
		}
		else if (ParamIt->HasAnyPropertyFlags(CPF_OutParm))
		{
			Result += ParamIt->HasAnyPropertyFlags(CPF_ReferenceParm) ? "[ref] " : "[out] ";
		}
		Result += ParamIt->GetName();
		// Raw flags, size, GC offset and (for struct/object/enum/delegate parameters) the underlying type object -- the
		// per-parameter facts CompareDelegateParameterLists weighs -- so a logged mismatch names exactly which one differs.
		// GetPathNameSafe tolerates a null type object, so this cannot assert on malformed content.
		FString TypeIdentity;
		if (const FStructProperty* StructParam = CastField<FStructProperty>(*ParamIt))
		{
			TypeIdentity = FString::Printf(TEXT(", type=%s@%p"), *GetPathNameSafe(StructParam->Struct), static_cast<const void*>(StructParam->Struct));
		}
		else if (const FObjectPropertyBase* ObjectParam = CastField<FObjectPropertyBase>(*ParamIt))
		{
			TypeIdentity = FString::Printf(TEXT(", type=%s@%p"), *GetPathNameSafe(ObjectParam->PropertyClass), static_cast<const void*>(ObjectParam->PropertyClass));
		}
		else if (const FEnumProperty* EnumParam = CastField<FEnumProperty>(*ParamIt))
		{
			const UEnum* Enum = EnumParam->GetEnum();
			TypeIdentity = FString::Printf(TEXT(", type=%s@%p"), *GetPathNameSafe(Enum), static_cast<const void*>(Enum));
		}
		else if (const FByteProperty* ByteParam = CastField<FByteProperty>(*ParamIt))
		{
			TypeIdentity = FString::Printf(TEXT(", type=%s@%p"), *GetPathNameSafe(ByteParam->Enum), static_cast<const void*>(ByteParam->Enum));
		}
		else if (const FDelegateProperty* DelegateParam = CastField<FDelegateProperty>(*ParamIt))
		{
			TypeIdentity = FString::Printf(TEXT(", type=%s@%p"), *GetPathNameSafe(DelegateParam->SignatureFunction), static_cast<const void*>(DelegateParam->SignatureFunction));
		}
		else if (const FMulticastDelegateProperty* MulticastParam = CastField<FMulticastDelegateProperty>(*ParamIt))
		{
			TypeIdentity = FString::Printf(TEXT(", type=%s@%p"), *GetPathNameSafe(MulticastParam->SignatureFunction), static_cast<const void*>(MulticastParam->SignatureFunction));
		}
		Result += FString::Printf(TEXT(" (flags=0x%016llX, size=%d, offset=%d%s)"),
			static_cast<uint64>(ParamIt->PropertyFlags), ParamIt->GetSize(), ParamIt->GetOffset_ForGC(), *TypeIdentity);
	}

	Result += ")";
	return Result;
}

// Whether dispatch writes this parameter's value back into the shared parameter buffer (and so out to the caller's
// storage) after the call. True only for a non-const out parameter. CPF_OutParm alone is not the test: the reflection
// system tags every by-reference parameter -- including a read-only const T& -- as an out slot, but CPF_ConstParm
// means it is not copied back to the caller (the generated thunks copy a parameter back only when it is a non-const
// out parameter), so const T& is dispatch-equivalent to by-value T. CPF_ReferenceParm is deliberately not
// consulted: the script VM's copy-back keys only on CPF_OutParm, so pure-out (T&) and in-out reference (UPARAM(ref) T&)
// are equivalent, as are by-value (T) and const reference (const T&). A difference in this classification is a
// copy-back semantic difference over a parameter whose layout has already been matched, so the copy-back stays in
// bounds; CompareDelegateParameterLists therefore only reports it and never treats it as a compatibility criterion.
// (CPF_ReturnParm needs no special case: a return value is a non-const out slot, so it compares equal to an out
// parameter of identical layout.)
[[nodiscard]] static bool ParameterWritesBack(TNotNull<const FProperty*> Param)
{
	return Param->HasAnyPropertyFlags(CPF_OutParm) && !Param->HasAnyPropertyFlags(CPF_ConstParm);
}

// Classifies BoundFunction's parameter list against SignatureFunction's for delegate dispatch. Both are non-null (the
// caller resolves and null-checks them). Returns Incompatible when any parameter differs in a way that makes sharing a
// single parameter buffer between the two unsafe -- a different parameter count, or a parameter differing in size or
// type (exact type-object identity). Those decide how dispatch writes and reads the buffer, so a mismatch is the
// content-crafted type-confusion / out-of-bounds write this validator exists to stop. A write-back classification
// difference over a layout-matched parameter is only a copy-back semantic difference, never an out-of-bounds write, so
// it is outside that boundary (count + size + exact type identity) and never makes a binding Incompatible; instead
// bOutToleratedWriteBackMismatch is set so the caller can report it. It is never cleared here.
//
// Parameter offset is deliberately NOT an independent criterion. For two linked functions, equal per-parameter size +
// type + order already force an identical parameter layout, so offsets are then redundant with the checks above. The
// one case where offsets differ despite matching size/type is a Blueprint-generated function whose UStruct is not yet
// linked when this opportunistic load-time check runs: UStruct::Link assigns parameter offsets, and until it runs every
// parameter reports offset 0. Such a binding is genuinely compatible once linked, so rather than null it this returns
// Unresolved and the opportunistic caller keeps it (fail-open), leaving it for a later authoritative sweep (Tier 2, not
// yet landed), by which point it is linked.
// The unlinked state is read directly -- a parameter at offset 0 on one side where the other's is non-zero, which a
// linked function never produces (it never places a later parameter at offset 0) -- succeeding where the earlier
// readiness proxies (object load flags, package load state) could not, because it inspects the very value the
// comparison turns on. Either side can be the one still loading: the signature is only guaranteed non-placeholder, not
// linked, so the offset-0 test is symmetric.
[[nodiscard]] static UE::CoreUObject::Private::EDelegateBindingSignatureCompatibility CompareDelegateParameterLists(TNotNull<const UFunction*> BoundFunction, TNotNull<const UFunction*> SignatureFunction, bool& bOutToleratedWriteBackMismatch)
{
	using namespace UE::CoreUObject::Private;

	bool bDeferredForUnlinkedOffset = false;

	TFieldIterator<FProperty> BoundParamIt(BoundFunction);
	TFieldIterator<FProperty> SignatureParamIt(SignatureFunction);
	for (; BoundParamIt && (BoundParamIt->PropertyFlags & CPF_Parm); ++BoundParamIt, ++SignatureParamIt)
	{
		if (!SignatureParamIt || !(SignatureParamIt->PropertyFlags & CPF_Parm))
		{
			// The bound function has more parameters than the signature.
			return EDelegateBindingSignatureCompatibility::Incompatible;
		}

		const FProperty* BoundParam = *BoundParamIt;
		const FProperty* SignatureParam = *SignatureParamIt;

		const bool bLayoutDiffers =
			BoundParam->GetSize() != SignatureParam->GetSize()
			|| !BoundParam->SameType(SignatureParam);
		if (bLayoutDiffers)
		{
			return EDelegateBindingSignatureCompatibility::Incompatible;
		}

		if (ParameterWritesBack(BoundParam) != ParameterWritesBack(SignatureParam))
		{
			// The two sides disagree on whether dispatch copies this parameter back to the caller. This is a
			// copy-back semantic difference over a parameter whose layout (size and type) has already been
			// matched above, so it is never an out-of-bounds write -- only a possibly-unexpected or stale value.
			// Write-back classification is therefore not part of this validator's memory-safety boundary (count +
			// size + exact type identity). Keep the binding and report it rather than nulling it.
			bOutToleratedWriteBackMismatch = true;
		}

		const int32 BoundParamOffset = BoundParam->GetOffset_ForGC();
		const int32 SignatureParamOffset = SignatureParam->GetOffset_ForGC();
		if (BoundParamOffset != SignatureParamOffset)
		{
			if (BoundParamOffset == 0 || SignatureParamOffset == 0)
			{
				// One side's function is not yet linked: an unlinked UStruct reports offset 0 for every parameter until
				// UStruct::Link assigns them. Defer rather than null -- the offsets agree once both are linked, since
				// equal size/type/order force an identical layout.
				bDeferredForUnlinkedOffset = true;
			}
			else
			{
				return EDelegateBindingSignatureCompatibility::Incompatible;
			}
		}
	}

	if (SignatureParamIt && (SignatureParamIt->PropertyFlags & CPF_Parm))
	{
		// The signature has more parameters than the bound function.
		return EDelegateBindingSignatureCompatibility::Incompatible;
	}

	return bDeferredForUnlinkedOffset
		? EDelegateBindingSignatureCompatibility::Unresolved
		: EDelegateBindingSignatureCompatibility::Compatible;
}

#if USE_CIRCULAR_DEPENDENCY_LOAD_DEFERRING
// Whether Property's type references a linker placeholder (a stand-in not yet fixed up to the real class/function).
// Covers every type object a SameType comparison reads that can be a placeholder: object/class/soft-class classes,
// interface classes and delegate signatures, looking through containers and optionals, whose SameType compares
// their inner properties.
[[nodiscard]] static bool PropertyTypeReferencesUnresolvedPlaceholder(const FProperty* Property)
{
	if (!Property)
	{
		return false;
	}

	if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
	{
		if (Cast<ULinkerPlaceholderClass>(ObjectProperty->PropertyClass) != nullptr)
		{
			return true;
		}
		if (const FClassProperty* ClassProperty = CastField<FClassProperty>(ObjectProperty))
		{
			return Cast<ULinkerPlaceholderClass>(ClassProperty->MetaClass) != nullptr;
		}
		if (const FSoftClassProperty* SoftClassProperty = CastField<FSoftClassProperty>(ObjectProperty))
		{
			return Cast<ULinkerPlaceholderClass>(SoftClassProperty->MetaClass) != nullptr;
		}
		return false;
	}
	else if (const FInterfaceProperty* InterfaceProperty = CastField<FInterfaceProperty>(Property))
	{
		return Cast<ULinkerPlaceholderClass>(InterfaceProperty->InterfaceClass) != nullptr;
	}
	else if (const FDelegateProperty* DelegateProperty = CastField<FDelegateProperty>(Property))
	{
		return DelegateProperty->SignatureFunction && DelegateProperty->SignatureFunction->IsA<ULinkerPlaceholderFunction>();
	}
	else if (const FMulticastDelegateProperty* MulticastProperty = CastField<FMulticastDelegateProperty>(Property))
	{
		return MulticastProperty->SignatureFunction && MulticastProperty->SignatureFunction->IsA<ULinkerPlaceholderFunction>();
	}
	else if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
	{
		return PropertyTypeReferencesUnresolvedPlaceholder(ArrayProperty->Inner);
	}
	else if (const FSetProperty* SetProperty = CastField<FSetProperty>(Property))
	{
		return PropertyTypeReferencesUnresolvedPlaceholder(SetProperty->GetElementProperty());
	}
	else if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
	{
		return PropertyTypeReferencesUnresolvedPlaceholder(MapProperty->GetKeyProperty())
			|| PropertyTypeReferencesUnresolvedPlaceholder(MapProperty->GetValueProperty());
	}
	else if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
	{
		return PropertyTypeReferencesUnresolvedPlaceholder(OptionalProperty->GetValueProperty());
	}

	return false;
}

// During circular loading a parameter's type object can still be a linker placeholder (a stand-in not
// yet fixed up to the real class/function). SameType compares the type objects directly, so a
// placeholder on one side and the resolved type on the other reads as a type mismatch and would
// false-null a valid binding. This is distinct from the RF_NeedLoad gate: placeholder fixup runs
// separately from the function's serialization, so RF_NeedLoad can already be clear here. Treat the
// function as not-yet-resolved until its parameter types are fixed up, keeping the binding for the
// later authoritative sweep (Tier 2, not yet landed).
[[nodiscard]] static bool FunctionHasUnresolvedPlaceholderParameterType(TNotNull<const UFunction*> Function)
{
	for (TFieldIterator<FProperty> ParamIt(Function); ParamIt && (ParamIt->PropertyFlags & CPF_Parm); ++ParamIt)
	{
		if (PropertyTypeReferencesUnresolvedPlaceholder(*ParamIt))
		{
			return true;
		}
	}
	return false;
}
#endif

// A cleared RF_NeedLoad does not mean a function is ready to validate against: the linker clears RF_NeedLoad before it
// serializes the function's parameters and only sets RF_LoadCompleted when that is done, so a function found with
// RF_NeedLoad already clear can still be mid-serialize (empty/partial parameter list) or mid-link (parameter sizes and
// offsets not yet assigned). Treat a function as ready only once the loader has finished with it (RF_LoadCompleted) or
// when it is native/compiled-in, which never passes through a linker. Mirrors the readiness test in FLinkerLoad.
[[nodiscard]] static bool IsFunctionLoadComplete(TNotNull<const UFunction*> Function)
{
	const EObjectFlags Flags = Function->GetFlags(std::memory_order_acquire);
	return (Flags & RF_NeedLoad) == 0
		&& ((Flags & RF_LoadCompleted) != 0 || Function->GetOutermost()->HasAnyPackageFlags(PKG_CompiledIn));
}

UE::CoreUObject::Private::EDelegateBindingSignatureCompatibility UE::CoreUObject::Private::CheckDelegateBindingSignature(TNotNull<const UFunction*> SignatureFunction, const UObject* BoundObject, FName FunctionName)
{
	if (FunctionName.IsNone())
	{
		// An empty (non-)binding has no target to mis-dispatch, so it cannot be a signature mismatch.
		return EDelegateBindingSignatureCompatibility::Compatible;
	}

	if (!BoundObject)
	{
		return EDelegateBindingSignatureCompatibility::Unresolved;
	}

	const UFunction* BoundFunction = BoundObject->FindFunction(FunctionName);
	if (!BoundFunction)
	{
		return EDelegateBindingSignatureCompatibility::Unresolved;
	}

	// Defer a binding whose bound or signature function the loader has not finished with. RF_NeedLoad alone is not a
	// sufficient readiness signal -- it is cleared before serialization (see IsFunctionLoadComplete) -- so a mid-serialize
	// function (empty/partial parameter list -> false count mismatch) or a mid-link function (unassigned parameter sizes
	// and offsets -> false size mismatch) would otherwise be misread as Incompatible and null a valid binding. Keep such
	// bindings (fail-open) for the later authoritative sweep (Tier 2, not yet landed), by which point both functions are
	// fully loaded. CompareDelegateParameterLists keeps its offset-0 defer as a backstop.
	if (!IsFunctionLoadComplete(BoundFunction) || !IsFunctionLoadComplete(SignatureFunction))
	{
		return EDelegateBindingSignatureCompatibility::Unresolved;
	}

#if USE_CIRCULAR_DEPENDENCY_LOAD_DEFERRING
	if (FunctionHasUnresolvedPlaceholderParameterType(BoundFunction)
		|| FunctionHasUnresolvedPlaceholderParameterType(SignatureFunction))
	{
		return EDelegateBindingSignatureCompatibility::Unresolved;
	}
#endif

	// A binding is safe to dispatch when the bound function's parameter list matches the delegate signature's closely
	// enough that writing the shared parameter buffer as one and reading it as the other cannot reinterpret or overrun
	// memory. CompareDelegateParameterLists enforces exactly that (equal count, and per parameter equal size and exact
	// type identity) and distinguishes a genuine mismatch (Incompatible) from a bound function not yet linked at this
	// opportunistic load-time check (Unresolved, kept rather than falsely nulled; left for a later authoritative sweep,
	// Tier 2, not yet landed). A write-back classification difference over a layout-matched parameter is only a
	// copy-back semantic difference, so it is reported and the binding kept, never nulled. See its definition for why
	// parameter offset is not an independent safety criterion.
	bool bToleratedWriteBackMismatch = false;
	const EDelegateBindingSignatureCompatibility Compatibility =
		CompareDelegateParameterLists(BoundFunction, SignatureFunction, bToleratedWriteBackMismatch);
	if (Compatibility == EDelegateBindingSignatureCompatibility::Incompatible)
	{
		UE_LOGF(LogProperty, Warning,
			"Delegate binding signature mismatch: object '%ls' function '%ls' is not compatible with delegate signature '%ls'; binding nulled. "
			"Bound function: %ls. Delegate signature: %ls.",
			*BoundObject->GetPathName(), *FunctionName.ToString(), *SignatureFunction->GetPathName(),
			*DescribeFunctionParameters(BoundFunction), *DescribeFunctionParameters(SignatureFunction));
	}
	else if (bToleratedWriteBackMismatch)
	{
		UE_LOGF(LogProperty, Warning,
			"Delegate binding signature write-back mismatch: object '%ls' function '%ls' differs from delegate signature '%ls' in parameter write-back classification only; binding kept (write-back classification is a copy-back semantic over an already layout-matched parameter, not a memory-safety criterion). "
			"Bound function: %ls. Delegate signature: %ls.",
			*BoundObject->GetPathName(), *FunctionName.ToString(), *SignatureFunction->GetPathName(),
			*DescribeFunctionParameters(BoundFunction), *DescribeFunctionParameters(SignatureFunction));
	}

	return Compatibility;
}

void SkipWhitespace(const TCHAR*& Str)
{
	while(FChar::IsWhitespace(*Str))
	{
		Str++;
	}
}

bool AreInstancedObjectsIdentical( UObject* ObjectA, UObject* ObjectB, uint32 PortFlags )
{
	check(ObjectA && ObjectB);
	bool Result = true;

	// we check for recursive comparison here...if we have encountered this pair before on the call stack, the graphs are isomorphic
	struct FRecursionCheck
	{
		UObject* ObjectA;
		UObject* ObjectB;
		uint32 PortFlags;

		bool operator==(const FRecursionCheck& Other) const
		{
			return ObjectA == Other.ObjectA && ObjectB == Other.ObjectB && PortFlags == Other.PortFlags;
		}
	};
	static thread_local TArray<FRecursionCheck> RecursionCheck;
	FRecursionCheck Test;
	Test.ObjectA = ObjectA;
	Test.ObjectB = ObjectB;
	Test.PortFlags = PortFlags;
	if (!RecursionCheck.Contains(Test))
	{
		RecursionCheck.Push(Test);
		for ( FProperty* Prop = ObjectA->GetClass()->PropertyLink; Prop && Result; Prop = Prop->PropertyLinkNext )
		{
			// only the properties that could have been modified in the editor should be compared
			// (skipping the name and archetype properties, since name will almost always be different)
			bool bConsiderProperty;
			if ( (PortFlags&PPF_Copy) == 0 )
			{
				bConsiderProperty = Prop->ShouldDuplicateValue();
			}
			else
			{
				bConsiderProperty = (Prop->PropertyFlags&CPF_Edit) != 0;
			}

			if ( bConsiderProperty )
			{
				for ( int32 i = 0; i < Prop->ArrayDim && Result; i++ )
				{
					if ( !Prop->Identical_InContainer(ObjectA, ObjectB, i, PortFlags) )
					{
						Result = false;
					}
				}
			}
		}
		if (Result)
		{
			// Allow the component to compare its native/ intrinsic properties.
			Result = ObjectA->AreNativePropertiesIdenticalTo( ObjectB );
		}
		RecursionCheck.Pop();
	}
	return Result;
}

bool FDeltaIndexHelper::SerializeNext(FArchive &Ar, int32& Index)
{
	NET_CHECKSUM(Ar);
	if (Ar.IsSaving())
	{
		uint32 Delta = Index - LastIndex;
		Ar.SerializeIntPacked(Delta);
		LastIndex = Index;
		LastIndexFull = Index;
	}
	else
	{
		uint32 Delta = 0;
		Ar.SerializeIntPacked(Delta);
		Index = (Delta == 0 ? INDEX_NONE : LastIndex + Delta);
		LastIndex = Index;
		LastIndexFull = Index;
	}

	return (Index != INDEX_NONE && !Ar.IsError());
}

void FDeltaIndexHelper::SerializeNext(FArchive &OutBunch, FArchive &OutFull, int32 Index)
{
	NET_CHECKSUM(OutBunch);
	NET_CHECKSUM(OutFull);
		
	// Full state
	uint32 DeltaFull = Index - LastIndexFull;
	OutFull.SerializeIntPacked(DeltaFull);
	LastIndexFull = Index;

	// Delta State
	uint32 Delta = Index - LastIndex;
	OutBunch.SerializeIntPacked(Delta);
}

void FDeltaIndexHelper::SerializeEarlyEnd(FArchive &Ar)
{
	NET_CHECKSUM(Ar);

	uint32 End = 0;
	Ar.SerializeIntPacked(End);
}

const TCHAR* DelegatePropertyTools::ImportDelegateFromText( FScriptDelegate& Delegate, const UFunction* SignatureFunction, const TCHAR* Buffer, UObject* Parent, FOutputDevice* ErrorText )
{
	SkipWhitespace(Buffer);

	Delegate.Unbind();

	// Get object name
	while (*Buffer == TEXT('('))
	{
		++Buffer;
	}

	// Find the function name separator before finding the rest of the object name.
	const TCHAR* DelegatePathEnd = FAsciiSet::FindFirstOrEnd(Buffer, ",)");
	const TCHAR* NameEnd = FAsciiSet::FindLastOrEnd(Buffer, ".");

	if (*NameEnd != TEXT('.'))
	{
		// Didn't find the separator before the end - probably malformed text
		return nullptr;
	}

	// If a period comes after the path separator, it means the name doesn't contain
	// a period (e.g. "(null)"), so clamp the name to the end of the path.
	if (NameEnd > DelegatePathEnd)
	{
		NameEnd = DelegatePathEnd;
	}

	FStringView ObjNameView(Buffer, UE_PTRDIFF_TO_INT32(NameEnd - Buffer));
	Buffer += ObjNameView.Len();

	// Handle (null).None syntax used for empty delegates in ExportText
	bool bIsNullClass = *Buffer == TCHAR(')') && ObjNameView == TEXT("null");
	if (bIsNullClass)
	{
		++Buffer;
	}

	// Get function name
	FStringView FuncNameView;
	UClass* Cls = nullptr;
	UObject* Object = nullptr;
	if (*Buffer == TCHAR('.'))
	{
		++Buffer;
		const TCHAR* FuncNameEnd = FAsciiSet::FindFirstOrEnd(Buffer, "),");
		FuncNameView = FStringView(Buffer, UE_PTRDIFF_TO_INT32(FuncNameEnd - Buffer));
		Buffer += FuncNameView.Len();
	}
	else
	{
		// if there's no dot, then a function name was specified without any object qualifier
		// if we're importing for a subobject, assume the parent object as the source
		// otherwise, assume Parent for the source
		// if neither are valid, then the importing fails
		if (Parent == nullptr)
		{
			FString DelegateString = Delegate.GetFunctionName().ToString();
			FString SignatureFunctionString = GetNameSafe(SignatureFunction);
			ErrorText->Logf(ELogVerbosity::Warning, TEXT("Cannot import unqualified delegate name; no object to search. Delegate=%s SignatureFunction=%s"),
				*DelegateString, *SignatureFunctionString);
			return nullptr;
		}

		// since we don't support nested components, we only need to check one level deep
		if (!Parent->HasAnyFlags(RF_ClassDefaultObject) && Parent->GetOuter() && Parent->GetOuter()->HasAnyFlags(RF_ClassDefaultObject))
		{
			Object = Parent->GetOuter();
		}
		else
		{
			Object = Parent;
		}

		Cls = Object->GetClass();
		FuncNameView = ObjNameView;
	}

	if (bIsNullClass)
	{
		FName ParsedName(FuncNameView);
		if (ParsedName == NAME_None)
		{
			// Deliberately null
			return Buffer;
		}

		FString DelegateString = Delegate.GetFunctionName().ToString();
		FString SignatureFunctionString = GetNameSafe(SignatureFunction);
		ErrorText->Logf(ELogVerbosity::Warning, TEXT("Cannot import delegate with function name %.*s but null class. Delegate=%s SignatureFunction=%s"),
			FuncNameView.Len(), FuncNameView.GetData(), *DelegateString, *SignatureFunctionString);
		return nullptr;
	}

	if (!Cls)
	{
		Cls = UClass::TryFindTypeSlow<UClass>(ObjNameView);
		if (Cls)
		{
			Object = Cls->GetDefaultObject();
		}
		else
		{
			// Check outer chain before checking all packages
			UObject* OuterToCheck = Parent;
			while (Object == nullptr && OuterToCheck)
			{
				Object = StaticFindObject(UObject::StaticClass(), OuterToCheck, ObjNameView);
				OuterToCheck = OuterToCheck->GetOuter();
			}

			if (!Object)
			{
				Object = StaticFindFirstObject(UObject::StaticClass(), ObjNameView, EFindFirstObjectOptions::NativeFirst | EFindFirstObjectOptions::EnsureIfAmbiguous);
				if (!Object)
				{
					ErrorText->Logf(ELogVerbosity::Warning,TEXT("Unable to find object %.*s for delegate"), ObjNameView.Len(), ObjNameView.GetData());
					return nullptr;
				}
			}
			Cls = Object->GetClass();
		}
	}

	// Check function params.
	UFunction* Func = FindUField<UFunction>( Cls, *FString(FuncNameView) );
	if (!Func)
	{
		ErrorText->Logf(ELogVerbosity::Warning,TEXT("Unable to find function %.*s in object %.*s for delegate (found class: %s)"),FuncNameView.Len(),FuncNameView.GetData(),ObjNameView.Len(),ObjNameView.GetData(),*GetNameSafe(Cls));
		return nullptr;
	}

	// Find the delegate UFunction to check params
	check(SignatureFunction != nullptr && "Invalid delegate property");

	// check return type and params
	if (Func->NumParms != SignatureFunction->NumParms)
	{
		ErrorText->Logf(ELogVerbosity::Warning,TEXT("Function %s does not match number of params with delegate signature %s"),*Func->GetName(), *SignatureFunction->GetName());
		return nullptr;
	}

	int32 Count=0;
	for( TFieldIterator<FProperty> It1(Func),It2(SignatureFunction); Count<SignatureFunction->NumParms; ++It1,++It2,++Count )
	{
		if( It1->GetClass()!=It2->GetClass() || (It1->PropertyFlags&CPF_OutParm)!=(It2->PropertyFlags&CPF_OutParm) )
		{
			ErrorText->Logf(ELogVerbosity::Warning,TEXT("Function %s does not match param types with delegate signature %s"), *Func->GetName(), *SignatureFunction->GetName());
			return nullptr;
		}
	}

	//UE_LOGF(LogProperty, Log, "... importing delegate FunctionName:'%ls'(%.*ls)   Object:'%ls'(%.*ls)",Func != nullptr ? *Func->GetName() : TEXT("nullptr"), FuncNameView.Len(), FuncNameView.GetData(), Object != nullptr ? *Object->GetFullName() : TEXT("nullptr"), ObjNameView.Len(), ObjNameView.GetData());

	Delegate.BindUFunction(Object, Func->GetFName());

	return Buffer;
}

namespace UE
{

#if UE_INTERNAL_UNIVERSAL_PLACEHOLDERS
static FCoreRedirectObjectName BuildCoreRedirectObjectName(FPropertyTypeName TypeName);
#endif // UE_INTERNAL_UNIVERSAL_PLACEHOLDERS

UObject* FindObjectByTypePath(UClass* Class, FPropertyTypeName TypePath)
{
	if (const FName Name = TypePath.GetName(); !Name.IsNone())
	{
		TStringBuilder<256> Path;
		if (int32 ParamCount = TypePath.GetParameterCount())
		{
			Path << TypePath.GetParameterName(0) << TEXT('.');
			for (int32 OuterIndex = 1; OuterIndex < ParamCount; ++OuterIndex)
			{
				Path << TypePath.GetParameterName(OuterIndex) << (OuterIndex == 1 ? TEXT(':') : TEXT('.'));
			}
		}

		const int32 NameIndex = Path.Len();
		Path << Name;

		if (NameIndex)
		{
			if (UObject* Object = StaticFindObject(Class, (UObject*)nullptr, *Path))
			{
				return Object;
			}
		}

#if UE_INTERNAL_UNIVERSAL_PLACEHOLDERS
		// A type that moved or was renamed is where its core redirect leads. The tag of a
		// property that is not known keeps the type name it was saved with
		// (ApplyRedirectsToPropertyType), so this is where the redirect is followed.
		const FCoreRedirectObjectName OldName = BuildCoreRedirectObjectName(TypePath);
		const FCoreRedirectObjectName NewName = FCoreRedirects::GetRedirectedName(FCoreRedirects::GetFlagsForTypeClass(Class), OldName);
		if (NewName != OldName)
		{
			if (UObject* Object = StaticFindObject(Class, (UObject*)nullptr, *NewName.ToString()))
			{
				return Object;
			}
		}
#endif // UE_INTERNAL_UNIVERSAL_PLACEHOLDERS

		if (UObject* Object = StaticFindFirstObject(Class, *Path + NameIndex, EFindFirstObjectOptions::NativeFirst))
		{
			UE_CLOGFMT(NameIndex, LogProperty, Warning, "{Class} '{Path}' was found by its short name but not its path.", Class->GetFName(), Path);
			return Object;
		}
	}
	return nullptr;
}

#if WITH_EDITORONLY_DATA
const FName NAME_OriginalType(ANSITEXTVIEW("OriginalType"));

#if UE_INTERNAL_UNIVERSAL_PLACEHOLDERS
void KeepLoadedTypePath(FProperty* Property, const UField* Type, FPropertyTypeName TypePath)
{
	FPropertyTypeNameBuilder PathOfType;
	PathOfType.AddPath(Type);
	if (PathOfType.Build() != TypePath)
	{
		Property->SetMetaData(NAME_OriginalType, *WriteToString<256>(TypePath));
	}
}
#endif // UE_INTERNAL_UNIVERSAL_PLACEHOLDERS

const FString* FindOriginalTypeName(const UField* Field)
{
	return Field ? Field->FindMetaData(NAME_OriginalType) : nullptr;
}

const FString* FindOriginalTypeName(const FProperty* Property)
{
	// Prioritize metadata on the property over metadata on the type.
	if (const FString* OriginalType = Property->FindMetaData(NAME_OriginalType))
	{
		return OriginalType;
	}

	// Search the owner chain to support metadata defined in UPROPERTY on a container for testing purposes.
	for (FField* OwnerField = Property->Owner.ToField(); OwnerField; OwnerField = OwnerField->Owner.ToField())
	{
		if (const FString* OriginalType = OwnerField->FindMetaData(NAME_OriginalType))
		{
			return OriginalType;
		}
	}

	if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		return FindOriginalTypeName(StructProperty->Struct);
	}
	if (const FClassProperty* ClassProperty = CastField<FClassProperty>(Property))
	{
		return FindOriginalTypeName(ClassProperty->PropertyClass);
	}
	if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
	{
		return FindOriginalTypeName(EnumProperty->GetEnum());
	}
	if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
	{
		return FindOriginalTypeName(ByteProperty->Enum);
	}
	return nullptr;
}

FPropertyTypeName FindOriginalType(const UField* Field)
{
	if (const FString* OriginalType = FindOriginalTypeName(Field))
	{
		if (UE::FPropertyTypeNameBuilder Type; Type.TryParse(*OriginalType))
		{
			return Type.Build();
		}
	}
	return {};
}

FPropertyTypeName FindOriginalType(const FProperty* Property)
{
	if (const FString* OriginalType = FindOriginalTypeName(Property))
	{
		if (UE::FPropertyTypeNameBuilder Type; Type.TryParse(*OriginalType))
		{
			return Type.Build();
		}
	}
	return {};
}
#endif // WITH_EDITORONLY_DATA

static FCoreRedirectObjectName BuildCoreRedirectObjectName(FPropertyTypeName TypeName)
{
	FName OuterName;
	if (const int32 OuterCount = TypeName.GetParameterCount() - 1; OuterCount <= 1)
	{
		OuterName = TypeName.GetParameterName(1);
	}
	else
	{
		TStringBuilder<256> OuterChain;
		for (int32 OuterIndex = 0; OuterIndex < OuterCount; ++OuterIndex)
		{
			OuterChain << TypeName.GetParameterName(OuterIndex + 1) << (OuterIndex == 0 ? TEXT(':') : TEXT('.'));
		}
		OuterChain.RemoveSuffix(1);
		OuterName = FName(OuterChain);
	}

	const FName ObjectName = TypeName.GetName();
	const FName PackageName = TypeName.GetParameterName(0);
	checkfSlow(PackageName.IsNone() || String::FindFirstChar(WriteToString<256>(PackageName), TEXT('/')) != INDEX_NONE,
		TEXT("PropertyTypeName with an outer name but not a package name is not supported yet."));
	return FCoreRedirectObjectName(ObjectName, OuterName, PackageName);
}

static void BuildPropertyName(const FCoreRedirectObjectName& Redirect, FPropertyTypeNameBuilder& Builder)
{
	Builder.AddName(Redirect.ObjectName);
	if (!Redirect.PackageName.IsNone() || !Redirect.OuterName.IsNone())
	{
		Builder.BeginParameters();
		if (!Redirect.PackageName.IsNone())
		{
			Builder.AddName(Redirect.PackageName);
		}
		if (!Redirect.OuterName.IsNone())
		{
			TStringBuilder<256> OuterChain(InPlace, Redirect.OuterName);
			String::ParseTokensMultiple(OuterChain, {TEXT('.'), TEXT(':')}, [&Builder](FStringView Token)
			{
				Builder.AddName(FName(Token));
			});
		}
		Builder.EndParameters();
	}
}

template <typename PropertyType>
struct TFindRedirectForPropertyTraits;

template <>
struct TFindRedirectForPropertyTraits<FStructProperty>
{
	static const UField* GetField(const FStructProperty* Property) { return Property->Struct; }
	static ECoreRedirectFlags GetFlags() { return ECoreRedirectFlags::Type_Struct; }
};

template <>
struct TFindRedirectForPropertyTraits<FByteProperty>
{
	static const UField* GetField(const FByteProperty* Property) { return Property->Enum; }
	static ECoreRedirectFlags GetFlags() { return ECoreRedirectFlags::Type_Enum; }
};

template <>
struct TFindRedirectForPropertyTraits<FEnumProperty>
{
	static const UField* GetField(const FEnumProperty* Property) { return Property->GetEnum(); }
	static ECoreRedirectFlags GetFlags() { return ECoreRedirectFlags::Type_Enum; }
};

template <typename PropertyType>
static bool FindRedirectForProperty(FPropertyTypeName OldType, FPropertyTypeNameBuilder& NewType, const PropertyType* Property)
{
	using FTraits = TFindRedirectForPropertyTraits<PropertyType>;
	const UField* Field = Property ? FTraits::GetField(Property) : nullptr;

	// If the type in the tag matches the field then skip looking for redirects.
	// This is necessary to handle redirects where the old name continues to be used.
	const FCoreRedirectObjectName OldNameRedirect = BuildCoreRedirectObjectName(OldType);
	if (Field && Field->GetFName() == OldNameRedirect.ObjectName)
	{
		return false;
	}

	// Look for a partial match if there is a field to compare against, otherwise require a complete match.
	FCoreRedirectObjectName NewNameRedirect = FCoreRedirects::GetRedirectedName(FTraits::GetFlags(), OldNameRedirect,
		Field ? ECoreRedirectMatchFlags::AllowPartialMatch : ECoreRedirectMatchFlags::None);
	if (NewNameRedirect == OldNameRedirect)
	{
		return false;
	}

	// If a partial match does not match the field then repeat the lookup without allowing partial matches.
	// This is necessary to handle redirects of the original type of a property that changed type.
	if (Field)
	{
		FName FieldName = Field->GetFName();

	#if WITH_EDITORONLY_DATA
		// Compare against the original type of an impersonated type.
		if (const FPropertyTypeName OriginalType = FindOriginalType(Property); !OriginalType.IsEmpty())
		{
			FieldName = OriginalType.GetName();
			if (FieldName == OldNameRedirect.ObjectName)
			{
				return false;
			}
		}
	#endif // WITH_EDITORONLY_DATA

		if (FieldName != NewNameRedirect.ObjectName)
		{
			NewNameRedirect = FCoreRedirects::GetRedirectedName(FTraits::GetFlags(), OldNameRedirect, ECoreRedirectMatchFlags::None);
			if (OldNameRedirect == NewNameRedirect)
			{
				return false;
			}
		}
	}

	BuildPropertyName(NewNameRedirect, NewType);
	return true;
}

static void BuildNewNameForPropertyType(FPropertyTypeName OldTypeName, FPropertyTypeNameBuilder& NewTypeName, const FProperty* Property, bool& bHasRedirect)
{
	const FName OldName = OldTypeName.GetName();
	NewTypeName.AddName(OldName);

	const int32 OldParamCount = OldTypeName.GetParameterCount();
	if (OldParamCount == 0)
	{
		return;
	}

	int32 OldParamIndex = 0;
	NewTypeName.BeginParameters();

	if (const EName* OldEName = OldName.ToEName(); OldEName && OldName.GetNumber() == NAME_NO_NUMBER_INTERNAL)
	{
		switch (*OldEName)
		{
		case NAME_StructProperty:
		{
			if (FindRedirectForProperty(OldTypeName.GetParameter(OldParamIndex), NewTypeName, CastField<FStructProperty>(Property)))
			{
				++OldParamIndex;
				bHasRedirect = true;
			}
			break;
		}
		case NAME_ByteProperty:
		{
			if (FindRedirectForProperty(OldTypeName.GetParameter(OldParamIndex), NewTypeName, CastField<FByteProperty>(Property)))
			{
				++OldParamIndex;
				bHasRedirect = true;
			}
			break;
		}
		case NAME_EnumProperty:
		{
			if (FindRedirectForProperty(OldTypeName.GetParameter(OldParamIndex), NewTypeName, CastField<FEnumProperty>(Property)))
			{
				++OldParamIndex;
				bHasRedirect = true;
			}
			break;
		}
		case NAME_ArrayProperty:
		{
			const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
			const FProperty* Inner = ArrayProperty ? ArrayProperty->Inner : nullptr;
			BuildNewNameForPropertyType(OldTypeName.GetParameter(OldParamIndex++), NewTypeName, Inner, bHasRedirect);
			break;
		}
		case NAME_OptionalProperty:
		{
			const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property);
			const FProperty* Value = OptionalProperty ? OptionalProperty->GetValueProperty() : nullptr;
			BuildNewNameForPropertyType(OldTypeName.GetParameter(OldParamIndex++), NewTypeName, Value, bHasRedirect);
			break;
		}
		case NAME_SetProperty:
		{
			const FSetProperty* SetProperty = CastField<FSetProperty>(Property);
			const FProperty* Element = SetProperty ? SetProperty->ElementProp : nullptr;
			BuildNewNameForPropertyType(OldTypeName.GetParameter(OldParamIndex++), NewTypeName, Element, bHasRedirect);
			break;
		}
		case NAME_MapProperty:
		{
			const FMapProperty* MapProperty = CastField<FMapProperty>(Property);
			const FProperty* Key = MapProperty ? MapProperty->KeyProp : nullptr;
			const FProperty* Value = MapProperty ? MapProperty->ValueProp : nullptr;
			BuildNewNameForPropertyType(OldTypeName.GetParameter(OldParamIndex++), NewTypeName, Key, bHasRedirect);
			BuildNewNameForPropertyType(OldTypeName.GetParameter(OldParamIndex++), NewTypeName, Value, bHasRedirect);
			break;
		}
		default:
			break;
		}
	}

	for (; OldParamIndex < OldParamCount; ++OldParamIndex)
	{
		BuildNewNameForPropertyType(OldTypeName.GetParameter(OldParamIndex), NewTypeName, nullptr, bHasRedirect);
	}
	NewTypeName.EndParameters();
}

FPropertyTypeName ApplyRedirectsToPropertyType(FPropertyTypeName OldTypeName, const FProperty* Property)
{
#if UE_INTERNAL_UNIVERSAL_PLACEHOLDERS
	// The tag of a property that is not known keeps the type name it was saved with: the
	// property built for it is saved under that name again, and a type that moved is found
	// when the name is resolved (FindObjectByTypePath).
	if (!Property)
	{
		return FPropertyTypeName();
	}
#endif // UE_INTERNAL_UNIVERSAL_PLACEHOLDERS
	bool bHasRedirect = false;
	FPropertyTypeNameBuilder NewTypeName;
	BuildNewNameForPropertyType(OldTypeName, NewTypeName, Property, bHasRedirect);
	return bHasRedirect ? NewTypeName.Build() : FPropertyTypeName();
}

} // UE
