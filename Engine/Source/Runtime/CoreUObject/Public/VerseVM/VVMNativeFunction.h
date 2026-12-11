// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// IWYU pragma: begin_exports

#if WITH_VERSE_BPVM
#include "Containers/StringFwd.h"
#include "CoreTypes.h"
#include "Logging/LogMacros.h"
#include "Misc/AssertionMacros.h"
#include "Serialization/StructuredArchiveSlots.h"
#include "Templates/SharedPointer.h"
#include "Templates/TypeCompatibleBytes.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/ScriptDelegates.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtr.h"
#include "VerseVM/LegacyFunction.h"
#include "VerseVM/VVMContentScope.h"
#include "VerseVM/VVMCoroutine.h"
#include "VerseVM/VVMExecutionContext.h"
#include "VerseVM/VVMIfNoRuntimeError.h"
#include "VerseVM/VVMNativeConverter.h"
#include "VerseVM/VVMNativeTuple.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMVerseClass.h"

#include "Math/FloatStateSaveRestore.h"

#include <memory>  // For `std::addressof`, needed to take the address of incomplete types
#include <utility> // For `std::index_sequence_for`, used for unpacking tuple parameters

#include <cstring>
#else
#include "VerseVM/Inline/VVMEnterVMInline.h"
#include "VerseVM/Inline/VVMShapeInline.h"
#include "VerseVM/Inline/VVMVerseClassInline.h"
#include "VerseVM/LegacyFunction.h"
#include "VerseVM/LegacyFunctionProperty.h"
#include "VerseVM/VVMCoroutine.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMIfNoRuntimeError.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMNativeTuple.h"
#include "VerseVM/VVMRestValue.h"
#include "VerseVM/VVMVerseFunction.h"
#endif // WITH_VERSE_BPVM

// IWYU pragma: end_exports

// `constexpr TCHAR const ...[]` fails `consteval` call to `Printf` in "Compile ClangEditor Win64".
#define VERSE_FUNCTION_AMBIGUOUS_ERROR_TEXT \
	TEXT("Attempting to lookup a function using an old mangled name that produces multiple results using the current mangled name")

// Helper struct to allow native <decides> functions to fail
struct FDecidesContext
{
	enum class EDefaultContruct
	{
		UnsafeDoNotUse
	};
	FDecidesContext() = delete;
	FDecidesContext(EDefaultContruct) {}

	// Create a new failure context from within a native function implementation
	template <typename TFunctor> // (FDecidesContext)->TOptional<ReturnType>
	FORCENOINLINE static auto Transact(AUTORTFM_IMPLICIT_ENABLE const TFunctor& Functor)
	{
		using ReturnType = decltype(Functor(FDecidesContext(FDecidesContext::EDefaultContruct::UnsafeDoNotUse)));
		static_assert(TIsTOptional_V<ReturnType>, "Functor must return TOptional<>");
		ReturnType Result;
#if WITH_VERSE_BPVM
		AutoRTFM::Transact([&] {
			Result = Functor(FDecidesContext(FDecidesContext::EDefaultContruct::UnsafeDoNotUse));
		});
#else
		Verse::FRunningContext Context = Verse::FRunningContextPromise();
		Context.TransactThenEnterVM([&] {
			Verse::FOpResult TransactResult = Context.Close([&] { Result = Functor(FDecidesContext(FDecidesContext::EDefaultContruct::UnsafeDoNotUse)); });
			if (!TransactResult.IsReturn())
			{
				Result.Reset();
			}
		});
#endif
		return Result;
	}
};

// This allows an explicit form of default construction for FVerseFunction/TVerseFunction.
enum class EDefaultConstructVerseFunction
{
	UnsafeDoNotUse
};

#if WITH_VERSE_BPVM
struct FVerseIgnoredResult
{
};

namespace _Verse_Private___
{
struct FPropertyGuard
{
	FPropertyGuard(const FProperty* InProperty, void* InBuffer)
		: Property(InProperty)
		, Buffer(InBuffer)
	{
		if (Buffer)
		{
			Property->InitializeValue(Buffer);
		}
	}

	FPropertyGuard(const FPropertyGuard&) = delete;

	FPropertyGuard(FPropertyGuard&&) = delete;

	FPropertyGuard& operator=(const FPropertyGuard&) = delete;

	FPropertyGuard& operator=(FPropertyGuard&&) = delete;

	~FPropertyGuard()
	{
		if (Buffer)
		{
			Property->DestroyValue(Buffer);
		}
	}

	const FProperty* Property;
	void* Buffer;
};

struct FPropertyInContainerGuard
{
	FPropertyInContainerGuard(const FProperty* InProperty, void* InBuffer)
		: Property(InProperty)
		, Buffer(InBuffer)
	{
		if (Buffer)
		{
			Property->InitializeValue_InContainer(Buffer);
		}
	}

	FPropertyInContainerGuard(const FPropertyInContainerGuard&) = delete;

	FPropertyInContainerGuard(FPropertyInContainerGuard&&) = delete;

	FPropertyInContainerGuard& operator=(const FPropertyInContainerGuard&) = delete;

	FPropertyInContainerGuard& operator=(FPropertyInContainerGuard&&) = delete;

	~FPropertyInContainerGuard()
	{
		if (Buffer)
		{
			Property->DestroyValue_InContainer(Buffer);
		}
	}

