// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "SolarisMapLibrary.h"
#include "Containers/Map.h"
#include "VerseInteropTypes.h"
#include "UObject/PropertyOptional.h"
#include "PropertyReference.h"
#include "Templates/UnrealTemplate.h"
#include "VerseStm.h"
#include "VerseClassVarProxy.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SolarisMapLibrary)

#include <type_traits>

namespace
{
static int32 CoerceIndexToInt32(FScriptMapHelper& MapHelper, int64 Index64)
{
	static_assert(std::is_same_v<decltype(MapHelper.GetMaxIndex()), int32>, "Expected FScriptMapHelper to use int32 for indices");
	checkf(Index64 < INT32_MAX, TEXT("%") INT64_FMT, Index64);
	return int32(Index64);
}

static void DeduplicateMap(FScriptMapHelper& SourceMapHelper, FScriptMapHelper& DestMapHelper)
{
	DestMapHelper.EmptyValues(SourceMapHelper.Num());

	// Hash the map. This is assumed to link pairs with higher indices first in the chain for
	// a given hash bucket, and so when a lookup is done for a duplicate key, it will return the
	// higher pair.
	SourceMapHelper.Rehash();

	// Copy the pairs from the source map where the pair is what is found when looking up the key
	// in the hash map. Based on the above assumptions about Rehash, this will drop the redundant
	// pairs, favoring the highest-indexed pair with the same key.
	for (int32 PairIndex = 0; PairIndex < SourceMapHelper.GetMaxIndex(); ++PairIndex)
	{
		check(SourceMapHelper.IsValidIndex(PairIndex));
		void* KeyPointer = SourceMapHelper.GetKeyPtr(PairIndex);
		void* HashedTempPairPointer = SourceMapHelper.FindMapPairPtrFromHash(KeyPointer);
		if (HashedTempPairPointer == SourceMapHelper.GetPairPtr(PairIndex))
		{
			DestMapHelper.AddPair(KeyPointer, SourceMapHelper.GetValuePtr(PairIndex));
		}
	}
}
}

