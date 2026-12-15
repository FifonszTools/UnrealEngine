// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class FProperty;
class FReferenceCollector;
class UFunction;
class UObject;

namespace Verse::BPVerseInterop
{
	/**
	 * What a latent call resumes: the Verse caller waiting for the call, as the backend represents it (on the Blueprint
	 * VM backend, the latent call task, ULatentCallTask, a verse::task).
	 */
	class ILatentCallWaiter
	{
	public:
		virtual ~ILatentCallWaiter() = default;

		/** Whether the waiter still waits for the call: false once it was cancelled or freed, after which a completion is stale. */
		virtual bool IsWaitingForLatentCall() const = 0;

		/**
		 * The call's action is pending and the function is about to be called. The waiter arranges for
		 * FLatentCall::RemovePendingAction to run when it is freed (cancelled, terminated, completed), from inside the
		 * call too, so an action registered for a waiter that is gone is removed.
		 */
		virtual void OnLatentCallPending() = 0;

		/** The action completed; the outputs it wrote are in the parameter block. Not called for a stale completion. */
		virtual void CompleteLatentCall() = 0;
	};

	/**
	 * One call of a Blueprint latent function (IsLatentFunction) from Verse, made as a Blueprint latent node makes it:
	 * the function's parameter block with the hidden parameters filled, an FLatentActionInfo naming a callback target's
	 * UFunction (CompletedFunctionName, where a node names its graph's resume point), and the action the
	 * function registers on the world's latent action manager. The latent action manager calls the callback target's
	 * CompletedFunctionName when the action completes; that UFunction calls OnCompleted, which hands the completion to
	 * the waiter. The backend supplies the callback target (a UObject, as FLatentActionInfo requires; on the Blueprint VM
	 * backend the task itself) and the waiter, and decides what completing it means.
	 *
	 * The block lives as long as the call object, so an action that still runs after the waiter was cancelled (its removal
	 * is only processed at the manager's next pass) writes into live memory. The block's object references are reported
	 * to GC by the owner (AddReferencedObjects).
	 */
	class FLatentCall
	{
	public:
		/** Name of the callback target's UFunction the latent action manager calls when the action completes (one int32 parameter, the link id). */
		BPVERSEINTEROP_API static const FName CompletedFunctionName;

		enum class EStartResult : uint8
		{
			/** The call is over, its results are in the block: no action was registered, the waiter stopped waiting during the call, or the call failed with a runtime error. */
			Completed,
			/** An action is registered; OnCompleted ends the call. */
			Pending,
		};

		FLatentCall() = default;
		FLatentCall(const FLatentCall&) = delete;
		FLatentCall& operator=(const FLatentCall&) = delete;

		/**
		 * Gives the call its latent function and the name of its world context parameter (None if it has none), and
		 * initializes the parameter block. Once, before Start. The name comes from the Verse compiler, which reads the
		 * `WorldContext` metadata; cooked builds have none.
		 */
		BPVERSEINTEROP_API void Initialize(UFunction& InFunction, FName InWorldContextParameterName);

		/** The receiver of an instance method call. */
		void SetReceiver(UObject* InReceiver) { Receiver = InReceiver; }

		/** The function's parameter named Name in the parameter block, and the parameter. Null if there is none. */
		BPVERSEINTEROP_API void* FindParameter(FName Name, const FProperty** OutParameter = nullptr) const;

		/** Start has been called. */
		bool WasCalled() const { return bCalled; }

		/** An action is registered for the call and has not completed. */
		bool IsPending() const { return bPending; }

		/**
		 * Fills the hidden parameters and calls the function: the world context parameter with ScopeContext (the active
		 * content scope's world context, as a synchronous reflected call passes), the FLatentActionInfo with
		 * CallbackTarget and CompletedFunctionName. The action is registered in the world of the world context, or of
		 * the receiver of an instance method without one. Raises a Verse runtime error, and completes, when the call
		 * cannot be made. Once.
		 */
		BPVERSEINTEROP_API EStartResult Start(UObject& CallbackTarget, ILatentCallWaiter& Waiter, UObject* ScopeContext);

		/** What the callback target's CompletedFunctionName does: ends a pending call and completes the waiter, unless the completion is stale. */
		BPVERSEINTEROP_API void OnCompleted(ILatentCallWaiter& Waiter);

		/** Removes the action if one is pending (the waiter was cancelled or freed). The parameter block stays. */
		BPVERSEINTEROP_API void RemovePendingAction();

		/** Reports the function, the receiver and the block's object references. */
		BPVERSEINTEROP_API void AddReferencedObjects(FReferenceCollector& Collector, const UObject* Referencer);

		/** Destroys and frees the parameter block; when the owner is destroyed. */
		BPVERSEINTEROP_API void FreeParameters();

	private:
		TObjectPtr<UFunction> Function;
		/** Function's world context parameter, named by the Verse compiler; None if Function has none. */
		FName WorldContextParameterName;
		TObjectPtr<UObject> Receiver;
		/** Function's parameter block, until FreeParameters. */
		uint8* Parms = nullptr;
		/** The world whose latent action manager holds the action, and the callback target it is registered for (the owner). */
		TWeakObjectPtr<UObject> World;
		UObject* CallbackTarget = nullptr;
		int32 UUID = 0;
		bool bCalled = false;
		bool bPending = false;
	};
}
