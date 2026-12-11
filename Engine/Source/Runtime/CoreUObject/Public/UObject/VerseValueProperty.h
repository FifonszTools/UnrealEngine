// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "Async/Mutex.h"
#include "HAL/Platform.h"
#include "UObject/UnrealType.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMWriteBarrier.h"

template <typename T>
class TWriteBarrierProperty : public FProperty
{
public:
	COREUOBJECT_API TWriteBarrierProperty(EInternal InInternal, FFieldClass* InClass);
	COREUOBJECT_API TWriteBarrierProperty(FFieldVariant InOwner, const FName& InName);
	COREUOBJECT_API TWriteBarrierProperty(FFieldVariant InOwner, const UECodeGen_Private::FPropertyParamsBaseWithOffset& Prop);

#if UE_WITH_CONSTINIT_UOBJECT
	explicit consteval TWriteBarrierProperty(UE::CodeGen::ConstInit::FPropertyParams InBaseParams)
		: FProperty(InBaseParams.SetElementSize(sizeof(Verse::TWriteBarrier<T>)))
	{
	}
#endif

#if WITH_EDITORONLY_DATA
	COREUOBJECT_API explicit TWriteBarrierProperty(UField* InField);
#endif

	// UHT interface
	COREUOBJECT_API virtual FString GetCPPType(FString* ExtendedTypeText, uint32 CPPExportFlags) const override;
	// End of UHT interface

	// FProperty interface
	COREUOBJECT_API virtual void LinkInternal(FArchive& Ar) override;
	COREUOBJECT_API virtual bool Identical(TNotNull<const void*> A, const void* B, uint32 PortFlags) const override;
	COREUOBJECT_API virtual void SerializeItem(FStructuredArchive::FSlot Slot, TNotNull<void*> Value, void const* Defaults) const override;
	COREUOBJECT_API virtual void ExportText_Internal(FString& ValueStr, TNotNull<const void*> PropertyValueOrContainer, EPropertyPointerType PointerType, const void* DefaultValue, UObject* Parent, int32 PortFlags, UObject* ExportRootScope) const override;
	COREUOBJECT_API virtual const TCHAR* ImportText_Internal(const TCHAR* Buffer, TNotNull<void*> ContainerOrPropertyPtr, EPropertyPointerType PropertyPointerType, UObject* OwnerObject, int32 PortFlags, FOutputDevice* ErrorText) const override;
	COREUOBJECT_API virtual void CopyValuesInternal(void* Dest, const void* Src, int32 Count) const override;
	COREUOBJECT_API virtual void ClearValueInternal(void* Data) const override;
	COREUOBJECT_API virtual void DestroyValueInternal(void* Dest) const override;
	COREUOBJECT_API virtual void InitializeValueInternal(void* Dest) const override;
	COREUOBJECT_API virtual int32 GetMinAlignment() const override;
	COREUOBJECT_API virtual bool ContainsObjectReference(TArray<const FStructProperty*>& EncounteredStructProps, EPropertyObjectReferenceType InReferenceType) const override;
	COREUOBJECT_API virtual void EmitReferenceInfo(UE::GC::FSchemaBuilder& Schema, int32 BaseOffset, TArray<const FStructProperty*>& EncounteredStructProps, UE::GC::FPropertyStack& DebugPath) override;
	COREUOBJECT_API virtual bool HasIntrusiveUnsetOptionalState() const override;
	// End of FProperty interface

	static UE_FORCEINLINE_HINT const Verse::TWriteBarrier<T>* GetPropertyValuePtr(const void* A)
	{
		return static_cast<const Verse::TWriteBarrier<T>*>(A);
	}
	static UE_FORCEINLINE_HINT Verse::TWriteBarrier<T>* GetPropertyValuePtr(void* A)
	{
		return static_cast<Verse::TWriteBarrier<T>*>(A);
	}

	static UE_FORCEINLINE_HINT const Verse::TWriteBarrier<T>& GetPropertyValue(const void* A)
	{
		return *GetPropertyValuePtr(A);
	}
};

extern template class TWriteBarrierProperty<Verse::VCell>;

