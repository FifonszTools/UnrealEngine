// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/UnrealType.h"
#include "UObject/Stack.h"
#include "Misc/Optional.h"

#define UE_API VERSENATIVE_API

/**
 * A reference to a location: the value of an FReferenceProperty.
 *
 * A reference to an element of a container records the container, the element's position in it, and the element's
 * slot (its address) at that time. `Parent` is the reference the container itself was reached through, a local of the
 * same frame that outlives this one (see FCodeGenerator::EmitLValueReference). A boxed value (FVerseDynamicProperty)
 * is a container of one element: its data.
 *
 * A reference stays valid while every container on its path still has the recorded slot at the recorded position.
 * Growth that reallocates moves the slots, and so does assigning a new container, which installs the right side's
 * storage. Native code may also remove elements or rebuild a map. Changing a box's storage or type replaces it. Using
 * a reference after its slot has moved raises ErrRuntime_InvalidRef.
 *
 * The Verse VM's references are an object and an index, so it keeps a write after in-place growth and drops it after a
 * replacement. A raw address cannot tell those apart once the storage moves, so the BPVM raises the error for both.
 * Where the storage has not moved it writes, as the Verse VM does after in-place growth; a replacement that reuses the
 * storage cannot be detected and is written too.
 *
 * A reference to a field of an object, or to a struct member there, holds the object in `Object`, which keeps it alive.
 * `Object` is a TObjectPtr and values are copied by assignment, so every store of it applies the incremental-GC
 * barrier. A local or a module var needs nothing to keep it alive.
 *
 * Only an assignment that goes through no container other than boxes can suspend in its right side (subscripts are
 * `<decides>`). So a reference held across a suspension is to a var, a struct member in one, or the data of a box
 * reached from one. A task is not expected to be saved while suspended. If one is, it loads with its references
 * cleared, and the assignment raises ErrRuntime_InvalidRef when it resumes.
 *
 * A field with accessors has no address: the reference points at a proxy that invokes the accessors. When the right
 * side may suspend, the reference records the field's name and the struct members on its path instead, and the proxy
 * is made when the reference is dereferenced (see USolarisUtilLibrary::RefClassField).
 */
struct FReferencePropertyValue
{
	FProperty* Property = nullptr;
	uint8* PropertyAddress = nullptr;

	// For a reference to a field of an object or a member of a struct there, the object. The garbage collector clears it
	// if the object is marked as garbage, so a reference with `bInObject` but no `Object` is invalid.
	TObjectPtr<UObject> Object = nullptr;

	// For a reference to a field of `Object` with accessors, before its proxy is made: the field's name, whether the
	// proxy invokes its setters (`bClassVarSetter`), and the names, separated by '.', of the struct members the reference
	// goes through, which the proxy is given (see USolarisUtilLibrary::RefStructField). `PropertyAddress` is null until
	// then.
	FName ClassVarName;
	FName MemberPath;

	bool bInObject = false;
	bool bClassVarSetter = false;
	bool bInLocalFrame = false;

	// Set by USolarisUtilLibrary::execDereference when unwrapping a non-proxy local-frame reference so that an
	// enclosing compound-assignment intrinsic can verify the referent's frame locality via StepDereferencedOperand.
	static UE_API const void* LastDereferencedLocalAddress;

	static FORCEINLINE bool IsAddressInLocalFrame(const FFrame& Stack, const void* Address)
	{
		return Stack.Locals && Stack.Node
			&& (reinterpret_cast<UPTRINT>(Address) - reinterpret_cast<UPTRINT>(Stack.Locals)) < static_cast<UPTRINT>(Stack.Node->PropertiesSize);
	}

	template <typename StepThunk>
	static FORCEINLINE const void* StepDereferencedOperand(StepThunk&& StepOperand)
	{
		LastDereferencedLocalAddress = nullptr;
		StepOperand();
		const void* LocalAddress = LastDereferencedLocalAddress;
		LastDereferencedLocalAddress = nullptr;
		return LocalAddress;
	}

	// For a reference to a predicts var, or to a member of a struct there, the var's field. The var is marked dirty for
	// replication when the reference, or one derived from it through a container (`Parent`), is dereferenced, after the
	// right side (see USolarisUtilLibrary::RefClassField).
	const FProperty* PredictsVarProperty = nullptr;

