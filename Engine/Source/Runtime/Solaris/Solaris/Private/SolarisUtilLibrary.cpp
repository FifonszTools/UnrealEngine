// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "SolarisUtilLibrary.h"
#include "VerseContentScope.h"
#include "VerseFallbackContentScope.h"
#include "VerseVM/VVMContentScope.h"
#include "VerseVM/VVMExecutionContext.h"
#include "VerseStm.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/Package.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SolarisUtilLibrary)

#if WITH_VERSE_BPVM
#include "UObject/VerseStringProperty.h"
#include "VerseVM/VVMNativeFunction.h"
#include "VerseVM/VVMNativeType.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMVerseStruct.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseClassVarProxy.h"
#include "UObject/PropertyOptional.h"
#include "UObject/ScriptInterface.h"
#include "PropertyReference.h"
#include "VerseFunctionReport.h"
#include "VerseValue.h"
#include "VerseString.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseRuntimeType.h"
#include "UObject/Script.h"
#include "UObject/ObjectInstancingGraph.h"
#include "UObject/UObjectThreadContext.h"
#include "Math/UnrealMathUtility.h"
#include "AutoRTFM.h"
#include "VerseProfilingLibrary.h"
#include "SolarisCVars.h"
#include "VerseNativeCVars.h"
#include "uLang/Common/Common.h"


#include "VersePredictsContext.h"
#include "SolarisModule.h"

namespace {
using FPropertyProperty = TProperty<FProperty*, FProperty>;

using FOptionalPropertyProperty = TProperty<FOptionalProperty*, FProperty>;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execDynamicCastClassOrInterfaceType)
{
	P_GET_OBJECT(UObject, Object);
	P_GET_OBJECT(UObject, TargetClassObj);
	P_FINISH;

	UObject* ResultObject = nullptr;

	UClass* TargetClassType = Cast<UClass>(TargetClassObj);

	if (Object && TargetClassType && !Verse::IsParametricType(TargetClassType))
	{
		if (TargetClassType->HasAnyClassFlags(CLASS_Interface)
			? Object->GetClass()->ImplementsInterface(TargetClassType)
			: Object->IsA(TargetClassType))
		{
			ResultObject = Object;
		}
	}

	*(UObject**)RESULT_PARAM = ResultObject;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execMakeOptionFromValue)
{
	P_GET_OBJECT(FOptionalProperty, OptionProperty); // This is really an FOptionalProperty
	void* ResultValuePointer = OptionProperty->MarkSetAndGetInitializedValuePointerToReplace(RESULT_PARAM);
	Stack.StepCompiledIn<FProperty>(ResultValuePointer); // This argument's type is really the value type of the option
	P_FINISH;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execMakeUnsetOption)
{
	P_GET_OBJECT(FOptionalProperty, OptionProperty);
	P_FINISH;
	OptionProperty->ClearValue(RESULT_PARAM);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execIsOptionSet)
{
	Stack.StepCompiledIn<FOptionalProperty>(nullptr); // This argument's type is really an option
	P_FINISH;

	FOptionalProperty* OptionProperty = CastFieldChecked<FOptionalProperty>(Stack.MostRecentProperty);
	void* OptionAddr = Stack.MostRecentPropertyAddress;
 	auto* Proxy = CVerseClassVarProxy::FindProxyOf(OptionAddr);
	*reinterpret_cast<bool*>(RESULT_PARAM) =
		Proxy
		? (!Proxy->IsInvoked() || OptionProperty->IsSet(Proxy->GetResultAddress()))
		: OptionProperty->IsSet(OptionAddr);
}

bool USolarisUtilLibrary::IsValidSetNonProxyOption(FFrame& Stack, bool bValidate, FOptionalProperty* OptionProperty, void* OptionAddr)
{
	if (Stack.bAbortingExecution || !OptionProperty || !OptionAddr)
	{
		return false;
	}
	checkSlow(!CVerseClassVarProxy::FindProxyOf(OptionAddr));
	if (!OptionProperty->IsSet(OptionAddr))
	{
		return false;
	}
	if (bValidate && !ValidateInternal(OptionProperty->GetValueProperty(), OptionProperty->GetValuePointerForRead(OptionAddr)))
	{
		return false;
	}
	return !Stack.bAbortingExecution;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execIsNonProxyOptionSet)
{
	P_GET_PROPERTY(FIntProperty, bValidate);
	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.StepCompiledIn<FOptionalProperty>(nullptr);
	FOptionalProperty* OptionProperty = CastField<FOptionalProperty>(Stack.MostRecentProperty);
	void* OptionAddr = Stack.MostRecentPropertyAddress;
	P_FINISH;

	*reinterpret_cast<bool*>(RESULT_PARAM) = IsValidSetNonProxyOption(Stack, bValidate != 0, OptionProperty, OptionAddr);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execTryGetOptionValue)
{
	P_GET_PROPERTY(FIntProperty, bValidate);
	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.StepCompiledIn<FProperty>(nullptr);
	FProperty* DestinationProperty = Stack.MostRecentProperty;
	void* DestinationAddr = Stack.MostRecentPropertyAddress;

	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.StepCompiledIn<FOptionalProperty>(nullptr);
	FOptionalProperty* OptionProperty = CastField<FOptionalProperty>(Stack.MostRecentProperty);
	void* OptionAddr = Stack.MostRecentPropertyAddress;
	P_FINISH;

	if (!IsValidSetNonProxyOption(Stack, bValidate != 0, OptionProperty, OptionAddr) || !DestinationProperty || !DestinationAddr)
	{
		*reinterpret_cast<bool*>(RESULT_PARAM) = false;
		return;
	}

	FProperty* ValueProperty = OptionProperty->GetValueProperty();
	const void* ValueAddr = OptionProperty->GetValuePointerForRead(OptionAddr);
	if (FBoolProperty* DestBool = CastField<FBoolProperty>(DestinationProperty))
	{
		if (const FBoolProperty* SrcBool = CastField<FBoolProperty>(ValueProperty))
		{
			DestBool->SetPropertyValue(DestinationAddr, SrcBool->GetPropertyValue(ValueAddr));
		}
		else if (const FEnumProperty* SrcEnum = CastField<FEnumProperty>(ValueProperty);
			SrcEnum && SrcEnum->GetEnum() == StaticEnum<EVerseTrue>())
		{
			// The only value of the Verse type `true` is `false`.
			DestBool->SetPropertyValue(DestinationAddr, false);
		}
		else
		{
			checkNoEntry();
			*reinterpret_cast<bool*>(RESULT_PARAM) = false;
			return;
		}
	}
	else
	{
		ValueProperty->CopyCompleteValue(DestinationAddr, ValueAddr);
	}
	*reinterpret_cast<bool*>(RESULT_PARAM) = true;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execGetOptionValue)
{
	Stack.StepCompiledIn<FOptionalProperty>(nullptr); // This argument's type is really an option
	P_FINISH;

	FOptionalProperty* OptionProperty = CastFieldChecked<FOptionalProperty>(Stack.MostRecentProperty);
	void* OptionAddr = Stack.MostRecentPropertyAddress;

	auto* Proxy = CVerseClassVarProxy::FindProxyOf(OptionAddr);
	if (Proxy)
	{
		OptionAddr = Proxy->GetResultAddress();
	}

	if (RESULT_PARAM)
	{
		OptionProperty->GetValueProperty()->CopyCompleteValue(RESULT_PARAM, OptionAddr); // Return value type
		if (Proxy)
		{
			Proxy->MapTo(RESULT_PARAM);
		}
	}
	Stack.MostRecentProperty = OptionProperty->GetValueProperty();
	Stack.MostRecentPropertyAddress = reinterpret_cast<uint8*>(OptionAddr);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execReplaceOptionValue)
{
	PARAM_PASSED_BY_VAL_ZEROED(ResultProperty, FOptionalPropertyProperty, FOptionalProperty*);
	Stack.StepCompiledIn<FOptionalProperty>(nullptr);
	FOptionalProperty* OptionProperty = CastFieldChecked<FOptionalProperty>(Stack.MostRecentProperty);
	if (OptionProperty->IsSet(Stack.MostRecentPropertyAddress))
	{
		void* ResultValue = ResultProperty->MarkSetAndGetInitializedValuePointerToReplace(RESULT_PARAM);
		Stack.StepCompiledIn<FProperty>(ResultValue);
	}
	else
	{
		Stack.StepCompiledIn<FProperty>(nullptr);
		ResultProperty->ClearValue(RESULT_PARAM);
	}
	P_FINISH;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execReferenceIsValid)
{
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;
	FReferencePropertyValue ReferenceProperty;
	Stack.Step(Stack.Object, &ReferenceProperty);

	P_FINISH;

	auto Proxy = CVerseClassVarProxy::FindProxyOf(ReferenceProperty.PropertyAddress);
	*reinterpret_cast<bool*>(RESULT_PARAM) =
		Proxy || ((ReferenceProperty.Property != nullptr) && (ReferenceProperty.PropertyAddress != nullptr));
}

DEFINE_FUNCTION(USolarisUtilLibrary::execDestroyClassVarProxy)
{
	P_GET_PROPERTY(FIntProperty, bPassResultThrough);

	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.Step(Stack.Object, (bPassResultThrough && RESULT_PARAM) ? RESULT_PARAM : nullptr);
	P_FINISH;

	auto* Proxy = CVerseClassVarProxy::FindProxyOf(Stack.MostRecentPropertyAddress);
	if (!Proxy)
	{
		return;
	}

	if (bPassResultThrough && RESULT_PARAM)
	{
		Proxy->CopyResultTo(RESULT_PARAM);
	}
	CVerseClassVarProxy::Delete(Proxy);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execAddressof)
{
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FProperty>(nullptr);
	P_FINISH;
	FReferencePropertyHelper ResultHelper;
	ResultHelper.Set(
		RESULT_PARAM,
		Stack.MostRecentProperty,
		Stack.MostRecentPropertyAddress,
		FReferencePropertyValue::IsAddressInLocalFrame(Stack, Stack.MostRecentPropertyAddress));
}

