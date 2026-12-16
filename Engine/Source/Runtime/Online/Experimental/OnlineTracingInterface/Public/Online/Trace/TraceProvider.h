// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Online/Trace/SpanContext.h"
#include "Online/Trace/SpanHandle.h"
#include "Online/Trace/SpanName.h"
#include "Online/Trace/SpanRecorder.h"
#include "Online/Trace/TraceScope.h"
#include "Online/Trace/TraceTypes.h"
#include "Templates/Function.h"

namespace UE::Online::Trace
{

/** A span to start, with its parent already resolved. The scope and the name are valid only during StartSpan: copy what you keep. */
struct FSpanStartRequest
{
	const FTraceScope& Scope;
	FSpanName Name;
	ESpanKind Kind = ESpanKind::Internal;
	/** The explicit parent or the thread's current span; invalid for a new trace, and remote when it came from another process, trusted or not. */
	FSpanContext Parent;
};

/**
 * What records spans in this process. A provider, and the recorder its handles call, are never freed while a handle
 * may still reach them. In production the provider is installed once and never destroyed: removing it at shutdown
 * leaves it in memory, so a late write from any thread reaches a live recorder, which ignores it. A test keeps its
 * provider until its spans have ended and its threads have finished, then restores the previous one. Until a
 * provider is installed every scope stays disabled.
 */
class ITraceProvider
{
public:
	virtual ~ITraceProvider() = default;

	/**
	 * Whether spans from Scope should reach this provider. Asked for every listed scope when the provider is
	 * installed, for each scope listed later, and again on RefreshTraceScopes(), on any thread. It may run during a
	 * module's static initialization, so it must be quick and must not wait on other threads. Called with the scope
	 * list locked, so it must not call SetTraceProvider, RefreshTraceScopes or ForEachTraceScope, nor load a module
	 * that defines a scope: such a call fails an ensure and is refused, changing nothing. Unloading a module that
	 * defines a scope from it is a fatal error.
	 */
	virtual bool ShouldEnableScope(const FTraceScope& Scope) const = 0;

	/**
	 * Starts a span in an enabled scope, on any thread, without blocking. Returns a handle from MakeSpanHandle whose
	 * context is new and local: a new span id in the parent's trace, keeping a local or trusted parent's sampled
	 * flag, or a new trace at a root; under a parent from an untrusted peer the provider decides sampling. The handle
	 * has a recorder for a span this provider records, and only the context for one it does not. A recorded handle
	 * without a valid context, or a context outside a valid parent's trace or with the parent's span id, fails an
	 * ensure.
	 */
	virtual FSpanHandle StartSpan(const FSpanStartRequest& Request) = 0;

protected:
	/** A handle that records nothing and carries Context: no context at all when Context is invalid. */
	static FSpanHandle MakeSpanHandle(const FSpanContext& Context)
	{
		return Private::FSpanAccess::MakeUnrecordedHandle(Context);
	}

	/**
	 * A handle to a span Recorder records under Id, with its own Context. Only a provider makes one, so only a handle
	 * a provider made reaches a recorder.
	 */
	static FSpanHandle MakeSpanHandle(const FSpanContext& Context, ISpanRecorder& Recorder, const FSpanRecordId Id)
	{
		FSpanHandle Handle;
		Handle.Context = Context;
		Handle.Recorder = &Recorder;
		Handle.RecordId = Id;
		return Handle;
	}
};

/** The installed provider, or null. */
ONLINETRACINGINTERFACE_API ITraceProvider* GetTraceProvider();

/**
 * Installs Provider, or none when null, and returns the provider it replaced. Every scope is enabled or disabled as
 * the new provider decides. Installing the first provider is safe while spans start on other threads; replacing or
 * removing one is not, so only single-threaded setup, such as a test installing its own, may do that. A provider and
 * its recorder must outlive every copy of every handle to a span it started, ended or not; in production that means
 * for the life of the process. Called from a provider callback or a scope visitor it fails an ensure and is refused:
 * it changes nothing and returns the installed provider.
 */
ONLINETRACINGINTERFACE_API ITraceProvider* SetTraceProvider(ITraceProvider* Provider);

/** Asks the installed provider again which scopes to enable, after its own settings changed. Refused, like SetTraceProvider, from a callback. */
ONLINETRACINGINTERFACE_API void RefreshTraceScopes();

/**
 * Calls Visitor for every listed scope, with the list locked. Visitor may call GetTraceProvider, but must not call
 * SetTraceProvider, RefreshTraceScopes or ForEachTraceScope, nor load a module that defines a scope: such a call fails
 * an ensure and is refused. Unloading a module that defines a scope from it is a fatal error.
 */
ONLINETRACINGINTERFACE_API void ForEachTraceScope(TFunctionRef<void(const FTraceScope&)> Visitor);

} // UE::Online::Trace
