// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AIAssistantWebJavaScriptResultDelegate.h"

#include "Async/UniqueLock.h"
#include "Templates/SharedPointer.h"

// Name of this object when registered with the JavaScript binder.
// NOTE: This is lower case as FCEFJSScripting::GetBindingName() will silently change the name
// to lower case if FCEFJSScripting::bJSBindingToLoweringEnabled is true (the default).
const FString UAIAssistantWebJavaScriptResultDelegate::BaseName(TEXT("aiassistantresultdelegate"));
// Result set when a promise is canceled.
const FString UAIAssistantWebJavaScriptResultDelegate::CanceledError(
	TEXT(R"json("canceled")json"));

void UAIAssistantWebJavaScriptResultDelegate::Bind(
	UE::AIAssistant::IWebJavaScriptDelegateBinder& WebJavaScriptDelegateBinder,
	FSimpleMulticastDelegate& UnbindDelegate)
{
	ScopedWebJavaScriptDelegateBinder.Emplace(
		WebJavaScriptDelegateBinder, GetName(), this, true /* bIsPermanent */);
	OnPreExitDelegateHandle = UE::ToolsetRegistry::FDelegateHandleRaii::Create(
		UnbindDelegate,
		UnbindDelegate.AddUObject(
			this, &UAIAssistantWebJavaScriptResultDelegate::Unbind));
}

void UAIAssistantWebJavaScriptResultDelegate::Unbind()
{
	ScopedWebJavaScriptDelegateBinder.Reset();
	// Released before the drain, whose continuations may bind this object again and take a new
	// subscription that this call must leave in place.
	OnPreExitDelegateHandle.Reset();
	DrainPendingCalls();
}

FString UAIAssistantWebJavaScriptResultDelegate::CreateHandlerId()
{
	return FGuid::NewGuid().ToString(EGuidFormats::DigitsLower);
}

void UAIAssistantWebJavaScriptResultDelegate::RegisterResultHandlerWithId(
	FResultHandler&& Handler, const FString& HandlerId, TOptional<TPromise<FResult>>&& Promise)
{
	TSharedPtr<FReplyingResultHandler> ReplyingHandler = MakeShared<FReplyingResultHandler>(
		[Handler = MoveTemp(Handler)](FResultHandlerContext&& ResultHandlerContext) mutable
		{
			return FHandlerReply{ Handler(MoveTemp(ResultHandlerContext)) };
		});
	UE::TUniqueLock Lock(PendingCallsLock);
	PendingCalls.Emplace(HandlerId, FPendingCall{ MoveTemp(ReplyingHandler), MoveTemp(Promise) });
}

void UAIAssistantWebJavaScriptResultDelegate::UnregisterResultHandler(const FString& HandlerId)
{
	TOptional<FPendingCall> Removed;
	{
		UE::TUniqueLock Lock(PendingCallsLock);
		if (FPendingCall* Call = PendingCalls.Find(HandlerId))
		{
			Removed.Emplace(MoveTemp(*Call));
			PendingCalls.Remove(HandlerId);
		}
	}
	// A future whose handler is withdrawn before it ran would otherwise never resolve.
	if (Removed.IsSet() && Removed->Promise.IsSet())
	{
		Removed->Promise->SetValue(FResult{ CanceledError, true });
	}
}

FString UAIAssistantWebJavaScriptResultDelegate::RegisterResultHandler(FResultHandler&& Handler)
{
	FString HandlerId = CreateHandlerId();
	RegisterResultHandlerWithId(MoveTemp(Handler), HandlerId, TOptional<TPromise<FResult>>());
	return HandlerId;
}

TPair<FString, TFuture<UAIAssistantWebJavaScriptResultDelegate::FResult>>
UAIAssistantWebJavaScriptResultDelegate::RegisterResultHandlerForFuture()
{
	FString HandlerId = CreateHandlerId();
	TPromise<FResult> Promise;
	TFuture<FResult> Future = Promise.GetFuture();
	RegisterResultHandlerWithId(
		[this](FResultHandlerContext&& ResultHandlerContext) mutable -> EHandlerStatus
		{
			TryCompletePendingPromise(MoveTemp(ResultHandlerContext));
			return EHandlerStatus::Unregister;
		},
		HandlerId,
		TOptional<TPromise<FResult>>(MoveTemp(Promise)));
	return TPair<FString, TFuture<FResult>>(MoveTemp(HandlerId), MoveTemp(Future));
}

FString UAIAssistantWebJavaScriptResultDelegate::RegisterResultHandlerForCallback(
	TFunction<EHandlerStatus(FResult)> Callback)
{
	FString HandlerId = CreateHandlerId();
	RegisterResultHandlerWithId(
		[Callback=MoveTemp(Callback)](FResultHandlerContext ResultHandlerContext) mutable ->
			UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus
		{
			return Callback(MoveTemp(ResultHandlerContext));
		},
		HandlerId,
		TOptional<TPromise<FResult>>());
	return HandlerId;
}