DEFINE_FUNCTION(USolarisUtilLibrary::execResetStruct)
{
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FStructProperty>(nullptr);
	P_FINISH;
	const UScriptStruct* Struct = CastFieldChecked<FStructProperty>(Stack.MostRecentProperty)->Struct;
	Struct->DestroyStruct(Stack.MostRecentPropertyAddress);
	Struct->InitializeStruct(Stack.MostRecentPropertyAddress);
}

// The UVerseClass that owns the accessor table for the vars of an object of `ObjectClass`, if any. When the class is a
// Blueprint-generated subclass of a UVerseClass (e.g. an entity prefab whose parent is an asset-reflected
// umg_widget_entity subclass), it is a UBlueprintGeneratedClass, not a UVerseClass, so the super chain is walked.
static UVerseClass* FindClassVarAccessorsClass(UClass* ObjectClass)
{
	for (UClass* ClassCandidate = ObjectClass; ClassCandidate; ClassCandidate = ClassCandidate->GetSuperClass())
	{
		if (UVerseClass* Class = Cast<UVerseClass>(ClassCandidate))
		{
			return Class;
		}
	}
	return nullptr;
}

// `VarProp`, or for a virtual property (an interface's data member), the property of the same name in `Class`.
static FProperty* ResolveClassVarProperty(UVerseClass* Class, FProperty* VarProp)
{
	if (VarProp->HasAllPropertyFlags(CPF_Virtual))
	{
		// Why are ChildProperties FFields and not FProperties?
		// If linear search is to slow then add map to UVerseClass.
		for (UStruct* Temp = Class; Temp; Temp = Temp->GetSuperStruct())
		{
			for (FField* Child = Temp->ChildProperties; Child; Child = Child->Next)
			{
				if (Child->NamePrivate == VarProp->NamePrivate)
				{
					return (FProperty*)Child;
				}
			}
		}
		return nullptr;
	}
	return VarProp;
}

// A proxy invoking those of `Accessors` of `Kind` for `Obj`'s var of type `VarProp`, deleted if the transaction rolls
// back.
static FORCENOINLINE TWeakPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> MakeClassVarProxyForAccessors(UObject* Obj, FProperty* VarProp, const FVerseClassVarAccessors* Accessors, EClassVarAccessorKind Kind, bool bMapResult = true);

// Makes `Reference` a reference to the result of `Proxy`, of type `Property`, which finds the proxy by the reference's
// address. It keeps `Object`, if any, alive for the proxy, which refers to it weakly.
static void SetReferenceToProxy(FReferencePropertyValue& Reference, CVerseClassVarProxy& Proxy, FProperty* Property, UObject* Object)
{
	Reference.Reset();
	Reference.Object = Object;
	Reference.Property = Property;
	Reference.PropertyAddress = Proxy.GetResultAddress();
	Proxy.MapTo(&Reference);
}

static UWorld* GetVerseExecutionWorld()
{
#if WITH_ENGINE
	const UObject* WorldContext = verse::FContentScopeGuard::GetActiveScope()->GetWorldContext();
	return WorldContext ? WorldContext->GetWorld() : nullptr;
#else
	return nullptr;
#endif
}

// Marks the predicts var of `Obj` whose property is `Prop` dirty for replication.
static void MarkPredictsVarDirty(UObject* Obj, const FProperty* Prop)
{
	// The object's own class is not a UVerseClass when it is a Blueprint-generated subclass of one.
	const UVerseClass* VerseClass = FindClassVarAccessorsClass(Obj->GetClass());
	if (!VerseClass)
	{
		return;
	}

	const FAnsiString* FieldName = nullptr;
	VerseClass->ForEachClassInHierarchy([Prop, &FieldName](const UVerseClass* Class)
	{
		for (const TPair<FAnsiString, FPredictsVarInfo>& PredictsVar : Class->PredictsVars)
		{
			if (PredictsVar.Value.PropertyName == Prop->GetFName())
			{
				FieldName = &PredictsVar.Key;
				return false;
			}
		}
		return true;
	});
	// TODO: a class that implements two interfaces which each declare a <predicts> var of the same name holds two vars,
	// but UVerseClass::PredictsVars is keyed by the var's unqualified name, so it lists only one of them. The other has
	// no entry here and is never replicated: its value changes on the server alone. Fixing it means identifying a
	// predicts var by its qualified name in PredictsVars and wherever Predicts names a field.
	if (!FieldName)
	{
		return;
	}

	verse::FPredictsContextDelegates::ServerMarkObjectFieldDirty.ExecuteIfBound(GetVerseExecutionWorld(), Obj, *FieldName);
}

// Whether a store that leaves a predicts var of type `VarProperty` as it is may go unsent. It may only where a client
// that mispredicted the var corrects it without the server: Cadence keeps the server's value of an int, a float, a
// logic, an enum and an object reference, and of an option or a struct of those. This must accept no type that
// IsCopyableVar in CadencePredictsVarStateSource.cpp rejects.
static bool CanSkipUnchangedStore(const FProperty* VarProperty)
{
	if (VarProperty->ArrayDim != 1)
	{
		return false;
	}
	if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(VarProperty))
	{
		return CanSkipUnchangedStore(OptionalProperty->GetValueProperty());
	}
	if (const FStructProperty* StructProperty = CastField<FStructProperty>(VarProperty))
	{
		// A Verse struct replicates its predicts members, and any other struct every member that replicates.
		const UVerseStruct* VerseStruct = Cast<UVerseStruct>(StructProperty->Struct);
		if (VerseStruct && !VerseStruct->PredictsAsNativeValue())
		{
			for (const TPair<FAnsiString, FName>& PredictsVar : VerseStruct->PredictsVars)
			{
				const FProperty* Member = VerseStruct->FindPropertyByName(PredictsVar.Value);
				if (!Member || !CanSkipUnchangedStore(Member))
				{
					return false;
				}
			}
			return true;
		}

		for (TFieldIterator<FProperty> MemberIt(StructProperty->Struct); MemberIt; ++MemberIt)
		{
			if (!MemberIt->HasAnyPropertyFlags(CPF_EditorOnly | CPF_RepSkip | CPF_Transient) && !CanSkipUnchangedStore(*MemberIt))
			{
				return false;
			}
		}
		return true;
	}
	return VarProperty->IsA<FInt64Property>() || VarProperty->IsA<FDoubleProperty>() || VarProperty->IsA<FBoolProperty>() || VarProperty->IsA<FEnumProperty>() || VarProperty->IsA<FObjectProperty>();
}

// Whether storing the value at `Source`, of type `SourceProperty`, in `Destination`, of type `Property`, may change the
// value there.
static bool StoreMayChangeValue(const FProperty* Property, const void* Destination, const FProperty* SourceProperty, const void* Source)
{
	// `Identical` reads both bools with the destination's bit layout, and the source's may differ.
	if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
	{
		const FBoolProperty* SourceBoolProperty = CastFieldChecked<FBoolProperty>(SourceProperty);
		return BoolProperty->GetPropertyValue(Destination) != SourceBoolProperty->GetPropertyValue(Source);
	}
	return !Property->Identical(Destination, Source);
}

// Marks dirty the predicts var `Reference` refers into, if any. A reference into a container records the reference the
// container was reached through, which leads to the var's. Given `Source`, of type `SourceProperty`, the value about to
// be stored through `Reference`, a store that leaves the var as it is marks nothing.
static void MarkPredictsVarDirtyThrough(const FReferencePropertyValue& Reference, const FProperty* SourceProperty = nullptr, const void* Source = nullptr)
{
	// Only the server replicates predicts vars, so a client has nothing to mark.
	if (verse::GetTLSPredictsClientContextNodeID().IsClient())
	{
		return;
	}

	// A store to an array or map element is not compared: it may have just inserted the map entry it writes.
	if (Source && Reference.PredictsVarProperty && CanSkipUnchangedStore(Reference.PredictsVarProperty)
		&& !StoreMayChangeValue(Reference.Property, Reference.PropertyAddress, SourceProperty, Source))
	{
		return;
	}

	for (const FReferencePropertyValue* VarReference = &Reference; VarReference; VarReference = VarReference->Parent)
	{
		if (VarReference->PredictsVarProperty)
		{
			if (VarReference->Object)
			{
				MarkPredictsVarDirty(VarReference->Object, VarReference->PredictsVarProperty);
			}
			return;
		}
	}
}

static bool ResolveDeferredClassVarAccessors(FReferencePropertyValue& Reference)
{
	if (Reference.ClassVarName.IsNone())
	{
		return true;
	}

	UObject* Obj = Reference.Object;
	UVerseClass* Class = Obj ? FindClassVarAccessorsClass(Obj->GetClass()) : nullptr;
	const FVerseClassVarAccessors* Accessors = Class ? Class->FindAccessors(Reference.ClassVarName) : nullptr;
	if (!Accessors)
	{
		RAISE_VERSE_RUNTIME_ERROR(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidRef, TEXT("The object whose `var` an assignment's left side names was destroyed."));
		return false;
	}
	// The proxy is given the struct members the reference goes through, as RefStructField gives an earlier one.
	FProperty* VarProp = Reference.Property;
	CVerseClassVarProxy* NewProxy = MakeClassVarProxyForAccessors(Obj, VarProp, Accessors, Reference.bClassVarSetter ? EClassVarAccessorKind::Setter : EClassVarAccessorKind::Getter).Pin().Get();
	if (!Reference.MemberPath.IsNone())
	{
		TArray<FString> MemberNames;
		Reference.MemberPath.ToString().ParseIntoArray(MemberNames, TEXT("."));
		for (const FString& MemberName : MemberNames)
		{
			NewProxy->AppendArg(FName(MemberName));
		}
	}
	SetReferenceToProxy(Reference, *NewProxy, VarProp, Obj);
	return true;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execDereference)
{
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;

	Stack.StepCompiledIn<FReferenceProperty>(nullptr);
	FReferencePropertyValue* ReferenceProperty = reinterpret_cast<FReferencePropertyValue*>(Stack.MostRecentPropertyAddress);

	P_FINISH;
	// The operand is the referent, which each path that succeeds sets. One that raises an error leaves none: without
	// AutoRTFM the error doesn't unwind the intrinsic this operand belongs to, which must not take the reference
	// temporary for its operand.
	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;

	// A reference to a field with accessors that was made before a right side that may suspend makes its proxy now.
	if (ReferenceProperty && !ResolveDeferredClassVarAccessors(*ReferenceProperty))
	{
		return;
	}

	auto* Proxy = ReferenceProperty ? CVerseClassVarProxy::FindProxyOf(ReferenceProperty) : nullptr;
	if (Proxy)
	{
		ULANG_ASSERT(ReferenceProperty);
		Proxy->SetResultType(ReferenceProperty->Property);
		Stack.MostRecentProperty = ReferenceProperty->Property;
		Stack.MostRecentPropertyAddress = Proxy->GetResultAddress();

		if (RESULT_PARAM)
		{
			Proxy->MapTo(RESULT_PARAM);
			ReferenceProperty->Property->CopyCompleteValueToScriptVM(RESULT_PARAM, Stack.MostRecentPropertyAddress);
		}

		return;
	}

	if (ReferenceProperty != nullptr)
	{
		if (ReferenceProperty->RaiseRuntimeErrorIfInvalid())
		{
			return;
		}

		// A reference into a predicts var marks it dirty now, after the right side, which may have suspended.
		MarkPredictsVarDirtyThrough(*ReferenceProperty);

		if (RESULT_PARAM)
		{
			ReferenceProperty->Property->CopyCompleteValueToScriptVM(RESULT_PARAM, ReferenceProperty->PropertyAddress);
		}

		Stack.MostRecentProperty = ReferenceProperty->Property;
		Stack.MostRecentPropertyAddress = ReferenceProperty->PropertyAddress;
		FReferencePropertyValue::LastDereferencedLocalAddress = ReferenceProperty->bInLocalFrame ? ReferenceProperty->PropertyAddress : nullptr;

		// These references aren't reused after they're dereferenced, nor are those they were derived through, so their
		// objects, the only members the garbage collector sees, are cleared so as not to keep them alive.
		ReferenceProperty->ReleaseObjects();
	}
}