	const FProperty* Property;
	void* Buffer;
};

template <typename TArg>
void CopyProperty(const FProperty* Property, char* Buffer, TArg&& Arg)
{
	// Buffer is null only for a function without parameters; this overload needs an argument (core.NullPointerArithm)
	UE_CLANG_SUPPRESS Property->CopyCompleteValue(Buffer + Property->GetOffset_ForUFunction(), std::addressof(Arg));
}

template <>
inline void CopyProperty(const FProperty* Property, char* Buffer, FVerseIgnoredResult& Arg)
{
}

inline void CopyProperties(const FProperty*, char*)
{
}

template <typename TArg, typename... TArgs>
void CopyProperties(const FProperty* Property, char* Buffer, TArg&& Arg, TArgs&&... Args)
{
	_Verse_Private___::CopyProperty(Property, Buffer, ::Forward<TArg>(Arg));
	return _Verse_Private___::CopyProperties(
		static_cast<const FProperty*>(Property->Next),
		Buffer,
		::Forward<TArgs>(Args)...);
}

template <typename TArg>
void CopyReturn(const FProperty* ReturnProperty, const char* Buffer, TArg&& Arg)
{
	// Buffer is null only for a function without parameters or return value (core.NullPointerArithm)
	UE_CLANG_SUPPRESS ReturnProperty->CopyCompleteValue(std::addressof(Arg), Buffer + ReturnProperty->GetOffset_ForUFunction());
}

template <>
inline void CopyReturn(const FProperty* ReturnProperty, const char* Buffer, FVerseIgnoredResult& Arg)
{
}

inline void InvokeInternal(verse::FExecutionContext ExecutionContext, UObject* Object, UFunction* Function, char* Buffer)
{
	UE::FFloatStateSaveRestoreGuard FloatStateGuard;
	verse::FEnsureGameThreadScope EnsureGameThreadScope;
	if (AutoRTFM::IsClosed())
	{
		Object->ProcessEvent(Function, Buffer);
	}
	else
	{
		// #jira SOL-6303: What should we do with a failing transaction?
		// Verse functions should only be called from outside a transaction entirely, or in the closed while in a transaction.
		verify(!AutoRTFM::IsTransactional());
		UE_AUTORTFM_TRANSACT
		{
			Object->ProcessEvent(Function, Buffer);
		};
	}
}

template <typename TResult, typename... TArgs>
void Invoke(verse::FExecutionContext ExecutionContext, UObject* Object, UFunction* Function, TResult& Result, TArgs&&... Args)
{
	uint16 ParmsSize = Function->ParmsSize;
	int32 ParmsAlignment = Function->GetMinAlignment();
	char* const Buffer = static_cast<char*>(FMemory_Alloca_Aligned(ParmsSize, ParmsAlignment));
	checkSlow(Buffer || ParmsSize == 0);
	FStructProperty* ArgProperty = static_cast<FStructProperty*>(Function->ChildProperties);
	FProperty* ArgProperties = static_cast<FProperty*>(ArgProperty->Struct->ChildProperties);
	FPropertyInContainerGuard ArgGuard(ArgProperty, Buffer);
	_Verse_Private___::CopyProperties(ArgProperties, Buffer, ::Forward<TArgs>(Args)...);
	FProperty* ReturnProperty = Function->GetReturnProperty();
	FPropertyInContainerGuard ReturnGuard(ReturnProperty, Buffer);
	_Verse_Private___::CopyProperty(ReturnProperty, Buffer, Result);
	InvokeInternal(ExecutionContext, Object, Function, Buffer);
	_Verse_Private___::CopyReturn(ReturnProperty, Buffer, Result);
}

template <typename... TArgs>
void VoidInvoke(verse::FExecutionContext ExecutionContext, UObject* Object, UFunction* Function, TArgs&&... Args)
{
	FStructProperty* ArgProperty = static_cast<FStructProperty*>(Function->ChildProperties);
	UStruct* ArgStruct = ArgProperty->Struct;
	FProperty* ArgProperties = static_cast<FProperty*>(ArgProperty->Struct->ChildProperties);
	char* const Buffer = static_cast<char*>(FMemory_Alloca_Aligned(ArgStruct->PropertiesSize, ArgStruct->GetMinAlignment()));
	checkSlow(Buffer || ArgStruct->PropertiesSize == 0);
	FPropertyInContainerGuard ArgGuard(ArgProperty, Buffer);
	_Verse_Private___::CopyProperties(
		static_cast<FProperty*>(ArgProperties),
		Buffer,
		::Forward<TArgs>(Args)...);
	InvokeInternal(ExecutionContext, Object, Function, Buffer);
}

template <typename... TArgs>
void TaskInvoke(verse::FExecutionContext ExecutionContext, UObject* Object, UFunction* Function, verse::task*& Result, verse::task* Caller, int64 CallerResumeState, int64 CallerCancelState, TArgs&&... Args)
{
	uint16 ParmsSize = Function->ParmsSize;
	int32 ParmsAlignment = Function->GetMinAlignment();
	char* const Buffer = static_cast<char*>(FMemory_Alloca_Aligned(ParmsSize, ParmsAlignment));
	checkSlow(Buffer || ParmsSize == 0);

	checkSlow(Function->ChildProperties->IsA<FObjectProperty>());
	FObjectProperty* CallerProperty = static_cast<FObjectProperty*>(Function->ChildProperties);
	FPropertyInContainerGuard ArgGuardCaller(CallerProperty, Buffer);
	_Verse_Private___::CopyProperty(CallerProperty, Buffer, Caller);

	checkSlow(CallerProperty->Next->IsA<FInt64Property>());
	FInt64Property* ResumeProperty = static_cast<FInt64Property*>(CallerProperty->Next);
	FPropertyInContainerGuard ArgGuardResume(ResumeProperty, Buffer);
	_Verse_Private___::CopyProperty(ResumeProperty, Buffer, CallerResumeState);

	checkSlow(ResumeProperty->Next->IsA<FInt64Property>());
	FInt64Property* CancelProperty = static_cast<FInt64Property*>(ResumeProperty->Next);
	FPropertyInContainerGuard ArgGuardCancel(CancelProperty, Buffer);
	_Verse_Private___::CopyProperty(CancelProperty, Buffer, CallerCancelState);

	checkSlow(CancelProperty->Next->IsA<FStructProperty>());
	FStructProperty* ArgProperty = static_cast<FStructProperty*>(CancelProperty->Next);
	FProperty* ArgProperties = static_cast<FProperty*>(ArgProperty->Struct->ChildProperties);
	FPropertyInContainerGuard ArgGuard(ArgProperty, Buffer);
	// The argument struct exists, so Buffer is a real allocation (core.NullPointerArithm)
	UE_CLANG_SUPPRESS _Verse_Private___::CopyProperties(ArgProperties, Buffer + ArgProperty->GetOffset_ForUFunction(), ::Forward<TArgs>(Args)...);

	FProperty* ReturnProperty = Function->GetReturnProperty();
	FPropertyInContainerGuard ReturnGuard(ReturnProperty, Buffer);
	_Verse_Private___::CopyProperty(ReturnProperty, Buffer, Result);

	InvokeInternal(ExecutionContext, Object, Function, Buffer);

	_Verse_Private___::CopyReturn(ReturnProperty, Buffer, Result);
}

template <typename TResult, typename TArg>
void Invoke(verse::FExecutionContext ExecutionContext, UObject* Object, UFunction* Function, TResult& Result, TArg&& Arg)
{
	uint16 ParmsSize = Function->ParmsSize;
	int32 ParmsAlignment = Function->GetMinAlignment();
	char* const Buffer = static_cast<char*>(FMemory_Alloca_Aligned(ParmsSize, ParmsAlignment));
	checkSlow(Buffer || ParmsSize == 0);
	FProperty* ArgProperty = static_cast<FProperty*>(Function->ChildProperties);
	FPropertyInContainerGuard ArgGuard(ArgProperty, Buffer);
	_Verse_Private___::CopyProperty(ArgProperty, Buffer, ::Forward<TArg>(Arg));
	FProperty* ReturnProperty = Function->GetReturnProperty();
	FPropertyInContainerGuard ReturnGuard(ReturnProperty, Buffer);
	_Verse_Private___::CopyProperty(ReturnProperty, Buffer, Result);
	InvokeInternal(ExecutionContext, Object, Function, Buffer);
	_Verse_Private___::CopyReturn(ReturnProperty, Buffer, Result);
}

template <typename TArg>
void VoidInvoke(verse::FExecutionContext ExecutionContext, UObject* Object, UFunction* Function, TArg&& Arg)
{
	FProperty* ArgProperty = static_cast<FProperty*>(Function->ChildProperties);
	char* const Buffer = static_cast<char*>(FMemory_Alloca_Aligned(ArgProperty->GetSize(), ArgProperty->GetMinAlignment()));
	checkSlow(Buffer);
	FPropertyInContainerGuard ArgGuard(ArgProperty, Buffer);
	_Verse_Private___::CopyProperty(ArgProperty, Buffer, ::Forward<TArg>(Arg));
	InvokeInternal(ExecutionContext, Object, Function, Buffer);
}

template <typename TArg>
void TaskInvoke(verse::FExecutionContext ExecutionContext, UObject* Object, UFunction* Function, verse::task*& Result, verse::task* Caller, int64 CallerResumeState, int64 CallerCancelState, TArg&& Arg)
{
	uint16 ParmsSize = Function->ParmsSize;
	int32 ParmsAlignment = Function->GetMinAlignment();
	char* const Buffer = static_cast<char*>(FMemory_Alloca_Aligned(ParmsSize, ParmsAlignment));
	checkSlow(Buffer || ParmsSize == 0);

	checkSlow(Function->ChildProperties->IsA<FObjectProperty>());
	FObjectProperty* CallerProperty = static_cast<FObjectProperty*>(Function->ChildProperties);
	FPropertyInContainerGuard ArgGuardCaller(CallerProperty, Buffer);
	_Verse_Private___::CopyProperty(CallerProperty, Buffer, Caller);

	checkSlow(CallerProperty->Next->IsA<FInt64Property>());
	FInt64Property* ResumeProperty = static_cast<FInt64Property*>(CallerProperty->Next);
	FPropertyInContainerGuard ArgGuardResume(ResumeProperty, Buffer);
	_Verse_Private___::CopyProperty(ResumeProperty, Buffer, CallerResumeState);

	checkSlow(ResumeProperty->Next->IsA<FInt64Property>());
	FInt64Property* CancelProperty = static_cast<FInt64Property*>(ResumeProperty->Next);
	FPropertyInContainerGuard ArgGuardCancel(CancelProperty, Buffer);
	_Verse_Private___::CopyProperty(CancelProperty, Buffer, CallerCancelState);

	FProperty* ArgProperty = static_cast<FProperty*>(CancelProperty->Next);
	FPropertyInContainerGuard ArgGuard(ArgProperty, Buffer);
	_Verse_Private___::CopyProperty(ArgProperty, Buffer, ::Forward<TArg>(Arg));

	FProperty* ReturnProperty = Function->GetReturnProperty();
	FPropertyInContainerGuard ReturnGuard(ReturnProperty, Buffer);
	_Verse_Private___::CopyProperty(ReturnProperty, Buffer, Result);

	InvokeInternal(ExecutionContext, Object, Function, Buffer);

	_Verse_Private___::CopyReturn(ReturnProperty, Buffer, Result);
}

} // namespace _Verse_Private___

