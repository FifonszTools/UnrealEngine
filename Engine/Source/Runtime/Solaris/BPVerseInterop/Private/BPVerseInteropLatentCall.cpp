// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BPVerseInteropLatentCall.h"

#include "BPVerseInteropBindingRules.h"
#include "UObject/Class.h"
#include "UObject/GarbageCollection.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "IBPVerseEngineHooks.h"
#include "VerseVM/VVMRuntimeError.h"

namespace Verse::BPVerseInterop
{

const FName FLatentCall::CompletedFunctionName("OnLatentActionCompleted");

void FLatentCall::Initialize(UFunction& InFunction, FName InWorldContextParameterName)
{
	if (!ensure(Function == nullptr && Parms == nullptr))
	{
		return;
	}
	Function = &InFunction;
	WorldContextParameterName = InWorldContextParameterName;
	const int32 Size = FMath::Max<int32>(InFunction.ParmsSize, 1);
	Parms = static_cast<uint8*>(FMemory::Malloc(Size, 16));
	FMemory::Memzero(Parms, Size);
	for (TFieldIterator<FProperty> ParamIt(&InFunction, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
	{
		ParamIt->InitializeValue_InContainer(Parms);
	}
}

void* FLatentCall::FindParameter(FName Name, const FProperty** OutParameter) const
{
	const FProperty* Parameter = (Function && Parms) ? Function->FindPropertyByName(Name) : nullptr;
	if (OutParameter)
	{
		*OutParameter = Parameter;
	}
	return Parameter ? Parameter->ContainerPtrToValuePtr<void>(Parms) : nullptr;
}

FLatentCall::EStartResult FLatentCall::Start(UObject& CallbackTargetObject, ILatentCallWaiter& Waiter, UObject* ScopeContext)
{
	bCalled = true;

#if WITH_ENGINE
	if (Function == nullptr || Parms == nullptr)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, TEXT("The latent call task `%s` has no latent function."), *CallbackTargetObject.GetName());
		return EStartResult::Completed;
	}

	const bool bIsInstanceMethod = !Function->HasAnyFunctionFlags(FUNC_Static);
	if (bIsInstanceMethod && Receiver == nullptr)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, TEXT("Called the latent function `%s` on a null object."), *Function->GetName());
		return EStartResult::Completed;
	}

	// The world context: the scope's instantiation outer (an actor under the BPVerse per-actor scopes), what a
	// synchronous reflected call passes. The action is registered in the world the function finds from it, or from the
	// receiver of an instance method without a world context. The parameter is found by the name the Verse compiler
	// recorded (the `WorldContext` metadata is editor-only), as results are (FindParameter).
	const FObjectPropertyBase* WorldContextParameter = WorldContextParameterName.IsNone()
		? nullptr
		: CastField<FObjectPropertyBase>(Function->FindPropertyByName(WorldContextParameterName));
	if (!WorldContextParameterName.IsNone() && WorldContextParameter == nullptr)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, TEXT("The latent function `%s` has no object parameter `%s` to take the world context."), *Function->GetName(), *WorldContextParameterName.ToString());
		return EStartResult::Completed;
	}

	IBPVerseEngineHooks& EngineHooks = IBPVerseEngineHooks::Get();
	UObject* WorldSource = (WorldContextParameter || !bIsInstanceMethod) ? ScopeContext : Receiver.Get();
	UObject* WorldPtr = WorldSource ? EngineHooks.GetWorldFromContextObject(WorldSource) : nullptr;
	if (WorldPtr == nullptr)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, TEXT("The latent function `%s` was called with no world to run in."), *Function->GetName());
		return EStartResult::Completed;
	}

	World = WorldPtr;
	CallbackTarget = &CallbackTargetObject;

	if (WorldContextParameter)
	{
		WorldContextParameter->SetObjectPropertyValue_InContainer(Parms, ScopeContext);
	}

	static int32 NextUUID = 0;
	UUID = (++NextUUID > 0) ? NextUUID : (NextUUID = 1); // Never INDEX_NONE (FLatentActionInfo's "no node").
	if (const FStructProperty* LatentInfoParameter = FindLatentInfoParameter(*Function))
	{
		EngineHooks.WriteLatentActionInfo(LatentInfoParameter->ContainerPtrToValuePtr<void>(Parms), /*Linkage*/ 0, UUID, *CompletedFunctionName.ToString(), &CallbackTargetObject);
	}

	// Pending across the call, so that freeing the waiter from inside it removes whatever got registered.
	bPending = true;
	Waiter.OnLatentCallPending();

	UObject* Target = bIsInstanceMethod ? Receiver.Get() : Function->GetOuterUClass()->GetDefaultObject();
	// As the synchronous reflected call: a non-final method dispatches by name, reaching a Blueprint or Verse override,
	// which has the overridden function's parameter layout.
	UFunction* Callee = (bIsInstanceMethod && !Function->HasAnyFunctionFlags(FUNC_Final)) ? Target->FindFunctionChecked(Function->GetFName()) : Function.Get();
	Target->ProcessEvent(Callee, Parms);

	// The call may have ended the wait (a runtime error terminating the waiter's scope frees it).
	if (!Waiter.IsWaitingForLatentCall() || !bPending)
	{
		return EStartResult::Completed;
	}
	if (EngineHooks.GetNumLatentActionsForObject(WorldPtr, &CallbackTargetObject) > 0)
	{
		return EStartResult::Pending;
	}

	// No action was registered (the function returned early): done at once, results as the call left them.
	bPending = false;
#endif // WITH_ENGINE
	return EStartResult::Completed;
}

void FLatentCall::OnCompleted(ILatentCallWaiter& Waiter)
{
	// Stale calls: the waiter already completed, was cancelled, or never waited.
	if (!Waiter.IsWaitingForLatentCall() || !bPending)
	{
		return;
	}
	// The completing action is already off the manager; the outputs it wrote are in the parameter block.
	bPending = false;
	Waiter.CompleteLatentCall();
}

void FLatentCall::RemovePendingAction()
{
#if WITH_ENGINE
	if (bPending)
	{
		bPending = false;
		if (UObject* WorldPtr = World.Get())
		{
			// Only queued: the manager drops the action at the start of its next pass. Until then it may still run
			// (when the cancel came from another action's callback in the same pass) and write an output into the
			// parameter block, which lives until FreeParameters.
			IBPVerseEngineHooks::Get().RemoveLatentActionsForObject(WorldPtr, CallbackTarget);
		}
	}
#endif
}

void FLatentCall::AddReferencedObjects(FReferenceCollector& Collector, const UObject* Referencer)
{
	Collector.AddReferencedObject(Function, Referencer);
	Collector.AddReferencedObject(Receiver, Referencer);
	if (Function && Parms)
	{
		Collector.AddPropertyReferences(Function, Parms, Referencer);
	}
}

void FLatentCall::FreeParameters()
{
	if (Parms)
	{
		// At exit the native function may already be gone; leak the parameters' contents rather than touch it.
		if (Function && !GExitPurge)
		{
			for (TFieldIterator<FProperty> ParamIt(Function, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
			{
				ParamIt->DestroyValue_InContainer(Parms);
			}
		}
		FMemory::Free(Parms);
		Parms = nullptr;
	}
}

} // namespace Verse::BPVerseInterop
