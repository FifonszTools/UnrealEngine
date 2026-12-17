// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UObject/DynamicallyTypedValue.h"
#include "VerseVM/LegacyRuntimeType.h"
#include "VerseVM/VVMEngineEnvironment.h"
#include "VerseVM/VVMVerse.h"

UE::FDynamicallyTypedValueType& UE::FDynamicallyTypedValue::NullType()
{
	struct FNullType : FDynamicallyTypedValueType
	{
		FNullType(): FDynamicallyTypedValueType(0, 0, EContainsReferences::DoesNot) {}

		virtual void MarkReachable(FReferenceCollector& Collector) override {}
		virtual void MarkValueReachable(void* Data, FReferenceCollector& Collector) const override {}

		virtual void InitializeValue(void* Data) const override {}
		virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const UE::Verse::FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override { return false; }
		virtual void InitializeValueFrom(void* DestData, const void* SourceData, const UE::Verse::FRuntimeType& SourceType) const override {}
		virtual void InitializeValueFromCopy(void* DestData, const void* SourceData) const override {}
		virtual void DestroyValue(void* Data) const override {}

#if WITH_VERSE_VM
		virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override { return {}; }
		AUTORTFM_DISABLE virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override { return false; }
#endif

		virtual void SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const override {}

		virtual uint32 GetValueHash(const void* Data) const override { return 0; }
		virtual bool AreIdentical(const void* DataA, const void* DataB) const override { return true; }

		virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override {};
	};

	static FNullType Singleton;
	return Singleton;
}

#if WITH_VERSE_VM
bool UE::FDynamicallyTypedValue::InitializeFromVValue(::Verse::FAllocationContext Context, ::Verse::VValue Value)
{
	if (Value.IsUninitialized())
	{
		SetToNull();
		return true;
	}

	::Verse::IEngineEnvironment* Environment = ::Verse::VerseVM::GetEngineEnvironment();
	if (!Environment)
	{
		SetToNull();
		return false;
	}

	UE::Verse::FRuntimeType* RuntimeType = Environment->GetRuntimeTypeForVValue(Context, Value);
	if (!RuntimeType)
	{
		SetToNull();
		return false;
	}

	return InitializeFromVValue(Context, *RuntimeType, Value);
}
#endif