// Forward declaration for friend declaration.
namespace UE
{
namespace Verse
{
struct FRuntimeTypeFunction;
}
} // namespace UE

struct FVerseFunction
{
	FVerseFunction(EDefaultConstructVerseFunction) {}

	COREUOBJECT_API FVerseFunction(verse::FExecutionContext ExecContext, UObject* InContext, FUtf8StringView DecoratedFunctionName);

	FVerseFunction(UObject* InContext, const FName& InFunction)
		: Value(InContext, InFunction)
	{
	}

	FVerseFunction(verse::FExecutionContext ExecContext, UObject* InContext, const FName& InFunction)
		: FVerseFunction(InContext, InFunction)
	{
	}

	FVerseFunction(const FVerseFunction&) = default;

	FVerseFunction& operator=(FVerseFunction Right)
	{
		Swap(Right);
		return *this;
	}

	void Swap(FVerseFunction& Right) { Value.Swap(Right.Value); }

	Verse::FLegacyFunction& GetLegacyFunction() { return Value; }
	const Verse::FLegacyFunction& GetLegacyFunction() const { return Value; }

	bool IsValid() const { return Value.IsValid(); }
	UFunction* FindFunction() const { return Value.FindFunction(); }
	static UFunction* FindFunction(UClass* Class, FName InFunctionName) { return Verse::FLegacyFunction::FindFunction(Class, InFunctionName); }

	void InstanceSubobjects(const FVerseFunction* DefaultFunction, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph)
	{
		Value.InstanceSubobjects(DefaultFunction ? &DefaultFunction->Value : nullptr, Owner, InstanceGraph);
	}

	bool CanBeCalledFromPredicts() const { return Value.CanBeCalledFromPredicts(); }
	FName CoercedOriginalFunctionName() const { return Value.CoercedOriginalFunctionName(); }
	void AddReferencedObjects(FReferenceCollector& Collector) { Value.AddReferencedObjects(Collector); }
	UObject* GetUObject() const { return Value.GetUObject(); }
	FName GetFunctionName() const { return Value.GetFunctionName(); }
	FName GetUFunctionName() const { return Value.GetUFunctionName(); }

	friend bool operator==(const FVerseFunction& Left, const FVerseFunction& Right) { return Left.Value == Right.Value; }
	friend uint32 GetTypeHash(const FVerseFunction& Function) { return GetTypeHash(Function.Value); }
	friend void operator<<(FStructuredArchiveSlot Slot, FVerseFunction& Function) { Slot << Function.Value; }

	template <typename TResult, typename... TArgs>
	TIfNoRuntimeError<TResult> Invoke(verse::FExecutionContext ExecContext, TArrayView<const FUtf8StringView> NamedArgs, TArgs... Args) const
	{
		checkf(NamedArgs.IsEmpty(), TEXT("BPVM does not support named arguments"));
		if (verse::FContentScopeGuard::IsActive() && !verse::FContentScopeGuard::GetActiveScope()->ShouldExecuteCodeWithThisScope())
		{
			return {};
		}

		// Extract the context and UFunction from the FScriptDelegate.
		UFunction* Function = FindFunction();
		if (!Function)
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(
				Verse::ERuntimeDiagnostic::ErrRuntime_Internal,
				VERSE_FUNCTION_AMBIGUOUS_ERROR_TEXT);
			return {};
		}
		FProperty* ReturnProperty = Function->GetReturnProperty();
		int32 ResultSize = ReturnProperty->GetSize();
		int32 ResultAlignment = ReturnProperty->GetMinAlignment();
		TResult* const Result = static_cast<TResult*>(FMemory_Alloca_Aligned(ResultSize, ResultAlignment));
		checkSlow(Result);
		std::memset((void*)Result, 0, ResultSize);
		_Verse_Private___::FPropertyGuard ResultGuard(ReturnProperty, Result);
		_Verse_Private___::Invoke(ExecContext, GetUObject(), Function, *Result, Args...);

