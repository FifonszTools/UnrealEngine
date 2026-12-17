// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "SolarisArrayLibrary.h"
#include "VerseInteropTypes.h"
#include "UObject/PropertyOptional.h"
#include "PropertyReference.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseClassVarProxy.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseStm.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SolarisArrayLibrary)

#include <type_traits>

void USolarisArrayLibrary::Internal_Empty(void* TargetArray, const FArrayProperty* ArrayProp)
{
	if (TargetArray)
	{
		FScriptArrayHelper ArrayHelper(ArrayProp, TargetArray);
		ArrayHelper.EmptyValues();
	}
}

int64 USolarisArrayLibrary::Internal_Add(void* TargetArray, const FArrayProperty* ArrayProp, const void* NewItem)
{
	int32 NewIndex = INDEX_NONE;

	if (TargetArray)
	{
		FScriptArrayHelper ArrayHelper(ArrayProp, TargetArray);
		const int64 ArrayNum = ArrayHelper.Num();
		if (ArrayNum >= 0 && ArrayNum + 1 <= INT32_MAX)
		{
			NewIndex = ArrayHelper.AddValue();
			ArrayProp->Inner->CopySingleValueToScriptVM(ArrayHelper.GetRawPtr(NewIndex), NewItem);
		}
		else
		{
			// The resulting array size would have overflowed an int32 causing a fatal-log in 
			// UE::Core which kills everything. Instead, we'll shunt this to the VM as a runtime 
			// error.
			RAISE_VERSE_RUNTIME_ERROR_CODE(Verse::ERuntimeDiagnostic::ErrRuntime_InvalidArrayLength);
		}
	}

	return NewIndex;
}

int64 USolarisArrayLibrary::Internal_Length(const void* TargetArray, const FArrayProperty* ArrayProp)
{
	if (TargetArray)
	{
		FScriptArrayHelper ArrayHelper(ArrayProp, TargetArray);
		return ArrayHelper.Num();
	}

	return 0;
}

void USolarisArrayLibrary::Internal_Move(void* TargetArray, const void* SourceArray, const FArrayProperty* TargetProp)
{
	if (ensureAlways(TargetArray && SourceArray && TargetProp))
	{
		FScriptArrayHelper TargetArrayHelper(TargetProp, TargetArray);
		TargetArrayHelper.MoveAssign((void*)SourceArray);
	}
}

void USolarisArrayLibrary::Internal_Copy(void* TargetArray, const void* SourceArray, const FArrayProperty* Prop)
{
	if (ensureAlways(TargetArray && SourceArray && Prop))
	{
		Prop->CopySingleValue(TargetArray, SourceArray);
	}
}

