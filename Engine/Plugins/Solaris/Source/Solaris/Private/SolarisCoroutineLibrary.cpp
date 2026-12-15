// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "SolarisCoroutineLibrary.h"
#include "SolarisCoreDelegates.h"
#include "VerseVM/VVMContentScope.h"
#include "VerseVM/VVMExecutionContext.h"
#include "VerseVM/VVMVerseClass.h"
#include "Internationalization/Text.h"
#include "AutoRTFM.h"
#include "Templates/UnrealTemplate.h"
#include "BPVerseInteropBindingRules.h"
#include "VerseVM/VVMRuntimeError.h"

#if WITH_VERSE_BPVM
#include "VerseTask.h"
#include "VerseTaskGroup.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(SolarisCoroutineLibrary)

UObject* USolarisCoroutineLibrary::TaskMake(UClass* Type, UObject* Caller, int64 CallerResumeState, int64 CallerCancelState)
{
	UObject* Result = nullptr;

#if WITH_VERSE_BPVM
	// A class without the entry thunk (loaded rather than generated, or not a dialect class) arrives with no guard pushed.
	const TSharedRef<verse::FContentScope>& ContentScope = Verse::FallbackContentScope::GetActiveOrFallbackScope();

	if (ContentScope->ShouldExecuteCodeWithThisScope())
	{
		if (verse::task_group* TaskGroup = ContentScope->GetTaskGroup(); ensure(TaskGroup))
		{
			Result = TaskGroup->TaskMake(
				ContentScope,
				Type,
				Caller ? CastChecked<verse::task>(Caller) : nullptr,
				IntCastChecked<int32>(CallerResumeState),
				IntCastChecked<int32>(CallerCancelState));

			// TaskMake should only return null if it's raised a runtime exception.
			ensure(Result || !ContentScope->ShouldExecuteCodeWithThisScope());
		}
	}
#endif // WITH_VERSE_BPVM

	return Result;
}

UObject* USolarisCoroutineLibrary::TaskMakeLatent(UFunction* Function, FName WorldContextParameter, UObject* Caller, int64 CallerResumeState, int64 CallerCancelState)
{
#if WITH_VERSE_BPVM
	UClass* LatentTaskClass = Verse::FBPVerseRuntimeDelegates::GetLatentCallTaskClass.IsBound() ? Verse::FBPVerseRuntimeDelegates::GetLatentCallTaskClass.Execute() : nullptr;
	if (!Function || !LatentTaskClass || !Verse::FBPVerseRuntimeDelegates::InitializeLatentCallTask.IsBound() || !Verse::BPVerseInterop::IsLatentFunction(*Function))
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, TEXT("Could not make the latent call task for `%s`."), *GetNameSafe(Function));
		return nullptr;
	}
	UObject* Task = TaskMake(LatentTaskClass, Caller, CallerResumeState, CallerCancelState);
	if (Task)
	{
		Verse::FBPVerseRuntimeDelegates::InitializeLatentCallTask.Execute(Task, *Function, WorldContextParameter);
	}
	return Task;
#else
	return nullptr;
#endif // WITH_VERSE_BPVM
}