		if (verse::FContentScopeGuard::IsActive() && !verse::FContentScopeGuard::GetActiveScope()->ShouldExecuteCodeWithThisScope())
		{
			return {};
		}
		return MoveTemp(*Result);
	}

	template <typename TResult, typename... TArgs>
	EVerseNativeCallResult RefInvoke(verse::FExecutionContext ExecContext, TResult& Result, TArrayView<const FUtf8StringView> NamedArgs, TArgs... Args) const
	{
		checkf(NamedArgs.IsEmpty(), TEXT("BPVM does not support named arguments"));
		if (verse::FContentScopeGuard::IsActive() && !verse::FContentScopeGuard::GetActiveScope()->ShouldExecuteCodeWithThisScope())
		{
			return EVerseNativeCallResult::Invalid;
		}

		// Extract the context and UFunction from the FScriptDelegate.
		UFunction* Function = FindFunction();
		if (!Function)
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(
				Verse::ERuntimeDiagnostic::ErrRuntime_Internal,
				VERSE_FUNCTION_AMBIGUOUS_ERROR_TEXT);
			return EVerseNativeCallResult::Invalid;
		}
		_Verse_Private___::Invoke(ExecContext, GetUObject(), Function, Result, Args...);
		if (verse::FContentScopeGuard::IsActive() && !verse::FContentScopeGuard::GetActiveScope()->ShouldExecuteCodeWithThisScope())
		{
			return EVerseNativeCallResult::Invalid;
		}
		return EVerseNativeCallResult::Valid;
	}

	template <typename... TArgs>
	void VoidInvoke(verse::FExecutionContext ExecContext, TArrayView<const FUtf8StringView> NamedArgs, TArgs... Args) const
	{
		checkf(NamedArgs.IsEmpty(), TEXT("BPVM does not support named arguments"));
		if (verse::FContentScopeGuard::IsActive() && !verse::FContentScopeGuard::GetActiveScope()->ShouldExecuteCodeWithThisScope())
		{
			return;
		}

		// Extract the context and UFunction from the FScriptDelegate.
		UFunction* Function = FindFunction();
		if (!Function)
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(
				Verse::ERuntimeDiagnostic::ErrRuntime_Internal,
				VERSE_FUNCTION_AMBIGUOUS_ERROR_TEXT);
			return;
		}
		_Verse_Private___::VoidInvoke(ExecContext, GetUObject(), Function, Args...);
	}

	template <typename... TArgs>
	verse::task* TaskInvoke(verse::FExecutionContext ExecContext, verse::task* Caller, int64 CallerResumeState, int64 CallerCancelState, TArgs... Args) const
	{
		if (verse::FContentScopeGuard::IsActive() && !verse::FContentScopeGuard::GetActiveScope()->ShouldExecuteCodeWithThisScope())
		{
			return nullptr;
		}

		// Extract the context and UFunction from the FScriptDelegate.
		UFunction* Function = FindFunction();
		if (!Function)
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(
				Verse::ERuntimeDiagnostic::ErrRuntime_Internal,
				VERSE_FUNCTION_AMBIGUOUS_ERROR_TEXT);
			return nullptr;
		}
		verse::task* Result = nullptr;
		_Verse_Private___::TaskInvoke(ExecContext, GetUObject(), Function, Result, Caller, CallerResumeState, CallerCancelState, Args...);
		return Result;
	}

	// Invoking a fallible function - for BPVM simply pass the arguments through and ignore FDecidesContext
	template <typename ReturnType, typename... ParamTypes>
	TIfNoRuntimeError<TOptional<ReturnType>> DecidesInvoke(verse::FExecutionContext ExecContext, FDecidesContext DecidesContext, TArrayView<const FUtf8StringView> NamedArgs, ParamTypes... Args) const
	{
		return Invoke<TOptional<ReturnType>, ParamTypes...>(ExecContext, NamedArgs, Args...);
	}

	COREUOBJECT_API void AppendDiagnosticString(FUtf8StringBuilderBase& Builder, uint32 RecursionDepth) const;

private:
	Verse::FLegacyFunction Value;
};

static_assert(sizeof(FVerseFunction) == sizeof(Verse::FLegacyFunction));
static_assert(alignof(FVerseFunction) == alignof(Verse::FLegacyFunction));

#else

struct FVerseFunction
{
#if WITH_VERSE_VM_LAYOUT
	Verse::TWriteBarrier<Verse::VFunction> Function;
#else
	Verse::FLegacyFunction Value;
#endif

	FVerseFunction(EDefaultConstructVerseFunction) {}

#if WITH_VERSE_VM_LAYOUT
	FVerseFunction(const FVerseFunction& Other)
	{
		Function.SetTransactionallyIfClosed(Verse::FAllocationContextPromise(), Other.Function.Get());
	}
	FVerseFunction& operator=(const FVerseFunction& Other)
	{
		Function.SetTransactionallyIfClosed(Verse::FAllocationContextPromise(), Other.Function.Get());
		return *this;
	}
#else
	FVerseFunction(const FVerseFunction&) = default;
	FVerseFunction& operator=(const FVerseFunction&) = default;

	FVerseFunction(UObject* InContext, const FName& InFunction)
		: Value(InContext, InFunction)
	{
	}
#endif

	FVerseFunction(verse::FExecutionContext ExecContext, UObject* InContext, FUtf8StringView DecoratedFunctionName)
	{
#if WITH_VERSE_VM_LAYOUT
		Verse::FAllocationContext Context = ExecContext.GetContext();

		Verse::FOpResult LoadResult = AutoRTFM::Open([&] {
			Verse::VUniqueString& Name = Verse::VUniqueString::New(Context, DecoratedFunctionName);
			return UVerseClass::LoadField(Context, InContext, Name);
		});
		checkSlow(LoadResult.IsReturn()); // Loading a field containing Verse function should never result in a runtime error.
		Function.SetTransactionallyIfClosed(Context, &LoadResult.Value.StaticCast<Verse::VFunction>());
#else
		Value = Verse::FLegacyFunction(InContext, FName(Verse::Names::Private::EncodeName(DecoratedFunctionName)));
#endif
	}

