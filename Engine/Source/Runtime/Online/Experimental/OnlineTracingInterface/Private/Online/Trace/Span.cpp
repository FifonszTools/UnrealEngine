// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Online/Trace/Span.h"

#include "AutoRTFM.h"
#include "Containers/UnrealString.h"
#include "Misc/AssertionMacros.h"
#include "Online/Trace/TraceProvider.h"

#include <atomic>

namespace UE::Online::Trace::Private
{

namespace
{
	/** The span's name and scope, for a report about what a provider returned. */
	FString DescribeSpan(const FTraceScope& Scope, const FSpanName Name)
	{
		return FString::Printf(TEXT("%s in scope %s"), *FString(Name.GetLiteral()), *FString(Scope.GetName()));
	}
}

FSpanHandle StartSpanInProvider(const FTraceScope& Scope, const FSpanName Name, const ESpanKind Kind, const FSpanContext& Parent)
{
	// Callers come here once Scope.bEnabled has read true in IsEnabled(), a relaxed load that keeps the disabled path
	// free of ordering. The registry exchanges Provider (acq_rel), then stores bEnabled with release; an acquire fence
	// after a load that read that store synchronizes with it ([atomics.fences]), so the acquire load of Provider below
	// sees the provider that enabled Scope. Without the fence, weakly ordered hardware may read null here and pass the
	// span through; strongly ordered hardware keeps loads in order, so no test there can show the difference.
	std::atomic_thread_fence(std::memory_order_acquire);
	ITraceProvider* const Provider = GetTraceProvider();
	// IsEnabled() is read without the registry lock, so the provider that enabled Scope may since have been removed
	// or replaced: a removal is handled here, and SetTraceProvider's contract forbids a replacement meanwhile.
	if (!Provider)
	{
		return FSpanAccess::MakeUnrecordedHandle(Parent);
	}
	const FSpanStartRequest Request{ Scope, Name, Kind, Parent };
	FSpanHandle Started;
	if (AutoRTFM::IsClosed())
	{
		// The provider is not transactional. An abort ends the span the transaction started, and its rollback restores
		// the thread's span context stack.
		UE_AUTORTFM_OPEN
		{
			Started = Provider->StartSpan(Request);
		};
		if (FSpanAccess::IsRecorded(Started))
		{
			AutoRTFM::PushOnAbortHandler(FSpanAccess::GetAbortKey(Started), [Started]()
			{
				FSpanAccess::AddEvent(Started, "aborted");
				Started.End();
			});
		}
	}
	else
	{
		Started = Provider->StartSpan(Request);
	}
	const FSpanContext& Context = Started.GetContext();
	ensureMsgf(!FSpanAccess::IsRecorded(Started) || Context.IsValid(),
		TEXT("A trace provider recorded span %s without a valid context, so nothing can be parented to it."), *DescribeSpan(Scope, Name));
	ensureMsgf(!Parent.IsValid() || Context.GetTraceId() == Parent.GetTraceId(),
		TEXT("A trace provider started span %s outside its parent's trace; the span must continue the parent's trace."), *DescribeSpan(Scope, Name));
	ensureMsgf(!Parent.IsValid() || !(Context.GetSpanId() == Parent.GetSpanId()),
		TEXT("A trace provider gave span %s its parent's span id; every started span needs a new one."), *DescribeSpan(Scope, Name));
	return Started;
}

} // UE::Online::Trace::Private
