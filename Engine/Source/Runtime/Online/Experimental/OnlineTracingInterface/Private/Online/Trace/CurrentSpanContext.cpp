// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Online/Trace/CurrentSpanContext.h"

#include "Containers/UnrealString.h"
#include "HAL/PlatformTLS.h"
#include "Misc/AssertionMacros.h"
#include "Online/Trace/TraceIds.h"

namespace UE::Online::Trace
{

namespace Private
{
	// The top of this thread's stack of activations; each activation keeps the context it replaced.
	static constinit thread_local FSpanContext GCurrentSpanContext;

	// How many suppression scopes this thread is in, beside its context stack as the thread-local rule asks.
	static constinit thread_local uint32 GSuppressionDepth = 0;

#if DO_ENSURE
	// How many activations made on this thread are live, so each one's end can be checked against its own depth. An
	// activation ended on another thread is never taken off, so the activations enclosing it fail the check too; like
	// every ensure, the check reports once per call site per run.
	static constinit thread_local uint32 GActivationDepth = 0;
#endif

	void EnterTracingSuppression()
	{
		++GSuppressionDepth;
	}

	void LeaveTracingSuppression()
	{
		--GSuppressionDepth;
	}

	FSpanContext ExchangeCurrentSpanContext(const FSpanContext& Context)
	{
		const FSpanContext Previous = GCurrentSpanContext;
		GCurrentSpanContext = Context;
		return Previous;
	}

#if DO_ENSURE
	FSpanContext BeginActivation(const FSpanContext& Context, FActivationRecord& Record)
	{
		Record.ThreadId = FPlatformTLS::GetCurrentThreadId();
		Record.Depth = ++GActivationDepth;
		return ExchangeCurrentSpanContext(Context);
	}

	void EndActivation(const FSpanContext& Previous, const FSpanContext& Activated, const FActivationRecord& Record)
	{
		if (Record.ThreadId != FPlatformTLS::GetCurrentThreadId())
		{
			// Restoring here would overwrite this thread's context, and nothing could restore the other thread's.
			ensureMsgf(false, TEXT("An activation of span %s in trace %s ended on another thread than the one that made it; neither thread's current span was changed."),
				*LexToString(Activated.GetSpanId()), *LexToString(Activated.GetTraceId()));
			return;
		}
		// The depth catches a thread's first out-of-order end, not every later one: activate A and B, end A (caught),
		// activate C, end B: B's depth is now C's, so B passes unreported and restores A's context while C is live.
		ensureMsgf(Record.Depth == GActivationDepth, TEXT("An activation of span %s in trace %s ended out of order; spans started after it get the wrong parent."),
			*LexToString(Activated.GetSpanId()), *LexToString(Activated.GetTraceId()));
		--GActivationDepth;
		ExchangeCurrentSpanContext(Previous);
	}
#endif
}

FSpanContext GetCurrentSpanContext()
{
	return Private::GCurrentSpanContext;
}

bool IsTracingSuppressedOnThisThread()
{
	return Private::GSuppressionDepth != 0;
}

} // UE::Online::Trace