	FVerseFunction(verse::FExecutionContext ExecContext, FUtf8StringView VersePackageName, FUtf8StringView VerseScopePath, FUtf8StringView DecoratedFunctionName)
	{
#if WITH_VERSE_VM_LAYOUT
		Verse::FAllocationContext Context = ExecContext.GetContext();

		Verse::VFunction* LookupResult = AutoRTFM::Open([&] {
			Verse::VPackage* Package = Verse::GlobalProgram->LookupPackage(VersePackageName);
			// Function names are decorated twice: Once with the scope path they are defined in,
			// and once with the scope path of their base definition (usually these two are the same)
			return Package->LookupDefinition<Verse::VFunction>(Verse::Names::GetDecoratedName(VerseScopePath, DecoratedFunctionName).ToView());
		});
		if (LookupResult)
		{
			Function.SetTransactionallyIfClosed(Context, LookupResult);
		}
#else
		UClass* ModuleClass = AutoRTFM::Open([&] {
			Verse::VPackage* Package = Verse::GlobalProgram->LookupPackage(VersePackageName);
			return Package ? Cast<UClass>(Package->LookupDefinition(VerseScopePath).Follow().ExtractUObject()) : nullptr;
		});
		if (ModuleClass)
		{
			// <suspends> module functions omit the scope prefix in DecoratedFunctionName; prepend VerseScopePath so ResolveFunction can find them.
			FName UEFuncName;
			if (Verse::Names::GetScopePath(DecoratedFunctionName).IsEmpty())
			{
				const TUtf8StringBuilder<Verse::Names::DefaultNameLength> Qualified = Verse::Names::GetDecoratedName(VerseScopePath, DecoratedFunctionName);
				UEFuncName = FName(Verse::Names::Private::EncodeName(Qualified.ToView()));
			}
			else
			{
				UEFuncName = FName(Verse::Names::Private::EncodeName(DecoratedFunctionName));
			}
			Value = Verse::FLegacyFunction(ModuleClass->GetDefaultObject(), UEFuncName);
		}
#endif
	}

#if WITH_VERSE_VM_LAYOUT
	COREUOBJECT_API bool IsValid() const;
	COREUOBJECT_API UObject* GetUObject() const;
	FName GetUFunctionName() const { return UVerseFunction::GetUFunctionFName(*Function); }
	void AddReferencedObjects(FReferenceCollector& Collector) { Collector.AddReferencedVerseValue(Function); }
	COREUOBJECT_API bool CanBeCalledFromPredicts() const;

	// Verse functions are not generally comparable or hashable, but the framework currently hashes FVerseFunctions.
	friend uint32 GetTypeHash(const FVerseFunction& InFunction)
	{
		uint32 SelfHash = 0;
		if (Verse::VCell* SelfCell = InFunction.Function->Self.Get().ExtractCell())
		{
			SelfHash = GetTypeHash(SelfCell);
		}
		else if (UObject* SelfObject = InFunction.Function->Self.Get().ExtractUObject())
		{
			SelfHash = GetTypeHash(SelfObject);
		}
		else
		{
			VERSE_UNREACHABLE();
		}
		return HashCombine(SelfHash, GetTypeHash(InFunction.Function->Procedure.Get().ExtractCell()));
	}
#else
	Verse::FLegacyFunction& GetLegacyFunction() { return Value; }
	const Verse::FLegacyFunction& GetLegacyFunction() const { return Value; }

	bool IsValid() const { return Value.IsValid(); }
	UObject* GetUObject() const { return Value.GetUObject(); }
	FName GetFunctionName() const { return Value.GetFunctionName(); }
	FName GetUFunctionName() const { return Value.GetUFunctionName(); }
	bool CanBeCalledFromPredicts() const { return Value.CanBeCalledFromPredicts(); }
	void AddReferencedObjects(FReferenceCollector& Collector) { Value.AddReferencedObjects(Collector); }
	void InstanceSubobjects(const FVerseFunction* DefaultFunction, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph)
	{
		Value.InstanceSubobjects(DefaultFunction ? &DefaultFunction->Value : nullptr, Owner, InstanceGraph);
	}

	friend bool operator==(const FVerseFunction& Left, const FVerseFunction& Right) { return Left.Value == Right.Value; }
	friend uint32 GetTypeHash(const FVerseFunction& InFunction) { return GetTypeHash(InFunction.Value); }
#endif

	AUTORTFM_DISABLE Verse::VFunction* ResolveFunction(Verse::FAllocationContext Context) const
	{
#if WITH_VERSE_VM_LAYOUT
		return Function.Get();
#else
		Verse::VValue Resolved = FVerseFunctionProperty::ResolveFunction(Context, Value);
		return Resolved.DynamicCast<Verse::VFunction>();
#endif
	}

protected:
	template <typename ReturnType, typename... ParamTypes>
	AUTORTFM_OPEN TIfNoRuntimeError<ReturnType> Invoke(verse::FExecutionContext ExecContext, TArrayView<const FUtf8StringView> NamedArgs, ParamTypes... Args) const
	{
		Verse::FRunningContext Context = ExecContext.GetContext();

		Verse::FOpResult OpResult = InvokeInternal(Context, NamedArgs, {Verse::FNativeConverter::ToVValue(Context, Args)...});
		if (OpResult.IsReturn())
		{
			Verse::TFromVValue<ReturnType> ReturnValue;
			Verse::FOpResult ConvertResult = Verse::FNativeConverter::FromVValue(Context, OpResult.Value, ReturnValue);
			if (ConvertResult.IsReturn())
			{
				return ReturnValue.GetValue();
			}
		}
		return {};
	}

	template <typename ReturnType, typename... ParamTypes>
	AUTORTFM_OPEN EVerseNativeCallResult RefInvoke(verse::FExecutionContext ExecContext, ReturnType& OutResult, TArrayView<const FUtf8StringView> NamedArgs, ParamTypes... Args) const
	{
		Verse::FRunningContext Context = ExecContext.GetContext();

		Verse::FOpResult OpResult = InvokeInternal(Context, NamedArgs, {Verse::FNativeConverter::ToVValue(Context, Args)...});
		if (OpResult.IsReturn())
		{
			Verse::TFromVValue<ReturnType> Result;
			Verse::FOpResult ConvertResult = Verse::FNativeConverter::FromVValue(Context, OpResult.Value, Result);
			if (ConvertResult.IsReturn())
			{
				OutResult = Result.GetValue();
				return EVerseNativeCallResult::Valid;
			}
		}
		return EVerseNativeCallResult::Invalid;
	}

