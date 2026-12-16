// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Online/Trace/SpanContext.h"

namespace UE::Online::Trace
{

/**
 * The context the innermost live FSpanActivation, or FScopedSpan of an enabled scope, made current on this thread;
 * invalid when there is none or with tracing compiled out. Owned spans never become current.
 *
 * The context is per thread: it does not follow work onto other threads or into UE::Tasks, and a task that a waiting
 * thread runs inline sees the waiting code's context. To parent work that runs elsewhere, capture the context where
 * the work is launched and activate it with FSpanActivation where it runs.
 */
[[nodiscard]] ONLINETRACINGINTERFACE_API FSpanContext GetCurrentSpanContext();

/** Whether the calling thread runs code a provider's drain calls, such as a sink, where a start records nothing. */
[[nodiscard]] ONLINETRACINGINTERFACE_API bool IsTracingSuppressedOnThisThread();

namespace Private
{
	/** One suppression scope on the calling thread; use FTracingSuppressionScope. */
	ONLINETRACINGINTERFACE_API void EnterTracingSuppression();
	ONLINETRACINGINTERFACE_API void LeaveTracingSuppression();

	/** Makes Context current on this thread and returns the one it replaced. Activations call it in strict nesting. */
	ONLINETRACINGINTERFACE_API FSpanContext ExchangeCurrentSpanContext(const FSpanContext& Context);

#if DO_ENSURE
	/** The thread an activation was made on and how deeply it nests there, so that its end can be checked. */
	struct FActivationRecord
	{
		uint32 ThreadId = 0;
		uint32 Depth = 0;
	};

	/** Makes Context current on this thread, as ExchangeCurrentSpanContext does, and fills Record for EndActivation. */
	ONLINETRACINGINTERFACE_API FSpanContext BeginActivation(const FSpanContext& Context, FActivationRecord& Record);

	/**
	 * Ends the activation Record describes, which made Activated current in place of Previous. In order on its own
	 * thread it restores Previous. Out of order on its own thread it fails an ensure naming Activated's ids, and still
	 * restores Previous. On another thread it fails an ensure and changes neither thread's context.
	 */
	ONLINETRACINGINTERFACE_API void EndActivation(const FSpanContext& Previous, const FSpanContext& Activated, const FActivationRecord& Record);
#endif
}

/** Suppresses tracing on the calling thread while it lives; scopes nest. */
class FTracingSuppressionScope
{
public:
	FTracingSuppressionScope()
	{
		Private::EnterTracingSuppression();
	}

	~FTracingSuppressionScope()
	{
		Private::LeaveTracingSuppression();
	}

	FTracingSuppressionScope(const FTracingSuppressionScope&) = delete;
	FTracingSuppressionScope& operator=(const FTracingSuppressionScope&) = delete;
};

} // UE::Online::Trace
