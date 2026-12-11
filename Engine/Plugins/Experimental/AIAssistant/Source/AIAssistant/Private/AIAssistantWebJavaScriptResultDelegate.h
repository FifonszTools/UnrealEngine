// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Async/Mutex.h"
#include "Async/Future.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Object.h"

#include "ToolsetRegistry/DelegateHandle.h"
#include "AIAssistantWebJavaScriptDelegateBinder.h"

#include "AIAssistantWebJavaScriptResultDelegate.generated.h"

namespace UE::AIAssistant
{
	class FWebJavaScriptResultDelegateAccessor;
}

// Routes a JavaScript function call to a C++ handler (ResultHandler).
//
// This is registered with a JavaScript execution environment (e.g a web browser) using Bind().
// After binding, C++ result handlers can be registered to handle callbacks using
// RegisterResultHandler().
UCLASS(MinimalAPI)
class UAIAssistantWebJavaScriptResultDelegate : public UObject
{
	// Expose this class to a test accessor object.
	friend class UE::AIAssistant::FWebJavaScriptResultDelegateAccessor;

	GENERATED_BODY()

public:
	// Result of a JavaScript execution.
	struct FResult
	{
		// JSON representation of a JavaScript function's result or error object.
		FString Json;
		// Whether an error occurred, i.e ResultJson is represents an error object.
		bool bJsonIsError;
	};

	// Context passed to a result handler.
	struct FResultHandlerContext : public FResult
	{
		// ID of the handler, this is used internally by
		// UAIAssistantWebJavaScriptResultDelegate.
		FString HandlerId;
	};

	// Whether or not the handler should remain registered or be unregistered after running.
	enum class EHandlerStatus
	{
		Continue,
		Unregister
	};

	// Handles a JavaScript execution result.
	// This functor should return EHandlerStatus::Unregister to unregister the handler or
	// EHandlerStatus::Continue to leave the handler registered for future callbacks.
	using FResultHandler = TFunction<EHandlerStatus(FResultHandlerContext&&)>;

	// What a replying callback returns: whether it stays registered, and the reply for the
	// JavaScript caller.
	struct FHandlerReply
	{
		EHandlerStatus Status = EHandlerStatus::Continue;
		// JSON the JavaScript caller's Promise resolves with; empty resolves it with an empty
		// string, which the caller reads as no reply.
		FString Json;
	};

public:
	// Bind this object to a JavaScript execution environment as Name ("aiassistantresultdelegate").
	AIASSISTANT_API void Bind(
		UE::AIAssistant::IWebJavaScriptDelegateBinder& WebJavaScriptDelegateBinder,
		FSimpleMulticastDelegate& UnbindDelegate = FCoreDelegates::OnPreExit);

	// Unregister this object from the previous JavaScript delegate binder, cancel every pending
	// future and drop every registered handler. A canceled future's continuation runs inside this
	// call. A handler registered afterwards waits for the next Unbind() or for destruction; the
	// web API releases its reference to this object when it is unbound, so it never registers one.
	// NOTE: This must be called before the bound IWebJavaScriptDelegateBinder is destroyed. It's not
	// possible to rely upon automatic object lifetimes as this is a UObject and therefore can be
	// garbage collected way far later than all references to it are dropped.
	AIASSISTANT_API void Unbind();

	// Register a handler for a JavaScript execution returning the ID that should be passed to this
	// delegate.
	AIASSISTANT_API FString RegisterResultHandler(FResultHandler&& Handler);

	// Register a handler that completes a future when it's executed.
	// This handler will always only be executed once. The future is canceled by Unbind().
	AIASSISTANT_API TPair<FString, TFuture<FResult>> RegisterResultHandlerForFuture();

	// Register a callback that may be called multiple times. Return EHandlerStatus::Unregister
	// from the callback to unregister the handler, or explicitly call UnregisterResultHandler.
	AIASSISTANT_API FString RegisterResultHandlerForCallback(TFunction<EHandlerStatus(FResult)> Callback);

	// Register a callback that may be called multiple times and replies to its JavaScript caller.
	// Called through the format string from FormatJavaScriptReplyingHandler(), its reply becomes
	// the value the caller's Promise resolves with; called through FormatJavaScriptHandler(), its
	// reply is dropped. Return EHandlerStatus::Unregister in the reply to unregister the handler,
	// or explicitly call UnregisterResultHandler.
	AIASSISTANT_API FString RegisterResultHandlerForReplyingCallback(
		TFunction<FHandlerReply(FResult)> Callback);

