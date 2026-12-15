// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PropertyReference.h"
#include "UObject/DynamicallyTypedValue.h"
#include "UObject/GarbageCollectionSchema.h"
#include "UObject/VerseStringProperty.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/VVMNativeString.h"
#include "VerseVM/VVMRuntimeError.h"

IMPLEMENT_FIELD(FReferenceProperty)

const void* FReferencePropertyValue::LastDereferencedLocalAddress = nullptr;

// The slot of the element at `Index` in the container at `Container`, or null if the container holds no element there:
// the element itself, or for a map its pair.
static const void* FindSlot(const FProperty* ContainerProperty, uint8* Container, int32 Index)
{
	if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(ContainerProperty))
	{
		FScriptArrayHelper ArrayHelper(ArrayProperty, Container);
		return ArrayHelper.IsValidIndex(Index) ? ArrayHelper.GetRawPtr(Index) : nullptr;
	}
	if (const FMapProperty* MapProperty = CastField<FMapProperty>(ContainerProperty))
	{
		FScriptMapHelper MapHelper(MapProperty, Container);
		return MapHelper.IsValidIndex(Index) ? MapHelper.GetPairPtr(Index) : nullptr;
	}
	check(CastField<FVerseStringProperty>(ContainerProperty));
	const Verse::FNativeString& String = *reinterpret_cast<const Verse::FNativeString*>(Container);
	return Index < String.Len() ? GetData(String) + Index : nullptr;
}

// For a map, the hash of the key of the pair at `Index`, which must hold one; 0 for other containers.
static uint32 KeyHashAt(const FProperty* ContainerProperty, uint8* Container, int32 Index)
{
	const FMapProperty* MapProperty = CastField<FMapProperty>(ContainerProperty);
	return MapProperty ? MapProperty->KeyProp->GetValueTypeHash(FScriptMapHelper(MapProperty, Container).GetKeyPtr(Index)) : 0;
}

void FReferencePropertyValue::InitElement(const FReferencePropertyValue* ContainerReference, const FProperty* InContainerProperty, uint8* InContainer, FProperty* ElementProperty, uint8* Element, int32 InIndex, bool bContainerInLocalFrame)
{
	check(ContainerReference != this);
	const bool bResolvedInLocalFrame = ContainerReference ? ContainerReference->bInLocalFrame : bContainerInLocalFrame;
	Reset();
	Parent = ContainerReference;
	bInLocalFrame = bResolvedInLocalFrame;
	ContainerProperty = InContainerProperty;
	Container = InContainer;
	Index = InIndex;
	Slot = FindSlot(ContainerProperty, Container, Index);
	check(Slot);
	KeyHash = KeyHashAt(ContainerProperty, Container, Index);
	Property = ElementProperty;
	PropertyAddress = Element;
}

void FReferencePropertyValue::InitField(UObject* InObject, FProperty* FieldProperty, FName InClassVarName, bool bSetter)
{
	Reset();
	Object = InObject;
	bInObject = true;
	bInLocalFrame = false;
	Property = FieldProperty;
	ClassVarName = InClassVarName;
	bClassVarSetter = bSetter;
	if (ClassVarName.IsNone())
	{
		PropertyAddress = FieldProperty->ContainerPtrToValuePtr<uint8>(InObject);
	}
}

void FReferencePropertyValue::InitBoxData(const FReferencePropertyValue* BoxReference, FProperty* DataProperty)
{
	check(BoxReference != this);
	const bool bBoxInLocalFrame = BoxReference->bInLocalFrame;
	UE::FDynamicallyTypedValue& Box = *reinterpret_cast<UE::FDynamicallyTypedValue*>(BoxReference->PropertyAddress);
	Reset();
	Parent = BoxReference;
	bInLocalFrame = bBoxInLocalFrame;
	ContainerProperty = BoxReference->Property;
	Container = BoxReference->PropertyAddress;
	Slot = Box.GetDataPointer();
	SlotType = &Box.GetType();
	Property = DataProperty;
	PropertyAddress = static_cast<uint8*>(Box.GetDataPointer());
}

bool FReferencePropertyValue::Validate() const
{
	if (!Property || !PropertyAddress || (bInObject && !Object))
	{
		return false;
	}
	// Outermost first: a container instance lives in its parent's storage, which must be intact before it is read.
	if (Parent && !Parent->Validate())
	{
		return false;
	}
	// A root location has no container.
	if (!ContainerProperty)
	{
		return true;
	}
	if (CastField<FVerseDynamicProperty>(ContainerProperty))
	{
		const UE::FDynamicallyTypedValue& Box = *reinterpret_cast<const UE::FDynamicallyTypedValue*>(Container);
		return Box.GetDataPointer() == Slot && &Box.GetType() == SlotType;
	}
	// The recorded slot is non-null, so a match means there is a pair whose key hash can be read.
	return FindSlot(ContainerProperty, Container, Index) == Slot && KeyHashAt(ContainerProperty, Container, Index) == KeyHash;
}