	template <typename... ParamTypes>
	AUTORTFM_OPEN void VoidInvoke(verse::FExecutionContext ExecContext, TArrayView<const FUtf8StringView> NamedArgs, ParamTypes... Args) const
	{
		Verse::FRunningContext Context = ExecContext.GetContext();

		InvokeInternal(Context, NamedArgs, {Verse::FNativeConverter::ToVValue(Context, Args)...});
	}

	template <typename... ParamTypes>
	AUTORTFM_OPEN FVerseTask TaskInvoke(verse::FExecutionContext ExecContext, TArrayView<const FUtf8StringView> NamedArgs, ParamTypes... Args) const
	{
		Verse::FRunningContext Context = ExecContext.GetContext();

		Verse::VFunction::Args ArgValues{Verse::FNativeConverter::ToVValue(Context, Args)...};
		Verse::VFunction::Args NamedArgValues;
		TArray<Verse::TWriteBarrier<Verse::VUniqueString>> ArgNames = MapNamedArgs(Context, NamedArgs, ArgValues, NamedArgValues);
		Verse::FOpResult OpResult{Verse::FOpResult::Error};
		Context.EnterVM([this, Context, &ArgValues, &ArgNames, &NamedArgValues, &OpResult] {
			Verse::VFunction* TargetFunction = ResolveFunction(Context);
			V_DIE_UNLESS(TargetFunction);
			OpResult = TargetFunction->Spawn(Context, ArgValues, ArgNames, NamedArgValues);
		});
		return FVerseTask(Context, OpResult.Value.DynamicCast<Verse::VTask>(), verse::FContentScopeGuard::GetActiveScope());
	}

	template <typename ReturnType, typename... ParamTypes>
	AUTORTFM_DISABLE TIfNoRuntimeError<TOptional<ReturnType>> DecidesInvokeOpen(verse::FExecutionContext ExecContext, FDecidesContext DecidesContext, TArrayView<const FUtf8StringView> NamedArgs, ParamTypes... Args) const
	{
		Verse::FRunningContext Context = ExecContext.GetContext();

		Verse::FOpResult OpResult = InvokeInternal(Context, NamedArgs, {Verse::FNativeConverter::ToVValue(Context, Args)...});
		if (OpResult.IsReturn())
		{
			Verse::TFromVValue<ReturnType> ReturnValue;
			Verse::FOpResult ConvertResult = Verse::FNativeConverter::FromVValue(Context, OpResult.Value, ReturnValue);
			if (ConvertResult.IsReturn())
			{
				return ReturnValue.GetValue();
			}
		}
		else if (OpResult.Kind == Verse::FOpResult::Fail)
		{
			return TOptional<ReturnType>{};
		}

		return {};
	}

	template <typename ReturnType, typename... ParamTypes>
	AUTORTFM_OPEN TIfNoRuntimeError<TOptional<ReturnType>> DecidesInvoke(verse::FExecutionContext ExecContext, FDecidesContext DecidesContext, TArrayView<const FUtf8StringView> NamedArgs, ParamTypes... Args) const
	{
		return DecidesInvokeOpen<ReturnType, ParamTypes...>(ExecContext, DecidesContext, NamedArgs, Args...);
	}

private:
	AUTORTFM_DISABLE static TArray<Verse::TWriteBarrier<Verse::VUniqueString>> MapNamedArgs(Verse::FRunningContext Context, TArrayView<const FUtf8StringView> NamedArgs, Verse::VFunction::Args& ArgValues, Verse::VFunction::Args& NamedArgValues)
	{
		NamedArgValues.Reserve(NamedArgs.Num());
		int32 PositionalArgs = ArgValues.Num() - NamedArgs.Num();
		for (int32 I = PositionalArgs; I < ArgValues.Num(); I++)
		{
			// Named arguments are passed in as `TOptional`s, which get converted to `VOptions`.
			// We then unwrap them, as the bytecode function expects the inner value or an uninit VValue.
			if (Verse::VOption* Optional = ArgValues[I].DynamicCast<Verse::VOption>())
			{
				NamedArgValues.Push(Optional->GetValue());
			}
			else
			{
				NamedArgValues.Push(Verse::VValue());
			}
		}
		ArgValues.SetNum(PositionalArgs);
		TArray<Verse::TWriteBarrier<Verse::VUniqueString>> ArgNames;
		ArgNames.Reserve(NamedArgs.Num());
		for (FUtf8StringView Name : NamedArgs)
		{
			ArgNames.Push(Verse::TWriteBarrier(Context, Verse::VUniqueString::New(Context, Name)));
		}
		return ArgNames;
	}

	AUTORTFM_DISABLE Verse::FOpResult InvokeInternal(Verse::FRunningContext Context, TArrayView<const FUtf8StringView> NamedArgs, Verse::VFunction::Args ArgValues) const
	{
		Verse::VFunction::Args NamedArgValues;
		TArray<Verse::TWriteBarrier<Verse::VUniqueString>> ArgNames = MapNamedArgs(Context, NamedArgs, ArgValues, NamedArgValues);
		Verse::FOpResult OpResult{Verse::FOpResult::Error};
		Context.EnterVM([this, Context, &ArgValues, &ArgNames, &NamedArgValues, &OpResult] {
			Verse::VFunction* TargetFunction = ResolveFunction(Context);
			V_DIE_UNLESS(TargetFunction);
			OpResult = TargetFunction->Invoke(Context, ArgValues, ArgNames, NamedArgValues);
		});
		return OpResult;
	}
};

#if !WITH_VERSE_VM_LAYOUT
static_assert(sizeof(FVerseFunction) == sizeof(Verse::FLegacyFunction));
static_assert(alignof(FVerseFunction) == alignof(Verse::FLegacyFunction));
#endif
#endif // WITH_VERSE_BPVM

// Needs to be declared to support compilation by VC in non-standards-compliant mode.
// See https://docs.microsoft.com/en-us/cpp/build/reference/permissive-standards-conformance
uint32 GetTypeHash(const FVerseFunction&);

// A Verse function with a specific function type.
//
// VNI instantiates this based on the function's type, but calls it according to its signature.
// This distinction is observable for functions that accept a single tuple parameter,
// so `TVerseFunction` is callable in both ways.
template <typename FunctionType>
struct TVerseFunction;

#if !WITH_VERSE_BPVM
enum class ECallWithNamedParams
{
	UnsafeDoNotUse
}; // To signal that `CallWithNamedParams` is not for use outside of VNI generated code
#endif

template <typename ReturnType, typename... ParamTypes>
struct TVerseFunction<ReturnType(ParamTypes...)> final : public FVerseFunction
{
	using FVerseFunction::FVerseFunction;

	TVerseFunction(const FVerseFunction& Copyee)
		: FVerseFunction(Copyee) {}