	const FProperty* ContainerProperty = nullptr; // FArrayProperty, FMapProperty, FVerseStringProperty or FVerseDynamicProperty; null for a root location
	uint8* Container = nullptr;
	const void* Slot = nullptr; // the element, or for a map its pair, or for a box its data, when the reference was derived
	// A box's reference records its type, and any other container's the element's position.
	union
	{
		const void* SlotType = nullptr; // for a box, its type when the reference was derived
		struct
		{
			int32 Index;    // element index; for a map, the pair's internal index
			uint32 KeyHash; // catches a rebuilt map that reused the freed pair storage; colliding keys and same-key reinsertion are indistinguishable
		};
	};
	const FReferencePropertyValue* Parent = nullptr;

	void Reset()
	{
		*this = FReferencePropertyValue();
	}

	/**
	 * Clears the object of this reference and of each reference it was derived through (`Parent`), once a store or a read
	 * has consumed it: none of them is used again, and their objects, which the garbage collector sees, would otherwise
	 * stay alive until the temporaries holding them are overwritten.
	 */
	void ReleaseObjects()
	{
		// A step only reads the reference it is derived through, hence the const `Parent`; each is a temporary of its own.
		for (FReferencePropertyValue* Reference = this; Reference; Reference = const_cast<FReferencePropertyValue*>(Reference->Parent))
		{
			Reference->Object = nullptr;
		}
	}

	/**
	 * Makes this a reference to the field `FieldProperty` of `InObject`. With `InClassVarName`, the field has accessors
	 * (its setters if `bSetter`), which a proxy made when the reference is dereferenced invokes.
	 */
	UE_API void InitField(UObject* InObject, FProperty* FieldProperty, FName InClassVarName = NAME_None, bool bSetter = false);

	/**
	 * Makes this a reference to `Element` of type `ElementProperty`, at `InIndex` (for a map, the pair's internal index)
	 * in the container at `InContainer`. `ContainerReference`, if any, is the reference the container was reached
	 * through; it must be another object, and it must outlive this one.
	 */
	UE_API void InitElement(const FReferencePropertyValue* ContainerReference, const FProperty* InContainerProperty, uint8* InContainer, FProperty* ElementProperty, uint8* Element, int32 InIndex, bool bContainerInLocalFrame = false);

	/**
	 * Makes this a reference to the data, of type `DataProperty`, of the box that `BoxReference` refers to.
	 * `BoxReference` must be another object, and it must outlive this one.
	 */
	UE_API void InitBoxData(const FReferencePropertyValue* BoxReference, FProperty* DataProperty);

	/**
	 * Whether the reference is non-null and every container it was derived through still has the recorded slot at the
	 * recorded position. Replacement identity is best effort: storage reuse and map key hash collisions can go
	 * undetected. A cleared reference is invalid.
	 */
	UE_API bool Validate() const;

	/** Raises ErrRuntime_InvalidRef if the reference is invalid (Validate), returning whether it did. */
	UE_API bool RaiseRuntimeErrorIfInvalid() const;
};

class FReferenceProperty : public FProperty
{
	DECLARE_FIELD_API(FReferenceProperty, FProperty, CASTFIELD_None, UE_API)

public:

	UE_API FReferenceProperty(FFieldVariant InOwner, const FName& InName);

	// FProperty interface
	UE_API virtual void LinkInternal(FArchive& Ar) override;
	UE_API virtual bool Identical(TNotNull<const void*> A, const void* B, uint32 PortFlags) const override;
	UE_API virtual void SerializeItem(FStructuredArchive::FSlot Slot, TNotNull<void*> Value, void const* Defaults) const override;
	UE_API virtual bool ContainsObjectReference(TArray<const FStructProperty*>& EncounteredStructProps, EPropertyObjectReferenceType InReferenceType = EPropertyObjectReferenceType::Strong) const override;
	UE_API virtual void EmitReferenceInfo(UE::GC::FSchemaBuilder& Schema, int32 BaseOffset, TArray<const FStructProperty*>& EncounteredStructProps, UE::GC::FPropertyStack& DebugPath) override;
	UE_API virtual void ExportText_Internal(FString& ValueStr, TNotNull<const void*> PropertyValueOrContainer, EPropertyPointerType PointerType, const void* DefaultValue, UObject* Parent, int32 PortFlags, UObject* ExportRootScope) const override;
	UE_API virtual const TCHAR* ImportText_Internal(const TCHAR* Buffer, TNotNull<void*> ContainerOrPropertyPtr, EPropertyPointerType PointerType, UObject* OwnerObject, int32 PortFlags, FOutputDevice* ErrorText) const override;
	UE_API virtual void CopyValuesInternal(void* Dest, void const* Src, int32 Count) const override;
	UE_API virtual void ClearValueInternal(void* Data) const override;
	UE_API virtual void InitializeValueInternal(void* Data) const override;
	UE_API virtual void DestroyValueInternal(void* Data) const override;
	UE_API virtual int32 GetMinAlignment() const override;
	virtual FString GetCPPType( FString* ExtendedTypeText=NULL, uint32 CPPExportFlags=0 ) const override { return TEXT("FReferencePropertyValue"); }
	virtual bool HasIntrusiveUnsetOptionalState() const override
	{
		return false;
	}
	// End of FProperty interface
};