bool FReferencePropertyValue::RaiseRuntimeErrorIfInvalid() const
{
	if (Validate())
	{
		return false;
	}
	// Only loading clears a reference that was derived (FReferenceProperty::SerializeItem).
	RAISE_VERSE_RUNTIME_ERROR(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidRef, Property
		? TEXT("A container that an assignment's left side goes through was reallocated, replaced, or lost the element.")
		: TEXT("The task was saved and loaded while an assignment's right side was suspended."));
	return true;
}

FReferenceProperty::FReferenceProperty(FFieldVariant InOwner, const FName& InName)
	: FProperty(InOwner, InName)
{
}

void FReferenceProperty::LinkInternal(FArchive& Ar)
{
	SetElementSize(sizeof(FReferencePropertyValue));
	// Not plain old data: a value is copied by assignment, so that copying `Object`, a TObjectPtr, applies its barrier.
	PropertyFlags |= (CPF_ZeroConstructor | CPF_NoDestructor | CPF_HasGetValueTypeHash);
}

bool FReferenceProperty::Identical(TNotNull<const void*> Left, const void* Right, uint32 PortFlags) const
{
	if (Right)
	{
		FReferencePropertyHelper PropertyHelper;
		FReferencePropertyValue LeftPropertyValue;
		PropertyHelper.Get(Left, &LeftPropertyValue);
		FReferencePropertyValue RightPropertyValue;
		PropertyHelper.Get(Right, &RightPropertyValue);
		return
			LeftPropertyValue.Property == RightPropertyValue.Property &&
			LeftPropertyValue.PropertyAddress == RightPropertyValue.PropertyAddress &&
			LeftPropertyValue.Object == RightPropertyValue.Object &&
			LeftPropertyValue.ClassVarName == RightPropertyValue.ClassVarName &&
			LeftPropertyValue.MemberPath == RightPropertyValue.MemberPath;
	}
	return false;
}

void FReferenceProperty::SerializeItem(FStructuredArchive::FSlot Slot, TNotNull<void*> Value, void const* Defaults) const
{
	// Reference temporaries are members of a coroutine's task object, which may be saved and loaded, though not while an
	// assignment's right side is suspended, holding a reference. A loaded value is cleared: raw pointers cannot be saved.

	FReferencePropertyHelper PropertyHelper;

	if(Slot.GetUnderlyingArchive().IsLoading())
	{
		PropertyHelper.Set(Value, nullptr, nullptr);
	}

	// the serialization system requires that we serialize -something-
	int32 DummyZero = 0;
	Slot << DummyZero;
}

bool FReferenceProperty::ContainsObjectReference(TArray<const FStructProperty*>& EncounteredStructProps, EPropertyObjectReferenceType InReferenceType) const
{
	return EnumHasAnyFlags(InReferenceType, EPropertyObjectReferenceType::Strong);
}

void FReferenceProperty::EmitReferenceInfo(UE::GC::FSchemaBuilder& Schema, int32 BaseOffset, TArray<const FStructProperty*>& EncounteredStructProps, UE::GC::FPropertyStack& DebugPath)
{
	Schema.Add(UE::GC::DeclareMember(DebugPath, BaseOffset + GetOffset_ForGC() + STRUCT_OFFSET(FReferencePropertyValue, Object), UE::GC::EMemberType::Reference));
}

void FReferenceProperty::ExportText_Internal(FString& ValueStr, TNotNull<const void*> PropertyValueOrContainer, EPropertyPointerType PointerType, const void* DefaultValue, UObject* Parent, int32 PortFlags, UObject* ExportRootScope) const
{
	check(false);
}

const TCHAR* FReferenceProperty::ImportText_Internal(const TCHAR* Buffer, TNotNull<void*> ContainerOrPropertyPtr, EPropertyPointerType PointerType, UObject* OwnerObject, int32 PortFlags, FOutputDevice* ErrorText) const
{
	check(false);
	return Buffer;
}

void FReferenceProperty::CopyValuesInternal(void* Dest, void const* Src, int32 Count) const
{
	FReferencePropertyValue* DestValues = static_cast<FReferencePropertyValue*>(Dest);
	const FReferencePropertyValue* SrcValues = static_cast<const FReferencePropertyValue*>(Src);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		DestValues[Index] = SrcValues[Index];
	}
}

void FReferenceProperty::ClearValueInternal(void* Data) const
{
	static_cast<FReferencePropertyValue*>(Data)->Reset();
}

void FReferenceProperty::InitializeValueInternal(void* Data) const
{
	memset(Data, 0, GetElementSize());
}

void FReferenceProperty::DestroyValueInternal(void* Data) const
{
	memset(Data, 0, GetElementSize());
}

int32 FReferenceProperty::GetMinAlignment() const
{
	int32 Alignment = alignof(FReferencePropertyValue);
	return Alignment;
}