void USolarisArrayLibrary::Internal_Concat(void* TargetArray, const void* LhsArray,  const FArrayProperty* LhsProp, const void* RhsArray, const FArrayProperty* RhsProp)
{
	if (ensureAlways(TargetArray && LhsArray && RhsArray))
	{
		FScriptArrayHelper LhsArrayHelper(LhsProp, LhsArray);
		FScriptArrayHelper RhsArrayHelper(RhsProp, RhsArray);
		
		// We don't have direct access to the target array's property (not without passing it as a param), so 
		// we fallback to using the LHS array's type -- this is fine, since it's the LHS that determines the 
		// output type, and we do have the target's raw memory pointer.
		const FArrayProperty* OutputType = LhsProp;
		if (OutputType->Inner->IsA<FObjectProperty>())
		{
			UClass* LhsClass = CastField<FObjectProperty>(LhsProp->Inner)->PropertyClass;
			UClass* RhsClass = CastFieldChecked<FObjectProperty>(RhsProp->Inner)->PropertyClass;
			// If the RHS prop is a super-type, then use it's type for the output instead
			if (LhsClass->IsChildOf(RhsClass))
			{
				OutputType = RhsProp;
			}
		}

		FScriptArrayHelper TargetArrayHelper(OutputType, TargetArray);

		auto InsertArray = [OutputType, &TargetArrayHelper](FScriptArrayHelper& SourceArrayHelper, int32 DstIndex, int32 SrcAddCount)
		{
			if (SrcAddCount > 0)
			{
				FProperty* InnerProp = OutputType->Inner;
				if (InnerProp->HasAllPropertyFlags(CPF_IsPlainOldData))
				{
					FMemory::Memcpy(
						TargetArrayHelper.GetRawPtr(DstIndex),
						SourceArrayHelper.GetRawPtr(0),
						SrcAddCount * static_cast<size_t>(InnerProp->GetElementSize()));
				}
				else
				{
					for (int32 SrcIndex = 0; SrcIndex < SrcAddCount; ++SrcIndex, ++DstIndex)
					{
						InnerProp->CopySingleValueToScriptVM(
							TargetArrayHelper.GetRawPtr(DstIndex),
							SourceArrayHelper.GetRawPtr(SrcIndex));
					}
				}
			}
		};

		const int32 LhsAddCount = LhsArrayHelper.Num();
		const int32 RhsAddCount = RhsArrayHelper.Num();
		if (LhsAddCount >= 0 && RhsAddCount >= 0 && static_cast<int64>(LhsAddCount) + static_cast<int64>(RhsAddCount) <= INT32_MAX)
		{
			if (TargetArray == LhsArray)
			{
				// A = A + B
				const int32 DstIndex = TargetArrayHelper.AddValues(RhsAddCount);
				if (LhsArray == RhsArray)
				{
					InsertArray(TargetArrayHelper, DstIndex, LhsAddCount);
				}
				else
				{
					InsertArray(RhsArrayHelper, DstIndex, RhsAddCount);
				}
			}
			else if (TargetArray == RhsArray)
			{
				// B = A + B
				TargetArrayHelper.InsertValues(0, LhsAddCount);
				InsertArray(LhsArrayHelper, 0, LhsAddCount);
			}
			else
			{
				// C = A + B
				TargetArrayHelper.Resize(LhsAddCount + RhsAddCount);
				InsertArray(LhsArrayHelper, 0, LhsAddCount);
				InsertArray(RhsArrayHelper, LhsAddCount, RhsAddCount);
			}
		}
		else
		{
			// The resulting array size would have overflowed an int32 causing a fatal-log in 
			// UE::Core which kills everything. Instead, we'll shunt this to the VM as a runtime 
			// error.
			RAISE_VERSE_RUNTIME_ERROR_CODE(Verse::ERuntimeDiagnostic::ErrRuntime_InvalidArrayLength);
		}
	}
}

DEFINE_FUNCTION(USolarisArrayLibrary::execAdd)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FArrayProperty>(NULL);
	void* ArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);
	if (!ArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}

	UE_VSTACK_MAKE_FRAME(Bookmark, Stack.CachedThreadVirtualStackAllocator);

	// Since NewItem isn't really an int, step the stack manually
	const FProperty* InnerProp = ArrayProperty->Inner;
	const int32 PropertySize = InnerProp->GetElementSize() * InnerProp->ArrayDim;
	void* StorageSpace = UE_VSTACK_ALLOC(Stack.CachedThreadVirtualStackAllocator, PropertySize);
	InnerProp->InitializeValue(StorageSpace);

	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.StepCompiledIn<FProperty>(StorageSpace);

	P_FINISH;
	if (!Stack.bAbortingExecution)
	{
		P_NATIVE_BEGIN;
		*(int64*)RESULT_PARAM = Internal_Add(ArrayAddr, ArrayProperty, StorageSpace);
		P_NATIVE_END;
	}
	InnerProp->DestroyValue(StorageSpace);
}

