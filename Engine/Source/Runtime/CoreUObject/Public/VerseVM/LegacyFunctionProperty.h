// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/UnrealType.h"
#include "VerseVM/LegacyFunction.h"

#if WITH_VERSE_VM
#include "VerseVM/VVMValue.h"
#endif

namespace UE::Verse
{
struct FRuntimeTypeFunction;
}

/**
 * Describes a pointer to a function bound to an Object.
 */
class FVerseFunctionProperty : public TProperty<Verse::FLegacyFunction, FProperty>
{
	DECLARE_FIELD_API(FVerseFunctionProperty, TProperty, CASTFIELD_None, COREUOBJECT_API)

	/** The function signature that values of this property must match. */
	TObjectPtr<UFunction> SignatureFunction;

public:
	using TTypeFundamentals = Super::TTypeFundamentals;
	using TCppType = TTypeFundamentals::TCppType;

	FVerseFunctionProperty(FFieldVariant InOwner, const FName& InName)
		: Super(InOwner, InName)
	{
	}

	COREUOBJECT_API FVerseFunctionProperty(FFieldVariant InOwner, const UECodeGen_Private::FVerseFunctionPropertyParams& Prop);

#if UE_WITH_CONSTINIT_UOBJECT
	explicit consteval FVerseFunctionProperty(UE::CodeGen::ConstInit::FPropertyParams InBaseParams, UE::CodeGen::ConstInit::TObjectRefParam<UFunction> InSignatureFunction)
		: Super(InBaseParams)
		, SignatureFunction(InSignatureFunction)
	{
	}
#endif

	// UObject interface
	COREUOBJECT_API virtual void Serialize(FArchive& Ar) override;
	COREUOBJECT_API virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	// End of UObject interface

	// Field interface
	COREUOBJECT_API virtual void PostDuplicate(const FField& InField) override;

	// FProperty interface
	COREUOBJECT_API virtual FString GetCPPType(FString* ExtendedTypeText, uint32 CPPExportFlags) const override;
	COREUOBJECT_API virtual bool Identical(TNotNull<const void*> A, const void* B, uint32 PortFlags) const override;
	COREUOBJECT_API virtual void SerializeItem(FStructuredArchive::FSlot Slot, TNotNull<void*> Value, void const* Defaults) const override;
	COREUOBJECT_API virtual bool NetSerializeItem(FArchive& Ar, UPackageMap* Map, TNotNull<void*> Data, TArray<uint8>* MetaData = nullptr) const override;

protected:
	COREUOBJECT_API virtual void ExportText_Internal(FString& ValueStr, TNotNull<const void*> PropertyValueOrContainer, EPropertyPointerType PropertyPointerType, const void* DefaultValue, UObject* Parent, int32 PortFlags, UObject* ExportRootScope) const override;
	COREUOBJECT_API virtual const TCHAR* ImportText_Internal(const TCHAR* Buffer, TNotNull<void*> ContainerOrPropertyPtr, EPropertyPointerType PropertyPointerType, UObject* OwnerObject, int32 PortFlags, FOutputDevice* ErrorText) const override;

public:
	COREUOBJECT_API virtual bool ContainsObjectReference(TArray<const FStructProperty*>& EncounteredStructProps, EPropertyObjectReferenceType InReferenceType = EPropertyObjectReferenceType::Strong) const override;
	COREUOBJECT_API virtual void EmitReferenceInfo(UE::GC::FSchemaBuilder& Schema, int32 BaseOffset, TArray<const FStructProperty*>& EncounteredStructProps, UE::GC::FPropertyStack& DebugPath) override;
	COREUOBJECT_API virtual void InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, struct FObjectInstancingGraph* InstanceGraph) override;
	COREUOBJECT_API virtual bool SameType(const FProperty* Other) const override;
	COREUOBJECT_API virtual EConvertFromTypeResult ConvertFromType(const FPropertyTag& Tag, FStructuredArchive::FSlot Slot, uint8* Data, const UStruct* DefaultsStruct, const uint8* Defaults) override;
#if WITH_EDITORONLY_DATA
	COREUOBJECT_API virtual void AppendSchemaHash(FBlake3& Builder, bool bSkipEditorOnly) const override;
#endif
	// End of FProperty interface

#if WITH_VERSE_VM
	/**
	 * Returns the VFunction that Value's (UObject, FName) pair names.
	 *
	 * An empty pair, which is what BPVM wrote for a field with no initializer, comes back as a
	 * VFunction with no procedure. An uninitialized VValue means the pair could not be resolved.
	 */
	AUTORTFM_OPEN COREUOBJECT_API static Verse::VValue ResolveFunction(Verse::FAllocationContext Context, const Verse::FLegacyFunction& Value);

	/**
	 * Converts a VFunction into a Verse::FLegacyFunction (inverse of ResolveFunction).
	 * Returns false for closures or functions without a UObject/module receiver.
	 */
	AUTORTFM_DISABLE COREUOBJECT_API static bool FromFunction(Verse::FAllocationContext Context, Verse::VValue Value, Verse::FLegacyFunction& OutValue);
#endif

private:
	friend struct UE::Verse::FRuntimeTypeFunction;

	/**
	 * Imports a Verse::FLegacyFunction as "object.function", or "function" (self is object) from a text buffer
	 *
	 * @param	Function			The function to import data into
	 * @param	SignatureFunction	The signature the imported function's parameters are validated against
	 * @param	Buffer				The text buffer to import from
	 * @param	Parent				The property object's parent object
	 * @param	ErrorText			Output device for emitting errors and warnings
	 *
	 * @return	The adjusted text buffer pointer on success, or nullptr on failure
	 */
	static COREUOBJECT_API const TCHAR* ImportValueFromText(Verse::FLegacyFunction& Function, const UFunction* SignatureFunction, const TCHAR* Buffer, UObject* Parent, FOutputDevice* ErrorText);

	/** Exports a Verse::FLegacyFunction as "object.function" */
	static COREUOBJECT_API void ExportValueToText(FString& OutputString, const Verse::FLegacyFunction& Function, UObject* Parent);
};