class FVCellProperty : public TWriteBarrierProperty<Verse::VCell>
{
	DECLARE_FIELD_API(FVCellProperty, TWriteBarrierProperty<Verse::VCell>, CASTFIELD_FVCellProperty, COREUOBJECT_API)

	COREUOBJECT_API FVCellProperty(FFieldVariant InOwner, const FName& InName);

	/**
	 * Constructor used for constructing compiled in properties
	 * @param InOwner Owner of the property
	 * @param Prop Pointer to the compiled in structure describing the property
	 **/
	COREUOBJECT_API FVCellProperty(FFieldVariant InOwner, const UECodeGen_Private::FVerseCellValuePropertyParams& Prop);

#if UE_WITH_CONSTINIT_UOBJECT
	explicit consteval FVCellProperty(UE::CodeGen::ConstInit::FPropertyParams InBaseParams)
		: Super(InBaseParams)
	{
	}
#endif
};

extern template class TWriteBarrierProperty<Verse::VValue>;

class FVValueProperty : public TWriteBarrierProperty<Verse::VValue>
{
	DECLARE_FIELD_API(FVValueProperty, TWriteBarrierProperty<Verse::VValue>, CASTFIELD_FVValueProperty, COREUOBJECT_API)

	COREUOBJECT_API FVValueProperty(FFieldVariant InOwner, const FName& InName);

	/**
	 * Constructor used for constructing compiled in properties
	 * @param InOwner Owner of the property
	 * @param Prop Pointer to the compiled in structure describing the property
	 **/
	COREUOBJECT_API FVValueProperty(FFieldVariant InOwner, const UECodeGen_Private::FVerseValuePropertyParams& Prop);
	
#if UE_WITH_CONSTINIT_UOBJECT
	explicit consteval FVValueProperty(UE::CodeGen::ConstInit::FPropertyParams InBaseParams)
		: Super(InBaseParams)
	{
	}
#endif
};

class FVRestValueProperty : public TWriteBarrierProperty<Verse::VValue>
{
	DECLARE_FIELD_API(FVRestValueProperty, TWriteBarrierProperty<Verse::VValue>, CASTFIELD_FVRestValueProperty, COREUOBJECT_API)

	Verse::TWriteBarrier<Verse::VValue> Type;
	mutable UE::FMutex LegacyPropertyMutex;
	FProperty* LegacyProperty = nullptr;
	// See CDataDefinition::IsNativeRepresentation for the meaning of this flag.
	bool bNativeRepresentation = true;

	COREUOBJECT_API FVRestValueProperty(FFieldVariant InOwner, const FName& InName);

	/**
	 * Constructor used for constructing compiled in properties
	 * @param InOwner Owner of the property
	 * @param Prop Pointer to the compiled in structure describing the property
	 **/
	COREUOBJECT_API FVRestValueProperty(FFieldVariant InOwner, const UECodeGen_Private::FVerseValuePropertyParams& Prop);

#if UE_WITH_CONSTINIT_UOBJECT
	explicit consteval FVRestValueProperty(UE::CodeGen::ConstInit::FPropertyParams InBaseParams)
		: Super(InBaseParams)
	{
	}

	explicit consteval FVRestValueProperty(UE::CodeGen::ConstInit::FPropertyParams InBaseParams, FProperty* InLegacyProperty)
		: Super(InBaseParams)
		, LegacyProperty(InLegacyProperty)
		, bNativeRepresentation(false)
	{
	}
#endif

	COREUOBJECT_API virtual ~FVRestValueProperty();

	// UObject interface
	COREUOBJECT_API virtual void Serialize(FArchive& Ar) override;
	COREUOBJECT_API virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
#if UE_WITH_CONSTINIT_UOBJECT && !IS_MONOLITHIC
	COREUOBJECT_API virtual void LinkCompiledInPointerFields(UE::CoreUObject::Private::FCompiledInObjectLinker& Linker) override;
#endif // UE_WITH_CONSTINIT_UOBJECT && !IS_MONOLITHIC
	// End of UObject interface

	// UField interface
	COREUOBJECT_API virtual void AddCppProperty(FProperty* Property) override;
	COREUOBJECT_API virtual FField* GetInnerFieldByName(const FName& InName) override;
	COREUOBJECT_API virtual void GetInnerFields(TArray<FField*>& OutFields) override;
	// End of UField interface