DEFINE_FUNCTION(USolarisUtilLibrary::execRefStructField)
{
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FReferenceProperty>(nullptr);
	FReferencePropertyValue* Reference = reinterpret_cast<FReferencePropertyValue*>(Stack.MostRecentPropertyAddress);

	FName MemberName;
	Stack.Step(Stack.Object, &MemberName);
	FProperty* MemberProperty = nullptr;
	Stack.Step(Stack.Object, &MemberProperty);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	ULANG_ASSERT(Reference && MemberProperty);
	ULANG_ASSERT(Reference != RESULT_PARAM); // EmitStructFieldLValueReference uses a separate source temporary.

	// A member of a field with accessors whose proxy is not made yet is one more name for Dereference to give the proxy.
	if (!Reference->ClassVarName.IsNone())
	{
		if (RESULT_PARAM)
		{
			FReferencePropertyValue* Result = static_cast<FReferencePropertyValue*>(RESULT_PARAM);
			*Result = *Reference;
			Result->Property = MemberProperty;
			Result->MemberPath = Reference->MemberPath.IsNone()
				? MemberName
				: FName(*FString::Printf(TEXT("%s.%s"), *Reference->MemberPath.ToString(), *MemberName.ToString()));
			// The struct's reference isn't used again once the member's is derived from it, so its object moves too.
			Reference->Object = nullptr;
		}
		return;
	}

	if (auto* Proxy = CVerseClassVarProxy::FindProxyOf(Reference->PropertyAddress))
	{
		// As in AccessStructMemberViaClassVarProxy: the proxy resolves the member itself.
		Proxy->AppendArg(MemberName);
		Proxy->SetResultTypeReferenceTo(MemberProperty);
		if (RESULT_PARAM)
		{
			SetReferenceToProxy(*static_cast<FReferencePropertyValue*>(RESULT_PARAM), *Proxy, MemberProperty, Reference->Object);
			Reference->Object = nullptr;
		}
		return;
	}

	if (Reference->RaiseRuntimeErrorIfInvalid())
	{
		return;
	}
	if (RESULT_PARAM)
	{
		// The member is at the struct's level: its reference is the struct's, moved to the member.
		FReferencePropertyValue* Result = static_cast<FReferencePropertyValue*>(RESULT_PARAM);
		uint8* MemberAddress = MemberProperty->ContainerPtrToValuePtr<uint8>(Reference->PropertyAddress);
		*Result = *Reference;
		Result->Property = MemberProperty;
		Result->PropertyAddress = MemberAddress;
		Reference->Object = nullptr;
	}
}

// Assigns the value at `Source`, of type `SourceProperty`, to `Destination`, of type `Property`. A container moves: the
// destination must end up owning storage allocated while its old storage was still live, so that a reference that
// recorded the old storage detects the replacement (FReferencePropertyValue). An array or map takes over the source's
// allocation, a string its shared payload, and a generated struct or an option moves member by member. A native struct,
// whose members need not all be reflected, swaps with the source as a whole, and a value that owns no storage is
// copied. The source is a local destroyed with its frame, left empty or holding the old value.
//
// One Verse type may be several FProperty classes (a native field of type `type` is an FVerseClassProperty and a local
// of that type an FObjectProperty; a tuple literal's refined type gets its own generated struct), all with one
// representation, so the destination property drives the move and each case checks only what it needs of the source.
static void MoveValue(FProperty* Property, void* Destination, FProperty* SourceProperty, void* Source)
{
	// A bool is read through its own property and written through the destination's: either may be a packed bitfield,
	// whose mask and size are its own, where the other is a native bool.
	if (FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
	{
		const FBoolProperty* SourceBoolProperty = CastField<FBoolProperty>(SourceProperty);
		ULANG_ASSERT(SourceBoolProperty);
		BoolProperty->SetPropertyValue(Destination, SourceBoolProperty->GetPropertyValue(Source));
		return;
	}
	ULANG_ASSERTF(SourceProperty->GetSize() == Property->GetSize(),
		"Moving `%s`, a %s of %d bytes, into `%s`, a %s of %d bytes",
		TCHAR_TO_UTF8(*SourceProperty->GetName()), TCHAR_TO_UTF8(*SourceProperty->GetClass()->GetName()), SourceProperty->GetSize(),
		TCHAR_TO_UTF8(*Property->GetName()), TCHAR_TO_UTF8(*Property->GetClass()->GetName()), Property->GetSize());
	if (FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
	{
		ULANG_ASSERT(SourceProperty->IsA<FArrayProperty>());
		FScriptArrayHelper(ArrayProperty, Destination).MoveAssign(Source);
	}
	else if (FMapProperty* MapProperty = CastField<FMapProperty>(Property))
	{
		ULANG_ASSERT(SourceProperty->IsA<FMapProperty>());
		FScriptMapHelper(MapProperty, Destination).MoveAssign(Source);
	}
	else if (CastField<FVerseStringProperty>(Property))
	{
		ULANG_ASSERT(SourceProperty->IsA<FVerseStringProperty>());
		*static_cast<verse::string*>(Destination) = MoveTemp(*static_cast<verse::string*>(Source));
	}
	else if (FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		FStructProperty* SourceStructProperty = CastField<FStructProperty>(SourceProperty);
		ULANG_ASSERT(SourceStructProperty);
		UScriptStruct* Struct = StructProperty->Struct;
		if (Struct->GetCppStructOps())
		{
			ULANG_ASSERT(SourceStructProperty->Struct == Struct);
			// Bitwise, as UE's containers relocate struct values.
			FMemory::Memswap(Destination, Source, Struct->GetStructureSize());
		}
		else
		{
			// Bit-compatible generated structs pun; the destination's fields drive the move.
			for (TFieldIterator<FProperty> It(Struct); It; ++It)
			{
				for (int32 Index = 0; Index < It->ArrayDim; ++Index)
				{
					MoveValue(*It, It->ContainerPtrToValuePtr<void>(Destination, Index), *It, It->ContainerPtrToValuePtr<void>(Source, Index));
				}
			}
		}
	}
	else if (CastField<FVerseDynamicProperty>(Property))
	{
		// A box moves too, taking over the source's data, which was allocated while the box's own still existed. Data
		// small enough to be inline is in the box itself, so its replacement keeps the address.
		ULANG_ASSERT(SourceProperty->IsA<FVerseDynamicProperty>());
		*static_cast<UE::FDynamicallyTypedValue*>(Destination) = MoveTemp(*static_cast<UE::FDynamicallyTypedValue*>(Source));
	}
	else if (FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
	{
		FOptionalProperty* SourceOptionalProperty = CastField<FOptionalProperty>(SourceProperty);
		ULANG_ASSERT(SourceOptionalProperty);
		if (OptionalProperty->IsSet(Source))
		{
			MoveValue(
				OptionalProperty->GetValueProperty(),
				OptionalProperty->MarkSetAndGetInitializedValuePointerToReplace(Destination),
				SourceOptionalProperty->GetValueProperty(),
				OptionalProperty->GetValuePointerForReplace(Source));
			OptionalProperty->MarkUnset(Source);
		}
		else
		{
			OptionalProperty->MarkUnset(Destination);
		}
	}
	else
	{
		Property->CopyCompleteValue(Destination, Source);
	}
}

static void StoreToLocation(FFrame& Stack, FProperty* Property, uint8* Destination, FProperty* SourceProperty, uint8* Source)
{
	bool bLocalDestination = false;
	if (CastField<FReferenceProperty>(Property))
	{
		FReferencePropertyValue* Reference = reinterpret_cast<FReferencePropertyValue*>(Destination);
		checkSlow(Reference->ClassVarName.IsNone() && !CVerseClassVarProxy::FindProxyOf(Reference) && !CVerseClassVarProxy::FindProxyOf(Reference->PropertyAddress));
		if (Reference->RaiseRuntimeErrorIfInvalid())
		{
			return;
		}
		// A predicts var is marked dirty now, after the right side, which may have suspended.
		MarkPredictsVarDirtyThrough(*Reference, SourceProperty, Source);

		if (CastField<FVerseStringProperty>(Reference->ContainerProperty))
		{
			uint8* StringContainer = Reference->Container;
			const int32 CharIndex = Reference->Index;
			const bool bStringInLocalFrame = Reference->bInLocalFrame;
			const verse::char8 NewChar = *reinterpret_cast<const verse::char8*>(Source);
			Reference->ReleaseObjects();

			verse::string& TargetString = *reinterpret_cast<verse::string*>(StringContainer);
			if (::Verse::Stm::StmActive())
			{
				const verse::char8 OldChar = AsConst(TargetString)[CharIndex];
				::Verse::Stm::StringCharWrite(StringContainer, CharIndex, static_cast<uint8>(OldChar), bStringInLocalFrame);
			}
			TargetString[CharIndex] = NewChar;
			return;
		}

		// The reference isn't used again, nor are those it was derived through, so their objects are cleared, as
		// Dereference clears them.
		bLocalDestination = Reference->bInLocalFrame;
		Property = Reference->Property;
		Destination = Reference->PropertyAddress;
		Reference->ReleaseObjects();
	}
	else if (::Verse::Stm::StmActive())
	{
		bLocalDestination = FReferencePropertyValue::IsAddressInLocalFrame(Stack, Destination);
	}
	if (::Verse::Stm::StmActive())
	{
		::Verse::Stm::StmSave(Property, Destination, bLocalDestination);
	}
	MoveValue(Property, Destination, SourceProperty, Source);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execSet)
{
	// The destination is an assignment's reference, or a local, which is its own reference.
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FProperty>(nullptr);
	FProperty* Property = Stack.MostRecentProperty;
	uint8* Destination = Stack.MostRecentPropertyAddress;

	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FProperty>(nullptr);
	FProperty* SourceProperty = Stack.MostRecentProperty;
	uint8* Source = Stack.MostRecentPropertyAddress;

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	StoreToLocation(Stack, Property, Destination, SourceProperty, Source);
}

void BlockFunctionCallHelper(UObject* TargetObject, UClass* CurrentClass, UClass* AncestorClass, FFrame& Stack, RESULT_DECL)
{
	if (CurrentClass == AncestorClass)
	{
		return;
	}

	UVerseClass* SuperClass = Cast<UVerseClass>(CurrentClass->GetSuperClass());
	if (SuperClass)
	{
		BlockFunctionCallHelper(TargetObject, SuperClass, AncestorClass, Stack, RESULT_PARAM);
	}

	static FName BlockName("$Block");
	if (UFunction* BlockFunction = CurrentClass->FindFunctionByName(BlockName, EIncludeSuperFlag::ExcludeSuper))
	{
		// Call $Block without parameters
		TargetObject->ProcessEvent(BlockFunction, nullptr);
	}
}

// call any $Block functions in order from AncestorClass to Target->Class
DEFINE_FUNCTION(USolarisUtilLibrary::execCallBlockFunctions)
{
	P_GET_OBJECT(UObject, TargetObject);
	P_GET_OBJECT(UObject, AncestorClassObject);
	P_FINISH;
	
	BlockFunctionCallHelper(TargetObject, TargetObject->GetClass(), Cast<UClass>(AncestorClassObject), Stack, RESULT_PARAM);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execValidate)
{
	FProperty* ValueProperty = nullptr;
	Stack.Step(Stack.Object, &ValueProperty);
	// Pass the argument right through
	Stack.Step(Stack.Object, RESULT_PARAM);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}

	if (!ValueProperty)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("NULL property argument passed into Validate()."));
		return;
	}

	ValidateInternal(ValueProperty, RESULT_PARAM);
}

