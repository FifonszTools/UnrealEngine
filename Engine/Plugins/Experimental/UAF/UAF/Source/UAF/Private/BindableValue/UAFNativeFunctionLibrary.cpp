// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BindableValue/UAFNativeFunctionLibrary.h"

#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFDataAssetProperty.h"
#include "BindableValue/UAFNativeFunction.h"
#include "BindableValue/UAFObjectFieldReference.h"
#include "Engine/DataAsset.h"
#include "Script/UAFScriptComponent.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITORONLY_DATA
#include "UObject/UObjectArray.h"
#endif

#define LOCTEXT_NAMESPACE "UAFNativeFunctionLibrary"

namespace UE::UAF::Private
{
#if WITH_EDITORONLY_DATA
	// How many times objects were reinstanced, which can make a broken field path resolve, such as after a property is added back.
	static std::atomic<int32> ReinstanceCount{ 0 };
	static FDelegateHandle ObjectsReinstancedHandle;

	void RegisterFieldPathInvalidation()
	{
		ObjectsReinstancedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddLambda([](const FCoreUObjectDelegates::FReplacementObjectMap&)
		{
			ReinstanceCount.fetch_add(1, std::memory_order_relaxed);
		});
	}

	void UnregisterFieldPathInvalidation()
	{
		FCoreUObjectDelegates::OnObjectsReinstanced.Remove(ObjectsReinstancedHandle);
	}
#endif

	static bool InvokeDataAssetProperty(FNativeFunctionContext& InContext)
	{
		// Only a data asset, whose data doesn't change while the game runs, since the call reads it on a worker thread.
		const UDataAsset* Asset = Cast<UDataAsset>(InContext.GetInputObject(DataAssetProperty::AssetInput));
		const FUAFObjectFieldReference* Field = InContext.GetInputStruct<FUAFObjectFieldReference>(DataAssetProperty::FieldInput);
		const FProperty* Property = Field != nullptr ? Field->ResolveProperty() : nullptr;
		const UClass* OwnerClass = Property != nullptr ? Property->GetOwnerClass() : nullptr;

		// Only an asset of the class that declares the property, or of a subclass, has it.
		if (Asset == nullptr || OwnerClass == nullptr || !Asset->IsA(OwnerClass))
		{
			return false;
		}

		// The result is read in place: the asset outlives the call, which copies the value out before it returns.
		InContext.SetResult(Property, Property->ContainerPtrToValuePtr<void>(Asset));
		return true;
	}

#if WITH_EDITOR
	static FAnimNextParamType ResolveDataAssetPropertyType(const FNativeTypeContext& InContext)
	{
		const FUAFObjectFieldReference* Field = ObjectField::FindField(InContext, DataAssetProperty::FieldInput);
		const FProperty* Property = Field != nullptr ? Field->ResolveProperty() : nullptr;
		return Property != nullptr && ObjectField::CanReadProperty(InContext, DataAssetProperty::AssetInput, Property)
			? FAnimNextParamType::FromProperty(Property) : FAnimNextParamType();
	}
#endif

	void RegisterNativeFunctionLibrary()
	{
		{
			FNativeFunction Function;
			Function.Id = DataAssetProperty::FunctionId;
			Function.Invoke = &InvokeDataAssetProperty;
#if WITH_EDITOR
			Function.Inputs = {
				{ DataAssetProperty::AssetInput, FAnimNextParamType(EPropertyBagPropertyType::Object, EPropertyBagContainerType::None, UDataAsset::StaticClass()) },
				{ DataAssetProperty::FieldInput, FAnimNextParamType::GetType<FUAFObjectFieldReference>() },
			};

			// The field decides the type of the call, so it must be a constant the editor can read.
			Function.Inputs[1].bConstantOnly = true;
			Function.Inputs[0].Tooltip = LOCTEXT("DataAssetPropertyAssetTooltip", "The data asset to read the property of.");
			Function.Inputs[1].Tooltip = LOCTEXT("DataAssetPropertyFieldTooltip", "The property to read, and the class that has it.");
			Function.DisplayName = LOCTEXT("DataAssetPropertyName", "Data Asset Property");
			Function.Category = GetThreadUnsafeNativeFunctionCategory();
			Function.Tooltip = LOCTEXT("DataAssetPropertyTooltip",
				"Reads a property of a data asset. The property's type is the type of the value. Reads the asset on a worker thread, so the asset must not change while the game runs.");
			Function.ResolveDependentReturnType = &ResolveDataAssetPropertyType;
#endif
			FNativeFunctionRegistry::Register(MoveTemp(Function));
		}

	}

