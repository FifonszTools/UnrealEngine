// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/EnumClassFlags.h"
#include "Online/Trace/TraceIds.h"

#include <type_traits>

namespace UE::Online::Trace
{

/** W3C trace flags. A context keeps only Sampled and drops every other bit it is given. */
enum class ETraceFlags : uint8
{
	None = 0,
	/** The trace is to be exported, not only recorded in this process. */
	Sampled = 1 << 0,
};
ENUM_CLASS_FLAGS(ETraceFlags)

/** Whether the process a context came from may decide sampling for this one. */
enum class EPeerTrust : uint8
{
	/** Another part of the same deployment, such as a server calling a service: its sampled flag is kept. */
	Trusted,
	/** A client, or anything outside the deployment: its trace id is kept, its sampled flag is dropped, and the receiver decides sampling. */
	Untrusted,
};

/** Where a span context was created. Only this process knows: a traceparent does not carry it. */
enum class ESpanContextOrigin : uint8
{
	/** In this process. */
	Local,
	/** In another process that is trusted, and received from it, for example in a traceparent. */
	TrustedRemote,
	/** In another process that is not trusted, such as a client, and received from it. */
	UntrustedRemote,
};

/** The ids and flags of a span that travel with work across threads and processes. */
class FSpanContext
{
public:
	/** An invalid context: no trace, not sampled, local. */
	FSpanContext() = default;

	/**
	 * A context missing either id is the invalid context, whatever flags and origin it is given, and a context from an
	 * untrusted peer never carries the sampled flag. Code building a context from another process's data passes its origin.
	 */
	FSpanContext(const FTraceId& InTraceId, const FSpanId& InSpanId, const ETraceFlags InFlags, const ESpanContextOrigin InOrigin = ESpanContextOrigin::Local)
	{
		if (InTraceId.IsValid() && InSpanId.IsValid())
		{
			TraceId = InTraceId;
			SpanId = InSpanId;
			Flags = InOrigin == ESpanContextOrigin::UntrustedRemote ? ETraceFlags::None : InFlags & ETraceFlags::Sampled;
			Origin = InOrigin;
		}
	}

	/** True when both the trace id and the span id are set. */
	bool IsValid() const
	{
		return TraceId.IsValid() && SpanId.IsValid();
	}

	/** True when the trace is to be exported. Never true for a context from an untrusted peer. */
	bool IsSampled() const
	{
		return EnumHasAnyFlags(Flags, ETraceFlags::Sampled);
	}

	/** True when the context came from another process, trusted or not. False for an invalid context. */
	bool IsRemote() const
	{
		return Origin != ESpanContextOrigin::Local;
	}

	/** True when the context came from a process that is not trusted. False for an invalid context. */
	bool IsFromUntrustedPeer() const
	{
		return Origin == ESpanContextOrigin::UntrustedRemote;
	}

	const FTraceId& GetTraceId() const
	{
		return TraceId;
	}

	const FSpanId& GetSpanId() const
	{
		return SpanId;
	}

	bool operator==(const FSpanContext& Other) const = default;

private:
	FTraceId TraceId;
	FSpanId SpanId;
	ETraceFlags Flags = ETraceFlags::None;
	ESpanContextOrigin Origin = ESpanContextOrigin::Local;
};

static_assert(std::is_trivially_copyable_v<FSpanContext>);

} // UE::Online::Trace