bool USolarisUtilLibrary::IsCheckedByValidate(const FProperty* Property)
{
	if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
	{
		return ObjectProperty->HasAnyPropertyFlags(CPF_NonNullable);
	}
	if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
	{
		return IsCheckedByValidate(OptionalProperty->GetValueProperty());
	}
	if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
	{
		return IsCheckedByValidate(ArrayProperty->Inner);
	}
	if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
	{
		return IsCheckedByValidate(MapProperty->KeyProp) || IsCheckedByValidate(MapProperty->ValueProp);
	}
	if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		// Any Verse struct counts: its fields are not looked at here.
		return StructProperty->Struct == nullptr || StructProperty->Struct->IsA<UVerseStruct>();
	}
	return Property == nullptr || Property->IsA<FVerseDynamicProperty>();
}

bool USolarisUtilLibrary::ValidateInternal(FProperty* Property, const void* Data)
{
	if (!Data)
	{
		return true;
	}

	ensure(Property->ArrayDim == 1); // Verse doesn't generate static arrays so this should always hold

	if (FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
	{
		if (ObjectProperty->HasAnyPropertyFlags(CPF_NonNullable))
		{
			const TObjectPtr<UObject>& ObjectPtr = *reinterpret_cast<const TObjectPtr<UObject>*>(Data);
			if (verse::GetTLSPredictsClientContextNodeID().IsClient()
				&& verse::FPredictsContextDelegates::ClientShouldAbortOnAccessOf.IsBound()
				&& verse::FPredictsContextDelegates::ClientShouldAbortOnAccessOf.Execute(ObjectPtr))
			{
				verse::FPredictsContextDelegates::ClientAbortCurrentPredictsContext.ExecuteIfBound();
				return false;
			}
			else if (!ObjectPtr)
			{
				RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Attempt to read a NULL value from `%s`."), *Property->GetName());
				return false;
			}
		}
	}
	else if (FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
	{
		if (const void* ValueData = OptionalProperty->GetValuePointerForReadIfSet(Data))
		{
			if (!ValidateInternal(OptionalProperty->GetValueProperty(), ValueData))
			{
				return false;
			}
		}
	}
	else if (FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
	{
		FScriptArrayHelper ArrayHelper(ArrayProperty, Data);
		for (int32 Index = 0; Index < ArrayHelper.Num(); ++Index)
		{
			if (!ValidateInternal(ArrayProperty->Inner, ArrayHelper.GetElementPtr(Index)))
			{
				return false;
			}
		}
	}
	else if (FMapProperty* MapProperty = CastField<FMapProperty>(Property))
	{
		FScriptMapHelper MapHelper(MapProperty, Data);
		for (FScriptMapHelper::FIterator It = MapHelper.CreateIterator(); It; ++It)
		{
			if (!ValidateInternal(MapProperty->KeyProp, MapHelper.GetKeyPtr(It.GetInternalIndex()))
				|| !ValidateInternal(MapProperty->ValueProp, MapHelper.GetValuePtr(It.GetInternalIndex())))
			{
				return false;
			}
		}
	}
	else if (FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		if (StructProperty->Struct->IsA<UVerseStruct>())
		{
			for (TFieldIterator<FProperty> PropertyIt(StructProperty->Struct); PropertyIt; ++PropertyIt)
			{
				if (!ValidateInternal(*PropertyIt, PropertyIt->ContainerPtrToValuePtr<void>(Data)))
				{
					return false;
				}
			}
		}
	}
	else if (FVerseDynamicProperty* DynamicProperty = CastField<FVerseDynamicProperty>(Property))
	{
		if (!UE::Verse::FRuntimeTypeDynamic::Get().IsValid(Data))
		{
			TUtf8StringBuilder<64> Builder;
			UE::Verse::FRuntimeTypeDynamic::Get().AppendDiagnosticString(Builder, Data, 0);
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Attempt to read an invalid value from `%s`: %hs"), *Property->GetName(), *Builder);
			return false;
		}
	}

	return true;
}

static void EnsureValidFunction(const FVerseFunction& Function, FFrame& Stack)
{
	if (Function.IsValid())
	{
		return;
	}
	
	TUtf8StringBuilder<64> Builder;
	Function.AppendDiagnosticString(Builder, 0);
	FString FunctionDebugFString = FString(MoveTemp(Builder));

	FString CallerFullName = Stack.Node->GetFullName();
	if (Stack.MostRecentProperty)
	{
		FString PropertyFullName = Stack.MostRecentProperty->GetFullName();
		ensureAlwaysMsgf(
			false,
			TEXT("Attempting to call invalid function %s contained in %s from %s"),
			*FunctionDebugFString,
			*PropertyFullName,
			*CallerFullName);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(
			::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidFunctionCall,
			TEXT("Attempting to call invalid function %s contained in %s from %s"),
			*FunctionDebugFString,
			*PropertyFullName,
			*CallerFullName);
	}
	else
	{
		ensureAlwaysMsgf(
			false,
			TEXT("Attempting to call invalid function %s from %s"),
			*FunctionDebugFString,
			*CallerFullName);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(
			::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidFunctionCall,
			TEXT("Attempting to call invalid function %s from %s"),
			*FunctionDebugFString,
			*CallerFullName);
	}
}

static FORCENOINLINE void CallClassVarProxyGetterWithProxy(void* const Result, CVerseClassVarProxy* Proxy, void* PropAddr, void* LookupKey)
{
	Proxy->MapTo(PropAddr);
	if (!Proxy->Invoke())
	{
		if (CVerseClassVarProxy::FindProxyOf(LookupKey) == Proxy)
		{
			CVerseClassVarProxy::Delete(Proxy);
		}
		return;
	}

	if (Result)
	{
		Proxy->CopyResultTo(Result);
	}
}

DEFINE_FUNCTION(USolarisUtilLibrary::execCallClassVarProxyGetter)
{
	void* PropAddr = Stack.MostRecentPropertyAddress;

	Stack.Step(Stack.Object, RESULT_PARAM);
	P_FINISH;

	void* LookupKey = Stack.MostRecentPropertyAddress;
	CVerseClassVarProxy* Proxy = CVerseClassVarProxy::FindProxyOf(LookupKey);
	if (!Proxy)
	{
		return;
	}

	CallClassVarProxyGetterWithProxy(RESULT_PARAM, Proxy, PropAddr, LookupKey);
}

static FORCENOINLINE void CallClassVarProxySetterWithProxy(FFrame& Stack, void* const Result, CVerseClassVarProxy* Proxy, FProperty* RHSType, void* PropAddr, void* LookupKey)
{
	void* RHSData = Proxy->SetSetterRHS(RHSType);

	// get RHS value
	Stack.Step(Stack.Object, RHSData);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		if (CVerseClassVarProxy::FindProxyOf(LookupKey) == Proxy)
		{
			CVerseClassVarProxy::Delete(Proxy);
		}
		return;
	}

	if (!Proxy->Invoke())
	{
		if (CVerseClassVarProxy::FindProxyOf(LookupKey) == Proxy)
		{
			CVerseClassVarProxy::Delete(Proxy);
		}
		return;
	}

	Proxy->MapTo(PropAddr);

	if (Result)
	{
		Proxy->CopyResultTo(Result);
	}
}

DEFINE_FUNCTION(USolarisUtilLibrary::execCallClassVarProxySetter)
{
	void* PropAddr = Stack.MostRecentPropertyAddress;

	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.Step(Stack.Object, nullptr);

	if (Stack.bAbortingExecution)
	{
		return;
	}

	// The target operand is the assignment's reference; reading the RHS type below overwrites MostRecentProperty.
	FProperty* TargetProp = Stack.MostRecentProperty;
	uint8* TargetAddr = Stack.MostRecentPropertyAddress;
	CastFieldChecked<FReferenceProperty>(TargetProp);
	FReferencePropertyValue* Reference = reinterpret_cast<FReferencePropertyValue*>(TargetAddr);
	check(Reference);
	if (!ResolveDeferredClassVarAccessors(*Reference))
	{
		return;
	}

	// read RHS type
	FProperty* RHSType = nullptr;
	Stack.Step(Stack.Object, &RHSType);

	auto* Proxy = CVerseClassVarProxy::FindProxyOf(Reference);
	if (!Proxy)
	{
		Stack.MostRecentProperty = nullptr;
		Stack.MostRecentPropertyAddress = nullptr;
		Stack.Step(Stack.Object, nullptr);
		FProperty* SourceProperty = Stack.MostRecentProperty;
		uint8* Source = Stack.MostRecentPropertyAddress;
		P_FINISH;

		if (Stack.bAbortingExecution)
		{
			return;
		}
		StoreToLocation(Stack, TargetProp, TargetAddr, SourceProperty, Source);
		return;
	}

	Proxy->SetResultType(Reference->Property);
	CallClassVarProxySetterWithProxy(Stack, RESULT_PARAM, Proxy, RHSType, PropAddr, Reference);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execDidClassVarProxyCallSucceed)
{
	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.Step(Stack.Object, nullptr);
	P_FINISH;

	auto* Proxy = CVerseClassVarProxy::FindProxyOf(Stack.MostRecentPropertyAddress);
	*reinterpret_cast<bool*>(RESULT_PARAM) = !Proxy || Proxy->DidInvocationSucceed();
}

DEFINE_FUNCTION(USolarisUtilLibrary::execUnsafeCast)
{
	P_GET_PROPERTY_REF(FVerseDynamicProperty, DynamicallyTypedValue);
	P_GET_OBJECT(UObject, Obj);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}

	if (RESULT_PARAM)
	{
		UE::FDynamicallyTypedValue* Result = static_cast<UE::FDynamicallyTypedValue*>(RESULT_PARAM);
		*Result = DynamicallyTypedValue;
	}
}

DEFINE_FUNCTION(USolarisUtilLibrary::execAccessStructMemberViaClassVarProxy)
{
	// get the struct ref
	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.Step(Stack.Object, nullptr);

	if (Stack.bAbortingExecution)
	{
		return;
	}

	ULANG_ASSERT(Stack.MostRecentPropertyAddress);

	FName MemberName;
	Stack.Step(Stack.Object, &MemberName);
	if (MemberName == FName{})
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead,
																		 TEXT("Attempt to read a struct member with an empty FName."));
		return;
	}

	FProperty* MemberProp = nullptr;
	Stack.Step(Stack.Object, &MemberProp);
	if (!MemberProp)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead,
																		 TEXT("Attempt to read a `var` of a NULL `FProperty*`."));
		return;
	}

	P_FINISH;

	if (auto* Proxy = CVerseClassVarProxy::FindProxyOf(Stack.MostRecentPropertyAddress))
	{
		Proxy->AppendArg(MemberName);
		Proxy->SetResultType(MemberProp);

		Stack.MostRecentPropertyContainer = nullptr;
		Stack.MostRecentPropertyAddress = Proxy->GetResultAddress();
		Stack.MostRecentProperty = MemberProp;

		if (RESULT_PARAM)
		{
			Proxy->MapTo(RESULT_PARAM);
			Stack.MostRecentProperty->CopyCompleteValue(RESULT_PARAM, Stack.MostRecentPropertyAddress);
		}
		return;
	}

	// nb: we don't create a proxy here because struct properties can only be dynamically read
	//		 if the struct is used as a data type for a class var.
	Stack.MostRecentPropertyContainer = Stack.MostRecentPropertyAddress;
	Stack.MostRecentPropertyAddress = MemberProp->ContainerPtrToValuePtr<uint8>(Stack.MostRecentPropertyAddress);
	Stack.MostRecentProperty = MemberProp;
	if (RESULT_PARAM)
	{
		MemberProp->CopyCompleteValue(RESULT_PARAM, Stack.MostRecentPropertyAddress);
	}
}