DEFINE_FUNCTION(USolarisMapLibrary::execLength)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FMapProperty>(nullptr);
	void* MapAddr = Stack.MostRecentPropertyAddress;
	FMapProperty* MapProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	if (!MapProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	P_FINISH;
	P_NATIVE_BEGIN;
	int64 Count = 0;
	if (MapAddr)
	{
		FScriptMapHelper MapHelper(MapProperty, MapAddr);
		Count = MapHelper.Num();
	}
	*(int64*)RESULT_PARAM = Count;
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisMapLibrary::execInitMap)
{
	// This function is very similar to EX_SetMap, but preserves the order of the resulting map in
	// the presence of duplicate keys.

	// Get the map address
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;
	Stack.Step( Stack.Object, nullptr ); // Map to set
	FMapProperty* MapProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	if (!MapProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	void* DestinationMap = Stack.MostRecentPropertyAddress;

	PARAM_PASSED_BY_VAL(Num, FIntProperty, int64);

	if (Num > 0)
	{
		// Evaluate parameters into map pairs in a temporary FScriptMap, without any removal of
		// redundant pairs.
		FScriptMap TemporaryMap;
		FScriptMapHelper TemporaryMapHelper(MapProperty, &TemporaryMap);
		TemporaryMapHelper.EmptyValues(IntCastChecked<int32>(Num));
		while (*Stack.Code != EX_EndFunctionParms)
		{
			const int32 NewPairIndex = TemporaryMapHelper.AddUninitializedValue();
			void* NewKeyPointer = TemporaryMapHelper.GetKeyPtr(NewPairIndex);
			void* NewValuePointer = TemporaryMapHelper.GetValuePtr(NewPairIndex);

			MapProperty->KeyProp->InitializeValue(NewKeyPointer);
			Stack.Step(Stack.Object, NewKeyPointer);

			MapProperty->ValueProp->InitializeValue(NewValuePointer);
			Stack.Step(Stack.Object, NewValuePointer);
		};
		checkf(TemporaryMapHelper.Num() == Num, TEXT("Incorrect pair count hint"));
		
		P_NATIVE_BEGIN;
		if (!Stack.bAbortingExecution)
		{
			// Copy the temporary FScriptMap's pairs to the result, dropping redundant pairs.
			FScriptMapHelper DestinationMapHelper(MapProperty, DestinationMap);
			DeduplicateMap(TemporaryMapHelper, DestinationMapHelper);
		}

		// Free the temporary map.
		TemporaryMapHelper.EmptyValues();
		P_NATIVE_END;
	}
	
	check(*Stack.Code == EX_EndFunctionParms);
 	P_FINISH;
}

DEFINE_FUNCTION(USolarisMapLibrary::execConcat)
{
	// Retrieve the LHS map
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FMapProperty>(nullptr);
	void* LhsMapAddr = Stack.MostRecentPropertyAddress;
	FMapProperty* LhsMapProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	if (!LhsMapProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	// Retrieve the RHS map
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FMapProperty>(nullptr);
	void* RhsMapAddr = Stack.MostRecentPropertyAddress;
	FMapProperty* RhsMapProperty = CastField<FMapProperty>(Stack.MostRecentProperty);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!RhsMapProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	P_NATIVE_BEGIN;
	if (RESULT_PARAM)
	{
		FScriptMapHelper LhsMapHelper(LhsMapProperty, LhsMapAddr);
		FScriptMapHelper RhsMapHelper(RhsMapProperty, RhsMapAddr);
		
		// Assume that the argument types are memory layout compatible, and can be manipulated by
		// either arguments' FProperty. Arbitrarily choose the LhsMapProperty.
		FMapProperty* JoinedMapProperty = LhsMapProperty;

		JoinedMapProperty->ClearValue(RESULT_PARAM);

		const int32 TotalNum = LhsMapHelper.Num() + RhsMapHelper.Num();

		FScriptMapHelper MapHelper(JoinedMapProperty, RESULT_PARAM);
		MapHelper.EmptyValues(TotalNum);

		if (TotalNum > 0)
		{
			// Add LHS first, skip any elements in RHS
			for (FScriptMapHelper::FIterator It(LhsMapHelper); It; ++It)
			{
				uint8* Key = LhsMapHelper.GetKeyPtr(It);
				// Don't add if in RHS, the value and position in RHS takes precedence
				if (!RhsMapHelper.FindValueFromHash(Key))
				{
					MapHelper.AddPair(Key, LhsMapHelper.GetValuePtr(It));
				}
			}

			for (FScriptMapHelper::FIterator It(RhsMapHelper); It; ++It)
			{
				MapHelper.AddPair(RhsMapHelper.GetKeyPtr(It), RhsMapHelper.GetValuePtr(It));
			}
		}
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisMapLibrary::execGetNextValidIndex)
{
	// Evaluate the map argument
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FMapProperty>(nullptr);
	void* MapAddr = Stack.MostRecentPropertyAddress;
	FMapProperty* MapProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	if (!MapProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	FScriptMapHelper MapHelper(MapProperty, MapAddr);

	// Evaluate the initial index argument.
	PARAM_PASSED_BY_VAL(Index64, FIntProperty, int64);
	P_FINISH;

	P_NATIVE_BEGIN;
	int32 Index = CoerceIndexToInt32(MapHelper, Index64);
	if (RESULT_PARAM)
	{
		// Find the next valid index, starting from the initial index.
		while (!MapHelper.IsValidIndex(Index))
		{
			++Index;

			// If we reach the end of the map, return -1.
			if (Index >= MapHelper.GetMaxIndex())
			{
				Index = -1;
				break;
			}
		};

		*reinterpret_cast<int64*>(RESULT_PARAM) = int64(Index);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisMapLibrary::execGetKeyByIndex)
{
	// Evaluate the map argument
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FMapProperty>(nullptr);
	void* MapAddr = Stack.MostRecentPropertyAddress;
	FMapProperty* MapProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	if (!MapProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	FScriptMapHelper MapHelper(MapProperty, MapAddr);

	// Evaluate the index argument.
	PARAM_PASSED_BY_VAL(Index64, FIntProperty, int64);
	P_FINISH;

	P_NATIVE_BEGIN;
	// This function should only be called if the index is known to be valid.
	const int32 Index = CoerceIndexToInt32(MapHelper, Index64);
	checkf(MapHelper.IsValidIndex(Index), TEXT("Index=%i"), Index);
	uint8* MapKeyPointer = MapHelper.GetKeyPtr(Index);
	check(MapKeyPointer);

	if (RESULT_PARAM)
	{
		MapProperty->KeyProp->CopySingleValue(RESULT_PARAM, MapKeyPointer);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisMapLibrary::execGetValueByIndex)
{
	// Evaluate the map argument
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FMapProperty>(nullptr);
	void* MapAddr = Stack.MostRecentPropertyAddress;
	FMapProperty* MapProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	if (!MapProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	FScriptMapHelper MapHelper(MapProperty, MapAddr);

	// Evaluate the index argument.
	PARAM_PASSED_BY_VAL(Index64, FIntProperty, int64);
	P_FINISH;

	P_NATIVE_BEGIN;
	// This function should only be called if the index is known to be valid.
	const int32 Index = CoerceIndexToInt32(MapHelper, Index64);
	checkf(MapHelper.IsValidIndex(Index), TEXT("Index=%i"), Index);
	uint8* MapValuePointer = MapHelper.GetValuePtr(Index);
	check(MapValuePointer);

	if (RESULT_PARAM)
	{
		MapProperty->ValueProp->CopySingleValue(RESULT_PARAM, MapValuePointer);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisMapLibrary::execAdd)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FMapProperty>(nullptr);
	void* MapAddress = Stack.MostRecentPropertyAddress;
	FMapProperty* MapProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	if (!MapProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	FScriptMapHelper MapHelper(MapProperty, MapAddress);

	// Key
	const FProperty* KeyProperty = MapProperty->GetKeyProperty();
	int32 KeySize = KeyProperty->GetSize();
	int32 KeyMinAlignment = KeyProperty->GetMinAlignment();
	void* KeyAddress = FMemory_Alloca_Aligned(KeySize, KeyMinAlignment);
	KeyProperty->InitializeValue(KeyAddress);

	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.StepCompiledIn<FProperty>(KeyAddress);

	// Value
	const FProperty* ValueProperty = MapProperty->GetValueProperty();
	int32 ValueSize = ValueProperty->GetSize();
	int32 ValueMinAlignment = ValueProperty->GetMinAlignment();
	void* ValueAddress = FMemory_Alloca_Aligned(ValueSize, ValueMinAlignment);
	ValueProperty->InitializeValue(ValueAddress);

	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.StepCompiledIn<FProperty>(ValueAddress);

	P_FINISH;

	if (!Stack.bAbortingExecution)
	{
		P_NATIVE_BEGIN;
		MapHelper.AddPair(KeyAddress, ValueAddress);
		P_NATIVE_END;
	}

	ValueProperty->DestroyValue(ValueAddress);
	KeyProperty->DestroyValue(KeyAddress);
}

DEFINE_FUNCTION(USolarisMapLibrary::execRemove)
{
	// Map
	Stack.MostRecentProperty = nullptr;
	const void* DereferencedLocalAddress = FReferencePropertyValue::StepDereferencedOperand([&Stack]()
	{
		Stack.StepCompiledIn<FMapProperty>(nullptr);
	});
	void* MapAddress = Stack.MostRecentPropertyAddress;
	FMapProperty* MapProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	// Stepping the map raised an error (an invalidated reference) without AutoRTFM to unwind this, leaving no property.
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!MapProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}

	// Key
	const FProperty* KeyProperty = MapProperty->GetKeyProperty();
	const int32 KeySize = KeyProperty->GetSize();
	const int32 KeyMinAlignment = KeyProperty->GetMinAlignment();
	void* KeyAddress = FMemory_Alloca_Aligned(KeySize, KeyMinAlignment);
	KeyProperty->InitializeValue(KeyAddress);

	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.StepCompiledIn<FProperty>(KeyAddress);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		KeyProperty->DestroyValue(KeyAddress);
		return;
	}

	P_NATIVE_BEGIN;
#if WITH_VERSE_BPVM
	if (CVerseClassVarProxy* Proxy = CVerseClassVarProxy::FindProxyOf(MapAddress))
	{
		// A var overridden with custom accessors (e.g. by a subclass or an interface
		// implementation) is read through a proxy that calls them, and they can't remove a
		// key yet. Nothing else will use the proxy now, so release it before erroring
		CVerseClassVarProxy::Delete(Proxy);
		RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, "Removing a key from a `var` with custom `<getter>` and `<setter>` accessors is not supported yet.");
	}
	else
#endif
	{
		FScriptMapHelper MapHelper(MapProperty, MapAddress);
		if (Verse::Stm::StmActive())
		{
			// Without AutoRTFM, rollback goes through STM. Unlike the other map natives, which
			// only read or fill in maps that are still being constructed, removal mutates an
			// existing map and needs its old contents. StmSave moves the map out and leaves it empty, so remove from a copy
			// instead (same approach as execConcatEquals for arrays)
			const bool bLocal = (MapAddress && DereferencedLocalAddress == MapAddress) || FReferencePropertyValue::IsAddressInLocalFrame(Stack, MapAddress);
			void* MapCopy = FMemory_Alloca_Aligned(MapProperty->GetSize(), MapProperty->GetMinAlignment());
			MapProperty->InitializeValue(MapCopy);
			MapProperty->CopyCompleteValue(MapCopy, MapAddress);
			Verse::Stm::StmSave(MapProperty, MapAddress, bLocal);
			MapHelper.MoveAssign(MapCopy);
			MapProperty->DestroyValue(MapCopy);
		}
		// Verse maps are insertion-ordered, so the remaining pairs must keep their order
		MapHelper.RemovePair(KeyAddress, EMapRemoveOrder::PreserveOrder);
	}
	P_NATIVE_END;

	KeyProperty->DestroyValue(KeyAddress);
}

DEFINE_FUNCTION(USolarisMapLibrary::execMove)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FMapProperty>(nullptr);
	void* DestAddress = Stack.MostRecentPropertyAddress;
	FMapProperty* DestProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FMapProperty>(nullptr);
	void* SrcAddress = Stack.MostRecentPropertyAddress;
	FMapProperty* SrcProperty = CastField<FMapProperty>(Stack.MostRecentProperty);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!DestProperty || !SrcProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	P_NATIVE_BEGIN;
	FScriptMapHelper MapHelper(DestProperty, DestAddress);
	MapHelper.MoveAssign(SrcAddress);
	P_NATIVE_END;
}

