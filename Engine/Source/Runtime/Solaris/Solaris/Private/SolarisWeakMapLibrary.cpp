// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisWeakMapLibrary.h"

#include "Containers/Map.h"
#include "PropertyReference.h"
#include "UObject/PropertyOptional.h"

#include "VerseClassVarProxy.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseStm.h"
#include "VersePersistentVarWeakMapKey.h"

#include "ISolarisModule.h"
#include "VerseVM/VVMPersistence.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SolarisWeakMapLibrary)

static FString StepStringConst(FFrame& Stack)
{
	// Retrieve the Verse path
	check(*Stack.Code == EX_StringConst);
	++Stack.Code;

	std::size_t ByteLen = 0;
	const uint8* StringStart = Stack.Code;

	while (*Stack.Code != '\0')
	{
		++ByteLen;
		++Stack.Code;
	}
	++Stack.Code; // Skip null terminator

	return FString::ConstructFromPtrSize(reinterpret_cast<const char*>(StringStart), ByteLen);
}

using FMapOperand = TReferenceOperand<FMapProperty>;

static FDefaultConstructedPropertyElement StepKey(FFrame& Stack, const FMapProperty* MapProperty)
{
	FDefaultConstructedPropertyElement KeyElement(MapProperty->KeyProp);
	void* KeyAddress = KeyElement.GetObjAddress();
	Stack.Step(Stack.Object, KeyAddress);
	return KeyElement;
}

static void CallImpl(FFrame& Stack, const FMapProperty* MapProperty, void* Map, void* Key, void* Result)
{
	check(Result);
	FScriptMapHelper MapHelper(MapProperty, Map);
	FOptionalPropertyLayout ResultLayout(MapProperty->ValueProp);

#if WITH_VERSE_BPVM
	if (auto* Proxy = CVerseClassVarProxy::FindProxyOf(Map))
	{
		Proxy->AppendArg(MapProperty->KeyProp, Key);
		Proxy->SetResultTypeOptionOf(MapProperty->ValueProp);
		Stack.MostRecentPropertyAddress = Proxy->GetResultAddress();

		void* ResultValuePointer = ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(Proxy->GetResultAddress());
		MapProperty->ValueProp->InitializeValue(ResultValuePointer);
		Proxy->MapTo(Result);
		void* OutValuePointer = ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(Result);
		MapProperty->ValueProp->CopySingleValue(OutValuePointer, ResultValuePointer);
		return;
	}
#endif

	if (uint8* Value = MapHelper.FindValueFromHash(Key))
	{
		void* ResultValue = ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(Result);
		MapProperty->ValueProp->CopySingleValue(ResultValue, Value);
	}
	else
	{
		ResultLayout.MarkUnset(Result);
	}
}