namespace
{
	// Call-site cache: a call site hashes to one set of EntriesPerSet entries, and a new entry replaces the set's oldest.
	// A zeroed key must never match a lookup, because Empty() zeroes every entry.
	// The slow path gets only the key, so the value must follow from the key alone.
	template<typename KeyType, typename ValueType, auto SlowPathFunc, int32 NumSets>
	class TCallSiteCache
	{
		static_assert(FMath::IsPowerOfTwo(NumSets));

	public:
		FORCEINLINE const ValueType& FindOrAdd(const uint8* CallSiteAddress, const KeyType& Key)
		{
			const uint64 SetIndex = GetCacheBucketIndex(CallSiteAddress);
			FEntry* Set = Sets[SetIndex];
			for (int32 EntryIndex = 0; EntryIndex < EntriesPerSet; ++EntryIndex)
			{
				if (Set[EntryIndex].Key == Key)
				{
					return Set[EntryIndex].Value;
				}
			}

			return Add(SetIndex, Key);
		}

		void Empty()
		{
			if (!bEmpty)
			{
				FMemory::Memzero(Sets);
				bEmpty = true;
			}
		}

	private:
		static constexpr int32 EntriesPerSet = 2;
		static constexpr int32 SetIndexBits = FMath::ConstExprCeilLogTwo(NumSets);

		static FORCEINLINE uint64 GetCacheBucketIndex(const uint8* CallSiteAddress)
		{
			const uint64 Hash = static_cast<uint64>(UPTRINT(CallSiteAddress)) * 0x9E3779B97F4A7C15ull;
			return Hash >> (64 - SetIndexBits);
		}

		struct FEntry
		{
			KeyType Key;
			ValueType Value;
		};

		FORCENOINLINE const ValueType& Add(uint64 SetIndex, const KeyType& Key)
		{
			FEntry* Set = Sets[SetIndex];
			for (int32 EntryIndex = EntriesPerSet - 1; EntryIndex > 0; --EntryIndex)
			{
				Set[EntryIndex] = Set[EntryIndex - 1];
			}
			Set[0].Key = Key;
			Set[0].Value = SlowPathFunc(Key);
			bEmpty = false;
			return Set[0].Value;
		}

		FEntry Sets[NumSets][EntriesPerSet];
		bool bEmpty = true;
	};

	struct FClassVarKey
	{
		UClass* ObjectClass;
		FProperty* OperandProperty;
		FName VarName;

		bool operator==(const FClassVarKey&) const = default;
	};

	struct FClassVar
	{
		FProperty* Property;
		const FVerseClassVarAccessors* Accessors;
		bool bCheckedByValidate;
	};
}

static FClassVar FindClassVarInClass(const FClassVarKey& Key)
{
	UVerseClass* Class = FindClassVarAccessorsClass(Key.ObjectClass);
	if (!Class)
	{
		return FClassVar();
	}

	const FVerseClassVarAccessors* Accessors = Class->FindAccessors(Key.VarName);
	FProperty* Property = ResolveClassVarProperty(Class, Key.OperandProperty);
	if (!Accessors)
	{
		if (!Property)
		{
			return FClassVar();
		}
		UClass* OwnerClass = Property->GetOwner<UClass>();
		if (!OwnerClass || !Key.ObjectClass->IsChildOf(OwnerClass))
		{
			return FClassVar();
		}
	}
	else if (!Property)
	{
		Property = Key.OperandProperty;
	}

	return FClassVar(Property, Accessors, USolarisUtilLibrary::IsCheckedByValidate(Property));
}

// The property and accessors change only when the class is garbage collected or the compiler destroys its properties
// or adds accessors, all of which clear the cache.
static TCallSiteCache<FClassVarKey, FClassVar, FindClassVarInClass, 2048> ClassVarCache;

// ValidateInternal walks the whole value, so a read of the storage of `ClassVar` runs it only in a client's predicts
// context, which it aborts when the value holds an object that is not valid on that client, and only for a type it
// looks at.
static FORCEINLINE bool ShouldValidateClassVarRead(const FClassVar& ClassVar)
{
	return ClassVar.bCheckedByValidate && verse::GetTLSPredictsClientContextNodeID().IsClient();
}

// The accessor branches of the class var thunks stay out of line so the storage branch, which is what runs when the var
// has no accessors, is the whole thunk body.
static FORCENOINLINE TWeakPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> MakeClassVarProxyForAccessors(UObject* Obj, FProperty* VarProp, const FVerseClassVarAccessors* Accessors, EClassVarAccessorKind Kind, bool bMapResult)
{
	const CVerseClassVarProxy::TAccessors* KindAccessors = &Accessors->Getters;
	switch (Kind)
	{
	case EClassVarAccessorKind::Getter:
		break;
	case EClassVarAccessorKind::Setter:
		KindAccessors = &Accessors->Setters;
		break;
	case EClassVarAccessorKind::Remover:
		KindAccessors = &Accessors->Removers;
		break;
	}
	TWeakPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> SharedProxy = CVerseClassVarProxy::New(Obj, VarProp, KindAccessors);
	if (bMapResult)
	{
		CVerseClassVarProxy* Proxy = SharedProxy.Pin().Get();
		Proxy->MapTo(Proxy->GetResultAddress());
	}

	if (!AutoRTFM::IsTransactional())
	{
		::Verse::Stm::OnRollback([SharedProxy] { CVerseClassVarProxy::Delete(SharedProxy.Pin().Get()); });
	}
	return SharedProxy;
}