/**
 * An intrinsic's operand naming a location of type `TLocationProperty`: the location itself, or a reference to it (the
 * container an assignment's left side is derived through, see FCodeGenerator::EmitLValueReference). `Property` is null
 * when the operand is neither.
 */
template <typename TLocationProperty>
struct TReferenceOperand
{
	TLocationProperty* Property = nullptr;
	uint8* Address = nullptr;
	FReferencePropertyValue* Reference = nullptr;
	bool bInLocalFrame = false;

	/** Steps the operand, whose reference is checked (RaiseRuntimeErrorIfInvalid) once all operands are read. */
	static TReferenceOperand Step(FFrame& Stack)
	{
		Stack.MostRecentProperty = nullptr;
		Stack.MostRecentPropertyAddress = nullptr;
		Stack.StepCompiledIn<TLocationProperty>(nullptr);
		FProperty* OperandProperty = Stack.MostRecentProperty;
		uint8* OperandAddress = Stack.MostRecentPropertyAddress;
		TReferenceOperand Operand;
		if (CastField<FReferenceProperty>(OperandProperty))
		{
			Operand.Reference = reinterpret_cast<FReferencePropertyValue*>(OperandAddress);
			// The statement before derived the reference, and nothing else uses it.
			check(Operand.Reference->Property);
			OperandProperty = Operand.Reference->Property;
			OperandAddress = Operand.Reference->PropertyAddress;
			Operand.bInLocalFrame = Operand.Reference->bInLocalFrame;
		}
		else
		{
			Operand.bInLocalFrame = FReferencePropertyValue::IsAddressInLocalFrame(Stack, OperandAddress);
		}
		Operand.Property = CastField<TLocationProperty>(OperandProperty);
		Operand.Address = OperandAddress;
		return Operand;
	}

	/**
	 * Raises ErrRuntime_InvalidRef if the operand is an invalid reference, returning whether it did. The location
	 * itself needs no validation.
	 */
	bool RaiseRuntimeErrorIfInvalid() const
	{
		return Reference && Reference->RaiseRuntimeErrorIfInvalid();
	}
};

struct FReferencePropertyHelper
{
	/** Makes `Data` a reference to `SrcPointer` derived through no containers. */
	inline void Set(void* Data, FProperty* SrcProperty, void* SrcPointer, bool bInLocalFrame = false) const
	{
		FReferencePropertyValue* DstPropertyValue = static_cast<FReferencePropertyValue*>(Data);
		DstPropertyValue->Reset();
		DstPropertyValue->Property = SrcProperty;
		DstPropertyValue->PropertyAddress = static_cast<uint8*>(SrcPointer);
		DstPropertyValue->bInLocalFrame = bInLocalFrame;
	}

	/** Makes `Data` a reference to an element of a container; see FReferencePropertyValue::InitElement. */
	inline void SetElement(void* Data, const FReferencePropertyValue* ContainerReference, const FProperty* ContainerProperty, void* Container, FProperty* ElementProperty, void* Element, int32 Index, bool bContainerInLocalFrame = false) const
	{
		static_cast<FReferencePropertyValue*>(Data)->InitElement(ContainerReference, ContainerProperty, static_cast<uint8*>(Container), ElementProperty, static_cast<uint8*>(Element), Index, bContainerInLocalFrame);
	}

	inline void Get(const void* Data, FReferencePropertyValue* DstPropertyValue) const
	{
		const FReferencePropertyValue* SrcPropertyValue = static_cast<const FReferencePropertyValue*>(Data);
		*DstPropertyValue = *SrcPropertyValue;
	}
};

#undef UE_API
