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

} // UE::Online::Trace