DEFINE_FUNCTION(USolarisArrayLibrary::execLength)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FArrayProperty>(NULL);
	void* ArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);
	P_FINISH;
	if (!ArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	P_NATIVE_BEGIN;
	*(int64*)RESULT_PARAM = Internal_Length(ArrayAddr, ArrayProperty);
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisArrayLibrary::execMove)
{
	// Retrieve the target array
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FArrayProperty>(NULL);
	void* TargetArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* TargetArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);
	if (!TargetArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	// Retrieve the source array
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FArrayProperty>(NULL);
	void* SourceArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* SourceArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!SourceArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	P_NATIVE_BEGIN;
	Internal_Move(TargetArrayAddr, SourceArrayAddr, TargetArrayProperty);
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisArrayLibrary::execConcat)
{
	// Retrieve the LHS array
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FArrayProperty>(NULL);
	void* LhsArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* LhsArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);
	if (!LhsArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	// Retrieve the RHS array
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FArrayProperty>(NULL);
	void* RhsArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* RhsArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!RhsArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	P_NATIVE_BEGIN;
	Internal_Concat(RESULT_PARAM, LhsArrayAddr, LhsArrayProperty, RhsArrayAddr, RhsArrayProperty);
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisArrayLibrary::execConcatEquals)
{
	// Retrieve the LHS array
	Stack.MostRecentProperty = nullptr;
	const void* DereferencedLocalAddress = FReferencePropertyValue::StepDereferencedOperand([&Stack]()
	{
		Stack.StepCompiledIn<FArrayProperty>(NULL);
	});
	void* LhsArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* LhsArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);
	// Stepping the LHS raised an error (an invalidated reference) without AutoRTFM to unwind this, leaving no property.
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!LhsArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	// Retrieve the RHS array
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FArrayProperty>(NULL);
	void* RhsArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* RhsArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!RhsArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	P_NATIVE_BEGIN;

	bool bAppendInPlace = !Verse::Stm::StmActive();
#if WITH_VERSE_BPVM
	if (!bAppendInPlace && CVerseClassVarProxy::FindProxyOf(LhsArrayAddr))
	{
		bAppendInPlace = true;
	}
#endif
	if (bAppendInPlace)
	{
		Internal_Concat(LhsArrayAddr, LhsArrayAddr, LhsArrayProperty, RhsArrayAddr, RhsArrayProperty);
	}
	else
	{
		const bool bLocal = (LhsArrayAddr && DereferencedLocalAddress == LhsArrayAddr) || FReferencePropertyValue::IsAddressInLocalFrame(Stack, LhsArrayAddr);
		FScriptArray SavedLhsElements;
		Internal_Copy(&SavedLhsElements, LhsArrayAddr, LhsArrayProperty);
		Verse::Stm::StmSave(LhsArrayProperty, LhsArrayAddr, bLocal);
		const void* ConcatRhsAddr = (RhsArrayAddr == LhsArrayAddr) ? static_cast<const void*>(&SavedLhsElements) : RhsArrayAddr;
		Internal_Concat(LhsArrayAddr, &SavedLhsElements, LhsArrayProperty, ConcatRhsAddr, RhsArrayProperty);
		Internal_Empty(&SavedLhsElements, LhsArrayProperty);
	}

	if (!Stack.bAbortingExecution)
	{
		LhsArrayProperty->CopySingleValue(RESULT_PARAM, LhsArrayAddr);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisArrayLibrary::execCall)
{
	// Retrieve the array
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FArrayProperty>(NULL);
	void* ArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);
	// Retrieve index property
	P_GET_PROPERTY(FInt64Property, Index);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!ArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	P_NATIVE_BEGIN;

	Stack.MostRecentProperty = ArrayProperty->Inner;
	FScriptArrayHelper ArrayHelper(ArrayProperty, ArrayAddr);
	FOptionalPropertyLayout ResultLayout(ArrayProperty->Inner);

#if WITH_VERSE_BPVM
	if (auto* Proxy = CVerseClassVarProxy::FindProxyOf(ArrayAddr))
	{
		Proxy->AppendArg(Index);
		Proxy->SetResultTypeOptionOf(ArrayProperty->Inner);
		Stack.MostRecentPropertyAddress = Proxy->GetResultAddress();

		void* ResultValuePointer = ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(Proxy->GetResultAddress());
		ArrayProperty->Inner->InitializeValue(ResultValuePointer);
		if (RESULT_PARAM)
		{
			Proxy->MapTo(RESULT_PARAM);
			void* OutValuePointer = ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(RESULT_PARAM);
			ArrayProperty->Inner->CopySingleValue(OutValuePointer, ResultValuePointer);
		}
		return;
	}