FString UAIAssistantWebJavaScriptResultDelegate::RegisterResultHandlerForReplyingCallback(
	TFunction<FHandlerReply(FResult)> Callback)
{
	FString HandlerId = CreateHandlerId();
	FPendingCall Call;
	Call.Handler = MakeShared<FReplyingResultHandler>(
		[Callback = MoveTemp(Callback)](FResultHandlerContext&& ResultHandlerContext) mutable
		{
			return Callback(MoveTemp(ResultHandlerContext));
		});
	UE::TUniqueLock Lock(PendingCallsLock);
	PendingCalls.Emplace(HandlerId, MoveTemp(Call));
	return HandlerId;
}

void UAIAssistantWebJavaScriptResultDelegate::HandleResult(
	const FString& HandlerId, const FString& ResultJson, bool bResultJsonIsError)
{
	// Only a call through FormatJavaScriptReplyingHandler() has a caller waiting for the reply.
	RunResultHandler(HandlerId, ResultJson, bResultJsonIsError);
}

FString UAIAssistantWebJavaScriptResultDelegate::HandleResultWithReply(
	const FString& HandlerId, const FString& ResultJson, bool bResultJsonIsError)
{
	return RunResultHandler(HandlerId, ResultJson, bResultJsonIsError);
}

FString UAIAssistantWebJavaScriptResultDelegate::RunResultHandler(
	const FString& HandlerId, const FString& ResultJson, bool bResultJsonIsError)
{
	TSharedPtr<FReplyingResultHandler> Handler;
	{
		UE::TUniqueLock Lock(PendingCallsLock);
		const FPendingCall* Call = PendingCalls.Find(HandlerId);
		if (!Call)
		{
			return FString();
		}
		Handler = Call->Handler;
	}
	FResultHandlerContext Context{ { ResultJson, bResultJsonIsError }, HandlerId };
	FHandlerReply Reply = (*Handler)(MoveTemp(Context));
	if (Reply.Status == EHandlerStatus::Unregister)
	{
		UnregisterResultHandler(HandlerId);
	}
	return MoveTemp(Reply.Json);
}

FString UAIAssistantWebJavaScriptResultDelegate::FormatJavaScriptHandler(const FString& HandlerId) const
{
	return FString::Printf(
		TEXT(R"js(window.ue.%s.%s("%s", JSON.stringify({0}), {1});)js"),
		*GetName(),
		*GET_FUNCTION_NAME_CHECKED(
			UAIAssistantWebJavaScriptResultDelegate, HandleResult).ToString().ToLower(),
		*HandlerId);
}

FString UAIAssistantWebJavaScriptResultDelegate::FormatJavaScriptReplyingHandler(
	const FString& HandlerId) const
{
	return FString::Printf(
		TEXT(R"js(window.ue.%s.%s("%s", JSON.stringify({0}), {1}))js"),
		*GetName(),
		*GET_FUNCTION_NAME_CHECKED(
			UAIAssistantWebJavaScriptResultDelegate, HandleResultWithReply).ToString().ToLower(),
		*HandlerId);
}

const FString& UAIAssistantWebJavaScriptResultDelegate::GetName() const
{
	UE::TUniqueLock Lock(NameLock);
	if (Name.IsEmpty())
	{
		Name = FString::Printf(
			TEXT("%s_%s"), *BaseName,
			*FGuid::NewGuid().ToString(EGuidFormats::DigitsLower));
	}
	return Name;
}

void UAIAssistantWebJavaScriptResultDelegate::BeginDestroy()
{
	Super::BeginDestroy();
	Unbind();
}

void UAIAssistantWebJavaScriptResultDelegate::DrainPendingCalls()
{
	TMap<FString, FPendingCall> Drained;
	{
		UE::TUniqueLock Lock(PendingCallsLock);
		Drained = MoveTemp(PendingCalls);
		PendingCalls.Empty();
	}
	for (TPair<FString, FPendingCall>& HandlerIdAndCall : Drained)
	{
		if (HandlerIdAndCall.Value.Promise.IsSet())
		{
			HandlerIdAndCall.Value.Promise->SetValue(FResult{ CanceledError, true });
		}
	}
}

void UAIAssistantWebJavaScriptResultDelegate::TryCompletePendingPromise(
	FResultHandlerContext&& ResultHandlerContext)
{
	TOptional<TPromise<FResult>> PromiseToFulfill;
	{
		UE::TUniqueLock Lock(PendingCallsLock);
		FPendingCall* Call = PendingCalls.Find(ResultHandlerContext.HandlerId);
		if (Call && Call->Promise.IsSet())
		{
			PromiseToFulfill = MoveTemp(Call->Promise);
			Call->Promise.Reset();
		}
	}
	if (PromiseToFulfill.IsSet())
	{
		// NOTE: If PendingCallsLock is held when this is set any calls to register
		// handlers will attempt to acquire PendingCallsLock and deadlock.
		PromiseToFulfill->SetValue(MoveTemp(ResultHandlerContext));
	}
}