static FORCENOINLINE void ReadClassVarViaAccessors(FFrame& Stack, void* const Result, UObject* Obj, FProperty* VarProp, const FVerseClassVarAccessors* Accessors)
{
	TWeakPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> SharedProxy = CVerseClassVarProxy::New(Obj, VarProp, &Accessors->Getters);
	CVerseClassVarProxy* Proxy = SharedProxy.Pin().Get();
	if (!Proxy->Invoke())
	{
		CVerseClassVarProxy::Delete(Proxy);
		return;
	}

	// A failed fallible getter leaves the proxy's default-initialized result, which is what the destination receives.
	if (Result)
	{
		Proxy->CopyResultTo(Result);
	}
	Stack.MostRecentProperty = VarProp;
	Stack.MostRecentPropertyAddress = reinterpret_cast<uint8*>(Result);
	Stack.MostRecentPropertyContainer = nullptr;

	CVerseClassVarProxy::Delete(Proxy);
}

static FORCENOINLINE void SetClassVarViaAccessors(FFrame& Stack, UObject* Obj, FProperty* VarProp, const FVerseClassVarAccessors* Accessors, FProperty* RHSType)
{
	TWeakPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> SharedProxy = MakeClassVarProxyForAccessors(Obj, VarProp, Accessors, EClassVarAccessorKind::Setter);
	CVerseClassVarProxy* Proxy = SharedProxy.Pin().Get();

	void* RHSData = Proxy->SetSetterRHS(RHSType);
	Stack.Step(Stack.Object, RHSData);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		CVerseClassVarProxy::Delete(SharedProxy.Pin().Get());
		return;
	}

	Proxy->Invoke();
	CVerseClassVarProxy::Delete(SharedProxy.Pin().Get());
}

static FORCENOINLINE void WriteClassVarViaAccessors(FFrame& Stack, UObject* Obj, FProperty* VarProp, const FVerseClassVarAccessors* Accessors)
{
	// call the level-1 setter
	TWeakPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> SharedProxy = MakeClassVarProxyForAccessors(Obj, VarProp, Accessors, EClassVarAccessorKind::Setter, /*bMapResult*/ false);
	CVerseClassVarProxy* Proxy = SharedProxy.Pin().Get();

	void* RHSData = Proxy->SetSetterRHS(VarProp);
	Stack.Step(Stack.Object, RHSData);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		CVerseClassVarProxy::Delete(SharedProxy.Pin().Get());
		return;
	}

	TFunction<void()>&& InvokeProxy = [SharedProxy] {
		if (CVerseClassVarProxy* Proxy = SharedProxy.Pin().Get())
		{
			Proxy->Invoke();
			CVerseClassVarProxy::Delete(SharedProxy.Pin().Get());
		}
	};

	// this var has a setter function; if Obj is currently initializing it means
	// that the var is being written during Obj's archetype expression, so we defer
	// the actual write until class-scope "block:" expressions are about to run
	if (FObjectInitializer* ObjInitializer = FUObjectThreadContext::Get().TopInitializer();
			ObjInitializer && Obj == ObjInitializer->GetObj())
	{
		ObjInitializer->AddPropertyPostInitCallback(MoveTemp(InvokeProxy));
	}
	else
	{
		InvokeProxy();
	}
}

static FORCENOINLINE void DiscardClassVarRHSAndFinish(FFrame& Stack, FProperty* Property)
{
	if (Property)
	{
		void* DiscardStorage = FMemory_Alloca_Aligned(Property->GetSize(), Property->GetMinAlignment());
		Property->InitializeValue(DiscardStorage);
		Stack.Step(Stack.Object, DiscardStorage);
		Property->DestroyValue(DiscardStorage);
	}
	else
	{
		Stack.StepCompiledIn<FProperty>(nullptr);
	}
	P_FINISH;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execRefClassField)
{
	const uint8* CallSiteAddress = Stack.Code;
	P_GET_OBJECT(UObject, Obj);
	FName VarName;
	Stack.Step(Stack.Object, &VarName);
	FProperty* VarProp = nullptr;
	Stack.Step(Stack.Object, &VarProp);
	P_GET_PROPERTY(FIntProperty, AccessorKind);
	P_GET_PROPERTY(FIntProperty, bDeferAccessors);
	P_GET_PROPERTY(FIntProperty, bPredictsVar);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!Obj)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` out of a NULL object."));
		return;
	}
	ULANG_ASSERT(VarProp);
	FReferencePropertyValue* Result = static_cast<FReferencePropertyValue*>(RESULT_PARAM);
	if (!Result)
	{
		return;
	}
	// A field that cannot have accessors needs no lookup by name, unless it is an interface's, whose property stands
	// for the one in the object's class.
	if (VarName.IsNone() && !VarProp->HasAnyPropertyFlags(CPF_Virtual))
	{
		const UClass* OwnerClass = static_cast<const UClass*>(VarProp->InternalGetOwnerAsUObjectUnsafe());
		checkSlow(!OwnerClass || VarProp->GetOwner<UClass>() == OwnerClass);
		if (!OwnerClass || (Obj->GetClass() != OwnerClass && !Obj->IsA(OwnerClass)))
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` on an object of an incompatible class."));
			return;
		}
		Result->InitField(Obj, VarProp);
		Result->PredictsVarProperty = bPredictsVar ? VarProp : nullptr;
		return;
	}
	const FClassVar& ClassVar = ClassVarCache.FindOrAdd(CallSiteAddress, FClassVarKey(Obj->GetClass(), VarProp, VarName));
	if (!ClassVar.Property)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` on an object of an incompatible class."));
		return;
	}
	VarProp = ClassVar.Property;

	const FVerseClassVarAccessors* Accessors = ClassVar.Accessors;
	const EClassVarAccessorKind Kind = static_cast<EClassVarAccessorKind>(AccessorKind);
	if (!Accessors)
	{
		Result->InitField(Obj, VarProp);
		Result->PredictsVarProperty = bPredictsVar ? VarProp : nullptr;
	}
	else if (bDeferAccessors)
	{
		// Removers are never deferred
		ULANG_ASSERT(Kind != EClassVarAccessorKind::Remover);
		Result->InitField(Obj, VarProp, VarName, Kind == EClassVarAccessorKind::Setter);
	}
	else
	{
		SetReferenceToProxy(*Result, *MakeClassVarProxyForAccessors(Obj, VarProp, Accessors, Kind).Pin().Get(), VarProp, Obj);
	}
}

DEFINE_FUNCTION(USolarisUtilLibrary::execMakeClassVarProxy)
{
	const uint8* CallSiteAddress = Stack.Code;
	P_GET_PROPERTY(FIntProperty, bSetter);

	P_GET_OBJECT(UObject, Obj);
	if (!Obj)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` out of a NULL object."));
		return;
	}

	FName VarName;
	Stack.Step(Stack.Object, &VarName);
	if (VarName == FName{})
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` with an empty FName."));
		return;
	}

	FProperty* VarProp = nullptr;
	Stack.Step(Stack.Object, &VarProp);
	if (!VarProp)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` of a NULL `FProperty*`."));
		return;
	}
	P_FINISH;

	const FClassVar& ClassVar = ClassVarCache.FindOrAdd(CallSiteAddress, FClassVarKey(Obj->GetClass(), VarProp, VarName));
	if (!ClassVar.Property)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` on an object of an incompatible class."));
		return;
	}
	VarProp = ClassVar.Property;
	const FVerseClassVarAccessors* Accessors = ClassVar.Accessors;

	CVerseClassVarProxy* Proxy = Accessors ? MakeClassVarProxyForAccessors(Obj, VarProp, Accessors, bSetter ? EClassVarAccessorKind::Setter : EClassVarAccessorKind::Getter).Pin().Get() : nullptr;

	Stack.MostRecentProperty = VarProp;
	Stack.MostRecentPropertyAddress = Proxy ? Proxy->GetResultAddress() : VarProp->ContainerPtrToValuePtr<uint8>(Obj);
	Stack.MostRecentPropertyContainer = reinterpret_cast<uint8*>(Obj);

	if (RESULT_PARAM)
	{
		VarProp->CopyCompleteValueToScriptVM(RESULT_PARAM, Stack.MostRecentPropertyAddress);
		if (Proxy)
		{
			Proxy->MapTo(RESULT_PARAM);
		}
	}

	if (!bSetter && !Proxy && ShouldValidateClassVarRead(ClassVar))
	{
		ValidateInternal(VarProp, Stack.MostRecentPropertyAddress);
	}
}

// A whole read in one call: the getter, when there is one, is invoked and its proxy deleted before returning, so no
// proxy outlives the call. Emitted only where the read is not followed by further proxy operations.
DEFINE_FUNCTION(USolarisUtilLibrary::execReadClassVar)
{
	const uint8* CallSiteAddress = Stack.Code;

	P_GET_OBJECT(UObject, Obj);
	if (!Obj)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` out of a NULL object."));
		return;
	}

	FName VarName;
	Stack.Step(Stack.Object, &VarName);
	if (VarName == FName{})
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` with an empty FName."));
		return;
	}

	FProperty* VarProp = nullptr;
	Stack.Step(Stack.Object, &VarProp);
	if (!VarProp)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` of a NULL `FProperty*`."));
		return;
	}
	P_FINISH;

	const FClassVar& ClassVar = ClassVarCache.FindOrAdd(CallSiteAddress, FClassVarKey(Obj->GetClass(), VarProp, VarName));
	if (!ClassVar.Property)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead, TEXT("Attempt to access a `var` on an object of an incompatible class."));
		return;
	}
	VarProp = ClassVar.Property;

	if (!ClassVar.Accessors)
	{
		Stack.MostRecentProperty = VarProp;
		Stack.MostRecentPropertyAddress = VarProp->ContainerPtrToValuePtr<uint8>(Obj);
		Stack.MostRecentPropertyContainer = reinterpret_cast<uint8*>(Obj);
		if (RESULT_PARAM)
		{
			VarProp->CopyCompleteValueToScriptVM(RESULT_PARAM, Stack.MostRecentPropertyAddress);
		}

		if (ShouldValidateClassVarRead(ClassVar))
		{
			ValidateInternal(VarProp, Stack.MostRecentPropertyAddress);
		}
		return;
	}

	ReadClassVarViaAccessors(Stack, RESULT_PARAM, Obj, VarProp, ClassVar.Accessors);
}