	// Unregister a previously registered handler with the specified ID. A future registered under
	// the ID that has not completed is canceled, and its continuation runs inside this call.
	AIASSISTANT_API void UnregisterResultHandler(const FString& HandlerId);

	// Generate a FString::Format() format string to call the JavaScript function associated with
	// the handler using the specified ID. The returned format string has two arguments "{0}"
	// that expects to accept an object that can be serialized as JSON to pass to the
	// ResultHandler and "{1}" which should be truthy if the result is an error, falsey otherwise.
	AIASSISTANT_API FString FormatJavaScriptHandler(const FString& HandlerId) const;

	// Generate a FString::Format() format string, with the same two arguments as
	// FormatJavaScriptHandler(), for a JavaScript expression that calls the handler using the
	// specified ID and evaluates to a Promise. The Promise resolves with the reply JSON a
	// callback registered through RegisterResultHandlerForReplyingCallback() returned, or with an
	// empty string when the handler returned none or is no longer registered.
	AIASSISTANT_API FString FormatJavaScriptReplyingHandler(const FString& HandlerId) const;

	// Get the name of the delegate.
	AIASSISTANT_API const FString& GetName() const;

protected:
	// Handle the result of an execution.
	// HandlerId is the unique ID of the execution, ResultJson is the result of the execution or
	// an error as JSON and bResultJsonIsError is true if ResultJson is an error.
	UFUNCTION(BlueprintCallable, Category = "JavaScript", meta = (BlueprintInternalUseOnly))
	AIASSISTANT_API void HandleResult(
		const FString& HandlerId, const FString& ResultJson, bool bResultJsonIsError);

	// Handle the result of an execution as HandleResult() does, and return the handler's reply.
	// A bound UFUNCTION called from JavaScript returns a Promise there, which the web browser
	// resolves with this return value. Empty when the handler has no reply or is not registered.
	UFUNCTION(BlueprintCallable, Category = "JavaScript", meta = (BlueprintInternalUseOnly))
	AIASSISTANT_API FString HandleResultWithReply(
		const FString& HandlerId, const FString& ResultJson, bool bResultJsonIsError);

	// Called when the object starts being destroyed, this unbinds and cancels all pending
	// promises.
	void BeginDestroy() override;

private:
	// Handles a JavaScript execution result and replies to the caller.
	using FReplyingResultHandler = TFunction<FHandlerReply(FResultHandlerContext&&)>;

	// A registered JavaScript call that has not finished with this object: its handler, and the
	// promise it completes when it was registered through RegisterResultHandlerForFuture().
	struct FPendingCall
	{
		TSharedPtr<FReplyingResultHandler> Handler;
		TOptional<TPromise<FResult>> Promise;
	};

	// Run the handler registered under HandlerId, unregistering it if it asks to be.
	// Returns its reply, empty when it has none or no handler is registered under the ID.
	FString RunResultHandler(
		const FString& HandlerId, const FString& ResultJson, bool bResultJsonIsError);

	// Register a handler for a JavaScript execution with the specified ID. The handler's reply
	// carries its status and no JSON.
	void RegisterResultHandlerWithId(
		FResultHandler&& Handler, const FString& HandlerId, TOptional<TPromise<FResult>>&& Promise);

	// Take every pending call out, then cancel the promises among them. The lock is not held
	// while a promise is set, so a continuation that registers a handler of its own does not
	// deadlock on it.
	void DrainPendingCalls();

	// Complete a pending promise if the handler associated with the result is still available.
	void TryCompletePendingPromise(FResultHandlerContext&& ResultHandlerContext);

private:
	mutable UE::FMutex NameLock; // Guards Name
	// Name of the delegate that is lazily initialized to avoid exposing this as a UObject
	// property.
	mutable FString Name;
	UE::FMutex PendingCallsLock; // Guards PendingCalls
	TMap<FString, FPendingCall> PendingCalls;
	TOptional<UE::AIAssistant::FScopedWebJavaScriptDelegateBinder>
		ScopedWebJavaScriptDelegateBinder;

	UE::ToolsetRegistry::FDelegateHandleRaii OnPreExitDelegateHandle;

private:
	// Create a handler ID.
	static FString CreateHandlerId();

public:
	// Base name of this object when registered with the JavaScript binder.
	static AIASSISTANT_API const FString BaseName;
	// JSON result when a promise / future is canceled.
	static AIASSISTANT_API const FString CanceledError;
};