	template <typename... ArgTypes>
	TIfNoRuntimeError<ReturnType> operator()(verse::FExecutionContext ExecContext, ArgTypes&&... Args) const
	{
		return Invoke<ReturnType, ParamTypes...>(ExecContext, {}, ::Forward<ArgTypes>(Args)...);
	}

	template <typename... ArgTypes>
	TIfNoRuntimeError<ReturnType> operator()(verse::FExecutionContext ExecContext, const Verse::TNativeTuple<ArgTypes...>& Args) const
	{
		return Apply(ExecContext, {}, Args, std::index_sequence_for<ArgTypes...>{});
	}

#if !WITH_VERSE_BPVM
	template <typename... ArgTypes>
	TIfNoRuntimeError<ReturnType> CallWithNamedParams(verse::FExecutionContext ExecContext, ECallWithNamedParams, TArrayView<const FUtf8StringView> NamedArgs, ArgTypes&&... Args) const
	{
		return Invoke<ReturnType, ParamTypes...>(ExecContext, NamedArgs, ::Forward<ArgTypes>(Args)...);
	}
#endif

private:
	template <typename ArgsType, size_t... ArgIndices>
	TIfNoRuntimeError<ReturnType> Apply(verse::FExecutionContext ExecContext, TArrayView<const FUtf8StringView> NamedArgs, const ArgsType& Args, std::index_sequence<ArgIndices...>) const
	{
		return Invoke<ReturnType, ParamTypes...>(ExecContext, NamedArgs, Args.template Get<ArgIndices>()...);
	}
};

// Specialize TVerseFunction for incomplete return types
// TVerseFunctions returning EVerseNativeCallResult take the actual return value by reference in the second argument
template <typename ReturnType, typename... ParamTypes>
struct TVerseFunction<EVerseNativeCallResult(ReturnType&, ParamTypes...)> final : public FVerseFunction
{
	using FVerseFunction::FVerseFunction;

	TVerseFunction(const FVerseFunction& Copyee)
		: FVerseFunction(Copyee) {}

	template <typename... ArgTypes>
	EVerseNativeCallResult operator()(verse::FExecutionContext ExecContext, ReturnType& Result, ArgTypes&&... Args) const
	{
		return RefInvoke<ReturnType, ParamTypes...>(ExecContext, Result, {}, ::Forward<ArgTypes>(Args)...);
	}

	template <typename... ArgTypes>
	EVerseNativeCallResult operator()(verse::FExecutionContext ExecContext, ReturnType& Result, const Verse::TNativeTuple<ArgTypes...>& Args) const
	{
		return Apply(ExecContext, Result, {}, Args, std::index_sequence_for<ArgTypes...>{});
	}

#if !WITH_VERSE_BPVM
	template <typename... ArgTypes>
	EVerseNativeCallResult CallWithNamedParams(verse::FExecutionContext ExecContext, ECallWithNamedParams, ReturnType& Result, TArrayView<const FUtf8StringView> NamedArgs, ArgTypes&&... Args) const
	{
		return RefInvoke<ReturnType, ParamTypes...>(ExecContext, Result, NamedArgs, ::Forward<ArgTypes>(Args)...);
	}
#endif

private:
	template <typename ArgsType, size_t... ArgIndices>
	EVerseNativeCallResult Apply(verse::FExecutionContext ExecContext, ReturnType& Result, TArrayView<const FUtf8StringView> NamedArgs, const ArgsType& Args, std::index_sequence<ArgIndices...>) const
	{
		return RefInvoke<ReturnType, ParamTypes...>(ExecContext, Result, NamedArgs, Args.template Get<ArgIndices>()...);
	}
};

// Specialize TVerseFunction for void return types to work around the asymmetry of returning from a void function.
template <typename... ParamTypes>
struct TVerseFunction<void(ParamTypes...)> final : public FVerseFunction
{
	using FVerseFunction::FVerseFunction;

	TVerseFunction(EDefaultConstructVerseFunction)
		: FVerseFunction(EDefaultConstructVerseFunction::UnsafeDoNotUse)
	{
	}

	TVerseFunction(const FVerseFunction& Copyee)
		: FVerseFunction(Copyee) {}

	template <typename... ArgTypes>
	void operator()(verse::FExecutionContext ExecContext, ArgTypes&&... Args) const
	{
		VoidInvoke<ParamTypes...>(ExecContext, {}, ::Forward<ArgTypes>(Args)...);
	}

	template <typename... ArgTypes>
	void operator()(verse::FExecutionContext ExecContext, const Verse::TNativeTuple<ArgTypes...>& Args) const
	{
		Apply(ExecContext, {}, Args, std::index_sequence_for<ArgTypes...>{});
	}

#if !WITH_VERSE_BPVM
	template <typename... ArgTypes>
	void CallWithNamedParams(verse::FExecutionContext ExecContext, ECallWithNamedParams, TArrayView<const FUtf8StringView> NamedArgs, ArgTypes&&... Args) const
	{
		VoidInvoke<ParamTypes...>(ExecContext, NamedArgs, ::Forward<ArgTypes>(Args)...);
	}
#endif

private:
	template <typename ArgsType, size_t... ArgIndices>
	void Apply(verse::FExecutionContext ExecContext, TArrayView<const FUtf8StringView> NamedArgs, const ArgsType& Args, std::index_sequence<ArgIndices...>) const
	{
		VoidInvoke<ParamTypes...>(ExecContext, NamedArgs, Args.template Get<ArgIndices>()...);
	}
};

// Helper struct for sharing code between equivalent TVerseFunction specializations
template <typename ReturnType, typename... ParamTypes>
struct TVerseDecidesFunctionBase : public FVerseFunction
{
	using FVerseFunction::FVerseFunction;

	TVerseDecidesFunctionBase(const FVerseFunction& Copyee)
		: FVerseFunction(Copyee) {}

	template <typename... ArgTypes>
	TIfNoRuntimeError<TOptional<ReturnType>> operator()(verse::FExecutionContext ExecContext, FDecidesContext DecidesContext, ArgTypes&&... Args) const
	{
		return DecidesInvoke<ReturnType, ParamTypes...>(ExecContext, DecidesContext, {}, ::Forward<ArgTypes>(Args)...);
	}

