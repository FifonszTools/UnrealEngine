// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Async/UniqueLock.h"
#include "Containers/UnrealString.h"

#include "AIAssistantWebJavaScriptResultDelegate.h"

namespace UE::AIAssistant
{
	class FWebJavaScriptResultDelegateAccessor
	{
	public:
		// Call Delegate.HandleResult().
		static void CallHandleResult(
			UAIAssistantWebJavaScriptResultDelegate& Delegate,
			const FString& HandlerId, const FString& ResultJson, bool bResultJsonIsError)
		{
			Delegate.HandleResult(HandlerId, ResultJson, bResultJsonIsError);
		}

		// Call Delegate.HandleResultWithReply(), as JavaScript calling the bound object does.
		static FString CallHandleResultWithReply(
			UAIAssistantWebJavaScriptResultDelegate& Delegate,
			const FString& HandlerId, const FString& ResultJson, bool bResultJsonIsError)
		{
			return Delegate.HandleResultWithReply(HandlerId, ResultJson, bResultJsonIsError);
		}

		// The calls still registered with Delegate: handlers and pending futures alike.
		static int32 GetNumberOfPendingCalls(UAIAssistantWebJavaScriptResultDelegate& Delegate)
		{
			UE::TUniqueLock Lock(Delegate.PendingCallsLock);
			return Delegate.PendingCalls.Num();
		}
	};
}