	void UnregisterNativeFunctionLibrary()
	{
		FNativeFunctionRegistry::Unregister(DataAssetProperty::FunctionId);
	}
}

FUAFObjectFieldReference::FUAFObjectFieldReference(const FUAFObjectFieldReference& InOther)
{
	static_cast<FFieldPath&>(Property) = static_cast<const FFieldPath&>(InOther.Property);
}

FUAFObjectFieldReference& FUAFObjectFieldReference::operator=(const FUAFObjectFieldReference& InOther)
{
	static_cast<FFieldPath&>(Property) = static_cast<const FFieldPath&>(InOther.Property);
	ResetResolved();
	return *this;
}

const FProperty* FUAFObjectFieldReference::ResolveProperty() const
{
#if WITH_EDITORONLY_DATA
	const int32 Stamp = ResolvedStamp.load(std::memory_order_acquire);
	if (Stamp != INDEX_NONE)
	{
		if (bResolvedBroken.load(std::memory_order_relaxed))
		{
			if (Stamp == UE::UAF::Private::ReinstanceCount.load(std::memory_order_relaxed))
			{
				return nullptr;
			}
		}
		else
		{
			// An owner that was deleted or collected leaves the path to resolve again, which finds it broken.
			const int32 OwnerIndex = ResolvedOwnerIndex.load(std::memory_order_relaxed);
			const FUObjectItem* OwnerItem = OwnerIndex != INDEX_NONE ? GUObjectArray.IndexToValidObject(OwnerIndex, false) : nullptr;
			const UStruct* Owner = OwnerItem != nullptr && OwnerItem->GetSerialNumber() == ResolvedOwnerSerialNumber.load(std::memory_order_relaxed)
				? static_cast<const UStruct*>(OwnerItem->GetObject()) : nullptr;
			if (Owner != nullptr && Owner->FieldPathSerialNumber == Stamp)
			{
				return ResolvedProperty.load(std::memory_order_relaxed);
			}
		}
	}
#else
	if (ResolvedStamp.load(std::memory_order_acquire))
	{
		return bResolvedBroken.load(std::memory_order_relaxed) ? nullptr : ResolvedProperty.load(std::memory_order_relaxed);
	}
#endif

	// Resolved through a plain copy, since resolving writes the path's cache, which other threads read, and copying a TFieldPath
	// resolves the source. Only the game thread changes the path itself, while no call can read it.
	FFieldPath Path(static_cast<const FFieldPath&>(Property));
	const FProperty* Resolved = CastField<FProperty>(Path.GetTyped(FProperty::StaticClass()));

	ResolvedProperty.store(Resolved, std::memory_order_relaxed);
	bResolvedBroken.store(Resolved == nullptr, std::memory_order_relaxed);
#if WITH_EDITORONLY_DATA
	const UStruct* Owner = Resolved != nullptr ? Resolved->GetOwnerStruct() : nullptr;
	const int32 OwnerIndex = Owner != nullptr ? GUObjectArray.ObjectToIndex(Owner) : INDEX_NONE;
	ResolvedOwnerIndex.store(OwnerIndex, std::memory_order_relaxed);
	ResolvedOwnerSerialNumber.store(OwnerIndex != INDEX_NONE ? GUObjectArray.AllocateSerialNumber(OwnerIndex) : 0, std::memory_order_relaxed);
	ResolvedStamp.store(Owner != nullptr ? Owner->FieldPathSerialNumber : UE::UAF::Private::ReinstanceCount.load(std::memory_order_relaxed),
		std::memory_order_release);
#else
	ResolvedStamp.store(true, std::memory_order_release);
#endif
	return Resolved;
}