#endif

	if (Index >= 0 && Index < ArrayHelper.Num())
	{
		// Assume that ArrayHelper uses 32-bit ints as indices, and that Index < ArrayHelper.Num()
		// implies that Index must fit in a 32-bit int.
		static_assert(
			std::is_same_v<decltype(ArrayHelper.Num()), int32>,
			"Expected ArrayHelper.Num() to return an int32 value");

		uint8* ElementPointer = ArrayHelper.GetRawPtr(int32(Index));
		Stack.MostRecentPropertyAddress = ElementPointer;
		if (RESULT_PARAM)
		{
			void* ResultValuePointer = ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(RESULT_PARAM);
			ArrayProperty->Inner->CopySingleValue(ResultValuePointer, ElementPointer);

			// Raise a runtime error if we find a null UObject inside an array that is marked as non-nullable.
			if (ArrayProperty->Inner->HasAllPropertyFlags(CPF_NonNullable) &&
				ArrayProperty->Inner->IsA<FObjectProperty>() &&
				(*static_cast<UObject**>(ResultValuePointer) == nullptr))
			{
				RAISE_VERSE_RUNTIME_ERROR_CODE(Verse::ERuntimeDiagnostic::ErrRuntime_InvalidVarRead);
			}
		}
	}
	else if (RESULT_PARAM)
	{
		ResultLayout.MarkUnset(RESULT_PARAM);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisArrayLibrary::execUnsafeCall)
{
	// Retrieve the array
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FArrayProperty>(NULL);
	void* ArrayAddr = Stack.MostRecentPropertyAddress;
	FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Stack.MostRecentProperty);
	// Retrieve index property
	P_GET_PROPERTY(FInt64Property, Index);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	if (!ArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}
	P_NATIVE_BEGIN;
	Stack.MostRecentProperty = ArrayProperty->Inner;
	FScriptArrayHelper ArrayHelper(ArrayProperty, ArrayAddr);
	uint8* ElementPointer = ArrayHelper.GetRawPtr(static_cast<int32>(Index));
	Stack.MostRecentPropertyAddress = ElementPointer;
	if (RESULT_PARAM)
	{
		ArrayProperty->Inner->CopySingleValue(RESULT_PARAM, ElementPointer);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisArrayLibrary::execRefCall)
{
	// Retrieve the array
	const TReferenceOperand<FArrayProperty> Array = TReferenceOperand<FArrayProperty>::Step(Stack);
	FArrayProperty* ArrayProperty = Array.Property;
	void* ArrayAddr = Array.Address;
	if (!ArrayProperty)
	{
		Stack.bArrayContextFailed = true;
		return;
	}

	// Retrieve index property
	P_GET_PROPERTY(FInt64Property, Index);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	P_NATIVE_BEGIN;
	
	if (Array.RaiseRuntimeErrorIfInvalid())
	{
		return;
	}

	Stack.MostRecentProperty = ArrayProperty->Inner;
	FScriptArrayHelper ArrayHelper(ArrayProperty, ArrayAddr);
	FReferencePropertyHelper ResultHelper;

#if WITH_VERSE_BPVM
	if (auto* Proxy = CVerseClassVarProxy::FindProxyOf(ArrayAddr))
	{
		Proxy->AppendArg(Index);
		Proxy->SetResultTypeReferenceTo(ArrayProperty->Inner);
		Stack.MostRecentPropertyAddress = Proxy->GetResultAddress();

		if (RESULT_PARAM)
		{
			Proxy->MapTo(RESULT_PARAM);
			ResultHelper.Set(RESULT_PARAM, ArrayProperty->Inner, Stack.MostRecentPropertyAddress);
		}

		return;
	}
#endif

	if (Index >= 0 && Index < ArrayHelper.Num())
	{
		// Assume that ArrayHelper uses 32-bit ints as indices, and that Index < ArrayHelper.Num()
		// implies that Index must fit in a 32-bit int.
		static_assert(
			std::is_same_v<decltype(ArrayHelper.Num()), int32>,
			"Expected ArrayHelper.Num() to return an int32 value");

		Stack.MostRecentPropertyAddress = ArrayHelper.GetRawPtr(int32(Index));
		if (RESULT_PARAM)
		{
			ResultHelper.SetElement(RESULT_PARAM, Array.Reference, ArrayProperty, ArrayAddr, ArrayProperty->Inner, Stack.MostRecentPropertyAddress, int32(Index), Array.bInLocalFrame);
		}
	}
	else if (RESULT_PARAM)
	{
		ResultHelper.Set(RESULT_PARAM, ArrayProperty->Inner, nullptr);
	}
	P_NATIVE_END;
}
