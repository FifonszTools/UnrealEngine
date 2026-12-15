// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseRuntimeTypeProperty.h"

#if WITH_VERSE_BPVM
#include "UObject/DynamicallyTypedValue.h"
#include "VerseRuntimeType.h"

using UE::Verse::FRuntimeType;

IMPLEMENT_FIELD(FVerseRuntimeTypeProperty)

FVerseRuntimeTypeProperty::FVerseRuntimeTypeProperty(FFieldVariant InOwner, const FName& InName)
	: FProperty(InOwner, InName)
{
	SetElementSize(sizeof(FRuntimeType*));
}

FString FVerseRuntimeTypeProperty::GetCPPType(FString* ExtendedTypeText, uint32 CPPExportFlags) const
{
	return TEXT("FRuntimeType*");
}

FString FVerseRuntimeTypeProperty::GetCPPMacroType(FString& ExtendedTypeText) const
{
	return TEXT("FRUNTIMETYPE");
}

void FVerseRuntimeTypeProperty::LinkInternal(FArchive& Ar)
{
	PropertyFlags |= CPF_HasGetValueTypeHash;
}

bool FVerseRuntimeTypeProperty::Identical(TNotNull<const void*> A, const void* B, uint32 PortFlags) const
{
	if (!B)
	{
		return false;
	}
	const FRuntimeType* TypeA = *static_cast<FRuntimeType*const*>(NotNullGet(A));
	const FRuntimeType* TypeB = *static_cast<FRuntimeType*const*>(B);
	return TypeA == TypeB;
}

void FVerseRuntimeTypeProperty::SerializeItem(FStructuredArchive::FSlot Slot, TNotNull<void*> InValue, void const* Defaults) const
{
	Slot << *static_cast<FRuntimeType**>(NotNullGet(InValue));
}

void FVerseRuntimeTypeProperty::ExportText_Internal(FString& ValueStr, TNotNull<const void*> PropertyValueOrContainer, EPropertyPointerType PointerType, const void* DefaultValue, UObject* Parent, int32 PortFlags, UObject* ExportRootScope) const
{
	UE::Verse::ExportRuntimeTypeToText(ValueStr, **static_cast<FRuntimeType* const*>(PointerToValuePtr(PropertyValueOrContainer, PointerType)));
}

const TCHAR* FVerseRuntimeTypeProperty::ImportText_Internal(const TCHAR* Buffer, TNotNull<void*> ContainerOrPropertyPtr, EPropertyPointerType PropertyPointerType, UObject* OwnerObject, int32 PortFlags, FOutputDevice* ErrorText) const
{
	FRuntimeType*& Value = *static_cast<FRuntimeType**>(PointerToValuePtr(ContainerOrPropertyPtr, PropertyPointerType));
	const TCHAR* InputCursor = Buffer;
	if (FRuntimeType* RuntimeType = UE::Verse::ImportRuntimeTypeFromText(InputCursor, ErrorText))
	{
		Value = RuntimeType;
		return InputCursor;
	}
	else
	{
		return Buffer;
	}
}

void FVerseRuntimeTypeProperty::CopyValuesInternal(void* Dest, void const* Source, int32 Count) const
{
	FRuntimeType** DestType = static_cast<FRuntimeType**>(Dest);
	FRuntimeType*const* SourceType = static_cast<FRuntimeType*const*>(Source);
	for (int32 Index = 0; Index < Count; ++Index, ++DestType, ++SourceType)
	{
		*DestType = *SourceType;
	}
}

void FVerseRuntimeTypeProperty::ClearValueInternal(void* Data) const
{
	FRuntimeType** Type = static_cast<FRuntimeType**>(Data);
	*Type = nullptr;
}

void FVerseRuntimeTypeProperty::InitializeValueInternal(void* Data) const
{
	FRuntimeType** Type = static_cast<FRuntimeType**>(Data);
	*Type = nullptr;
}

void FVerseRuntimeTypeProperty::DestroyValueInternal(void* Data) const
{
	FRuntimeType** Type = static_cast<FRuntimeType**>(Data);
	*Type = nullptr;
}

int32 FVerseRuntimeTypeProperty::GetMinAlignment() const
{
	return alignof(TCppType);
}

bool FVerseRuntimeTypeProperty::ContainsObjectReference(TArray<const FStructProperty*>& EncounteredStructProps, EPropertyObjectReferenceType InReferenceType) const
{
	return true;
}

void FVerseRuntimeTypeProperty::EmitReferenceInfo(UE::GC::FSchemaBuilder& Schema, int32 BaseOffset, TArray<const FStructProperty*>& EncounteredStructProps, UE::GC::FPropertyStack& DebugPath)
{
	UE_LOGF(LogGarbage, Fatal, "Unexpected call to EmitReferenceInfo for %ls.", *GetFullName());
}

EConvertFromTypeResult FVerseRuntimeTypeProperty::ConvertFromType(const FPropertyTag& Tag, FStructuredArchive::FSlot Slot, uint8* Data, const UStruct* DefaultsStruct, const uint8* Defaults)
{
	return EConvertFromTypeResult::UseSerializeItem;
}

uint32 FVerseRuntimeTypeProperty::GetValueTypeHashInternal(const void* Src) const
{
	return PointerHash(*static_cast<FRuntimeType*const*>(Src));
}
#endif