// A whole write in one call, for a `set` whose target is the var itself. The assignment's value is the RHS, which the
// generator stores separately, so this thunk produces no result.
DEFINE_FUNCTION(USolarisUtilLibrary::execSetClassVar)
{
	const uint8* CallSiteAddress = Stack.Code;

	P_GET_OBJECT(UObject, Obj);
	FName VarName;
	Stack.Step(Stack.Object, &VarName);
	FProperty* VarProp = nullptr;
	Stack.Step(Stack.Object, &VarProp);
	FProperty* RHSType = nullptr;
	Stack.Step(Stack.Object, &RHSType);

	if (!Obj)
	{
		DiscardClassVarRHSAndFinish(Stack, RHSType);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarWrite, TEXT("Attempt to write a `var` of a NULL object."));
		return;
	}
	if (VarName == FName{})
	{
		DiscardClassVarRHSAndFinish(Stack, RHSType);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarWrite, TEXT("Attempt to write a `var` with an empty FName."));
		return;
	}
	if (!VarProp)
	{
		DiscardClassVarRHSAndFinish(Stack, RHSType);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarWrite, TEXT("Attempt to write a `var` of a NULL `FProperty*`."));
		return;
	}

	const FClassVar& ClassVar = ClassVarCache.FindOrAdd(CallSiteAddress, FClassVarKey(Obj->GetClass(), VarProp, VarName));
	if (!ClassVar.Property)
	{
		DiscardClassVarRHSAndFinish(Stack, RHSType);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarWrite, TEXT("Attempt to write a `var` of an object of an incompatible class."));
		return;
	}
	VarProp = ClassVar.Property;

	if (!ClassVar.Accessors)
	{
		// The value is evaluated into a temporary and moved in, as Set stores, so the var takes the value's storage
		// and a reference into the storage it had sees the replacement.
		void* Source = FMemory_Alloca_Aligned(VarProp->GetSize(), VarProp->GetMinAlignment());
		VarProp->InitializeValue(Source);
		Stack.Step(Stack.Object, Source);
		P_FINISH;
		if (!Stack.bAbortingExecution)
		{
			uint8* Destination = VarProp->ContainerPtrToValuePtr<uint8>(Obj);
			::Verse::Stm::StmSave(VarProp, Destination, false);
			MoveValue(VarProp, Destination, VarProp, Source);
		}
		VarProp->DestroyValue(Source);
		return;
	}

	SetClassVarViaAccessors(Stack, Obj, VarProp, ClassVar.Accessors, RHSType);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execWriteClassVar)
{
	const uint8* CallSiteAddress = Stack.Code;
	P_GET_OBJECT(UObject, Obj);
	FName VarName;
	Stack.Step(Stack.Object, &VarName);
	FProperty* VarProp = nullptr;
	Stack.Step(Stack.Object, &VarProp);

	if (!Obj)
	{
		DiscardClassVarRHSAndFinish(Stack, VarProp);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarWrite,
																		 TEXT("Attempt to write a `var` of a NULL object."));
		return;
	}
	if (VarName == FName{})
	{
		DiscardClassVarRHSAndFinish(Stack, VarProp);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarWrite,
																		 TEXT("Attempt to write a `var` with an empty FName."));
		return;
	}
	if (!VarProp)
	{
		DiscardClassVarRHSAndFinish(Stack, VarProp);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarWrite,
																		 TEXT("Attempt to write a `var` of a NULL `FProperty*`."));
		return;
	}

	const FClassVar& ClassVar = ClassVarCache.FindOrAdd(CallSiteAddress, FClassVarKey(Obj->GetClass(), VarProp, VarName));
	if (!ClassVar.Property)
	{
		DiscardClassVarRHSAndFinish(Stack, VarProp);
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarWrite, TEXT("Attempt to write a `var` of an object of an incompatible class."));
		return;
	}
	VarProp = ClassVar.Property;
	const FVerseClassVarAccessors* Accessors = ClassVar.Accessors;

	if (!Accessors)
	{
		// Evaluate the value into a temporary and move it in after checking `bAbortingExecution`, matching `SetClassVar`.
		void* Source = FMemory_Alloca_Aligned(VarProp->GetSize(), VarProp->GetMinAlignment());
		VarProp->InitializeValue(Source);
		Stack.Step(Stack.Object, Source);
		P_FINISH;

		if (!Stack.bAbortingExecution)
		{
			uint8* Destination = VarProp->ContainerPtrToValuePtr<uint8>(Obj);
			Stack.MostRecentProperty = VarProp;
			Stack.MostRecentPropertyAddress = Destination;
			Stack.MostRecentPropertyContainer = reinterpret_cast<uint8*>(Obj);
			::Verse::Stm::StmSave(VarProp, Destination, false);
			MoveValue(VarProp, Destination, VarProp, Source);
		}
		VarProp->DestroyValue(Source);
		return;
	}

	WriteClassVarViaAccessors(Stack, Obj, VarProp, Accessors);
}

namespace
{
	struct FCallKey
	{
		UClass* Class;
		FName FunctionName;
		uint32 FunctionMapGeneration;

		bool operator==(const FCallKey&) const = default;
	};
}

static TCallSiteCache<FCallKey, UFunction*, [](const FCallKey& Key) { return Verse::FLegacyFunction::FindFunction(Key.Class, Key.FunctionName); }, 2048> CallCache;

UFunction* USolarisUtilLibrary::FindConversionFunction(const Verse::BPVerseInterop::FTypeConversion& Conversion, bool bToVerse)
{
	using EKind = Verse::BPVerseInterop::ETypeConversionKind;
	FName Name;
	switch (Conversion.Kind)
	{
	case EKind::String:    Name = bToVerse ? GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertFStringToVerseString) : GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertVerseStringToFString); break;
	case EKind::Int32:     Name = bToVerse ? GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertI32ToI64)             : GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertI64ToI32);             break;
	case EKind::Int8:      Name = bToVerse ? GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertI8ToI64)              : GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertI64ToI8);              break;
	case EKind::Byte:      Name = bToVerse ? GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertByteToI64)            : GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertI64ToByte);            break;
	case EKind::Float:     Name = bToVerse ? GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertF32ToF64)             : GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertF64ToF32);             break;
	case EKind::EnumInt32: Name = bToVerse ? GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertI32ToByte)            : GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertByteToI32);            break;
	case EKind::EnumInt64: Name = bToVerse ? GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertI64ToByte)            : GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertByteToI64);            break;
	default:
		return nullptr;
	}
	return StaticClass()->FindFunctionByName(Name);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execConvertReflectedContainer)
{
	P_GET_OBJECT(FProperty, SourceProperty); // This is really an FProperty

	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.StepCompiledIn<FProperty>(nullptr);
	FProperty* DestinationProperty = Stack.MostRecentProperty;
	uint8* Destination = RESULT_PARAM ? static_cast<uint8*>(RESULT_PARAM) : Stack.MostRecentPropertyAddress;

	// The source is evaluated into a value of its own type, so a literal or call result serves as well as a local.
	void* SourceValue = FMemory_Alloca_Aligned(SourceProperty->GetSize(), SourceProperty->GetMinAlignment());
	SourceProperty->InitializeValue(SourceValue);
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.StepCompiledIn<FProperty>(SourceValue);
	P_FINISH;

	P_NATIVE_BEGIN;
	if (ensureMsgf(DestinationProperty && Destination, TEXT("ConvertReflectedContainer needs a destination local.")))
	{
		Verse::BPVerseInterop::ConvertValue(DestinationProperty, Destination, SourceProperty, SourceValue);
	}
	Stack.MostRecentProperty = DestinationProperty;
	Stack.MostRecentPropertyAddress = Destination;
	Stack.MostRecentPropertyContainer = nullptr;
	P_NATIVE_END;
	SourceProperty->DestroyValue(SourceValue);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execCallFunction)
{
	// Evaluate the callee.
	FVerseFunction Callee(EDefaultConstructVerseFunction::UnsafeDoNotUse);
	Stack.Step(Stack.Object, &Callee);

	if (Stack.bAbortingExecution)
	{
		return;
	}

	EnsureValidFunction(Callee, Stack);

	// Call the function, passing this function's arguments through.

	UFunction* Function = Callee.FindFunction();
	if (!Function)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(
			Verse::ERuntimeDiagnostic::ErrRuntime_Internal,
			VERSE_FUNCTION_AMBIGUOUS_ERROR_TEXT);
		return;
	}
	Callee.GetUObject()->CallFunction(Stack, RESULT_PARAM, Function);
}

void USolarisUtilLibrary::FlushCallSiteCaches()
{
	ClassVarCache.Empty();
	CallCache.Empty();
}