void FUAFObjectFieldReference::PostSerialize(const FArchive& Ar)
{
	if (Ar.IsLoading())
	{
		ResetResolved();
	}
}

void FUAFObjectFieldReference::ResetResolved()
{
#if WITH_EDITORONLY_DATA
	ResolvedStamp.store(INDEX_NONE, std::memory_order_relaxed);
#else
	ResolvedStamp.store(false, std::memory_order_relaxed);
#endif
	ResolvedProperty.store(nullptr, std::memory_order_relaxed);
	bResolvedBroken.store(false, std::memory_order_relaxed);
}

#if WITH_EDITOR
namespace UE::UAF::ObjectField
{
	const UClass* ResolveClass(const FNativeTypeContext& InContext, FName InObjectInput, const UClass* InFieldClass)
	{
		if (const FBindableObject* Constant = InContext.FindConstantArgument<FBindableObject>(InObjectInput))
		{
			const UObject* Object = Constant->GetConstantValue();
			return Object != nullptr ? Object->GetClass() : nullptr;
		}

		const FUAFFunctionArgument* ObjectArgument = InContext.FindArgument(InObjectInput);
		const UClass* BoundClass = ObjectArgument != nullptr ? Cast<UClass>(InContext.GetArgumentType(*ObjectArgument).GetValueTypeObject()) : nullptr;
		if (IsSpecificClass(BoundClass))
		{
			return BoundClass;
		}

		return InFieldClass != nullptr ? InFieldClass : BoundClass;
	}

	bool CanReadProperty(const FNativeTypeContext& InContext, FName InObjectInput, TNotNull<const FProperty*> InProperty)
	{
		const UClass* OwnerClass = InProperty->GetOwnerClass();
		const UClass* Class = ResolveClass(InContext, InObjectInput, OwnerClass);
		return OwnerClass != nullptr && Class != nullptr && Class->IsChildOf(OwnerClass) && IsReadableProperty(InProperty);
	}

	bool IsSpecificClass(const UClass* InClass)
	{
		return InClass != nullptr && InClass != UObject::StaticClass() && InClass != UDataAsset::StaticClass() && InClass != UPrimaryDataAsset::StaticClass();
	}

	bool NeedsFieldClass(const FNativeTypeContext& InContext, FName InObjectInput)
	{
		if (InContext.FindConstantArgument<FBindableObject>(InObjectInput) != nullptr)
		{
			return false;
		}

		const FUAFFunctionArgument* ObjectArgument = InContext.FindArgument(InObjectInput);
		return ObjectArgument == nullptr || !IsSpecificClass(Cast<UClass>(InContext.GetArgumentType(*ObjectArgument).GetValueTypeObject()));
	}

	const FUAFObjectFieldReference* FindField(const FNativeTypeContext& InContext, FName InFieldInput)
	{
		const FBindableStruct* Constant = InContext.FindConstantArgument<FBindableStruct>(InFieldInput);
		return Constant != nullptr ? Constant->GetConstantValue().GetPtr<const FUAFObjectFieldReference>() : nullptr;
	}

	bool IsReadableProperty(TNotNull<const FProperty*> InProperty)
	{
		return !InProperty->HasAnyPropertyFlags(CPF_EditorOnly | CPF_Deprecated) && InProperty->ArrayDim == 1
			&& InProperty->HasAnyPropertyFlags(CPF_Edit | CPF_BlueprintVisible)
			&& FAnimNextParamType::FromProperty(InProperty).IsValid();
	}
}
#endif

#undef LOCTEXT_NAMESPACE