DEFINE_FUNCTION(USolarisCoroutineLibrary::execTaskMakeLatent)
{
	P_GET_OBJECT(UFunction, Function);
	P_GET_PROPERTY(FNameProperty, WorldContextParameter);
	P_GET_OBJECT(UObject, Caller);
	P_GET_PROPERTY(FInt64Property, CallerResumeState);
	P_GET_PROPERTY(FInt64Property, CallerCancelState);

#if WITH_VERSE_BPVM
	UObject* Task = Function ? TaskMakeLatent(Function, WorldContextParameter, Caller, CallerResumeState, CallerCancelState) : nullptr;

	// Steps the next input through zeroed scratch of the parameter's type (raw storage for the receiver) into the
	// task's parameter block. Without a task the value is dropped, so the rest of the bytecode is still consumed.
	auto StepInput = [&Stack](const FProperty* Parameter, void* Destination)
	{
		const int32 Size = FMath::Max(Parameter ? Parameter->GetSize() : 0, 16);
		void* Scratch = FMemory::Malloc(Size, FMath::Max(Parameter ? Parameter->GetMinAlignment() : 0, 16));
		FMemory::Memzero(Scratch, Size);
		if (Parameter)
		{
			Parameter->InitializeValue(Scratch);
		}
		Stack.MostRecentPropertyAddress = nullptr;
		Stack.MostRecentPropertyContainer = nullptr;
		Stack.Step(Stack.Object, Scratch);
		if (Destination)
		{
			if (const FBoolProperty* Bool = CastField<FBoolProperty>(Parameter))
			{
				// Through zeroed scratch rather than in place, so that a bool written with another bool's mask still reads true.
				bool bValue = false;
				for (int32 Index = 0; Index < Size; ++Index)
				{
					bValue |= static_cast<const uint8*>(Scratch)[Index] != 0;
				}
				Bool->SetPropertyValue(Destination, bValue);
			}
			else if (Parameter)
			{
				Parameter->CopyCompleteValue(Destination, Scratch);
			}
		}
		if (Parameter)
		{
			Parameter->DestroyValue(Scratch);
		}
		return Scratch;
	};

	// The receiver, then every Verse-visible input, as the code generator passes them (EmitLatentReflectedInvocation).
	// The world context parameter is recognized by the name the generator passed, not by its `WorldContext` metadata:
	// cooked builds have no metadata, and consuming one input too many would read past the call's arguments.
	if (Function)
	{
		if (!Function->HasAnyFunctionFlags(FUNC_Static))
		{
			void* Scratch = StepInput(nullptr, nullptr);
			if (Task && Verse::FBPVerseRuntimeDelegates::SetLatentCallTaskReceiver.IsBound())
			{
				Verse::FBPVerseRuntimeDelegates::SetLatentCallTaskReceiver.Execute(Task, *static_cast<UObject**>(Scratch));
			}
			FMemory::Free(Scratch);
		}
		for (TFieldIterator<FProperty> ParamIt(Function, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
		{
			const FProperty* Parameter = *ParamIt;
			// The world context comes by name: it is metadata, which cooked builds strip; the latent info is known by its type.
			if (!Parameter->HasAnyPropertyFlags(CPF_ReturnParm)
				&& Verse::BPVerseInterop::IsInputParameter(Parameter)
				&& (WorldContextParameter.IsNone() || Parameter->GetFName() != WorldContextParameter)
				&& Verse::BPVerseInterop::GetHiddenParameter(*Function, *Parameter) != Verse::BPVerseInterop::EHiddenParameter::LatentInfo)
			{
				void* ParamDst = (Task && Verse::FBPVerseRuntimeDelegates::FindLatentCallTaskParameter.IsBound())
					? Verse::FBPVerseRuntimeDelegates::FindLatentCallTaskParameter.Execute(Task, Parameter->GetFName(), nullptr)
					: nullptr;
				FMemory::Free(StepInput(Parameter, ParamDst));
			}
		}
	}
	P_FINISH;
	*(UObject**)RESULT_PARAM = Task;
#else
	P_FINISH;
	*(UObject**)RESULT_PARAM = nullptr;
#endif // WITH_VERSE_BPVM
}

DEFINE_FUNCTION(USolarisCoroutineLibrary::execTaskGetLatentResult)
{
	P_GET_OBJECT(UObject, Task);
	P_GET_PROPERTY(FNameProperty, ResultName);
	P_FINISH;

	const FProperty* ResultProperty = nullptr;
	void* ResultAddress = nullptr;
#if WITH_VERSE_BPVM
	if (Task && Verse::FBPVerseRuntimeDelegates::FindLatentCallTaskParameter.IsBound())
	{
		ResultAddress = Verse::FBPVerseRuntimeDelegates::FindLatentCallTaskParameter.Execute(Task, ResultName, &ResultProperty);
	}
#endif // WITH_VERSE_BPVM
	if (ResultAddress == nullptr)
	{
#define LOCTEXT_NAMESPACE "ScriptCore"
		FBlueprintExceptionInfo ExceptionInfo(EBlueprintExceptionType::AbortExecution, FText::Format(LOCTEXT("MissingLatentResult", "Attempted to read the missing latent call result '{0}'."), FText::FromName(ResultName)));
		FBlueprintCoreDelegates::ThrowScriptException(Task, Stack, ExceptionInfo);
#undef LOCTEXT_NAMESPACE
		Stack.MostRecentProperty = nullptr;
		Stack.MostRecentPropertyAddress = nullptr;
		Stack.MostRecentPropertyContainer = nullptr;
		return;
	}
	// Addressable like a variable (the float32 conversion requires it): the parameter in the task's parameter block,
	// which lives as long as the task.
	Stack.MostRecentProperty = const_cast<FProperty*>(ResultProperty);
	Stack.MostRecentPropertyAddress = static_cast<uint8*>(ResultAddress);
	Stack.MostRecentPropertyContainer = static_cast<uint8*>(ResultAddress) - ResultProperty->GetOffset_ForUFunction();
	if (RESULT_PARAM)
	{
		ResultProperty->CopyCompleteValueToScriptVM(RESULT_PARAM, Stack.MostRecentPropertyAddress);
	}
}

void USolarisCoroutineLibrary::TaskComplete(UObject* InTask)
{
#if WITH_VERSE_BPVM
	if (InTask)
	{
		verse::task* Task = CastChecked<verse::task>(InTask);
		Task->PhaseToComplete();
		Task->CancelSubtasks();
		Task->Free();
	}
#endif // WITH_VERSE_BPVM
}

void USolarisCoroutineLibrary::TaskCancel(UObject* Task)
{
#if WITH_VERSE_BPVM
	if (Task)
	{
		CastChecked<verse::task>(Task)->Cancel();
	}
#endif // WITH_VERSE_BPVM
}

int64 USolarisCoroutineLibrary::TaskGetState(UObject* Task)
{
#if WITH_VERSE_BPVM
	return CastChecked<verse::task>(Task)->_State;
#else
	return 0;
#endif // WITH_VERSE_BPVM
}

DEFINE_FUNCTION(USolarisCoroutineLibrary::execTaskGetReturnProperty)
{
#if WITH_VERSE_BPVM
	P_GET_OBJECT(verse::task, Task);
	P_FINISH;

	FProperty* ReturnProperty = (FProperty*)((UFunction*)Task->GetClass())->GetReturnProperty();
	Stack.MostRecentProperty = ReturnProperty;

	if (ReturnProperty == nullptr || !Task->IsA((UClass*)ReturnProperty->InternalGetOwnerAsUObjectUnsafe()))
	{
#define LOCTEXT_NAMESPACE "ScriptCore"
		FBlueprintExceptionInfo ExceptionInfo(EBlueprintExceptionType::AbortExecution, FText::Format(LOCTEXT("MissingProperty", "Attempted to access missing property '{0}'. If this is a packaged/cooked build, are you attempting to use an editor-only property?"), FText::FromString(GetNameSafe(ReturnProperty))));
		FBlueprintCoreDelegates::ThrowScriptException(Task, Stack, ExceptionInfo);
#undef LOCTEXT_NAMESPACE

		Stack.MostRecentPropertyAddress = nullptr;
		Stack.MostRecentPropertyContainer = nullptr;
	}
	else
	{
		Stack.MostRecentPropertyAddress = ReturnProperty->ContainerPtrToValuePtr<uint8>(Task);
		Stack.MostRecentPropertyContainer = (uint8*)Task;

		if (RESULT_PARAM)
		{
			ReturnProperty->CopyCompleteValueToScriptVM(RESULT_PARAM, Stack.MostRecentPropertyAddress);
		}
	}
#endif // WITH_VERSE_BPVM
}