static void RefCallImpl(FFrame& Stack, const FMapOperand& Map, void* Key, void* Result, bool bInsertIfMissing)
{
	check(Result);
	if (Map.RaiseRuntimeErrorIfInvalid())
	{
		return;
	}
	const FMapProperty* MapProperty = Map.Property;
	FScriptMapHelper MapHelper(MapProperty, Map.Address);
	FReferencePropertyHelper ResultHelper;

#if WITH_VERSE_BPVM
	if (auto* Proxy = CVerseClassVarProxy::FindProxyOf(Map.Address))
	{
		Proxy->AppendArg(MapProperty->KeyProp, Key);
		Proxy->SetResultTypeReferenceTo(MapProperty->ValueProp);
		Stack.MostRecentPropertyAddress = Proxy->GetResultAddress();

		Proxy->MapTo(Result);
		ResultHelper.Set(Result, MapProperty->ValueProp, Stack.MostRecentPropertyAddress);

		return;
	}
#endif

	int32 PairIndex = MapHelper.FindMapPairIndexFromHash(Key);
	if (PairIndex < 0 && bInsertIfMissing)
	{
#if WITH_VERSE_BPVM
		if (Verse::Stm::StmActive())
		{
			const int32 OldNum = MapHelper.Num();
			const size_t Stride = static_cast<size_t>(MapProperty->MapLayout.SetLayout.Size);
			int32 FirstIndex = INDEX_NONE;
			const uint8* OldBase = nullptr;
			size_t OldBytes = 0;
			if (OldNum > 0)
			{
				FirstIndex = MapHelper.CreateIterator().GetInternalIndex();
				OldBase = MapHelper.GetPairPtr(FirstIndex) - static_cast<size_t>(FirstIndex) * Stride;
				OldBytes = static_cast<size_t>(MapHelper.GetMaxIndex()) * Stride;
			}

			MapHelper.FindOrAdd(Key);
			if (OldBase)
			{
				uint8* NewBase = MapHelper.GetPairPtr(FirstIndex) - static_cast<size_t>(FirstIndex) * Stride;
				if (NewBase != OldBase)
				{
					Verse::Stm::StmRebase(Map.Address, OldBase, OldBytes, NewBase, OldNum);
				}
			}
			Verse::Stm::MapPropertyAdd(MapProperty, Map.Address, Key, Map.bInLocalFrame);
		}
		else
#endif
		{
			MapHelper.FindOrAdd(Key);
		}
		PairIndex = MapHelper.FindMapPairIndexFromHash(Key);
	}
	if (PairIndex >= 0)
	{
		uint8* Value = MapHelper.GetValuePtr(PairIndex);
		Stack.MostRecentPropertyAddress = Value;
		ResultHelper.SetElement(Result, Map.Reference, MapProperty, Map.Address, MapProperty->ValueProp, Value, PairIndex, Map.bInLocalFrame);
	}
	else
	{
		Stack.MostRecentPropertyAddress = nullptr;
		ResultHelper.Set(Result, MapProperty->ValueProp, nullptr);
	}
}

