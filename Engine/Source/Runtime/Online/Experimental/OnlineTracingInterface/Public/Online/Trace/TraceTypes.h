// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

namespace UE::Online::Trace
{

/** The role a span plays in a call between processes or components: OpenTelemetry's span kinds, which exporters map by name. */
enum class ESpanKind : uint8
{
	/** Work inside this process. */
	Internal,
	/** Handling a request that came from elsewhere. */
	Server,
	/** An outgoing request to another process or service. */
	Client,
	/** Sending a message that is handled later, without waiting for it. */
	Producer,
	/** Handling a message sent by a producer. */
	Consumer,
};

/** The kind's name, as OpenTelemetry spells it in its API: what exporters and debugging text show. */
inline const TCHAR* LexToString(const ESpanKind Kind)
{
	switch (Kind)
	{
	case ESpanKind::Internal:
		return TEXT("Internal");
	case ESpanKind::Server:
		return TEXT("Server");
	case ESpanKind::Client:
		return TEXT("Client");
	case ESpanKind::Producer:
		return TEXT("Producer");
	case ESpanKind::Consumer:
		return TEXT("Consumer");
	default:
		return TEXT("Unknown");
	}
}

/** The outcome recorded on a span, as OpenTelemetry defines it. */
enum class ESpanStatus : uint8
{
	/** The default: the operation is not known to have failed. */
	Unset,
	/** Marked successful by the code that owns the span; final. */
	Ok,
	/** The operation failed; a short error code goes with it. */
	Error,
};

/** The status's name, as OpenTelemetry spells it in its API. */
inline const TCHAR* LexToString(const ESpanStatus Status)
{
	switch (Status)
	{
	case ESpanStatus::Unset:
		return TEXT("Unset");
	case ESpanStatus::Ok:
		return TEXT("Ok");
	case ESpanStatus::Error:
		return TEXT("Error");
	default:
		return TEXT("Unknown");
	}
}

/** The value type an attribute key accepts. */
enum class EAttributeType : uint8
{
	Bool,
	Int64,
	Double,
	String,
};

/** How carefully an attribute's value must be handled once recorded. */
enum class EAttributeSensitivity : uint8
{
	/** No class was given: providers drop the value. The zero value, so a class nobody set fails closed. */
	Unclassified,
	/** Neither personal nor secret: providers may export and log the value. */
	None,
	/** Personal data: exported for the ingest pipeline to drop or hash, and left out of logs in Shipping builds. */
	Pii,
	/** Secret, such as a credential: never exported or logged, in any build. */
	Sensitive,
};

/**
 * What a key's values look like: a FreeText key is dropped on every sink unless a schema keeps it, other shapes are
 * kept. A schema override matches a key by name only.
 */
enum class EAttributeShape : uint8
{
	/** A Bool, Int64 or Double key's shape, and no String key's. */
	Scalar,
	/** One of a small, fixed set of values. */
	Enumerated,
	/** An identifier: an id, a code or a name chosen from code. */
	Identifier,
	/** Text a person or another system wrote, which may hold anything. */
	FreeText,
};

} // UE::Online::Trace
