// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_BPVM
#include "UObject/UnrealType.h"
#include "UObject/DynamicallyTypedValue.h"

// Forward declarations.
namespace UE { namespace Verse { struct FRuntimeType; }};

//
// Metadata for a property of UE::Verse::FRuntimeType* type.
//
class FVerseRuntimeTypeProperty : public FProperty
{
	DECLARE_FIELD_API(FVerseRuntimeTypeProperty, FProperty, CASTFIELD_None, VERSENATIVE_API)

public:

	using TCppType = UE::Verse::FRuntimeType*;
	static inline TCppType GetDefaultPropertyValue()
	{
		return TCppType();
	}

	VERSENATIVE_API FVerseRuntimeTypeProperty(FFieldVariant InOwner, const FName& InName);

	// UHT interface
	VERSENATIVE_API virtual FString GetCPPType(FString* ExtendedTypeText = NULL, uint32 CPPExportFlags = 0) const override;
	VERSENATIVE_API virtual FString GetCPPMacroType(FString& ExtendedTypeText) const override;
	// End of UHT interface

	// FProperty interface
	VERSENATIVE_API virtual void LinkInternal(FArchive& Ar) override;
	VERSENATIVE_API virtual bool Identical(TNotNull<const void*> A, const void* B, uint32 PortFlags) const override;
	VERSENATIVE_API virtual void SerializeItem(FStructuredArchive::FSlot Slot, TNotNull<void*> Value, void const* Defaults) const override;
	VERSENATIVE_API virtual void ExportText_Internal(FString& ValueStr, TNotNull<const void*> PropertyValue, EPropertyPointerType PointerType, const void* DefaultValue, UObject* Parent, int32 PortFlags, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual const TCHAR* ImportText_Internal(const TCHAR* Buffer, TNotNull<void*> ContainerOrPropertyPtr, EPropertyPointerType PropertyPointerType, UObject* OwnerObject, int32 PortFlags, FOutputDevice* ErrorText) const override;
	VERSENATIVE_API virtual void CopyValuesInternal(void* Dest, void const* Src, int32 Count) const override;
	VERSENATIVE_API virtual void ClearValueInternal(void* Data) const override;
	VERSENATIVE_API virtual void InitializeValueInternal(void* Data) const override;
	VERSENATIVE_API virtual void DestroyValueInternal(void* Data) const override;
	VERSENATIVE_API virtual int32 GetMinAlignment() const override;
	VERSENATIVE_API virtual bool ContainsObjectReference(TArray<const FStructProperty*>& EncounteredStructProps, EPropertyObjectReferenceType InReferenceType = EPropertyObjectReferenceType::Strong) const override;
	VERSENATIVE_API virtual void EmitReferenceInfo(UE::GC::FSchemaBuilder& Schema, int32 BaseOffset, TArray<const FStructProperty*>& EncounteredStructProps, UE::GC::FPropertyStack& DebugPath) override;
	VERSENATIVE_API virtual EConvertFromTypeResult ConvertFromType(const FPropertyTag& Tag, FStructuredArchive::FSlot Slot, uint8* Data, const UStruct* DefaultsStruct, const uint8* Defaults) override;
	VERSENATIVE_API virtual uint32 GetValueTypeHashInternal(const void* Src) const override;
	// End of FProperty interface
};
#endif