DEFINE_FUNCTION(USolarisWeakMapLibrary::execType)
{
	UClass* KeyType;
	Stack.StepCompiledIn(&KeyType, FProperty::StaticClass());
	UClass* ValueType;
	Stack.StepCompiledIn(&ValueType, FProperty::StaticClass());
	P_FINISH;

	P_NATIVE_BEGIN;
	*static_cast<UClass**>(RESULT_PARAM) = nullptr;
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisWeakMapLibrary::execCall)
{
	const FMapOperand Map = FMapOperand::Step(Stack);
	if (!Map.Property)
	{
		check(Stack.bAbortingExecution);
		Stack.bArrayContextFailed = true;
		return;
	}
	FDefaultConstructedPropertyElement KeyElement = StepKey(Stack, Map.Property);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}

	P_NATIVE_BEGIN;
	CallImpl(Stack, Map.Property, Map.Address, KeyElement.GetObjAddress(), RESULT_PARAM);
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisWeakMapLibrary::execRefCall)
{
	const FMapOperand Map = FMapOperand::Step(Stack);
	if (!Map.Property)
	{
		check(Stack.bAbortingExecution);
		Stack.bArrayContextFailed = true;
		return;
	}
	FDefaultConstructedPropertyElement KeyElement = StepKey(Stack, Map.Property);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}

	P_NATIVE_BEGIN;
	RefCallImpl(Stack, Map, KeyElement.GetObjAddress(), RESULT_PARAM, /*bInsertIfMissing*/ false);
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisWeakMapLibrary::execCompletelyAssignedRefCall)
{
	const FMapOperand Map = FMapOperand::Step(Stack);
	if (!Map.Property)
	{
		check(Stack.bAbortingExecution);
		Stack.bArrayContextFailed = true;
		return;
	}
	FDefaultConstructedPropertyElement KeyElement = StepKey(Stack, Map.Property);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}

	P_NATIVE_BEGIN;
	RefCallImpl(Stack, Map, KeyElement.GetObjAddress(), RESULT_PARAM, /*bInsertIfMissing*/ true);
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisWeakMapLibrary::execPersistentVarCall)
{
	const FMapOperand Map = FMapOperand::Step(Stack);
	if (!Map.Property)
	{
		check(Stack.bAbortingExecution);
		Stack.bArrayContextFailed = true;
		return;
	}
	UObject* KeyObj = nullptr;
	Stack.StepCompiledIn<FObjectProperty>(&KeyObj);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}

	P_NATIVE_BEGIN;
	IVersePersistentVarWeakMapKey* Key = Cast<IVersePersistentVarWeakMapKey>(KeyObj);
	if (Key && Key->IsValidWeakMapKey())
	{
		CallImpl(Stack, Map.Property, Map.Address, &KeyObj, RESULT_PARAM);
	}
	else
	{
		RAISE_VERSE_RUNTIME_ERROR_CODE(Verse::ERuntimeDiagnostic::ErrRuntime_WeakMapInvalidKey);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisWeakMapLibrary::execPersistentVarRefCall)
{
	FString VersePath = StepStringConst(Stack);
	FString RelativeVersePath = StepStringConst(Stack);
	const FMapOperand Map = FMapOperand::Step(Stack);
	if (!Map.Property)
	{
		check(Stack.bAbortingExecution);
		Stack.bArrayContextFailed = true;
		return;
	}
	UObject* KeyObj = nullptr;
	Stack.StepCompiledIn<FObjectProperty>(&KeyObj);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}

	P_NATIVE_BEGIN;
	IVersePersistentVarWeakMapKey* Key = Cast<IVersePersistentVarWeakMapKey>(KeyObj);
	if (Key && Key->IsValidWeakMapKey())
	{
		RefCallImpl(Stack, Map, &KeyObj, RESULT_PARAM, /*bInsertIfMissing*/ false);
#if WITH_VERSE_BPVM
		if (Stack.MostRecentPropertyAddress)
		{
			Verse::Stm::PersistentVarUpdated(VersePath, RelativeVersePath, Map.Property, Map.Address, KeyObj);
		}
#endif
	}
	else
	{
		RAISE_VERSE_RUNTIME_ERROR_CODE(Verse::ERuntimeDiagnostic::ErrRuntime_WeakMapInvalidKey);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisWeakMapLibrary::execCompletelyAssignedPersistentVarRefCall)
{
	FString VersePath = StepStringConst(Stack);
	FString RelativeVersePath = StepStringConst(Stack);
	const FMapOperand Map = FMapOperand::Step(Stack);
	if (!Map.Property)
	{
		check(Stack.bAbortingExecution);
		Stack.bArrayContextFailed = true;
		return;
	}
	UObject* KeyObj = nullptr;
	Stack.StepCompiledIn<FObjectProperty>(&KeyObj);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}

	P_NATIVE_BEGIN;
	IVersePersistentVarWeakMapKey* Key = Cast<IVersePersistentVarWeakMapKey>(KeyObj);
	if (Key && Key->IsValidWeakMapKey())
	{
		RefCallImpl(Stack, Map, &KeyObj, RESULT_PARAM, /*bInsertIfMissing*/ true);
#if WITH_VERSE_BPVM
		if (Stack.MostRecentPropertyAddress)
		{
			Verse::Stm::PersistentVarUpdated(VersePath, RelativeVersePath, Map.Property, Map.Address, KeyObj);
		}
#endif
	}
	else
	{
		RAISE_VERSE_RUNTIME_ERROR_CODE(Verse::ERuntimeDiagnostic::ErrRuntime_WeakMapInvalidKey);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisWeakMapLibrary::execFitsInPlayerMap)
{
#if WITH_VERSE_BPVM
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FProperty>(nullptr);
	void* Address = Stack.MostRecentPropertyAddress;
	FProperty* Property = Stack.MostRecentProperty;
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(Property);

	P_NATIVE_BEGIN;
	const Verse::IVersePersistence::TPersistablePredicateVM& PersistablePredicate = ISolarisModule::Get().GetPersistence()->GetPersistablePredicate();
	if (!PersistablePredicate)
	{
		RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, "`FitsInPlayerMap` is unavailable.");
	}
	else
	{
		FOptionalPropertyLayout ResultLayout(Property);
		if (PersistablePredicate(Property, Address))
		{
			void* ResultValue = ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(RESULT_PARAM);
			Property->CopySingleValue(ResultValue, Address);
		}
		else
		{
			ResultLayout.MarkUnset(RESULT_PARAM);
		}
	}
	P_NATIVE_END;
#else
	RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, "`FitsInPlayerMap` is unavailable.");
#endif
}