	template <typename... ArgTypes>
	TIfNoRuntimeError<TOptional<ReturnType>> operator()(verse::FExecutionContext ExecContext, FDecidesContext DecidesContext, const Verse::TNativeTuple<ArgTypes...>& Args) const
	{
		return Apply(ExecContext, DecidesContext, {}, Args, std::index_sequence_for<ArgTypes...>{});
	}

#if !WITH_VERSE_BPVM
	template <typename... ArgTypes>
	TIfNoRuntimeError<TOptional<ReturnType>> CallWithNamedParams(verse::FExecutionContext ExecContext, ECallWithNamedParams, FDecidesContext DecidesContext, TArrayView<const FUtf8StringView> NamedArgs, ArgTypes&&... Args) const
	{
		return DecidesInvoke<ReturnType, ParamTypes...>(ExecContext, DecidesContext, NamedArgs, ::Forward<ArgTypes>(Args)...);
	}
#endif

	template <typename... ArgTypes>
	TIfNoRuntimeError<TOptional<ReturnType>> TransactThenInvoke(verse::FExecutionContext ExecContext, ArgTypes&&... Args) const
	{
		TIfNoRuntimeError<TOptional<ReturnType>> Result{TOptional<ReturnType>{}};

#if WITH_VERSE_BPVM
		AutoRTFM::Transact([&] {
			Result = DecidesInvoke<ReturnType, ParamTypes...>(ExecContext, FDecidesContext(FDecidesContext::EDefaultContruct::UnsafeDoNotUse), {}, ::Forward<ArgTypes>(Args)...);
		});
#else
		Verse::FRunningContext Context = Verse::FRunningContextPromise();
		Context.TransactThenEnterVM([&] {
			Result = DecidesInvokeOpen<ReturnType, ParamTypes...>(ExecContext, FDecidesContext(FDecidesContext::EDefaultContruct::UnsafeDoNotUse), {}, Args...);
		});
#endif

		return Result;
	}

protected:
	template <typename ArgsType, size_t... ArgIndices>
	TIfNoRuntimeError<TOptional<ReturnType>> Apply(verse::FExecutionContext ExecContext, FDecidesContext DecidesContext, TArrayView<const FUtf8StringView> NamedArgs, const ArgsType& Args, std::index_sequence<ArgIndices...>) const
	{
		return DecidesInvoke<ReturnType, ParamTypes...>(ExecContext, DecidesContext, NamedArgs, Args.template Get<ArgIndices>()...);
	}

	TVerseDecidesFunctionBase() = default;
};

// Specialize TVerseFunction for generic decides functions
template <typename ReturnType, typename... ParamTypes>
struct TVerseFunction<ReturnType(FDecidesContext, ParamTypes...)> final : public TVerseDecidesFunctionBase<ReturnType, ParamTypes...>
{
	using TVerseDecidesFunctionBase<ReturnType, ParamTypes...>::TVerseDecidesFunctionBase;

	TVerseFunction(const FVerseFunction& Copyee)
		: TVerseDecidesFunctionBase<ReturnType, ParamTypes...>(Copyee) {}
};

// Specialize TVerseFunction for decides functions that return void
template <typename... ParamTypes>
struct TVerseFunction<void(FDecidesContext, ParamTypes...)> final : public TVerseDecidesFunctionBase<EVerseTrue, ParamTypes...>
{
	using TVerseDecidesFunctionBase<EVerseTrue, ParamTypes...>::TVerseDecidesFunctionBase;

	TVerseFunction(const FVerseFunction& Copyee)
		: TVerseDecidesFunctionBase<EVerseTrue, ParamTypes...>(Copyee) {}
};

// Specialize TVerseFunction for coroutines - implementation in VerseTask.h
template <typename ReturnType, typename... ParamTypes>
struct TVerseFunction<FVerseResult(TVerseCall<ReturnType>, ParamTypes...)> final : public FVerseFunction
{
	using FVerseFunction::FVerseFunction;

	TVerseFunction(const FVerseFunction& Copyee)
		: FVerseFunction(Copyee) {}

	template <typename... ArgTypes>
	FVerseTask operator()(verse::FExecutionContext ExecContext, ArgTypes&&... Args) const;

	template <typename... ArgTypes>
	FVerseTask operator()(verse::FExecutionContext ExecContext, const Verse::TNativeTuple<ArgTypes...>& Args) const;

#if !WITH_VERSE_BPVM
	template <typename... ArgTypes>
	FVerseTask CallWithNamedParams(verse::FExecutionContext ExecContext, ECallWithNamedParams, TArrayView<const FUtf8StringView> NamedArgs, ArgTypes&&... Args) const;
#endif
};

#if !WITH_VERSE_BPVM
template <typename ReturnType, typename... ParamTypes>
struct Verse::TFromVValue<TVerseFunction<ReturnType(ParamTypes...)>>
{
	TVerseFunction<ReturnType(ParamTypes...)> Value{EDefaultConstructVerseFunction::UnsafeDoNotUse};
	const TVerseFunction<ReturnType(ParamTypes...)>& GetValue() { return Value; }
};

inline Verse::VValue Verse::FNativeConverter::ToVValue(FAllocationContext Context, const FVerseFunction& Function)
{
#if WITH_VERSE_VM_LAYOUT
	return *Function.Function;
#else
	return FVerseFunctionProperty::ResolveFunction(Context, Function.Value);
#endif
}

template <typename ReturnType, typename... ParamTypes>
inline Verse::FOpResult Verse::FNativeConverter::FromVValue(FAllocationContext Context, const VValue Value, Verse::TFromVValue<TVerseFunction<ReturnType(ParamTypes...)>>& OutNative)
{
#if WITH_VERSE_VM_LAYOUT
	OutNative.Value.Function.Set(Context, Value.StaticCast<VFunction>());
	return {FOpResult::Return};
#else
	if (!FVerseFunctionProperty::FromFunction(Context, Value, OutNative.Value.Value))
	{
		Context.RaiseVerseRuntimeError(ERuntimeDiagnostic::ErrRuntime_GeneratedNativeInternal, FText::FromString("Cannot convert this function to a legacy function."));
		return {FOpResult::Error};
	}
	return {FOpResult::Return};
#endif
}

template <typename ReturnType, typename... ParamTypes>
template <typename... ArgTypes>
FVerseTask TVerseFunction<FVerseResult(TVerseCall<ReturnType>, ParamTypes...)>::operator()(verse::FExecutionContext ExecContext, ArgTypes&&... Args) const
{
	return TaskInvoke<ParamTypes...>(ExecContext, {}, ::Forward<ArgTypes>(Args)...);
}

template <typename ReturnType, typename... ParamTypes>
template <typename... ArgTypes>
FVerseTask TVerseFunction<FVerseResult(TVerseCall<ReturnType>, ParamTypes...)>::CallWithNamedParams(verse::FExecutionContext ExecContext, ECallWithNamedParams, TArrayView<const FUtf8StringView> NamedArgs, ArgTypes&&... Args) const
{
	return TaskInvoke<ParamTypes...>(ExecContext, NamedArgs, ::Forward<ArgTypes>(Args)...);
}
#endif