	// FProperty interface
	COREUOBJECT_API virtual void PostDuplicate(const FField& InField) override;
	COREUOBJECT_API virtual EConvertFromTypeResult ConvertFromType(const FPropertyTag& Tag, FStructuredArchive::FSlot Slot, uint8* Data, const UStruct* DefaultsStruct, const uint8* Defaults) override;
	COREUOBJECT_API virtual bool Identical(TNotNull<const void*> A, const void* B, uint32 PortFlags) const override;
	COREUOBJECT_API virtual void SerializeItem(FStructuredArchive::FSlot Slot, TNotNull<void*> Value, void const* Defaults) const override;
	COREUOBJECT_API virtual void CopyValuesInternal(void* Dest, const void* Src, int32 Count) const override;
	COREUOBJECT_API virtual void InstanceSubobjects(void* Data, const void* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) override;
	// End of FProperty interface

	static UE_FORCEINLINE_HINT const Verse::VRestValue* GetPropertyValuePtr(const void* A)
	{
		return static_cast<const Verse::VRestValue*>(A);
	}
	static UE_FORCEINLINE_HINT Verse::VRestValue* GetPropertyValuePtr(void* A)
	{
		return static_cast<Verse::VRestValue*>(A);
	}

	static UE_FORCEINLINE_HINT const Verse::VRestValue& GetPropertyValue(const void* A)
	{
		return *GetPropertyValuePtr(A);
	}

	UE_FORCEINLINE_HINT const Verse::VRestValue* GetPropertyValuePtr_InContainer(const void* A, int32 ArrayIndex = 0) const
	{
		return GetPropertyValuePtr(ContainerPtrToValuePtr<void>(A, ArrayIndex));
	}
	UE_FORCEINLINE_HINT Verse::VRestValue* GetPropertyValuePtr_InContainer(void* A, int32 ArrayIndex = 0) const
	{
		return GetPropertyValuePtr(ContainerPtrToValuePtr<void>(A, ArrayIndex));
	}

	// Like FProperty::Visit, but not an override because this can easily cause stack overflows on cycles in unsuspecting callers.
	AUTORTFM_DISABLE COREUOBJECT_API void VisitProperties(const FPropertyVisitorContext& Context, const TFunctionRef<EPropertyVisitorControlFlow(const FPropertyVisitorContext&)> InFunc) const;

	// Defined in VVMNativeConverter.h
	// TODO(SOL-9134): Consider moving this to FVerseValue so consumers don't need to care about FVRestValueProperty.
	template <typename NativeType>
	NativeType GetVersePropertyValue_InContainer(const void* Container) const;

	COREUOBJECT_API FProperty* GetOrCreateLegacyProperty(Verse::FAllocationContext Context);
	AUTORTFM_DISABLE COREUOBJECT_API void* AllocateAndInitializeLegacyValue(Verse::FAllocationContext Context);

	// For conversion between VValue and legacy BPVM property representations.
	COREUOBJECT_API static Verse::VValue ConvertToVValueLegacy(Verse::FAllocationContext Context, const void* Container, FProperty* Property);
	COREUOBJECT_API static bool ConvertFromVValueLegacy(Verse::FAllocationContext Context, void* Container, FProperty* Property, Verse::VValue Value, Verse::EWriteMode WriteMode = Verse::EWriteMode::NonTransactional);
};

inline bool IsVerseProperty(const FProperty* Property)
{
	return Property->IsA<FVRestValueProperty>() || Property->IsA<FVValueProperty>() || Property->IsA<FVCellProperty>();
}

AUTORTFM_DISABLE COREUOBJECT_API TSharedPtr<FJsonValue> VersePropertyToJSON(Verse::FRunningContext, const FProperty*, const void* Value, TMap<const void*, Verse::EVisitState>& VisitedObjects, Verse::FToJsonCallback, const uint32 RecursionDepth = 0);
#endif // WITH_VERSE_VM

// FVerseValue uses a different representation depending on WITH_VERSE_VM_LAYOUT.
#if WITH_VERSE_VM_LAYOUT
using FVerseValueProperty = FVRestValueProperty;
#else
class FVerseDynamicProperty;
using FVerseValueProperty = FVerseDynamicProperty;
#endif