DEFINE_FUNCTION(USolarisUtilLibrary::execCallFunctionByName)
{
	const uint8* CallSiteAddress = Stack.Code;
	P_GET_OBJECT(UObject, SelfObject);
	P_GET_PROPERTY(FNameProperty, FunctionName);
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (SelfObject == nullptr)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Attempting to call function from null object"));
		return;
	}
	if (FunctionName == NAME_None)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Could not get name of function being called"));
		return;
	}

	uint32 Generation = 0;
	UE_AUTORTFM_OPEN
	{
		Generation = UClass::FunctionMapGeneration.load(std::memory_order_relaxed);
	};
	UFunction* Function = CallCache.FindOrAdd(CallSiteAddress, FCallKey(SelfObject->GetClass(), FunctionName, Generation));
	if (!Function)
	{
		EnsureValidFunction(FVerseFunction(SelfObject, FunctionName), Stack);
		return;
	}
	SelfObject->CallFunction(Stack, RESULT_PARAM, Function);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execCallFinalFunctionWithContext)
{
	P_GET_OBJECT(UObject, Self);
	P_GET_OBJECT(UFunction, SuperFunction);
	Self->CallFunction(Stack, RESULT_PARAM, SuperFunction);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execInstanceFunction)
{
	P_GET_OBJECT(UObject, SelfObject);
	if (SelfObject == nullptr)
	{
		// if we are already aborting, it is because we've hit an runtime error elsewhere, so we don't raise one here.
		if (!Stack.bAbortingExecution)
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Attempting to call function from null object"));
			return;
		}
	}

	P_GET_PROPERTY(FNameProperty, FunctionName);
	if (FunctionName == NAME_None)
	{
		if (!Stack.bAbortingExecution)
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Could not get name of function being called"));
			return;
		}
	}

	P_FINISH;
	*((FVerseFunction*)RESULT_PARAM) = FVerseFunction(SelfObject, FunctionName);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execUnboundFunction)
{
	FBlueprintExceptionInfo ExceptionInfo(
		EBlueprintExceptionType::FatalError,
		NSLOCTEXT("ScriptUtils", "UnboundFunction", "Executing unbound script function.")
	);
	FBlueprintCoreDelegates::ThrowScriptException(P_THIS_OBJECT, Stack, ExceptionInfo);

	ensureAlwaysMsgf(false, TEXT("Executing an unbound script function -- attempting to recover..."));

	// Skip through the byte-code concerning the params for whatever function this was supposed to be.
	int32 NestedCallCounter = 1;
	while (Stack.Code && NestedCallCounter && *Stack.Code != EX_EndOfScript)
	{
		// Nested function calls would also have their own EX_EndFunctionParms op-code.
		if (*Stack.Code == EX_VirtualFunction ||
			*Stack.Code == EX_CallMath ||
			*Stack.Code == EX_FinalFunction)
		{
			++NestedCallCounter;
		}
		else if (*Stack.Code == EX_EndFunctionParms)
		{
			--NestedCallCounter;
		}

		++Stack.Code;
	}
}

namespace {
void StepUntilEndFunctionParms(FFrame& Stack)
{
	MS_ALIGN(16) uint8 Buffer[MAX_SIMPLE_RETURN_VALUE_SIZE] GCC_ALIGN(16);
	while (!Stack.bAbortingExecution && *Stack.Code != EX_EndFunctionParms)
	{
		Stack.Step(Stack.Object, Buffer);
	}
}

bool IsPersistable(const UClass* Class)
{
	const UVerseClass* VerseClass = Cast<UVerseClass>(Class);
	if (!VerseClass)
	{
		return false;
	}
	if (!VerseClass->IsPersistable())
	{
		return false;
	}
	return true;
}

UObject* GetInstantiationOuter(const ISolarisRuntime& Runtime, const UClass* Class)
{
#if WITH_SERVER_CODE
	return Verse::bPersistableObjectTransientPackageOuter && IsPersistable(Class)? GetTransientPackage() : Runtime.GetInstantiationOuter();
#else
	return Runtime.GetInstantiationOuter();
#endif
}

using FObjectInstancingGraphProperty = FUInt64Property;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execInstantiateObject)
{
	P_GET_OBJECT(UClass, Class);

	if (!Class)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Attempted to instantiate a null class."));
		return;
	}

	if (Class->HasAnyClassFlags(CLASS_Abstract))
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Attempted to instantiate abstract class `%s`."), *Class->GetPathName());
		return;
	}

	// Address to point to `InstancingGraph` for use when walking code until
	// `EX_EndFunctionParms`.
	Stack.StepCompiledIn<FObjectInstancingGraphProperty>(nullptr);
	FObjectInstancingGraph** InstancingGraphAddress = reinterpret_cast<FObjectInstancingGraph**>(Stack.MostRecentPropertyAddress);

	static const TWeakPtr<ISolarisRuntime> WeakRuntime = ISolarisModule::Get().GetRuntime();
	TSharedPtr<ISolarisRuntime> Runtime = WeakRuntime.Pin();
	check(Runtime.IsValid());

	FStaticConstructObjectParameters Parameters(Class);
	FObjectInstancingGraph InstancingGraph;
	*InstancingGraphAddress = &InstancingGraph;
	Parameters.InstanceGraph = &InstancingGraph;
	Parameters.Outer = GetInstantiationOuter(*Runtime, Class);
	Parameters.SetFlags = Runtime->GetInstantiationFlags();
	Parameters.PropertyInitCallback = [&Stack] { StepUntilEndFunctionParms(Stack); };

	// If we detect that we are running out of `UObject` indices to be able to allocate, we throw a runtime error.
	// This is because we would otherwise trigger an assert that checks the `UObject` limit.
	if (!verse::CanAllocateUObjects())
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_MemoryLimitExceeded, TEXT("Ran out of memory for allocating `UObject`s while attempting to construct a Verse object: %s!"), *Class->GetFName().ToString());
		return;
	}

	StaticConstructObject_Internal(Parameters);
	check(Stack.bAbortingExecution || *Stack.Code == EX_EndFunctionParms);

	P_FINISH;
}

DEFINE_FUNCTION(USolarisUtilLibrary::execAddPropertyToSubobjectExclusionList)
{
	Stack.StepCompiledIn<FObjectInstancingGraphProperty>(nullptr);
	FObjectInstancingGraph* InstancingGraph = *reinterpret_cast<FObjectInstancingGraph**>(Stack.MostRecentPropertyAddress);
	PARAM_PASSED_BY_VAL_ZEROED(Property, FPropertyProperty, FProperty*);
	P_FINISH;
	InstancingGraph->AddPropertyToSubobjectExclusionList(Property);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execObjectHasNoFlags)
{
	P_GET_OBJECT(UObject, Object);
	P_GET_PROPERTY(FIntProperty, Flags);
	P_FINISH;
	*static_cast<bool*>(RESULT_PARAM) = !Object->HasAnyFlags(static_cast<EObjectFlags>(Flags));
}

DEFINE_FUNCTION(USolarisUtilLibrary::execDebugReportFunction)
{
	P_GET_PROPERTY(FNameProperty, FuncName);
	P_GET_PROPERTY(FNameProperty, FuncQualifier);
	P_FINISH;
	FVerseFunctionReport::GetRuntime().ReportFunction(FuncName, FuncQualifier);
}

DEFINE_FUNCTION(USolarisUtilLibrary::execCheckFunctionReportCVar)
{
	P_FINISH;

	if (!RESULT_PARAM)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal,
			TEXT("Failed attempting to find RESULT_PARAM address in execCheckFunctionReportCVar"));
		return;
	}

	*static_cast<bool*>(RESULT_PARAM) = FVerseFunctionReport::CheckFunctionReportCVar();
}

UObject* USolarisUtilLibrary::GetCurrentlyInstantiatedObject()
{
	FUObjectThreadContext& ThreadContext = FUObjectThreadContext::Get();
	FObjectInitializer& Initializer = ThreadContext.TopInitializerChecked();
	return Initializer.GetObj();
}

UObject* USolarisUtilLibrary::GetWorldContext()
{
	// The scope's instantiation outer: an actor, a world or an island, anything GEngine->GetWorldFromContextObject resolves.
	return const_cast<UObject*>(Verse::FallbackContentScope::GetActiveOrFallbackScope()->GetWorldContext());
}

DEFINE_FUNCTION(USolarisUtilLibrary::execInitializerSelf)
{
	// The caller's Self (FCodeGenerator::EmitInvocationIntrinsic). The analyzer already checked the type argument.
	P_GET_OBJECT(UObject, Object);
	P_FINISH;
	check(Object);

	// BPVM runs field initializers to build the CDO, and instances copy their fields from it. Best effort, since this
	// call cannot see the field that receives `Object`: refuse when the class has dynamic subobject instancing off.
	// With verse.UseDynamicSubobjectInstancing off, every package using InitializerSelf fails.
	if (!Object->GetClass()->ShouldUseDynamicSubobjectInstancing())
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_Internal,
			TEXT("`InitializerSelf` needs dynamic subobject instancing, which is off for %s."),
			*GetNameSafe(Object->GetClass()));
		return;
	}

	if (RESULT_PARAM)
	{
		UE::FDynamicallyTypedValue Value;
		Value.InitializeAsType(UE::Verse::FRuntimeTypeObject::Get());
		*static_cast<TObjectPtr<UObject>*>(Value.GetDataPointer()) = Object;
		*static_cast<UE::FDynamicallyTypedValue*>(RESULT_PARAM) = Value;
	}
}

void USolarisUtilLibrary::CheckAllocateVar(FName PropertyName)
{
	if (Verse::FInstantiationScope::Get().bModuleTopLevel)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_UnimplementedGlobalVariable, TEXT("Allocating a local mutable variable (%s) during module instantiation is not yet implemented."), *PropertyName.ToString());
		return;
	}
}

DEFINE_FUNCTION(USolarisUtilLibrary::execCheckNativeInitializerConflict)
{
	FProperty* DataMemberProperty = nullptr;
	Stack.StepCompiledIn<FProperty>(&DataMemberProperty);
	void* Value = DataMemberProperty->ContainerPtrToValuePtr<void>(Stack.Object);

	check(Stack.Object->HasAllFlags(RF_ClassDefaultObject));
	UObject* Defaults = Stack.Object->GetArchetype();
	// Note: UE-266713 means that this may return a pointer into the trailing padding of the superclass CDO.
	// The cast to uint8* disables a check that DataMemberProperty is actually owned by that superclass.
	// This is unfortunately necessary to match unversioned property serialization, until UE-266713 is fixed.
	void* DefaultValue = DataMemberProperty->ContainerPtrToValuePtrForDefaults<void>(Defaults->GetClass(), (uint8*)Defaults);

	// True if unversioned serialization would skip this property based on the value set by the C++ constructor.
	bool bNativeDefaultValue = DataMemberProperty->Identical(Value, DefaultValue);

	StepUntilEndFunctionParms(Stack);

	// True if unversioned serialization would skip this property based on the value set by Verse.
	bool bVerseDefaultValue = DataMemberProperty->Identical(Value, DefaultValue);

	// This check will fail if the C++ constructor sets the property to something non-default, but
	// Verse overwrites it back to something considered default. In this situation, a cooked build
	// will incorrectly see the value set by C++.
	if (bVerseDefaultValue)
	{
		ensureAlwaysMsgf(bNativeDefaultValue, TEXT("Property %s is initialized inconsistently by C++ and Verse."), *DataMemberProperty->GetPathName());
	}

	P_FINISH;
}

#endif // WITH_VERSE_BPVM
